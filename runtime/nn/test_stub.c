/* A test of the SDK stub: the parts of item 6 that the runtime implements for real.
 *
 * The test calls the functions through their mangled names, the way the game does,
 * and checks that they do what the SDK says they do.
 *
 * Build and run it with tools/lifter/test_stub.py
 */
#include "nn_stub.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The functions of the SDK, with the names the game uses. The names are the
   mangled ones, so this file is written the way the game writes its calls. */
int64_t _ZN2nn2os13GetSystemTickEv(void);
int64_t _ZN2nn2os22GetSystemTickFrequencyEv(void);
void _ZN2nn2os11SleepThreadENS_8TimeSpanE(int64_t span);
void _ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi(void *mutex, bool flag, int32_t number);
void _ZN2nn2os13FinalizeMutexEPNS0_9MutexTypeE(void *mutex);
bool _ZN2nn2os9LockMutexEPNS0_9MutexTypeE(void *mutex);
bool _ZN2nn2os12TryLockMutexEPNS0_9MutexTypeE(void *mutex);
void _ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE(void *mutex);
void _ZN2nn2os15InitializeEventEPNS0_9EventTypeEbNS0_14EventClearModeE(
    void *event, bool flag, int32_t mode);
void _ZN2nn2os13FinalizeEventEPNS0_9EventTypeE(void *event);
void _ZN2nn2os11SignalEventEPNS0_9EventTypeE(void *event);
void _ZN2nn2os10ClearEventEPNS0_9EventTypeE(void *event);
bool _ZN2nn2os9WaitEventEPNS0_9EventTypeE(void *event);
bool _ZN2nn2os12TryWaitEventEPNS0_9EventTypeE(void *event);
bool _ZN2nn2os14TimedWaitEventEPNS0_9EventTypeENS_8TimeSpanE(void *event, int64_t span);
void _ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi(
    void *thread, void (*entry)(void *, void *), void *argument, void *message,
    size_t stack_size, int priority);
void _ZN2nn2os11StartThreadEPNS0_10ThreadTypeE(void *thread);
void _ZN2nn2os13DestroyThreadEPNS0_10ThreadTypeE(void *thread);
void _ZN2nn2os10WaitThreadEPNS0_10ThreadTypeE(void *thread);
bool _ZN2nn2os13TryWaitThreadEPNS0_10ThreadTypeE(void *thread);

/* the thread the test starts */
static volatile int g_thread_ran = 0;

static void thread_body(void *argument, void *message)
{
    (void)argument;
    (void)message;
    g_thread_ran = 1;
}

static int failures = 0;

static void check(const char *what, int good)
{
    printf("%s: %s\n", what, good ? "yes" : "NO");
    if (!good)
        failures++;
}

int main(void)
{
    /* the clock */
    int64_t frequency = _ZN2nn2os22GetSystemTickFrequencyEv();
    check("the tick frequency is a nanosecond count", frequency == 1000000000LL);

    int64_t before = _ZN2nn2os13GetSystemTickEv();
    _ZN2nn2os11SleepThreadENS_8TimeSpanE(20000000LL);   /* 20ms */
    int64_t after = _ZN2nn2os13GetSystemTickEv();
    check("the clock moves when the guest sleeps", after - before >= 15000000LL);

    /* the mutex */
    void *mutex = NULL;
    _ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi(&mutex, false, 0);
    check("the mutex is there", mutex != NULL);
    check("the mutex can be locked", _ZN2nn2os9LockMutexEPNS0_9MutexTypeE(mutex));
    check("the mutex can be locked again by the same thread",
          _ZN2nn2os12TryLockMutexEPNS0_9MutexTypeE(mutex));
    _ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE(mutex);
    _ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE(mutex);
    check("the mutex can be locked after it was unlocked",
          _ZN2nn2os9LockMutexEPNS0_9MutexTypeE(mutex));
    _ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE(mutex);
    _ZN2nn2os13FinalizeMutexEPNS0_9MutexTypeE(mutex);

    /* the event */
    void *event = NULL;
    _ZN2nn2os15InitializeEventEPNS0_9EventTypeEbNS0_14EventClearModeE(&event, false, 0);
    check("the event is there", event != NULL);
    _ZN2nn2os10ClearEventEPNS0_9EventTypeE(event);
    check("the event is not set when it is clear",
          !_ZN2nn2os12TryWaitEventEPNS0_9EventTypeE(event));
    _ZN2nn2os11SignalEventEPNS0_9EventTypeE(event);
    check("the event is set when it is signalled",
          _ZN2nn2os12TryWaitEventEPNS0_9EventTypeE(event));
    _ZN2nn2os10ClearEventEPNS0_9EventTypeE(event);
    check("the event is clear again",
          !_ZN2nn2os12TryWaitEventEPNS0_9EventTypeE(event));
    _ZN2nn2os13FinalizeEventEPNS0_9EventTypeE(event);

    /* the thread */
    void *thread = NULL;
    _ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi(
        &thread, thread_body, NULL, NULL, 0, 0);
    check("the thread is there", thread != NULL);
    _ZN2nn2os11StartThreadEPNS0_10ThreadTypeE(thread);
    _ZN2nn2os10WaitThreadEPNS0_10ThreadTypeE(thread);
    check("the thread ran", g_thread_ran == 1);
    _ZN2nn2os13DestroyThreadEPNS0_10ThreadTypeE(thread);

    printf("\n%d failures\n", failures);
    return failures ? 1 : 0;
}
