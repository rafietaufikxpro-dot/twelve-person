/* The bodies of the SDK functions of item 6: memory, threads, mutexes and time.
 *
 * The generated file nn_stubs.c has the signatures and calls the function of the same
 * name here, so the symbols the game asks for are the ones the game gets.
 *
 * The guest runs on the host: a guest thread is a host thread, a guest mutex is a
 * host mutex, and the guest's clock is the host's clock. The guest's own scheduler
 * is not there, so a guest thread that waits for another one really waits.
 */
#include "nn_stub.h"
#include "nn_movie.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif

/* ---- the reports ---- */

#define MAX_REPORTS 256

static char g_reports[MAX_REPORTS][256];
static uint32_t g_report_count = 0;

void nn_stub_report(const char *what, uint64_t detail)
{
    if (g_report_count >= MAX_REPORTS)
        return;
    snprintf(g_reports[g_report_count], sizeof g_reports[0], "%s (0x%llx)",
             what, (unsigned long long)detail);
    g_report_count++;
}

uint32_t nn_stub_report_count(void)
{
    return g_report_count;
}

const char *nn_stub_report_text(uint32_t number)
{
    if (number >= g_report_count)
        return NULL;
    return g_reports[number];
}

/* ---- the pieces of the guest's world ---- */

/* The handle of a guest object. The SDK hands out pointers to these, so the runtime
   keeps them in a table and the pointer is the number of the entry. */
typedef struct {
    uint32_t kind;          /* what kind of object it is */
    uint32_t used;
    union {
        struct {
            void *handle;
            uint32_t kind;
        } thread;
        struct {
            void *handle;
            uint32_t kind;
        } mutex;
        struct {
            void *handle;
            uint32_t kind;
        } event;
        struct {
            void *handle;
            uint32_t kind;
        } cond;
        struct {
            void *handle;
            uint32_t kind;
        } queue;
        struct {
            void *handle;
            uint32_t kind;
        } timer;
        struct {
            void *handle;
            uint32_t kind;
        } fiber;
        struct {
            void *handle;
            uint32_t kind;
        } lock;
    } as;
} Object;

#define MAX_OBJECTS 4096

static Object g_objects[MAX_OBJECTS];
static uint32_t g_object_count = 0;

/* the kinds of object the runtime knows */
enum {
    OBJ_THREAD = 1,
    OBJ_MUTEX,
    OBJ_EVENT,
    OBJ_CONDITION,
    OBJ_QUEUE,
    OBJ_TIMER,
    OBJ_FIBER,
    OBJ_READER_WRITER_LOCK,
};

static Object *object_new(uint32_t kind)
{
    for (uint32_t i = 0; i < g_object_count; i++) {
        if (!g_objects[i].used && g_objects[i].kind == kind) {
            g_objects[i].used = 1;
            return &g_objects[i];
        }
    }
    if (g_object_count >= MAX_OBJECTS)
        return NULL;
    Object *o = &g_objects[g_object_count++];
    memset(o, 0, sizeof *o);
    o->kind = kind;
    o->used = 1;
    return o;
}

static Object *object_get(void *handle, uint32_t kind)
{
    /* the handle is the object itself */
    if (!handle)
        return NULL;
    Object *o = (Object *)handle;
    if (o < g_objects || o >= g_objects + MAX_OBJECTS)
        return NULL;
    if (!o->used || o->kind != kind)
        return NULL;
    return o;
}

/* ---- the clock ---- */

/* The guest's tick is a nanosecond count, like the SDK's. The host's clock is read
   through the system's steady clock, so the guest's time does not jump around. */
static int64_t host_nanoseconds(void)
{
#ifdef _WIN32
    LARGE_INTEGER freq, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (int64_t)((now.QuadPart * 1000000000LL) / freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
#endif
}

/* the tick the guest's clock started at, so the first tick is near zero */
static int64_t g_clock_start = 0;

static void clock_start(void)
{
    g_clock_start = host_nanoseconds();
}

int64_t nn_stub_system_tick(void)
{
    return host_nanoseconds() - g_clock_start;
}

int64_t nn_stub_system_tick_frequency(void)
{
    return 1000000000LL;         /* the ticks are nanoseconds */
}

void nn_stub_sleep(int64_t nanoseconds)
{
    if (nanoseconds <= 0)
        return;
#ifdef _WIN32
    Sleep((DWORD)((nanoseconds + 999999) / 1000000));
#else
    struct timespec ts;
    ts.tv_sec = (time_t)(nanoseconds / 1000000000LL);
    ts.tv_nsec = (long)(nanoseconds % 1000000000LL);
    nanosleep(&ts, NULL);
#endif
}

/* ---- the memory ---- */

/* Where the guest's heap lives inside the guest's own address range.

   The guest's range is 0..0x20000000 (memory.c). The modules end below 0xd800000,
   the strings of the C library sit at 0xe000000, and the guest's stack starts at
   0x1ff00000. The heap goes between them, so a block the guest asks for is an
   address the guest can really read and write. */
#define HEAP_BASE 0x10000000ull      /* where the guest's heap starts */
#define HEAP_SIZE 0x0f000000ull      /* 240 MB of heap */

void *nn_stub_allocate(size_t size, size_t alignment)
{
    if (alignment < sizeof(void *))
        alignment = sizeof(void *);
    void *p = NULL;
#if defined(_WIN32)
    p = _aligned_malloc(size ? size : 1, alignment);
#else
    if (posix_memalign(&p, alignment, size ? size : 1) != 0)
        p = NULL;
#endif
    if (!p)
        nn_stub_report("the memory could not be given out", size);
    return p;
}

/* The blocks of the guest's heap are never freed one by one, so freeing a guest
   address does nothing; a host pointer still goes back to the host's allocator. */
void nn_stub_free(void *p)
{
    if (!p)
        return;
    uint64_t address = (uint64_t)(uintptr_t)p;
    if (address >= HEAP_BASE && address < HEAP_BASE + HEAP_SIZE)
        return;             /* a block of the guest's heap: it stays */
#if defined(_WIN32)
    _aligned_free(p);
#else
    free(p);
#endif
}

/* The memory the guest asks for by size: the SDK's heap hands out blocks that are
   never freed one by one, so the runtime keeps them in a list.
   The blocks live in the guest's own memory, so the guest can use the address it
   gets as an address: the host's pointer would be a number the guest does not
   know. The blocks are taken from a heap that the runtime carves out of the
   guest's range, which is where the game's own heap manager expects them. */
#define MAX_BLOCKS 65536

static uint64_t g_heap_next;
static uint64_t g_heap_size;         /* the size the guest asked for, for QueryMemoryInfo */
static void *g_blocks[MAX_BLOCKS];
static uint32_t g_block_count = 0;

void *nn_stub_allocate_block(size_t size, uint64_t alignment)
{
    if (size == 0)
        size = 16;
    if (alignment < 16)
        alignment = 16;

    /* the heap starts the first time it is used */
    if (g_heap_next == 0)
        g_heap_next = HEAP_BASE;

    /* the block starts at a place that fits the alignment */
    uint64_t at = (g_heap_next + alignment - 1) & ~(alignment - 1);
    if (at + size > HEAP_BASE + HEAP_SIZE)
        return NULL;
    g_heap_next = at + size;

    /* the memory has to be there in the guest's range; if the runtime could not
       reserve it, the block is zeroed and the guest gets the address anyway */
    memset(guest_ptr(at), 0, size);

    if (g_block_count < MAX_BLOCKS)
        g_blocks[g_block_count++] = (void *)(uintptr_t)at;
    return (void *)(uintptr_t)at;
}

/* nn::os::AllocateMemoryBlock(uintptr_t *out, size_t size): the address of the block
   goes through the guest's pointer, and the result is a Result (0 is success). */
int32_t nn_stub_allocate_memory_block(uint64_t out, size_t size)
{
    void *block = nn_stub_allocate_block(size, 0x1000);
    if (!block)
        return (int32_t)0xca01;         /* os::ResultOutOfMemory */
    if (out)
        *(uint64_t *)guest_ptr(out) = (uint64_t)(uintptr_t)block;
    return 0;
}

/* nn::os::SetMemoryHeapSize(size): the game asks for the heap it computed from
   QueryMemoryInfo. The heap itself is the fixed range above, so a request that
   does not fit is refused, and the game falls back to a smaller one. */
int32_t nn_stub_set_heap_size(size_t size)
{
    if (size == 0 || size > HEAP_SIZE)
        return (int32_t)0xca01;         /* os::ResultOutOfMemory */
    g_heap_size = size;
    return 0;
}

/* nn::os::QueryMemoryInfo(MemoryInfo *info): what the application may use. The
   numbers are ours, and they are the range the runtime really gives out: the
   guest's memory is 512 MB, of which the image and the main thread's stack are
   already taken. The game computes its heap as
   (totalAvailableMemorySize - totalUsedMemorySize) & ~(2 MB - 1). */
int32_t nn_stub_query_memory_info(uint64_t out)
{
    if (!out)
        return (int32_t)0xca01;
    uint64_t *info = (uint64_t *)guest_ptr(out);
    info[0] = 0x10000000ull;            /* totalAvailableMemorySize: 256 MB */
    info[1] = 0x01400000ull;            /* totalUsedMemorySize: image + stack */
    info[2] = g_heap_size;              /* totalMemoryHeapSize */
    info[3] = g_heap_next ? g_heap_next - HEAP_BASE : 0; /* allocatedMemoryHeapSize */
    info[4] = 0x01400000ull;            /* programSize */
    info[5] = 0x00100000ull;            /* totalThreadStackSize */
    ((uint32_t *)info)[12] = 1;         /* threadCount, at +0x30 */
    return 0;
}

/* ---- the threads ---- */

/* A guest thread is a host thread with the guest's function and its argument. */
typedef struct {
    void (*entry)(void *, void *);
    void *argument;
    void *result;
    uint32_t started;
} ThreadInfo;

#ifdef _WIN32
static DWORD WINAPI thread_trampoline(LPVOID parameter)
#else
static void *thread_trampoline(void *parameter)
#endif
{
    ThreadInfo *info = (ThreadInfo *)parameter;
    info->started = 1;
    if (info->entry)
        info->entry(info->argument, NULL);
    return 0;
}

/* The thread the guest thinks it is on. */
static ThreadInfo g_main_thread;

void nn_stub_thread_init(void)
{
    clock_start();
    g_main_thread.entry = NULL;
    g_main_thread.argument = NULL;
}

void *nn_stub_thread_create(void **thread, void (*entry)(void *, void *),
                            void *argument, size_t stack_size, int priority)
{
    (void)priority;
    ThreadInfo *info = (ThreadInfo *)calloc(1, sizeof *info);
    if (!info)
        return NULL;
    info->entry = entry;
    info->argument = argument;

#ifdef _WIN32
    HANDLE handle = CreateThread(NULL, stack_size, thread_trampoline, info, 0, NULL);
    if (!handle) {
        free(info);
        return NULL;
    }
#else
    pthread_t handle;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (stack_size)
        pthread_attr_setstacksize(&attr, stack_size);
    if (pthread_create(&handle, &attr, thread_trampoline, info) != 0) {
        pthread_attr_destroy(&attr);
        free(info);
        return NULL;
    }
    pthread_attr_destroy(&attr);
#endif
    Object *o = object_new(OBJ_THREAD);
    if (!o) {
        free(info);
        return NULL;
    }
    o->as.thread.handle = (void *)handle;
    o->as.thread.kind = 1;
    /* the caller gets the handle in its own place */
    if (thread)
        *thread = o;
    return o;
}

void nn_stub_thread_start(void *thread)
{
    Object *o = object_get(thread, OBJ_THREAD);
    if (!o)
        return;
#ifdef _WIN32
    ResumeThread((HANDLE)o->as.thread.handle);
#else
    /* the thread was created running, so there is nothing to resume */
    (void)o;
#endif
}

void nn_stub_thread_destroy(void *thread)
{
    Object *o = object_get(thread, OBJ_THREAD);
    if (!o)
        return;
#ifdef _WIN32
    WaitForSingleObject((HANDLE)o->as.thread.handle, INFINITE);
    CloseHandle((HANDLE)o->as.thread.handle);
#else
    (void)o;
#endif
    o->used = 0;
}

int nn_stub_thread_wait(void *thread, int64_t timeout_ns)
{
    Object *o = object_get(thread, OBJ_THREAD);
    if (!o)
        return 0;
#ifdef _WIN32
    DWORD ms = timeout_ns < 0 ? INFINITE : (DWORD)((timeout_ns + 999999) / 1000000);
    DWORD r = WaitForSingleObject((HANDLE)o->as.thread.handle, ms);
    return r == WAIT_OBJECT_0;
#else
    (void)timeout_ns;
    return 1;
#endif
}

int nn_stub_thread_try_wait(void *thread)
{
    Object *o = object_get(thread, OBJ_THREAD);
    if (!o)
        return 0;
#ifdef _WIN32
    return WaitForSingleObject((HANDLE)o->as.thread.handle, 0) == WAIT_OBJECT_0;
#else
    return 0;
#endif
}

/* ---- the mutexes ---- */

void nn_stub_mutex_init(void **handle)
{
    Object *o = object_new(OBJ_MUTEX);
    if (!o) {
        if (handle)
            *handle = NULL;
        return;
    }
#ifdef _WIN32
    CRITICAL_SECTION *cs = (CRITICAL_SECTION *)calloc(1, sizeof *cs);
    InitializeCriticalSection(cs);
    o->as.mutex.handle = cs;
#else
    pthread_mutex_t *m = (pthread_mutex_t *)calloc(1, sizeof *m);
    pthread_mutex_init(m, NULL);
    o->as.mutex.handle = m;
#endif
    o->as.mutex.kind = 1;
    if (handle)
        *handle = o;
}

void nn_stub_mutex_finalize(void *handle)
{
    Object *o = object_get(handle, OBJ_MUTEX);
    if (!o)
        return;
#ifdef _WIN32
    if (o->as.mutex.handle) {
        DeleteCriticalSection((CRITICAL_SECTION *)o->as.mutex.handle);
        free(o->as.mutex.handle);
    }
#else
    if (o->as.mutex.handle) {
        pthread_mutex_destroy((pthread_mutex_t *)o->as.mutex.handle);
        free(o->as.mutex.handle);
    }
#endif
    o->used = 0;
}

int nn_stub_mutex_lock(void *handle)
{
    Object *o = object_get(handle, OBJ_MUTEX);
    if (!o || !o->as.mutex.handle)
        return 0;
#ifdef _WIN32
    EnterCriticalSection((CRITICAL_SECTION *)o->as.mutex.handle);
#else
    pthread_mutex_lock((pthread_mutex_t *)o->as.mutex.handle);
#endif
    return 1;
}

int nn_stub_mutex_try_lock(void *handle)
{
    Object *o = object_get(handle, OBJ_MUTEX);
    if (!o || !o->as.mutex.handle)
        return 0;
#ifdef _WIN32
    return TryEnterCriticalSection((CRITICAL_SECTION *)o->as.mutex.handle) != 0;
#else
    return pthread_mutex_trylock((pthread_mutex_t *)o->as.mutex.handle) == 0;
#endif
}

void nn_stub_mutex_unlock(void *handle)
{
    Object *o = object_get(handle, OBJ_MUTEX);
    if (!o || !o->as.mutex.handle)
        return;
#ifdef _WIN32
    LeaveCriticalSection((CRITICAL_SECTION *)o->as.mutex.handle);
#else
    pthread_mutex_unlock((pthread_mutex_t *)o->as.mutex.handle);
#endif
}

/* ---- the events ---- */

/* An event is a flag and a wait, which the host's own event object can do. */
void nn_stub_event_init(void **handle)
{
    Object *o = object_new(OBJ_EVENT);
    if (!o) {
        if (handle)
            *handle = NULL;
        return;
    }
#ifdef _WIN32
    HANDLE h = CreateEvent(NULL, TRUE, FALSE, NULL);
    o->as.event.handle = h;
#else
    pthread_cond_t *c = (pthread_cond_t *)calloc(1, sizeof *c);
    pthread_mutex_t *m = (pthread_mutex_t *)calloc(1, sizeof *m);
    pthread_mutex_init(m, NULL);
    pthread_cond_init(c, NULL);
    o->as.event.handle = c;
    o->as.timer.handle = m;     /* the mutex that goes with the condition */
#endif
    o->as.event.kind = 1;
    if (handle)
        *handle = o;
}

void nn_stub_event_finalize(void *handle)
{
    Object *o = object_get(handle, OBJ_EVENT);
    if (!o)
        return;
#ifdef _WIN32
    if (o->as.event.handle)
        CloseHandle((HANDLE)o->as.event.handle);
#else
    if (o->as.event.handle) {
        pthread_cond_destroy((pthread_cond_t *)o->as.event.handle);
        free(o->as.event.handle);
    }
    if (o->as.timer.handle) {
        pthread_mutex_destroy((pthread_mutex_t *)o->as.timer.handle);
        free(o->as.timer.handle);
    }
#endif
    o->used = 0;
}

void nn_stub_event_clear(void *handle)
{
    Object *o = object_get(handle, OBJ_EVENT);
    if (!o)
        return;
#ifdef _WIN32
    ResetEvent((HANDLE)o->as.event.handle);
#endif
}

void nn_stub_event_signal(void *handle)
{
    Object *o = object_get(handle, OBJ_EVENT);
    if (!o)
        return;
#ifdef _WIN32
    SetEvent((HANDLE)o->as.event.handle);
#else
    pthread_mutex_lock((pthread_mutex_t *)o->as.timer.handle);
    pthread_cond_signal((pthread_cond_t *)o->as.event.handle);
    pthread_mutex_unlock((pthread_mutex_t *)o->as.timer.handle);
#endif
}

int nn_stub_event_wait(void *handle, int64_t timeout_ns)
{
    Object *o = object_get(handle, OBJ_EVENT);
    if (!o)
        return 0;
#ifdef _WIN32
    DWORD ms = timeout_ns < 0 ? INFINITE : (DWORD)((timeout_ns + 999999) / 1000000);
    return WaitForSingleObject((HANDLE)o->as.event.handle, ms) == WAIT_OBJECT_0;
#else
    pthread_mutex_lock((pthread_mutex_t *)o->as.timer.handle);
    if (timeout_ns < 0) {
        pthread_cond_wait((pthread_cond_t *)o->as.event.handle,
                          (pthread_mutex_t *)o->as.timer.handle);
        pthread_mutex_unlock((pthread_mutex_t *)o->as.timer.handle);
        return 1;
    }
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += (time_t)(timeout_ns / 1000000000LL);
    deadline.tv_nsec += (long)(timeout_ns % 1000000000LL);
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec += 1;
        deadline.tv_nsec -= 1000000000L;
    }
    int r = pthread_cond_timedwait((pthread_cond_t *)o->as.event.handle,
                                   (pthread_mutex_t *)o->as.timer.handle,
                                   &deadline);
    pthread_mutex_unlock((pthread_mutex_t *)o->as.timer.handle);
    return r == 0;
#endif
}

/* ---- the call that has no body yet ---- */

void nn_stub_call(const char *name, void *a0, void *a1, void *a2, void *a3,
                  void *a4, void *a5, void *a6, void *a7)
{
    nn_stub_report(name, (uint64_t)(uintptr_t)a0);
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7;
}

uint32_t nn_load_shared_font(void *dst, uint32_t max_sz)
{
    if (!dst || max_sz == 0) return 0x1000u;
    const char *paths[] = {
        "d:/Games/onetwoswitch-recomp/deps/ARLRDBD_nx.ttf",
        "C:/Windows/Fonts/ARLRDBD.TTF",
        "C:/Windows/Fonts/segoeuib.ttf",
        "C:/Windows/Fonts/arialbd.ttf",
        "C:/Windows/Fonts/arial.ttf",
    };
    for (int i = 0; i < 5; i++) {
        FILE *f = fopen(paths[i], "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz > 0 && (uint32_t)sz <= max_sz) {
            size_t n = fread(dst, 1, (size_t)sz, f);
            fclose(f);
            fprintf(stderr, "nn::pl: loaded shared font %s (%zu bytes)\n", paths[i], n);
            return (uint32_t)n;
        }
        fclose(f);
    }
    return 0x1000u;
}

/* ---- nn::os::Fiber HLE via native Win32 Fibers ---- */

extern uint64_t guest_call_fiber(uint64_t fn, uint64_t arg, uint64_t stack_top);
extern void    *guest_ptr(uint64_t addr);

typedef struct {
    uint64_t guest_fiber;
    uint64_t fn;
    uint64_t arg;
    uint64_t stack_top;
    void    *win_fiber;
    void    *catch_jb;
    int      used;
} GuestFiberEntry;

#define MAX_GUEST_FIBERS 128
static GuestFiberEntry g_fibers[MAX_GUEST_FIBERS];
static _Thread_local void    *g_thread_main_fiber   = NULL;
static _Thread_local uint64_t g_current_guest_fiber = 0;

void nn_fiber_switch(uint64_t target_guest_fiber);

#ifdef _WIN32
static void WINAPI fiber_trampoline(void *param)
{
    GuestFiberEntry *e = (GuestFiberEntry *)param;
    uint64_t next = guest_call_fiber(e->fn, e->arg, e->stack_top);
    if (e->guest_fiber) {
        *(uint8_t *)guest_ptr(e->guest_fiber + 0x20) = 4; /* FiberStatus_Completed */
    }
    fprintf(stderr, "nn::os::Fiber returned next=0x%llx\n", (unsigned long long)next);
    fflush(stderr);
    nn_fiber_switch(next);
    for (;;) {
        nn_fiber_switch(0);
        Sleep(10);
    }
}
#endif

static GuestFiberEntry *fiber_find(uint64_t guest_fiber)
{
    for (int i = 0; i < MAX_GUEST_FIBERS; i++) {
        if (g_fibers[i].used && g_fibers[i].guest_fiber == guest_fiber)
            return &g_fibers[i];
    }
    return NULL;
}

int32_t nn_fiber_init(uint64_t guest_fiber, uint64_t fn, uint64_t arg,
                      uint64_t stack, uint64_t stack_size, int32_t flag)
{
    (void)flag;
    GuestFiberEntry *e = fiber_find(guest_fiber);
    if (!e) {
        for (int i = 0; i < MAX_GUEST_FIBERS; i++) {
            if (!g_fibers[i].used) { e = &g_fibers[i]; break; }
        }
    }
    if (!e) {
        fprintf(stderr, "nn::os::InitializeFiber: fiber table full!\n");
        return -1;
    }
#ifdef _WIN32
    if (e->used && e->win_fiber) {
        DeleteFiber(e->win_fiber);
        e->win_fiber = NULL;
    }
    e->guest_fiber = guest_fiber;
    e->fn          = fn;
    e->arg         = arg;
    e->stack_top   = (stack + stack_size) & ~15ULL;
    e->win_fiber   = CreateFiberEx(64u << 10, 16u << 20, 0, fiber_trampoline, e);
    e->catch_jb    = NULL;
    e->used        = 1;
    if (guest_fiber) {
        *(uint8_t  *)guest_ptr(guest_fiber + 0x20) = 1; /* FiberStatus_Initialized */
        *(uint64_t *)guest_ptr(guest_fiber + 0x28) = fn;
        *(uint64_t *)guest_ptr(guest_fiber + 0x30) = arg;
        *(uint64_t *)guest_ptr(guest_fiber + 0x38) = stack;
        *(uint64_t *)guest_ptr(guest_fiber + 0x40) = stack_size;
    }
    fprintf(stderr, "nn::os::InitializeFiber: fiber=0x%llx fn=0x%llx arg=0x%llx stack=0x%llx+0x%llx -> %p\n",
            (unsigned long long)guest_fiber, (unsigned long long)fn,
            (unsigned long long)arg, (unsigned long long)stack,
            (unsigned long long)stack_size, e->win_fiber);
#endif
    return 0;
}

void nn_fiber_finalize(uint64_t guest_fiber)
{
    GuestFiberEntry *e = fiber_find(guest_fiber);
    if (!e) return;
#ifdef _WIN32
    if (e->win_fiber) {
        if (!IsThreadAFiber() || e->win_fiber != GetCurrentFiber()) {
            DeleteFiber(e->win_fiber);
        }
        e->win_fiber = NULL;
    }
#endif
    e->used = 0;
}

void nn_fiber_switch(uint64_t target_guest_fiber)
{
#ifdef _WIN32
    if (!g_thread_main_fiber) {
        if (IsThreadAFiber())
            g_thread_main_fiber = GetCurrentFiber();
        else
            g_thread_main_fiber = ConvertThreadToFiber(NULL);
    }
    void *target_win = NULL;
    if (target_guest_fiber == 0) {
        target_win = g_thread_main_fiber;
    } else {
        GuestFiberEntry *e = fiber_find(target_guest_fiber);
        if (!e || !e->win_fiber) {
            fprintf(stderr, "nn::os::SwitchToFiber: unknown fiber 0x%llx\n",
                    (unsigned long long)target_guest_fiber);
            return;
        }
        target_win = e->win_fiber;
    }
    if (g_current_guest_fiber && *(uint8_t *)guest_ptr(g_current_guest_fiber + 0x20) != 4) {
        *(uint8_t *)guest_ptr(g_current_guest_fiber + 0x20) = 3; /* FiberStatus_Suspended */
    }
    if (target_guest_fiber) {
        *(uint8_t *)guest_ptr(target_guest_fiber + 0x20) = 2; /* FiberStatus_Running */
    }
    g_current_guest_fiber = target_guest_fiber;
    SwitchToFiber(target_win);
#else
    (void)target_guest_fiber;
#endif
}

uint64_t nn_fiber_current(void)
{
    return g_current_guest_fiber;
}

void *nn_fiber_push_catch(void *jb)
{
    GuestFiberEntry *e = fiber_find(g_current_guest_fiber);
    if (!e) return NULL;
    void *prev = e->catch_jb;
    e->catch_jb = jb;
    return prev;
}

void nn_fiber_pop_catch(void *prev)
{
    GuestFiberEntry *e = fiber_find(g_current_guest_fiber);
    if (e) e->catch_jb = prev;
}

void *nn_fiber_get_catch(void)
{
    GuestFiberEntry *e = fiber_find(g_current_guest_fiber);
    return e ? e->catch_jb : NULL;
}

/* ---- nn::ro NRO dynamic module loader ---- */

extern void nro_boot_load(void);
extern void nro_sq501_load(void);
extern void nro_sq502_load(void);
extern void nro_gameinst_load(void);
extern void nro_md604_load(void);
extern void nro_md610_load(void);
extern void nro_md612_load(void);
extern void nro_gm107_load(void);
extern void nro_gm102_load(void);
extern void nro_gm111_load(void);
extern void nro_gm113_load(void);
extern void nro_gm136_load(void);
extern void nro_gm105_load(void);
extern void nro_gm110_load(void);
extern void nro_gm112_load(void);
extern void nro_gm115_load(void);
extern void nro_gm116_load(void);
extern void nro_gm121_load(void);
extern void nro_gm124_load(void);
extern void nro_gm127_load(void);
extern void nro_gm130_load(void);
extern void nro_gm134_load(void);
extern void nro_gm135_load(void);
extern void nro_gm139_load(void);

uint32_t nn_ro_get_buffer_size(uint64_t out_size, uint64_t nro_image)
{
    uint32_t bss_size = 0x10000u;
    if (nro_image) {
        const uint8_t *hdr = (const uint8_t *)guest_ptr(nro_image);
        if (hdr[0x10] == 'N' && hdr[0x11] == 'R' && hdr[0x12] == 'O' && hdr[0x13] == '0') {
            uint32_t b = *(const uint32_t *)(hdr + 0x38);
            if (b > 0 && b < 0x10000000u) bss_size = b;
        }
    }
    if (out_size) *(uint64_t *)guest_ptr(out_size) = (uint64_t)bss_size;
    return 0;
}

uint32_t nn_ro_load_module(uint64_t module, uint64_t nro_image,
                           uint64_t bss_buf, uint64_t bss_size, int32_t flag)
{
    (void)module; (void)bss_buf; (void)bss_size; (void)flag;
    uint32_t nro_size = 0;
    if (nro_image) {
        const uint8_t *hdr = (const uint8_t *)guest_ptr(nro_image);
        if (hdr[0x10] == 'N' && hdr[0x11] == 'R' && hdr[0x12] == 'O' && hdr[0x13] == '0') {
            nro_size = *(const uint32_t *)(hdr + 0x18);
        }
    }
    fprintf(stderr, "nn::ro::LoadModule: nro_image=0x%llx size=0x%x\n",
            (unsigned long long)nro_image, nro_size);
    if (nro_size == 0x4000u) {
        nro_boot_load();
    } else if (nro_size == 0x55000u) {
        nro_sq501_load();
    } else if (nro_size == 0x88000u) {
        extern void nn_debug_spin_notify_sq502(void);
        nro_sq502_load();
        nn_debug_spin_notify_sq502();
    } else if (nro_size == 0x8000u) {
        nro_gameinst_load();
    } else if (nro_size == 0x25000u) {
        nro_md604_load();
    } else if (nro_size == 0x52000u) {
        nro_md610_load();
    } else if (nro_size == 0x9f000u) {
        extern void nn_debug_spin_notify_md612(void);
        extern void nvn_replay_set_uititle_active(int active);
        nvn_replay_set_uititle_active(0);
        nro_md612_load();
        nn_debug_spin_notify_md612();
        nn_movie_open("Contents:/movie/movie/MC_12s00.mp4", 640, 360, 1);
    } else if (nro_size == 0x40000u) {
        nro_gm107_load();
        nn_movie_open("Contents:/movie/movie/MC_12s00.mp4", 640, 360, 1);
    } else if (nro_size == 0x48000u) {
        nro_gm102_load();
    } else if (nro_size == 0x6f000u) {
        nro_gm111_load();
    } else if (nro_size == 0xc2000u) {
        nro_gm113_load();
    } else if (nro_size == 0x10d000u) {
        nro_gm136_load();
    } else if (nro_size == 0xa1000u) {
        nro_gm105_load();
    } else if (nro_size == 0x57000u) {
        uint32_t nro_bss = nro_image ? *(const uint32_t *)((const uint8_t *)guest_ptr(nro_image) + 0x38) : 0;
        if (nro_bss == 0) nro_gm110_load();
        else              nro_gm115_load();
    } else if (nro_size == 0x12e000u) {
        nro_gm112_load();
    } else if (nro_size == 0x2c000u) {
        nro_gm116_load();
    } else if (nro_size == 0x34000u) {
        nro_gm121_load();
    } else if (nro_size == 0x4d000u) {
        nro_gm124_load();
    } else if (nro_size == 0x3d000u) {
        nro_gm127_load();
    } else if (nro_size == 0x36000u) {
        nro_gm130_load();
    } else if (nro_size == 0x5b000u) {
        nro_gm134_load();
    } else if (nro_size == 0x5a000u) {
        nro_gm135_load();
    } else if (nro_size == 0x56000u) {
        nro_gm139_load();
    } else {
        fprintf(stderr, "nn::ro::LoadModule: WARNING unknown nro_size=0x%x (not lifted yet!)\n", nro_size);
    }
    return 0;
}

/* ---- nn::swkbd Software Keyboard HLE ---- */

static int g_swkbd_call_idx = 0;

int nn_swkbd_get_count(void) { return g_swkbd_call_idx; }

uint32_t nn_swkbd_show_keyboard(uint64_t a0, uint64_t a1)
{
    static const char *names[] = { "Player 1", "Player 2", "Player 3", "Player 4",
                                   "Player 5", "Player 6", "Player 7", "Player 8" };
    const char *name = names[g_swkbd_call_idx % 8];
    g_swkbd_call_idx++;
    if (a0) {
        uint64_t ptr = *(const uint64_t *)guest_ptr(a0);
        uint64_t bsz = *(const uint64_t *)guest_ptr(a0 + 8);
        uint8_t use_utf8 = a1 ? *(const uint8_t *)guest_ptr(a1 + 0x3D6) : 1;
        fprintf(stderr, "[nn::swkbd::ShowKeyboard] #%d ptr=0x%llx bsz=%llu use_utf8=%u -> \"%s\"\n",
                g_swkbd_call_idx, (unsigned long long)ptr, (unsigned long long)bsz, use_utf8, name);
        if (ptr && bsz >= 16) {
            char *dst = (char *)guest_ptr(ptr);
            size_t n = strlen(name);
            if (n >= bsz) n = (size_t)bsz - 1;
            memcpy(dst, name, n);
            dst[n] = '\0';
        }
    }
    return 0; /* nn::ResultSuccess */
}
