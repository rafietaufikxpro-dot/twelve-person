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
    host = VirtualAlloc(NULL, (size_t)size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!host)
        return NULL;
    memset(host, 0, (size_t)size);
#else
    host = mmap(NULL, size, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (host == MAP_FAILED)
        return NULL;
    memset(host, 0, size);
#endif

    /* the offset so that the guest's address base lands at the start */
    g_guest_base = (uint64_t)(uintptr_t)host - base;
    return host;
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
