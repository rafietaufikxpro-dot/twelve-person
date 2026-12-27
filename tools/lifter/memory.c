/* The guest's memory.

   The guest's code uses its own addresses for everything: its code, its data and its
   stack. So the runtime places the guest's memory at those addresses and the lifted
   code can load and store without translating anything.

   The range is reserved with the operating system, so the pointer the guest gets is
   the address the guest expects. */

#include "runtime.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#include <time.h>
#endif

/* The offset between the guest's addresses and the host's. It is zero when the host
   could give out the guest's own addresses. */
uint64_t g_guest_base = 0;

/* Place the guest's memory somewhere the host can give out.

   The guest's addresses are translated by an offset, so the memory is asked for at
   any free address and the offset is set so that the guest's own address 0 lands
   at the start of the range the host gave out. */
void *guest_map(uint64_t base, uint64_t size)
{
    if (size == 0)
        return NULL;

    void *host = NULL;
#ifdef _WIN32
    /* the operating system picks the address; the guest's addresses are translated
       by an offset, so the address itself does not matter */
    /* Reserve the full guest virtual address space (e.g. 80 GB so AliasRegion
       can host Nintendo's 60 GB VAMM reservation with 0 physical RAM up front),
       and commit the initial low 512 MB (code, data, heap, TCB, stack). */
    if (size > 0x20000000ULL) {
        host = VirtualAlloc(NULL, (size_t)size, MEM_RESERVE, PAGE_NOACCESS);
        if (!host)
            return NULL;
        if (!VirtualAlloc(host, 0x20000000ULL, MEM_COMMIT, PAGE_READWRITE)) {
            VirtualFree(host, 0, MEM_RELEASE);
            return NULL;
        }
    } else {
        host = VirtualAlloc(NULL, (size_t)size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!host)
            return NULL;
    }
#else
    host = mmap(NULL, size, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (host == MAP_FAILED)
        return NULL;
#endif

    /* the offset so that the guest's address base lands at the start */
    g_guest_base = (uint64_t)(uintptr_t)host - base;
    return host;
}

int guest_commit(uint64_t addr, uint64_t size)
{
    if (size == 0)
        return 1;
#ifdef _WIN32
    return VirtualAlloc(guest_ptr(addr), (size_t)size, MEM_COMMIT, PAGE_READWRITE) != NULL;
#else
    (void)addr; (void)size;
    return 1;
#endif
}

int guest_decommit(uint64_t addr, uint64_t size)
{
    if (size == 0)
        return 1;
#ifdef _WIN32
    return VirtualFree(guest_ptr(addr), (size_t)size, MEM_DECOMMIT) != 0;
#else
    (void)addr; (void)size;
    return 1;
#endif
}

void guest_unmap(void *address, uint64_t size)
{
    if (!address || size == 0)
        return;

#ifdef _WIN32
    uint64_t granularity = 64 * 1024;
    uintptr_t start = (uintptr_t)address & ~(granularity - 1);
    uintptr_t end = ((uintptr_t)address + size + granularity - 1) & ~(granularity - 1);
    VirtualFree((void *)start, (size_t)(end - start), MEM_RELEASE);
#else
    munmap(address, (size_t)size);
#endif
    g_guest_base = 0;
}

/* The thread's own block. The guest reads its address from tpidrro_el0 and hangs its
   thread-local data off it, so it has to be guest memory that stays put. It sits above
   the heap and below the stack, which the program does not use for anything else. */
#define GUEST_TCB 0x1f800000u
#define GUEST_TCB_SLOT 0x1f8u     /* where the block names the thread's data */
#define GUEST_TCB_DATA 0x1000u    /* the thread's data itself, inside the same range */
#define GUEST_TCB_ID 0x1b0u       /* the thread's id, which the lock code reads */

static _Thread_local uint64_t g_thread_pointer;
static _Thread_local uint64_t g_user_tpidr;

uint64_t guest_thread_pointer(void)
{
    if (g_thread_pointer)
        return g_thread_pointer;
    uint64_t block = GUEST_TCB;
    memset(guest_ptr(block), 0, 0x2000);
    *(uint64_t *)guest_ptr(block + GUEST_TCB_SLOT) = block + GUEST_TCB_DATA;
    *(uint32_t *)guest_ptr(block + GUEST_TCB_DATA + GUEST_TCB_ID) = 1;
    g_thread_pointer = block;
    return block;
}

void guest_set_tpidrro(uint64_t address)
{
    g_thread_pointer = address;
}

void guest_set_thread_pointer(uint64_t address)
{
    g_user_tpidr = address;
}

/* The system counter. The Switch counts at 19.2 MHz; the host's counter is scaled
   to that rate so the guest's timing comes out right. */
uint64_t guest_tick(void)
{
#ifdef _WIN32
    static LARGE_INTEGER freq, start;
    LARGE_INTEGER now;
    if (!freq.QuadPart) {
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&start);
    }
    QueryPerformanceCounter(&now);
    uint64_t t = (uint64_t)(now.QuadPart - start.QuadPart);
    uint64_t f = (uint64_t)freq.QuadPart;
    return (t / f) * 19200000ULL + (t % f) * 19200000ULL / f;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 19200000ULL + (uint64_t)ts.tv_nsec * 192ULL / 10000ULL;
#endif
}

/* The floating-point control and status registers. The host's own rounding is left
   alone; the values are kept so the guest reads back what it wrote. */
static uint64_t g_fpcr, g_fpsr;
uint64_t guest_get_fpcr(void) { return g_fpcr; }
void guest_set_fpcr(uint64_t value) { g_fpcr = value; }
uint64_t guest_get_fpsr(void) { return g_fpsr; }
void guest_set_fpsr(uint64_t value) { g_fpsr = value; }
