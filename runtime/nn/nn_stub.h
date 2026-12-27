/* The stub of the Nintendo SDK for the host.
 *
 * The game imports the SDK's functions by their mangled names, so the stub has to
 * define exactly those symbols. Every one of them is written here with the C
 * signature the Itanium mangling says it has, so the game calls it the way it
 * expects.
 *
 * This file holds the parts of item 6 of the roadmap: memory, threads, mutexes and
 * time. The other parts of the SDK come later.
 *
 * The guest runs on the host's threads, so a guest thread is a host thread and the
 * guest's own scheduler is not there: the runtime runs one guest thread at a time
 * until the game asks for more.
 */
#ifndef NN_STUB_H
#define NN_STUB_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The guest's memory lives at an offset from the address the guest expects, so a
   pointer the guest gives is not a pointer the host can use. These helpers turn one
   into the other; a null pointer stays null.

   The lifted code has its own guest_ptr in runtime.h, so these are only written
   when that header is not there. */
extern uint64_t g_guest_base;

/* The guest's memory is placed by the lifter's memory.c, which defines this. The
   tests of the SDK stubs link the stubs without memory.c, so a weak definition here
   keeps them linkable; a real definition wins over it. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((weak)) uint64_t g_guest_base = 0;
#endif

#ifndef GUEST_PTR_DEFINED
#define GUEST_PTR_DEFINED
static inline void *guest_ptr(uint64_t address)
{
    if (!address)
        return NULL;
    return (void *)(uintptr_t)(address + g_guest_base);
}
#endif

/* A host pointer back into the guest's own address space: when a function gives the
   guest a pointer to its memory, the guest has to see its own address, not the
   host's. */
#ifndef GUEST_ADDR_DEFINED
#define GUEST_ADDR_DEFINED
static inline uint64_t guest_addr(void *pointer)
{
    if (!pointer)
        return 0;
    return (uint64_t)(uintptr_t)pointer - g_guest_base;
}
#endif

/* A string of the guest, as a C string of the host. */
static inline const char *guest_str(uint64_t address)
{
    return (const char *)guest_ptr(address);
}

/* The types the SDK uses in its signatures. The game only ever passes them around as
   pointers or as numbers, so they can be plain blocks of memory here. */
typedef struct nn_os_ThreadType    nn_os_ThreadType;
typedef uint32_t                    nn_os_TlsSlot;
typedef struct nn_os_MutexType     nn_os_MutexType;
typedef struct nn_os_EventType     nn_os_EventType;
typedef struct nn_os_ConditionVariableType nn_os_ConditionVariableType;
typedef struct nn_os_MessageQueueType      nn_os_MessageQueueType;
typedef struct nn_os_MultiWaitType         nn_os_MultiWaitType;
typedef struct nn_os_MultiWaitHolderType   nn_os_MultiWaitHolderType;
typedef struct nn_os_TimerEventType        nn_os_TimerEventType;
typedef struct nn_os_LightEventType        nn_os_LightEventType;
typedef struct nn_os_FiberType             nn_os_FiberType;
typedef struct nn_os_ReaderWriterLockType  nn_os_ReaderWriterLockType;
typedef struct nn_lmem_ExpHeap             nn_lmem_ExpHeap;
typedef struct nn_lmem_FrameHeap           nn_lmem_FrameHeap;
typedef struct nn_lmem_UnitHeap            nn_lmem_UnitHeap;
typedef struct nn_time_StandardUserSystemClock nn_time_StandardUserSystemClock;

/* The time of the SDK: a span of nanoseconds and a point in time, both signed 64
   bit numbers, as the SDK has them. */
typedef int64_t nn_TimeSpan;
typedef int64_t nn_Tick;

/* The result of a call that can fail. */
typedef int32_t nn_Result;

/* The results the SDK uses. */
#define NN_RESULT_OK                0
#define NN_RESULT_OUT_OF_MEMORY    (-1)
#define NN_RESULT_INVALID_HANDLE   (-2)
#define NN_RESULT_TIMED_OUT        (-3)
#define NN_RESULT_NOT_SUPPORTED    (-4)

/* ---- what the runtime tells the game ---- */

/* A report of something the game did that the runtime cannot do. The runtime keeps
   the reports so a run can be looked at afterwards. */
void nn_stub_report(const char *what, uint64_t detail);

/* How many reports there were. */
uint32_t nn_stub_report_count(void);

/* The text of the report at the given number, or NULL when there is none. */
const char *nn_stub_report_text(uint32_t number);

#ifdef __cplusplus
}
#endif

#endif /* NN_STUB_H */
