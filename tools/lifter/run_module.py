"""Lift one module and run it on the host, to see how far its boot code gets.

This is the first step of the boot milestone: the module is lifted with the normal
pipeline, linked against the dispatch table and the guest memory, and its entry point
is called with a stack. The run stops at the first thing the runtime cannot answer -
a system call or a call to a function no module defines - and says where it stopped.
No game code is written out: the lifted C stays in a temporary directory.

Run:
    python tools/lifter/run_module.py <elf> [--limit N] [--keep DIR] [--timeout S]
"""
import argparse
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))

from coverage import _function_starts, _text_section
from lift import Lifter
from lift_module import lift_module, module_functions, Image, _fill_table
from jumptables import TableFinder, JumpTable

CLANG = r'd:/Games/onetwoswitch-recomp/deps/llvm-mingw/bin/clang.exe'


def entry_point(elf_path, limit):
    """The address the module starts at: its first function, the NRO's entry."""
    d = Path(elf_path).read_bytes()
    text_off, _ = _text_section(d)
    starts = sorted(set(_function_starts(str(elf_path), d, text_off)))
    if not starts:
        raise SystemExit('no function list for %s' % elf_path)
    return starts[0]


HARNESS = r'''
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>

#ifdef _WIN32
#include <windows.h>
#endif

extern void report_caller(const Ctx *c);
extern void register_module_%(module)s(void);
extern void register_imports(void);
extern void register_extras(void);
extern int load_extras(const char *main_image);
void %(entry_fn)s(Ctx *c);

static _Thread_local jmp_buf g_stop;
static _Thread_local Ctx *g_ctx;
static _Thread_local int g_is_worker = 0;
static _Thread_local uint32_t g_thread_id = 1;
static Ctx *g_live;   /* the main context, for the progress report */

static uint32_t g_next_handle = 0xe000;
static uint64_t g_heap_size = 0;

#ifdef _WIN32
typedef struct {
    uint32_t handle;
    uint32_t tid;
    uint64_t entry;
    uint64_t arg;
    uint64_t stack;
    uint64_t tcb;
    HANDLE hThread;
} GuestThread;

static GuestThread g_threads[64];
static int g_thread_count = 0;
static CRITICAL_SECTION g_arb_cs;
static CONDITION_VARIABLE g_arb_cv;
static CONDITION_VARIABLE g_cond_cv;
static CONDITION_VARIABLE g_addr_cv;
static volatile uint64_t g_cond_gen = 0;
static int g_sync_inited = 0;

static inline uint64_t qpc_now_us(void)
{
    static LARGE_INTEGER s_freq = {0};
    if (!s_freq.QuadPart) QueryPerformanceFrequency(&s_freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    uint64_t q = (uint64_t)now.QuadPart;
    uint64_t f = (uint64_t)s_freq.QuadPart;
    return (q / f) * 1000000ULL + ((q % f) * 1000000ULL) / f;
}

static void ensure_sync_init(void)
{
    if (!g_sync_inited) {
        InitializeCriticalSection(&g_arb_cs);
        InitializeConditionVariable(&g_arb_cv);
        InitializeConditionVariable(&g_cond_cv);
        InitializeConditionVariable(&g_addr_cv);
        g_sync_inited = 1;
    }
}

static DWORD WINAPI guest_worker_proc(LPVOID param)
{
    GuestThread *gt = (GuestThread *)param;
    Ctx wc;
    memset(&wc, 0, sizeof wc);
    g_is_worker = 1;
    g_thread_id = gt->tid;
    memset(guest_ptr(gt->tcb), 0, 0x2000);
    *(uint64_t *)guest_ptr(gt->tcb + 0x1f8) = gt->tcb + 0x1000;
    *(uint32_t *)guest_ptr(gt->tcb + 0x1000 + 0x1b0) = gt->handle;
    guest_set_tpidrro(gt->tcb);
    wc.sp = gt->stack;
    wc.x[0] = gt->arg;
    g_ctx = &wc;
    if (setjmp(g_stop) == 0) {
        call_at(&wc, gt->entry);
    } else {
        fflush(stdout);
        ExitProcess(1);
    }
    return 0;
}
#endif

static DWORD timeout_ns_to_ms(int64_t ns)
{
    if (ns < 0) return INFINITE;
    if (ns == 0) return 0;
    uint64_t ms = (uint64_t)ns / 1000000ULL;
    if (ms == 0) ms = 1;
    if (ms > 0x7fffffffULL) return INFINITE;
    return (DWORD)ms;
}

void guest_svc(Ctx *c, uint64_t number)
{
    switch (number) {
    case 0x01: { /* svcSetHeapSize(size) -> w0 result, x1 address */
        uint64_t size = c->x[1];
        if (size > 0x0c000000ULL) { c->x[0] = 0xd001ULL; return; }
        if (size > g_heap_size)
            memset(guest_ptr(0x10000000ULL + g_heap_size), 0, (size_t)(size - g_heap_size));
        g_heap_size = size;
        c->x[0] = 0;
        c->x[1] = 0x10000000ULL;
        return;
    }
    case 0x02: case 0x03: case 0x04: case 0x05: /* memory permission / attribute / map */
    case 0x0d: case 0x0f:                       /* SetThreadPriority, SetThreadCoreMask */
    case 0x11: case 0x12:                       /* SignalEvent, ClearEvent */
    case 0x13: case 0x14:                       /* Map/UnmapSharedMemory */
    case 0x15: { /* svcCreateTransferMemory(out handle, addr, size, perm) */
        uint32_t h = g_next_handle++;
        c->x[0] = 0;
        c->x[1] = h;
        return;
    }
    case 0x16: case 0x17: case 0x19: case 0x36: /* CloseHandle, ResetSignal, CancelSync, SyncPreemption */
        c->x[0] = 0;
        return;
    case 0x2c: /* MapPhysicalMemory(addr, size) */
        c->x[0] = guest_commit(c->x[0], c->x[1]) ? 0 : 0xce01ULL;
        return;
    case 0x2d: /* UnmapPhysicalMemory(addr, size) */
        guest_decommit(c->x[0], c->x[1]);
        c->x[0] = 0;
        return;
    case 0x1a: { /* ArbitrateLock(wait_tag, addr, self_tag) */
        uint32_t wait_tag = (uint32_t)c->x[0];
        uint64_t addr = c->x[1];
        uint32_t self_tag = (uint32_t)c->x[2];
        if (addr < 0x10000ULL) {
            printf("stopped: svcArbitrateLock on invalid address %%#llx\n",
                   (unsigned long long)addr);
            if (g_live) report_caller(g_live);
            fflush(stdout);
            g_ctx = c;
            longjmp(g_stop, 1);
        }
#ifdef _WIN32
        ensure_sync_init();
        EnterCriticalSection(&g_arb_cs);
        uint32_t *m = (uint32_t *)guest_ptr(addr);
        for (;;) {
            uint32_t cur = __atomic_load_n(m, __ATOMIC_ACQUIRE);
            if (cur == 0) {
                if (__atomic_compare_exchange_n(m, &cur, self_tag, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
                    break;
                continue;
            }
            if ((cur & 0x3fffffffu) == self_tag)
                break;
            if (!(cur & 0x40000000u))
                __atomic_compare_exchange_n(m, &cur, cur | 0x40000000u, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
            SleepConditionVariableCS(&g_arb_cv, &g_arb_cs, 5);
        }
        LeaveCriticalSection(&g_arb_cs);
#else
        (void)wait_tag; (void)self_tag;
#endif
        c->x[0] = 0;
        return;
    }
    case 0x1b: { /* ArbitrateUnlock(addr) */
        uint64_t addr = c->x[0];
#ifdef _WIN32
        ensure_sync_init();
        EnterCriticalSection(&g_arb_cs);
        if (addr >= 0x10000ULL) {
            *(volatile uint32_t *)guest_ptr(addr) = 0;
        }
        WakeAllConditionVariable(&g_arb_cv);
        LeaveCriticalSection(&g_arb_cs);
#else
        (void)addr;
#endif
        c->x[0] = 0;
        return;
    }
    case 0x06: { /* svcQueryMemory(out MemoryInfo *info, out u32 *page_info, u64 addr) */
        uint64_t out_ptr = c->x[0];
        uint64_t qaddr = c->x[2];
        if (out_ptr && (out_ptr < 0x20000000ULL || (out_ptr >= 0x400000000ULL && out_ptr < 0x1400000000ULL))) {
            uint64_t *mi = (uint64_t *)guest_ptr(out_ptr);
            memset(mi, 0, 40);
            if (qaddr >= 0x1f000000ULL && qaddr < 0x1f800000ULL) {
                /* StackRegion alias window (below GUEST_TCB 0x1f800000): report Free */
                mi[0] = 0x1f000000ULL;
                mi[1] = 0x00800000ULL;
            } else if (qaddr >= 0x18000000ULL && qaddr < 0x1f000000ULL) {
                mi[0] = 0x18000000ULL;
                mi[1] = 0x07000000ULL;
            } else if (qaddr >= 0x20000000ULL) {
                mi[0] = qaddr & ~0xfffULL;
                mi[1] = 0x10000000ULL;
            } else {
                mi[0] = qaddr & ~0xfffULL;
                mi[1] = 0x1000ULL;
            }
        }
        c->x[0] = 0;
        c->x[1] = 0;
        return;
    }
    case 0x0c: /* svcGetThreadPriority */
        c->x[0] = 0;
        c->x[1] = 44; /* default Switch main thread priority */
        return;
    case 0x0e: /* svcGetThreadCoreMask */
        c->x[0] = 0;
        c->x[1] = 0; /* ideal core */
        c->x[2] = 7; /* affinity mask: cores 0..2 */
        return;
    case 0x08: { /* CreateThread(out handle, entry, arg, stack, prio, core) */
#ifdef _WIN32
        ensure_sync_init();
        EnterCriticalSection(&g_arb_cs);
        uint32_t h = g_next_handle++;
        int idx = g_thread_count < 64 ? g_thread_count++ : -1;
        if (idx >= 0) {
            GuestThread *gt = &g_threads[idx];
            gt->handle = h;
            gt->tid = (uint32_t)(idx + 2);
            gt->entry = c->x[1];
            gt->arg = c->x[2];
            gt->stack = c->x[3];
            gt->tcb = 0x1f804000ULL + (uint64_t)idx * 0x2000ULL;
            gt->hThread = CreateThread(NULL, 16u << 20, guest_worker_proc, gt, CREATE_SUSPENDED, NULL);
        }
        LeaveCriticalSection(&g_arb_cs);
        printf("  svcCreateThread: entry=%%#llx arg=%%#llx stack=%%#llx -> handle %%#x\n",
               (unsigned long long)c->x[1], (unsigned long long)c->x[2],
               (unsigned long long)c->x[3], h);
        fflush(stdout);
        c->x[0] = 0;
        c->x[1] = h;
#else
        uint32_t h = g_next_handle++;
        c->x[0] = 0;
        c->x[1] = h;
#endif
        return;
    }
    case 0x09: { /* StartThread */
        uint32_t h = (uint32_t)c->x[0];
        printf("  svcStartThread: handle %%#x (real host thread)\n", (unsigned)h);
        fflush(stdout);
#ifdef _WIN32
        ensure_sync_init();
        EnterCriticalSection(&g_arb_cs);
        for (int i = 0; i < g_thread_count; i++) {
            if (g_threads[i].handle == h && g_threads[i].hThread) {
                ResumeThread(g_threads[i].hThread);
                break;
            }
        }
        LeaveCriticalSection(&g_arb_cs);
#endif
        c->x[0] = 0;
        return;
    }
    case 0x0a: /* ExitThread */
#ifdef _WIN32
        ExitThread(0);
#endif
        return;
    case 0x0b: { /* SleepThread(ns) */
#ifdef _WIN32
        int64_t ns = (int64_t)c->x[0];
        if (ns <= 0) SwitchToThread();
        else {
            DWORD ms = (DWORD)((uint64_t)ns / 1000000ULL);
            Sleep(ms == 0 ? 1 : (ms > 50 ? 50 : ms));
        }
#endif
        return;
    }
    case 0x10: /* GetCurrentProcessorNumber */
        c->x[0] = 0;
        return;
    case 0x18: { /* WaitSynchronization(handles=x1, num_handles=w2, timeout_ns=x3) */
        uint32_t num = (uint32_t)c->x[2];
        int64_t timeout_ns = (int64_t)c->x[3];
#ifdef _WIN32
        if (num > 0 && c->x[1] && c->x[1] < 0x1400000000ULL) {
            const uint32_t *hs = (const uint32_t *)guest_ptr(c->x[1]);
            uint32_t nchk = num > 64 ? 64 : num;
            for (uint32_t i = 0; i < nchk; i++) {
                if (hs[i] == 0x0000f001u) {
                    extern int nnaudio_wait_renderer_event(int64_t timeout_ns);
                    if (nnaudio_wait_renderer_event(timeout_ns)) {
                        c->x[0] = 0;
                        c->x[1] = (uint64_t)i;
                    } else {
                        c->x[0] = 0xea01ULL;
                        c->x[1] = 0;
                    }
                    return;
                }
            }
        }
        if (num > 0) {
            if (timeout_ns != 0) SwitchToThread();
        } else if (timeout_ns < 0) {
            Sleep(4);
        }
#endif
        if (num == 0) {
            c->x[0] = (timeout_ns < 0) ? 0xec01ULL : 0xea01ULL;
        } else {
            c->x[0] = 0;
        }
        c->x[1] = 0;
        return;
    }
    case 0x1c: { /* WaitProcessWideKeyAtomic(mutex_addr, cond_addr, self_tag, timeout_ns) */
#ifdef _WIN32
        uint64_t maddr = c->x[0];
        uint64_t cvaddr = c->x[1];
        uint32_t self_tag = (uint32_t)c->x[2];
        int64_t timeout_ns = (int64_t)c->x[3];
        ensure_sync_init();
        EnterCriticalSection(&g_arb_cs);
        if (cvaddr >= 0x10000ULL) {
            *(volatile uint32_t *)guest_ptr(cvaddr) += 1;
        }
        if (maddr >= 0x10000ULL) {
            *(volatile uint32_t *)guest_ptr(maddr) = 0;
            WakeAllConditionVariable(&g_arb_cv);
        }
        uint64_t gen = g_cond_gen;
        DWORD ms = timeout_ns_to_ms(timeout_ns);
        BOOL ok = TRUE;
        if (timeout_ns < 0) {
            while (g_cond_gen == gen)
                SleepConditionVariableCS(&g_cond_cv, &g_arb_cs, 50);
            ok = TRUE;
        } else if (ms == 0) {
            ok = FALSE;
        } else {
            ok = SleepConditionVariableCS(&g_cond_cv, &g_arb_cs, ms);
            if (!ok && g_cond_gen != gen) ok = TRUE;
        }
        if (cvaddr >= 0x10000ULL) {
            volatile uint32_t *cvp = (volatile uint32_t *)guest_ptr(cvaddr);
            if (*cvp > 0) *cvp -= 1;
        }
        if (maddr >= 0x10000ULL) {
            uint32_t *m = (uint32_t *)guest_ptr(maddr);
            for (;;) {
                uint32_t cur = __atomic_load_n(m, __ATOMIC_ACQUIRE);
                if (cur == 0) {
                    if (__atomic_compare_exchange_n(m, &cur, self_tag, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
                        break;
                    continue;
                }
                if ((cur & 0x3fffffffu) == self_tag)
                    break;
                if (!(cur & 0x40000000u))
                    __atomic_compare_exchange_n(m, &cur, cur | 0x40000000u, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
                SleepConditionVariableCS(&g_arb_cv, &g_arb_cs, 5);
            }
        }
        LeaveCriticalSection(&g_arb_cs);
        c->x[0] = ok ? 0 : 0xea01ULL;
#else
        c->x[0] = (int64_t)c->x[3] < 0 ? 0 : 0xea01ULL;
#endif
        return;
    }
    case 0x1d: { /* SignalProcessWideKey(cond_addr, count) */
#ifdef _WIN32
        ensure_sync_init();
        EnterCriticalSection(&g_arb_cs);
        g_cond_gen++;
        WakeAllConditionVariable(&g_cond_cv);
        LeaveCriticalSection(&g_arb_cs);
#endif
        c->x[0] = 0;
        return;
    }
    case 0x34: { /* WaitForAddress(addr, arb_type, value, timeout_ns) */
#ifdef _WIN32
        uint64_t addr = c->x[0];
        uint32_t arb_type = (uint32_t)c->x[1];
        int32_t val = (int32_t)c->x[2];
        int64_t timeout_ns = (int64_t)c->x[3];
        ensure_sync_init();
        EnterCriticalSection(&g_arb_cs);
        volatile int32_t *p = (volatile int32_t *)guest_ptr(addr);
        int cond = (arb_type == 2) ? (*p == val) : (*p < val);
        if (!cond) {
            LeaveCriticalSection(&g_arb_cs);
            c->x[0] = 0xfa01ULL; /* ResultInvalidState */
            return;
        }
        if (arb_type == 1) (*p)--;
        DWORD ms = timeout_ns_to_ms(timeout_ns);
        BOOL ok = TRUE;
        if (ms == 0) {
            ok = FALSE;
        } else {
            uint64_t t_start_us = qpc_now_us();
            uint64_t t_end_us = (ms == INFINITE) ? 0 : (t_start_us + (uint64_t)ms * 1000ULL);
            while ((arb_type == 2) ? (*p == val) : (*p < val)) {
                if (!g_is_worker) {
                    LeaveCriticalSection(&g_arb_cs);
                    { extern void window_poll_events(void); window_poll_events(); }
                    EnterCriticalSection(&g_arb_cs);
                    if (!((arb_type == 2) ? (*p == val) : (*p < val))) break;
                    /* Fast wakeup for main thread display sync wait (Vulkan swapchain paces to 60 Hz) */
                    {
                        extern int nvn_replay_has_drawn(void);
                        uint64_t max_wait_us = nvn_replay_has_drawn() ? 1000ULL : 16000ULL;
                        if (ms == INFINITE && addr >= 0x400000000ULL && addr < 0x1400000000ULL && (qpc_now_us() - t_start_us) >= max_wait_us) break;
                    }
                }
                DWORD rem = 1;
                if (ms != INFINITE) {
                    uint64_t now_us = qpc_now_us();
                    if (now_us >= t_end_us) { ok = FALSE; break; }
                    uint64_t left_ms = (t_end_us - now_us + 999ULL) / 1000ULL;
                    if (left_ms < rem) rem = (DWORD)left_ms;
                }
                if (!SleepConditionVariableCS(&g_addr_cv, &g_arb_cs, rem)) {
                    if (GetLastError() == ERROR_TIMEOUT && ms != INFINITE && qpc_now_us() >= t_end_us) { ok = FALSE; break; }
                }
            }
        }
        LeaveCriticalSection(&g_arb_cs);
        c->x[0] = ok ? 0 : 0xea01ULL;
#else
        c->x[0] = 0;
#endif
        return;
    }
    case 0x35: { /* SignalToAddress(addr, sig_type, value, count) */
#ifdef _WIN32
        uint64_t addr = c->x[0];
        uint32_t sig_type = (uint32_t)c->x[1];
        int32_t val = (int32_t)c->x[2];
        ensure_sync_init();
        EnterCriticalSection(&g_arb_cs);
        volatile int32_t *p = (volatile int32_t *)guest_ptr(addr);
        if (sig_type == 1) {
            if (*p == val) (*p)++;
        } else if (sig_type == 2) {
            if (*p == val) (*p) = val - 1;
        }
        WakeAllConditionVariable(&g_addr_cv);
        LeaveCriticalSection(&g_arb_cs);
#endif
        c->x[0] = 0;
        return;
    }
    case 0x1e: /* GetSystemTick */
        c->x[0] = guest_tick();
        return;
    case 0x1f: { /* ConnectToNamedPort */
        const char *name = c->x[1] ? (const char *)guest_ptr(c->x[1]) : "";
        uint32_t h = g_next_handle++;
        printf("  svcConnectToNamedPort: \"%%.12s\" -> handle %%#x\n", name, h);
        c->x[0] = 0; c->x[1] = h;
        return;
    }
    case 0x25: /* svcGetThreadId */
        c->x[0] = 0;
        c->x[1] = g_thread_id;
        return;
    case 0x26: { /* svcBreak */
        printf("stopped: svcBreak reason=%%#llx info_ptr=%%#llx size=%%#llx\n",
               (unsigned long long)c->x[0],
               (unsigned long long)c->x[1],
               (unsigned long long)c->x[2]);
        if (c->x[1] && c->x[1] < 0x20000000ULL) {
            printf("  svcBreak info raw: ");
            for (int i = 0; i < 32 && i < (int)c->x[2]; i++)
                printf("%%02x ", ((const unsigned char*)guest_ptr(c->x[1]))[i]);
            printf("\n");
        }
        {
            Ctx *cur = c ? c : g_live;
            if (cur) {
                printf("  the guest (tid=%%u) was at pc=%%#llx lr=%%#llx sp=%%#llx x0=%%#llx x1=%%#llx x2=%%#llx\n",
                       g_thread_id, (unsigned long long)cur->pc, (unsigned long long)cur->x[30],
                       (unsigned long long)cur->sp, (unsigned long long)cur->x[0],
                       (unsigned long long)cur->x[1], (unsigned long long)cur->x[2]);
                report_caller(cur);
                printf("  regs: x19=%%#llx x20=%%#llx x21=%%#llx x22=%%#llx x23=%%#llx x24=%%#llx\n",
                       (unsigned long long)cur->x[19], (unsigned long long)cur->x[20],
                       (unsigned long long)cur->x[21], (unsigned long long)cur->x[22],
                       (unsigned long long)cur->x[23], (unsigned long long)cur->x[24]);
                for (int r = 19; r <= 24; r++) {
                    uint64_t a = cur->x[r];
                    if (a >= 0x100000ULL && a < 0x20000000ULL) {
                        const char *s = (const char *)guest_ptr(a);
                        if (s[0] >= 0x20 && s[0] < 0x7f)
                            printf("    str(x%%d): %%.120s\n", r, s);
                    }
                }
                uint64_t fp = cur->x[29];
                printf("  guest stack frames:\n");
                for (int f = 0; f < 20 && fp >= 0x10000000ULL && fp < 0x20000000ULL; f++) {
                    uint64_t lr = *(const uint64_t *)guest_ptr(fp + 8);
                    uint64_t next_fp = *(const uint64_t *)guest_ptr(fp);
                    printf("    frame[%%d]: fp=%%#llx lr=%%#llx\n", f, (unsigned long long)fp, (unsigned long long)lr);
                    fp = next_fp;
                }
            }
        }
        fflush(stdout);
        g_ctx = c;
        longjmp(g_stop, 1);
    }
    case 0x27: { /* OutputDebugString */
        uint64_t len = c->x[1] > 4096 ? 4096 : c->x[1];
        if (c->x[0] && c->x[0] < 0x20000000ULL)
            printf("  [guest] %%.*s\n", (int)len, (const char *)guest_ptr(c->x[0]));
        fflush(stdout);
        c->x[0] = 0;
        return;
    }
    case 0x29: { /* svcGetInfo */
        uint32_t id0 = (uint32_t)c->x[1];
        uint64_t val = 0;
        switch (id0) {
            case 0x0: val = 0xfULL; break; /* CoreMask */
            case 0x1: val = ~0ULL; break;  /* PriorityMask */
            case 0x2: val = 0x400000000ULL; break; /* AliasRegionAddress (16GB, above IMP/MISSING_BASE) */
            case 0x3: val = 0x1000000000ULL; break; /* AliasRegionSize (64GB for VAMM) */
            case 0x4: val = 0x10000000ULL; break; /* HeapRegionAddress */
            case 0x5: val = 0x0c000000ULL; break; /* HeapRegionSize */
            case 0x6: val = 0xc0000000ULL; break; /* TotalMemorySize (3GB) */
            case 0x7: val = 0x02000000ULL + g_heap_size; break; /* UsedMemorySize */
            case 0x8: val = 0; break; /* IsCurrentProcessBeingDebugged */
            case 0xb: val = 0x9e3779b97f4a7c15ULL; break; /* RandomEntropy */
            case 0xc: val = 0; break; /* AslrRegionAddress */
            case 0xd: val = 0x20000000ULL; break; /* AslrRegionSize */
            case 0xe: val = 0x1f000000ULL; break; /* StackRegionAddress */
            case 0xf: val = 0x00800000ULL; break; /* StackRegionSize (8MB below GUEST_TCB) */
            case 0x10: val = 0x01000000ULL; break; /* SystemResourceSizeTotal (16MB: VirtualAddressMemory enabled) */
            case 0x11: val = 0; break; /* SystemResourceSizeUsed */
            case 0x12: val = 0x01006f900bf8e000ULL; break; /* ProgramId */
            case 0x14: val = 0; break; /* UserExceptionContextAddress */
            case 0x15: val = 0xc0000000ULL; break; /* TotalNonSystemMemorySize (3GB) */
            case 0x16: val = 0x02000000ULL + g_heap_size; break; /* UsedNonSystemMemorySize */
            default:
                val = 0;
                break;
        }
        c->x[0] = 0; /* Result success */
        c->x[1] = val;
        return;
    }
    default:
        printf("stopped: system call #%%llu\n", (unsigned long long)number);
        g_ctx = c;
        longjmp(g_stop, 1);
    }
}

void guest_bad_call(uint64_t address)
{
    printf("stopped: call to %%#llx, which no module defines\n",
           (unsigned long long)address);
    if (g_live) {
        printf("  the guest was at pc=%%#llx lr=%%#llx x0=%%#llx x1=%%#llx x2=%%#llx\n",
               (unsigned long long)g_live->pc, (unsigned long long)g_live->x[30],
               (unsigned long long)g_live->x[0], (unsigned long long)g_live->x[1],
               (unsigned long long)g_live->x[2]);
        report_caller(g_live);
    }
    fflush(stdout);
    longjmp(g_stop, 1);
}

void guest_missing_import(const char *name)
{
    printf("stopped: the import %%s, which the runtime does not provide\n", name);
    if (g_live) {
        printf("  the guest was at pc=%%#llx lr=%%#llx x0=%%#llx x1=%%#llx x2=%%#llx\n",
               (unsigned long long)g_live->pc, (unsigned long long)g_live->x[30],
               (unsigned long long)g_live->x[0], (unsigned long long)g_live->x[1],
               (unsigned long long)g_live->x[2]);
        report_caller(g_live);
    }
    fflush(stdout);
    longjmp(g_stop, 1);
}

#ifdef _WIN32
/* a guest address the memory does not cover, or a host stack that ran out */
static LONG WINAPI on_fault(EXCEPTION_POINTERS *e)
{
    ULONG_PTR code = e->ExceptionRecord->ExceptionCode;
    ULONG_PTR at = 0;
    if (e->ExceptionRecord->NumberParameters >= 2)
        at = e->ExceptionRecord->ExceptionInformation[1];
    ULONG_PTR gbase = (ULONG_PTR)guest_ptr(0);
    printf("stopped: %%s at %%#llx (guest_off=%%#llx, tid=%%u, in host code %%#llx, rva=%%#llx)\n",
           code == 0xc0000005 ? "an access to memory the guest does not have"
                              : "an exception",
           (unsigned long long)at,
           (unsigned long long)(at - gbase),
           g_thread_id,
           (unsigned long long)(ULONG_PTR)e->ExceptionRecord->ExceptionAddress,
           (unsigned long long)((ULONG_PTR)e->ExceptionRecord->ExceptionAddress - (ULONG_PTR)GetModuleHandleA(NULL)));
    Ctx *fc = g_ctx ? g_ctx : g_live;
    if (fc) {
        printf("  the guest was at pc=%%#llx lr=%%#llx x0=%%#llx x1=%%#llx x2=%%#llx\n",
               (unsigned long long)fc->pc, (unsigned long long)fc->x[30],
               (unsigned long long)fc->x[0], (unsigned long long)fc->x[1],
               (unsigned long long)fc->x[2]);
        printf("  x8=%%#llx x9=%%#llx x19=%%#llx x21=%%#llx x24=%%#llx sp=%%#llx\n",
               (unsigned long long)fc->x[8], (unsigned long long)fc->x[9],
               (unsigned long long)fc->x[19], (unsigned long long)fc->x[21],
               (unsigned long long)fc->x[24], (unsigned long long)fc->sp);
        report_caller(fc);
    }
    fflush(stdout);
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

/* where the module's segments sit in its own memory: address, offset in the file, size */
static const struct { uint64_t at, offset, size; } g_segments[] = {
%(segments)s
};

/* copy the module's image into the guest's memory, so its code and globals are there */
static int load_image(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("the module image %%s does not open\n", path);
        return 0;
    }
    static unsigned char buf[1 << 16];
    for (size_t i = 0; i < sizeof g_segments / sizeof g_segments[0]; i++) {
        uint64_t left = g_segments[i].size, at = g_segments[i].at; 
        if (fseek(f, (long)g_segments[i].offset, SEEK_SET) != 0)
            goto bad;
        while (left > 0) {
            size_t want = left < sizeof buf ? (size_t)left : sizeof buf;
            if (fread(buf, 1, want, f) != want)
                goto bad;
            memcpy(guest_ptr(at), buf, want);
            at += want;
            left -= want;
        }
    }
    fclose(f);
    return 1;
bad:
    fclose(f);
    printf("the module image %%s is shorter than its segments\n", path);
    return 0;
}

#ifdef _WIN32
/* where the guest is when it does not come back: report it while it runs */
static DWORD WINAPI progress(LPVOID unused)
{
    (void)unused;
    for (int k = 0; k < 36; k++) {
        Sleep(5000);
        printf("  still running: pc=%%#llx lr=%%#llx x0=%%#llx\n",
               (unsigned long long)g_live->pc, (unsigned long long)g_live->x[30],
               (unsigned long long)g_live->x[0]);
        report_caller(g_live);
        fflush(stdout);
    }
    return 0;
}
#endif

static int run(const char *image)
{
    Ctx c;
    memset(&c, 0, sizeof c);
    if (!guest_map(0, 0x%(mem_size)s)) {
        printf("the guest's memory could not be reserved\n");
        return 1;
    }
    if (!load_image(image))
        return 1;
    if (!load_extras(image))
        return 1;
    c.sp = 0x%(stack)s;
    register_module_%(module)s();
    register_extras();
#ifdef HAS_GROWN
    { extern void register_grown(void); register_grown(); }
#endif
    register_imports();
    {
        extern void dispatch_set_nvn_handler(void (*fn)(void *ctx, uint64_t addr));
        extern void nvn_guest_dispatch(void *ctx, uint64_t addr);
        dispatch_set_nvn_handler(nvn_guest_dispatch);
    }
    {
        extern void nnfs_set_romfs_root(const char *path);
        extern int nnfs_mount_rom(const char *name);
        nnfs_set_romfs_root("d:/Games/onetwoswitch-recomp/game_data/romfs");
        nnfs_mount_rom("romfs");
    }
    printf("calling the entry point %%s\n", "%(entry_fn)s");
    fflush(stdout);
    g_live = &c;
#ifdef _WIN32
    CreateThread(NULL, 0, progress, NULL, 0, NULL);
#endif
    if (setjmp(g_stop) == 0) {
        %(startup_call)s%(entry_fn)s(&c);%(main_call)s
        printf("returned: x0=%%#llx pc=%%#llx\n",
               (unsigned long long)c.x[0], (unsigned long long)c.pc);
        return 0;
    }
    printf("x0=%%#llx sp=%%#llx\n", (unsigned long long)c.x[0],
           (unsigned long long)c.sp);
    return 0;
}

#ifdef _WIN32
static const char *g_image;

static DWORD WINAPI thread_main(LPVOID unused)
{
    (void)unused;
    return (DWORD)run(g_image);
}

int main(int argc, char **argv)
{
    extern unsigned int __stdcall timeBeginPeriod(unsigned int uPeriod);
    timeBeginPeriod(1);
    g_image = argc > 1 ? argv[1] : "image.bin";
    SetUnhandledExceptionFilter(on_fault);
    /* the guest's calls are host calls, so the stack has to be deep */
    HANDLE t = CreateThread(NULL, 512u << 20, thread_main, NULL, 0, NULL);
    if (!t) {
        printf("the thread could not be started\n");
        return 1;
    }
    WaitForSingleObject(t, INFINITE);
    DWORD code = 0;
    GetExitCodeThread(t, &code);
    return (int)code;
}
#else
int main(int argc, char **argv)
{
    return run(argc > 1 ? argv[1] : "image.bin");
}
#endif
'''


def load_segments(elf_path):
    """The bytes of the module's PT_LOAD segments, as (address, offset, size)."""
    d = Path(elf_path).read_bytes()
    phoff = struct.unpack_from('<Q', d, 32)[0]
    phentsize, phnum = struct.unpack_from('<HH', d, 54)
    blob = bytearray()
    table = []
    for i in range(phnum):
        p = phoff + i * phentsize
        kind = struct.unpack_from('<I', d, p)[0]
        off, va = struct.unpack_from('<QQ', d, p + 8)
        size = struct.unpack_from('<Q', d, p + 32)[0]
        if kind != 1 or size == 0:      # PT_LOAD
            continue
        table.append((va, len(blob), size))
        blob += d[off:off + size]
    return bytes(blob), table


def _defined(text):
    return set(re.findall(r'\nvoid (f_[0-9a-f]+)\(Ctx \*c\) \{', '\n' + text))


def _section_list(d):
    """Every section, in the order of the section header table.

    A relocation section names the symbol table it uses with its link, and that table
    names the string table the same way; a module whose symbols live in .symtab-
    rather than .dynsym is read correctly only through that link.
    """
    shoff = struct.unpack_from('<Q', d, 40)[0]
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', d, 58)
    out = []
    for i in range(shnum):
        p = shoff + i * shentsize
        name = struct.unpack_from('<I', d, p)[0]
        off, size = struct.unpack_from('<QQ', d, p + 24)
        link = struct.unpack_from('<I', d, p + 40)[0]
        out.append((name, off, size, link))
    names_off = out[shstrndx][1]
    sections = []
    for name, off, size, link in out:
        end = d.index(b'\0', names_off + name)
        sections.append((d[names_off + name:end].decode(), off, size, link))
    return sections


def _sections(d):
    """The name of every section, with its file offset, size and link."""
    return {name: (off, size, link) for name, off, size, link in _section_list(d)}


def read_imports(elf_path):
    """The functions the module imports, as (slot address, symbol name).

    The module's calls to the SDK and to libc go through a thunk that loads the
    address of the function from a slot and jumps to it. The slots are the JUMP_SLOT
    relocations, and their symbol says which function each one is. A slot starts out
    holding the address of the resolver thunk, which is why a call into the import
    table looks like a call to a function nothing defines.
    """
    d = Path(elf_path).read_bytes()
    sections = _sections(d)
    if '.rela.plt' not in sections:
        return []
    off, size, link = sections['.rela.plt']
    table = _section_list(d)[link]
    sym_off = table[1]
    str_off = _section_list(d)[table[3]][1]
    imports = []
    for k in range(size // 24):
        p = off + k * 24
        slot, info = struct.unpack_from('<QQ', d, p)
        sym = info >> 32
        name_at = struct.unpack_from('<I', d, sym_off + sym * 24)[0]
        end = d.index(b'\0', str_off + name_at)
        imports.append((slot, d[str_off + name_at:end].decode()))
    return imports


R_AARCH64_ABS64 = 257
R_AARCH64_GLOB_DAT = 1025
R_AARCH64_JUMP_SLOT = 1026
R_AARCH64_RELATIVE = 1027


def apply_relocations(elf_path, base, blob, segments, imports, missing=None,
                      import_map=None, missing_map=None):
    """Write the relocations into the image, the way the loader does.

    Without this every pointer in the module's data still holds the value the file was
    written with, which is why the entry code sees an empty table and returns at once.
    A relative relocation says where a pointer to the module's own data goes; an
    absolute one names a symbol, which is either in this module or one of the import
    slots (then it becomes the pseudo address the dispatch table knows).
    """
    d = Path(elf_path).read_bytes()
    sections = _sections(d)
    relocations = [name for name in ('.rela.dyn', '.rela.plt') if name in sections]
    if not relocations:
        return blob, 0
    image = bytearray(blob)
    starts = []
    for at, offset, size in segments:
        starts.append((at, offset, size))

    def place(address):
        """Where a guest address sits in the image blob, or None."""
        for at, offset, size in starts:
            if at <= address < at + size:
                return offset + (address - at)
        return None

    skipped = 0
    slot_of = {name: i for i, (_, name) in enumerate(imports)}
    applied = 0
    for section in relocations:
        off, size, link = sections[section]
        table = _section_list(d)[link]
        sym_off = table[1]
        str_table = _section_list(d)[table[3]]
        str_off, str_size = str_table[1], str_table[2]
        for k in range(size // 24):
            p = off + k * 24
            r_offset, info, addend = struct.unpack_from('<QQq', d, p)
            kind, sym = info & 0xffffffff, info >> 32
            # the segments are the module's own, so the slot sits at r_offset in the
            # image; only the value written carries the base the module is placed at
            where = place(r_offset)
            if where is None:
                continue
            if kind == R_AARCH64_RELATIVE:
                value = base + addend
            elif kind in (R_AARCH64_ABS64, R_AARCH64_GLOB_DAT,
                          R_AARCH64_JUMP_SLOT):
                sp = sym_off + sym * 24
                if sp + 24 > len(d):
                    skipped += 1
                    continue
                name_at = struct.unpack_from('<I', d, sp)[0]
                shndx = struct.unpack_from('<H', d, sp + 6)[0]
                if name_at >= str_size:
                    # the dump's symbol table has entries that are not symbols; the
                    # relocation is left as the file wrote it and counted
                    skipped += 1
                    continue
                end = d.index(b'\0', str_off + name_at)
                name = d[str_off + name_at:end].decode()
                if kind == R_AARCH64_JUMP_SLOT:
                    # the slot of a call through the import table: it names the function
                    # the call has to go to, exactly like an import in the table. A
                    # symbol the module defines itself (its own copy of the C library,
                    # for one) is just the address of that function.
                    if shndx != 0:
                        value = base + struct.unpack_from('<Q', d, sp + 8)[0] + addend
                    elif import_map is not None and name in import_map:
                        value = import_map[name]
                    elif missing_map is not None and name in missing_map:
                        value = missing_map[name]
                    elif name in slot_of:
                        value = IMPORT_BASE + slot_of[name]
                    else:
                        if missing is not None:
                            missing.add(name)
                        continue
                elif shndx != 0:
                    value = base + struct.unpack_from('<Q', d, sp + 8)[0] + addend
                elif import_map is not None and name in import_map:
                    value = import_map[name]
                elif missing_map is not None and name in missing_map:
                    value = missing_map[name]
                elif name in slot_of:
                    value = IMPORT_BASE + slot_of[name]
                else:
                    if missing is not None:
                        missing.add(name)
                    continue
            else:
                continue
            struct.pack_into('<Q', image, where, value)
            applied += 1
    if skipped:
        print('  %d relocations name a symbol the dump does not have, left alone'
              % skipped)
    return bytes(image), applied


def entry_addresses(elf_dir, low, high):
    """The addresses inside a module's code that the other modules name as code.

    A relative relocation in another module can carry the address of a block that sits
    inside one of these functions: a shared epilogue or a case block the compiler placed
    after the first `ret`. Nothing in this module's own code has to mention such an
    address, so no branch gives it a label. This is where those addresses come from.
    """
    found = set()
    for path in sorted(Path(elf_dir).glob('*.elf')):
        d = path.read_bytes()
        sections = _sections(d)
        if '.rela.dyn' not in sections:
            continue
        off, size, link = sections['.rela.dyn']
        table = _section_list(d)[link]
        sym_off, sym_size = table[1], table[2]
        for k in range(size // 24):
            r_offset, info, addend = struct.unpack_from('<QQq', d, off + k * 24)
            kind, sym = info & 0xffffffff, info >> 32
            if kind == R_AARCH64_RELATIVE:
                at = addend
            elif kind in (R_AARCH64_ABS64, R_AARCH64_GLOB_DAT):
                if sym * 24 + 24 > sym_size:
                    continue
                shndx = struct.unpack_from('<H', d, sym_off + sym * 24 + 6)[0]
                if shndx == 0:
                    continue
                at = struct.unpack_from('<Q', d, sym_off + sym * 24 + 8)[0] + addend
            else:
                continue
            if low <= at < high:
                found.add(at)
    return sorted(found)


def module_symbols(elf_dir):
    """The symbols the modules export, as name -> (module, address, type).

    A module asks the others for functions and data objects by name: the import table
    and relocations say the name and the module that defines it has it in its own symbol
    table. The first module in alphabetical order wins, which for these dumps is always
    the one that owns it.
    """
    found = {}
    for path in sorted(Path(elf_dir).glob('*.elf')):
        d = path.read_bytes()
        sections = _sections(d)
        if '.dynsym' not in sections:
            continue
        off, size, link = sections['.dynsym']
        str_off = _section_list(d)[link][1]
        for k in range(size // 24):
            p = off + k * 24
            name_at = struct.unpack_from('<I', d, p)[0]
            info = d[p + 4]
            shndx = struct.unpack_from('<H', d, p + 6)[0]
            st_type = info & 0xf
            if shndx == 0 or (st_type != 1 and st_type != 2):      # defined object or function
                continue
            address = struct.unpack_from('<Q', d, p + 8)[0]
            end = d.index(b'\0', str_off + name_at)
            name = d[str_off + name_at:end].decode()
            found.setdefault(name, (path.stem, address, st_type))
    return found


def function_sizes_of(elf_path):
    """Map of function start offset in .text -> size in bytes from symbol table."""
    d = Path(elf_path).read_bytes()
    e_shoff = struct.unpack_from('<Q', d, 0x28)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHH', d, 58)
    sizes = {}
    for i in range(e_shnum):
        sh = d[e_shoff + i * e_shentsize: e_shoff + (i + 1) * e_shentsize]
        name_idx, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link = struct.unpack_from('<IIQQQQI', sh, 0)
        if sh_type in (2, 11):  # SYMTAB / DYNSYM
            entsize = 24
            for s_idx in range(sh_size // entsize):
                sym_bytes = d[sh_offset + s_idx * entsize: sh_offset + (s_idx + 1) * entsize]
                st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from('<IBBHQQ', sym_bytes, 0)
                if (st_info & 0xf) == 2 and st_size > 0:  # STT_FUNC
                    sizes[st_value] = st_size
    return sizes


def lift_from_module(elf_path, base, starts, cap=6000, skip=None):
    """Lift the functions of another module, at the base it will be loaded at.

    The function is lifted the way a module is: from its first instruction to `ret`
    (or to the jump through a register that ends an import thunk). Its own calls are
    lifted in turn, so a function that another function in the same module calls is
    there when it is needed. The addresses all carry `base`, which is what makes two
    modules that both start at 0 live in the same program.
    """
    d = Path(elf_path).read_bytes()
    text_off, text_size = _text_section(d)
    sizes = function_sizes_of(elf_path)
    image = Image(elf_path)
    finder = TableFinder()
    lifter = Lifter()
    bodies = {}
    queue = list(starts)
    while queue and len(bodies) < cap:
        at = queue.pop()
        if at in bodies or (skip and at in skip) or at >= text_size:
            continue
        if at in sizes:
            fn_size = sizes[at]
            words = [struct.unpack_from('<I', d, text_off + at + k * 4)[0]
                     for k in range(min(fn_size // 4, 16384))]
        else:
            words = []
            i = at
            while i < text_size and len(words) < 4096:
                w = struct.unpack_from('<I', d, text_off + i)[0]
                words.append(w)
                i += 4
                if w == 0xd65f03c0:
                    break
                if (w & 0xfffffc1f) == 0xd61f0000 and len(words) <= 4:
                    break
        if not words:
            continue

        pairs = [(at + i * 4, w) for i, w in enumerate(words)]
        tables = {}
        for t in finder.find(pairs, at):
            _fill_table(t, image)
            tb = JumpTable(t.address + base, t.base + base, t.index, t.width,
                           t.anchor + base if t.anchor is not None else None,
                           t.branch + base)
            tb.entries = [e + base for e in t.entries]
            tb.reads = [r + base for r in t.reads]
            tb.default = t.default + base if t.default is not None else None
            tb.count = t.count
            tables[tb.branch] = tb

        text = lifter.render(lifter.lift_function(at + base, words, tables))
        bodies[at] = text
        # a call is a direct call to f_<address> or a call through the dispatch table;
        # both name the function by its address with the module's base on it
        for target in re.findall(r'call_at\(c, (0x[0-9a-f]+)\)', text):
            inside = int(target, 16) - base
            if 0 <= inside < text_size and inside not in bodies:
                queue.append(inside)
        for name in re.findall(r'\bf_([0-9a-f]+)\(c\)', text):
            inside = int(name, 16) - base
            if 0 <= inside < text_size and inside not in bodies:
                queue.append(inside)
    # A call to a function that is not in the module (it sits in a hole of the image,
    # or the cap stopped the walk) cannot be a direct call: it goes through the
    # runtime, which reports it if nothing is there.
    defined = {'f_%x' % (base + at) for at in bodies}

    def undirected(m):
        return m.group(0) if 'f_' + m.group(1) in defined else 'call_at(c, 0x%s)' % m.group(1)

    for at in bodies:
        bodies[at] = re.sub(r'\bf_([0-9a-f]+)\(c\)', undirected, bodies[at])
    return bodies


def read_entries(path, elf):
    """The extra addresses to lift, as the file the run's stops are written into.

    A function can be reached only by an address in a table of the module's data: it
    has no export in the import table and no direct call, so nothing lifts it and the
    call stops the run at an address no body covers. Such an address is learned from
    the run itself and written into this file, which is how the boot is grown one stop
    at a time instead of lifting every code pointer a module holds.

    The file is JSON: {"sdk": ["0x347e20", ...], "main": ["0x1234", ...]}. The key of
    the program itself is its file name without `.elf`.
    """
    if not path:
        return {}, 0
    data = json.loads(Path(path).read_text(encoding='utf-8'))
    out = {}
    for module, addresses in data.items():
        out[module] = sorted({int(a, 16) if isinstance(a, str) else int(a)
                              for a in addresses})
    return out, sum(len(v) for v in out.values())


def read_stub_signatures(index=None):
    """The signature of every function the runtime stub defines, by its symbol.

    The stub is generated (tools/sdk/gen_stubs.py), so its definitions carry the C
    types the mangled name asks for. They are read back here, because the bridge that
    calls a stub from the guest needs the same types: a `float` argument comes in a
    vector register, not in an integer one.
    """
    path = HERE.parent.parent / 'runtime' / 'nn' / 'nn_stubs.c'
    if not path.exists():
        return {}
    text = path.read_text(encoding='utf-8', errors='replace')
    pattern = re.compile(r'^([A-Za-z_][A-Za-z0-9_ \*]*?)\s+'
                         r'(_ZN[A-Za-z0-9_]+|nvnBootstrapLoader|nnResultIs\w+)'
                         r'\s*\(([^)]*)\)\s*\{([^}]+)\}', re.M)
    # Pure in-process SDK libraries (no Horizon IPC daemon) should run real lifted
    # sdk.elf code. Horizon OS IPC services (nn::oe, nn::vi, nn::fs, nn::hid,
    # nn::audio, nn::account, nn::ro, etc.) are answered by HLE nn_stubs.c.
    IN_PROCESS_SDK = (
        '_ZN2nn2os', '_ZN2nn3mem', '_ZN2nn4lmem', '_ZN2nn4util',
        '_ZN2nn6crypto', '_ZN2nn5image', '_ZN2nn6fontll', '_ZN2nn4diag',
    )
    out = {}
    for m in pattern.finditer(text):
        ret, name, params, body = m.group(1), m.group(2), m.group(3), m.group(4)
        if name.startswith(IN_PROCESS_SDK) and index and name in index:
            continue
        types = []
        for param in params.split(','):
            bits = param.strip().split()
            if not bits or bits[0] == 'void':
                continue
            # 'const char** a0' and 'uint64_t a0' both name the type first
            types.append(' '.join(bits[:-1]))
        out[name] = (ret.strip(), types)
    return out


IMPORT_BASE = 0x100000000
# The symbols that a relocation names but the import table does not have: they get
# an address of their own, past the slots of the imports.
EXTRA_BASE = 0x180000000
# The imports of the other modules that nothing provides: they get an address whose
# stub reports the name, so the call stops there by name instead of jumping nowhere.
MISSING_BASE = 0x200000000


def imported_names(elf_path):
    """The names a module's relocations ask of the rest of the program.

    A symbol with section index 0 is not defined by the module itself, so the loader
    has to find it somewhere else: in the import table of the program or in another
    module.
    """
    d = Path(elf_path).read_bytes()
    sections = _sections(d)
    names = set()
    for name in ('.rela.dyn', '.rela.plt'):
        if name not in sections:
            continue
        off, size, link = sections[name]
        table = _section_list(d)[link]
        sym_off = table[1]
        str_table = _section_list(d)[table[3]]
        str_off, str_size = str_table[1], str_table[2]
        for k in range(size // 24):
            r_offset, info, addend = struct.unpack_from('<QQq', d, off + k * 24)
            kind, sym = info & 0xffffffff, info >> 32
            if kind not in (R_AARCH64_ABS64, R_AARCH64_GLOB_DAT,
                            R_AARCH64_JUMP_SLOT):
                continue
            sp = sym_off + sym * 24
            if sp + 24 > len(d):
                continue
            name_at = struct.unpack_from('<I', d, sp)[0]
            if name_at >= str_size or struct.unpack_from('<H', d, sp + 6)[0] != 0:
                continue
            end = d.index(b'\0', str_off + name_at)
            names.add(d[str_off + name_at:end].decode())
    return names


def _relocation_names(elf_path, segments):
    """The names the relocations of the module point at.

    A symbol can be named by a relocation without being in the table of imports:
    the C library's own functions are named that way, because the linker put their
    address in the data of the module.
    """
    d = Path(elf_path).read_bytes()
    sections = _sections(d)
    if '.rela.dyn' not in sections:
        return set()
    off, size, link = sections['.rela.dyn']
    table = _section_list(d)[link]
    sym_off = table[1]
    str_table = _section_list(d)[table[3]]
    str_off, str_size = str_table[1], str_table[2]
    names = set()
    for k in range(size // 24):
        p = off + k * 24
        r_offset, info, addend = struct.unpack_from('<QQq', d, p)
        kind, sym = info & 0xffffffff, info >> 32
        if kind == R_AARCH64_RELATIVE:
            continue
        if kind not in (R_AARCH64_ABS64, R_AARCH64_GLOB_DAT):
            continue
        sp = sym_off + sym * 24
        if sp + 24 > len(d):
            continue
        name_at = struct.unpack_from('<I', d, sp)[0]
        if name_at >= str_size:
            continue
        end = d.index(b'\0', str_off + name_at)
        names.add(d[str_off + name_at:end].decode())
    return names


def read_libc_symbols():
    """The imported symbols the host's own C library answers."""
    path = HERE.parent.parent / 'config' / 'libc_symbols.txt'
    if not path.exists():
        return set()
    return {line.split()[0].strip() for line in path.read_text(encoding='utf-8').splitlines()
            if line.strip()}


# The host's C library answers the guest's imports, but a guest pointer is not a
# host pointer: the guest's memory lives at an offset (g_guest_base). Each argument
# below says what it is, and the bridge translates it:
#
#   p  a guest pointer (an address in the guest's own memory)
#   i  an integer
#   f  a float, in the next vector register
#   d  a double, in the next vector register
#
# The return says how the result goes back to the guest: 'p' a guest pointer, 'i'
# an integer, 'f'/'d' a float, 'v' nothing. AAPCS64 counts integer and float
# arguments in separate register files, so the bridge keeps a counter for each.
LIBC_SPECS = {
    # memory and strings
    'memcpy': ('ppi', 'p'),
    'memmove': ('ppi', 'p'),
    'memset': ('pii', 'p'),
    'memcmp': ('ppi', 'i'),
    'memchr': ('pii', 'p'),
    'strlen': ('p', 'i'),
    'strnlen': ('pi', 'i'),
    'strcmp': ('pp', 'i'),
    'strncmp': ('ppi', 'i'),
    'strcasecmp': ('pp', 'i'),
    'strncasecmp': ('ppi', 'i'),
    'strcoll': ('pp', 'i'),
    'strcpy': ('pp', 'p'),
    'strncpy': ('ppi', 'p'),
    'strcat': ('pp', 'p'),
    'strncat': ('ppi', 'p'),
    'strchr': ('pi', 'p'),
    'strrchr': ('pi', 'p'),
    'strstr': ('pp', 'p'),
    'strpbrk': ('pp', 'p'),
    'strspn': ('pp', 'i'),
    'strcspn': ('pp', 'i'),
    'strtok': ('pp', 'p'),
    'atoi': ('p', 'i'),
    'atof': ('p', 'd'),
    # integers and characters
    'abs': ('i', 'i'),
    'isalnum': ('i', 'i'),
    'iscntrl': ('i', 'i'),
    'ispunct': ('i', 'i'),
    'isspace': ('i', 'i'),
    'isxdigit': ('i', 'i'),
    'tolower': ('i', 'i'),
    'toupper': ('i', 'i'),
    'rand': ('', 'i'),
    'srand': ('i', 'v'),
    'exit': ('i', 'v'),
    'abort': ('', 'v'),
    # the math, in the size the name asks for
    'acos': ('d', 'd'), 'asin': ('d', 'd'), 'atan': ('d', 'd'),
    'cos': ('d', 'd'), 'cosh': ('d', 'd'), 'exp': ('d', 'd'),
    'exp2': ('d', 'd'), 'log': ('d', 'd'), 'log10': ('d', 'd'),
    'log2': ('d', 'd'), 'sin': ('d', 'd'), 'sinh': ('d', 'd'),
    'sqrt': ('d', 'd'), 'tan': ('d', 'd'), 'tanh': ('d', 'd'),
    'atan2': ('dd', 'd'), 'fmod': ('dd', 'd'), 'pow': ('dd', 'd'),
    'ldexp': ('di', 'd'),
    'acosf': ('f', 'f'), 'asinf': ('f', 'f'), 'atanf': ('f', 'f'),
    'ceilf': ('f', 'f'), 'cosf': ('f', 'f'), 'expf': ('f', 'f'),
    'exp2f': ('f', 'f'), 'fabsf': ('f', 'f'), 'floorf': ('f', 'f'),
    'logf': ('f', 'f'), 'log2f': ('f', 'f'), 'sinf': ('f', 'f'),
    'sqrtf': ('f', 'f'), 'tanf': ('f', 'f'),
    'atan2f': ('ff', 'f'), 'fmodf': ('ff', 'f'), 'powf': ('ff', 'f'),
}

# The functions that need more than a translation: the printf and scanf families
# read their arguments themselves, a few give back a pointer into the host's own
# memory, and qsort calls a comparator of the guest. Each template is the body of
# the bridge; {n} is the number of the import.
LIBC_SPECIALS = {
    'snprintf': """
    GuestArgs a;
    guest_args_direct(&a, c, 3);
    c->x[0] = (uint64_t)(int64_t)guest_format((char *)guest_ptr(c->x[0]),
                                              (size_t)c->x[1],
                                              (const char *)guest_ptr(c->x[2]), &a);
""",
    'sprintf': """
    GuestArgs a;
    guest_args_direct(&a, c, 2);
    c->x[0] = (uint64_t)(int64_t)guest_format((char *)guest_ptr(c->x[0]),
                                              1u << 20,
                                              (const char *)guest_ptr(c->x[1]), &a);
""",
    'vsnprintf': """
    GuestArgs a;
    guest_args_va(&a, c, c->x[3]);
    c->x[0] = (uint64_t)(int64_t)guest_format((char *)guest_ptr(c->x[0]),
                                              (size_t)c->x[1],
                                              (const char *)guest_ptr(c->x[2]), &a);
""",
    'vsprintf': """
    GuestArgs a;
    guest_args_va(&a, c, c->x[2]);
    c->x[0] = (uint64_t)(int64_t)guest_format((char *)guest_ptr(c->x[0]),
                                              1u << 20,
                                              (const char *)guest_ptr(c->x[1]), &a);
""",
    'sscanf': """
    GuestArgs a;
    guest_args_direct(&a, c, 2);
    c->x[0] = (uint64_t)(int64_t)guest_scan((const char *)guest_ptr(c->x[0]),
                                            (const char *)guest_ptr(c->x[1]), &a);
""",
    'getenv': """
    const char *value = getenv((const char *)guest_ptr(c->x[0]));
    c->x[0] = value ? guest_copy_string(value) : 0;
""",
    'strerror': """
    c->x[0] = guest_copy_string(strerror((int)c->x[0]));
""",
    'strdup': """
    const char *text = (const char *)guest_ptr(c->x[0]);
    c->x[0] = text ? guest_copy_string(text) : 0;
""",
    'gmtime': """
    struct tm *value = gmtime((const time_t *)guest_ptr(c->x[0]));
    c->x[0] = value ? guest_copy(value, sizeof *value) : 0;
""",
    'strtok_r': """
    char *save = c->x[2] ? *(char **)guest_ptr(c->x[2]) : NULL;
    char *result = strtok_r((char *)guest_ptr(c->x[0]),
                            c->x[1] ? (const char *)guest_ptr(c->x[1]) : NULL,
                            &save);
    if (c->x[2])
        *(uint64_t *)guest_ptr(c->x[2]) = save ? guest_addr(save) : 0;
    c->x[0] = guest_addr(result);
""",
    # the guest's address 0 is the module's first segment, so a null pointer is not
    # guest_ptr(0): strtok(NULL, ...) continues the last string
    'strtok': """
    char *result = strtok(c->x[0] ? (char *)guest_ptr(c->x[0]) : NULL,
                          c->x[1] ? (const char *)guest_ptr(c->x[1]) : NULL);
    c->x[0] = guest_addr(result);
""",
    'strtol': """
    char *end = NULL;
    long value = strtol((const char *)guest_ptr(c->x[0]), &end, (int)c->x[2]);
    if (c->x[1])
        *(uint64_t *)guest_ptr(c->x[1]) = guest_addr(end);
    c->x[0] = (uint64_t)(int64_t)value;
""",
    'strtoul': """
    char *end = NULL;
    unsigned long value = strtoul((const char *)guest_ptr(c->x[0]), &end,
                                  (int)c->x[2]);
    if (c->x[1])
        *(uint64_t *)guest_ptr(c->x[1]) = guest_addr(end);
    c->x[0] = (uint64_t)value;
""",
    'strtoull': """
    char *end = NULL;
    unsigned long long value = strtoull((const char *)guest_ptr(c->x[0]), &end,
                                        (int)c->x[2]);
    if (c->x[1])
        *(uint64_t *)guest_ptr(c->x[1]) = guest_addr(end);
    c->x[0] = (uint64_t)value;
""",
    'strtod': """
    char *end = NULL;
    double value = strtod((const char *)guest_ptr(c->x[0]), &end);
    if (c->x[1])
        *(uint64_t *)guest_ptr(c->x[1]) = guest_addr(end);
    c->v[0] = fp_to_d(value);
    c->vh[0] = 0;
""",
    'strtof': """
    char *end = NULL;
    float value = strtof((const char *)guest_ptr(c->x[0]), &end);
    if (c->x[1])
        *(uint64_t *)guest_ptr(c->x[1]) = guest_addr(end);
    c->v[0] = fp_to_s(value);
    c->vh[0] = 0;
""",
    'frexp': """
    int exponent = 0;
    double value = frexp(fp_d(c->v[0]), &exponent);
    if (c->x[0])
        *(int32_t *)guest_ptr(c->x[0]) = exponent;
    c->v[0] = fp_to_d(value);
    c->vh[0] = 0;
""",
    'modf': """
    double integral = 0;
    double value = modf(fp_d(c->v[0]), &integral);
    if (c->x[0])
        *(double *)guest_ptr(c->x[0]) = integral;
    c->v[0] = fp_to_d(value);
    c->vh[0] = 0;
""",
    'modff': """
    float integral = 0;
    float value = modff(fp_s(c->v[0]), &integral);
    if (c->x[0])
        *(float *)guest_ptr(c->x[0]) = integral;
    c->v[0] = fp_to_s(value);
    c->vh[0] = 0;
""",
    'at_quick_exit': """
    /* the guest's function cannot be registered with the host: its address is not
       a host function. Nothing needs to run at exit here. */
    (void)c;
    c->x[0] = 0;
""",
}

# qsort needs state of its own: the comparator is a guest function, and the host's
# qsort calls it with host pointers.
QSORT_BRIDGE = """
static Ctx *g_sort_ctx;
static uint64_t g_sort_compare;

static int sort_thunk(const void *a, const void *b)
{
    Ctx *c = g_sort_ctx;
    c->x[0] = guest_addr((void *)a);
    c->x[1] = guest_addr((void *)b);
    call_at(c, g_sort_compare);
    return (int)(int64_t)c->x[0];
}

static void imp_%d(Ctx *c)
{
    Ctx *saved_ctx = g_sort_ctx;
    uint64_t saved_compare = g_sort_compare;
    g_sort_ctx = c;
    g_sort_compare = c->x[3];
    qsort(guest_ptr(c->x[0]), (size_t)c->x[1], (size_t)c->x[2], sort_thunk);
    g_sort_ctx = saved_ctx;
    g_sort_compare = saved_compare;
}
"""

# The fallback for a name the table does not know: the arguments go through as
# they are. This is only right for a function that takes numbers and gives back a
# number, so it is a last resort rather than the rule.
GENERIC_CALL = ('((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, '
                'uint64_t, uint64_t, uint64_t))&%s)(c->x[0], c->x[1], c->x[2], '
                'c->x[3], c->x[4], c->x[5], c->x[6], c->x[7])')

# the headers the probe compiles against, and that imports.c then includes
LIBC_HEADERS = ['stdint.h', 'stddef.h', 'string.h', 'stdlib.h', 'stdio.h',
                'math.h', 'ctype.h', 'time.h', 'wchar.h', 'errno.h']


def probe_libc(names):
    """Which of these symbols the host's headers declare, so they can be called.

    A symbol that is declared is referenced by name, so the linker finds the C
    library's own function; a symbol that is not declared cannot be named in C
    without declaring it again, which clashes with the header that has it.
    """
    if not names:
        return set()
    names = sorted(names)
    tmp = Path(tempfile.mkdtemp(prefix='probe_libc_'))
    try:
        probe = tmp / 'probe.c'
        lines = ['#include <%s>' % h for h in LIBC_HEADERS]
        lines.append('void *probe[] = {')
        lines += ['    (void *)&%s,' % n for n in names]
        lines.append('};')
        probe.write_text('\n'.join(lines), encoding='utf-8')
        exe = tmp / 'probe.exe'
        for _ in range(10):
            p = subprocess.run([CLANG, '-std=c11', '-w', '-ferror-limit=0', '-c',
                                str(probe), '-o', str(exe)],
                               capture_output=True, text=True)
            if p.returncode == 0:
                break
            gone = set(re.findall(r"use of undeclared identifier '([^']+)'", p.stderr))
            if not gone:
                break
            names = [n for n in names if n not in gone]
            lines = ['#include <%s>' % h for h in LIBC_HEADERS]
            lines.append('void *probe[] = {')
            lines += ['    (void *)&%s,' % n for n in names]
            lines.append('};')
            probe.write_text('\n'.join(lines), encoding='utf-8')
        else:
            names = []
        return set(names)
    finally:
        import shutil
        shutil.rmtree(tmp, ignore_errors=True)


def _libc_bridge(index, name):
    """The bridge for one host C library function, or None when it is not known.

    A guest pointer is translated to a host pointer, a float is read from the vector
    register the guest put it in, and a pointer result is translated back.
    """
    if name == 'qsort':
        return QSORT_BRIDGE % index
    if name in LIBC_SPECIALS:
        body = LIBC_SPECIALS[name].strip('\n')
        return 'static void imp_%d(Ctx *c)\n{\n%s\n}' % (index, body)
    spec = LIBC_SPECS.get(name)
    if spec is None:
        return None
    args, ret = spec
    gp = fp = 0
    cargs = []
    for kind in args:
        if kind == 'i':
            cargs.append('(uint64_t)c->x[%d]' % gp)
            gp += 1
        elif kind == 'p':
            cargs.append('(void *)guest_ptr(c->x[%d])' % gp)
            gp += 1
        elif kind == 'f':
            cargs.append('fp_s(c->v[%d])' % fp)
            fp += 1
        elif kind == 'd':
            cargs.append('fp_d(c->v[%d])' % fp)
            fp += 1
        else:
            raise ValueError('the argument kind %r' % kind)
    call = '%s(%s)' % (name, ', '.join(cargs))
    if ret == 'v':
        body = '    %s;' % call
    elif ret == 'p':
        body = '    c->x[0] = guest_addr((void *)%s);' % call
    elif ret == 'i':
        body = '    c->x[0] = (uint64_t)(int64_t)%s;' % call
    elif ret == 'd':
        body = '    c->v[0] = fp_to_d(%s);\n    c->vh[0] = 0;' % call
    elif ret == 'f':
        body = '    c->v[0] = fp_to_s(%s);\n    c->vh[0] = 0;' % call
    else:
        raise ValueError('the return kind %r' % ret)
    return 'static void imp_%d(Ctx *c)\n{\n%s\n}' % (index, body)


def _bridge(index, name, signature, libc, exporter=None):
    """The C that calls one imported function with the guest's registers."""
    if signature is None and name in libc:
        bridge = _libc_bridge(index, name)
        if bridge is not None:
            return bridge
        # a name the table does not know: the numbers go through as they are
        return ('static void imp_%d(Ctx *c)\n{\n    c->x[0] = %s;\n}'
                % (index, GENERIC_CALL % name))
    if signature is None and exporter is not None:
        # the function is in another module: its code was lifted at that module's
        # base, so the call is to that address, and the callee returns to us
        if name.startswith('_ZN2nn4diag6detail9AbortImpl'):
            return ('static void imp_%d(Ctx *c)\n{\n'
                    '    printf("  [AbortImpl] expr=%%s func=%%s file=%%s line=%%llu res=%%#x\\n",\n'
                    '           c->x[0] && c->x[0] < 0x20000000ULL ? (const char *)guest_ptr(c->x[0]) : "",\n'
                    '           c->x[1] && c->x[1] < 0x20000000ULL ? (const char *)guest_ptr(c->x[1]) : "",\n'
                    '           c->x[2] && c->x[2] < 0x20000000ULL ? (const char *)guest_ptr(c->x[2]) : "",\n'
                    '           (unsigned long long)c->x[3],\n'
                    '           c->x[4] && c->x[4] < 0x20000000ULL ? *(const uint32_t *)guest_ptr(c->x[4]) : 0u);\n'
                    '    printf("  [AbortImpl regs] x4=%%#llx x5=%%#llx x19=%%#llx x20=%%#llx x21=%%#llx x22=%%#llx\\n",\n'
                    '           (unsigned long long)c->x[4], (unsigned long long)c->x[5],\n'
                    '           (unsigned long long)c->x[19], (unsigned long long)c->x[20],\n'
                    '           (unsigned long long)c->x[21], (unsigned long long)c->x[22]);\n'
                    '    if (c->x[19] >= 0x10000000ULL && c->x[19] < 0x1f000000ULL) {\n'
                    '        uint64_t ltop = *(const uint64_t *)guest_ptr(c->x[19] + 0x10);\n'
                    '        if (ltop >= 0x10000040ULL && ltop < 0x1f000000ULL) {\n'
                    '            printf("  [Lua?] L->top=%%#llx\\n", (unsigned long long)ltop);\n'
                    '            for (int _k = 1; _k <= 4; _k++) {\n'
                    '                uint64_t tv = ltop - (uint64_t)_k * 16;\n'
                    '                uint64_t val = *(const uint64_t *)guest_ptr(tv);\n'
                    '                uint32_t tt = *(const uint32_t *)guest_ptr(tv + 8);\n'
                    '                printf("    top[-%%d]: val=%%#llx tt=%%#x", _k, (unsigned long long)val, tt);\n'
                    '                if ((tt & 0xf) == 4 && val >= 0x10000000ULL && val < 0x1f000000ULL) {\n'
                    '                    printf(" str=\\"%%.200s\\"", (const char *)guest_ptr(val + 0x18));\n'
                    '                }\n'
                    '                printf("\\n");\n'
                    '            }\n'
                    '        }\n'
                    '    }\n'
                    '    fflush(stdout);\n'
                    '    { extern void report_caller(const Ctx *c); report_caller(c); }\n'
                    '    { uint64_t fp = c->x[29]; printf("  [AbortImpl stack]");\n'
                    '      for (int _i = 0; _i < 12 && fp >= 0x1f000000ULL && fp < 0x1ff00000ULL; _i++) {\n'
                    '          uint64_t lr = *(const uint64_t *)guest_ptr(fp + 8);\n'
                    '          printf(" -> %%#llx", (unsigned long long)lr);\n'
                    '          fp = *(const uint64_t *)guest_ptr(fp);\n'
                    '      } printf("\\n"); fflush(stdout); }\n'
                    '    call_at(c, %#x);\n}' % (index, exporter))
        return ('static void imp_%d(Ctx *c)\n{\n    call_at(c, %#x);\n}'
                % (index, exporter))
    if signature is None:
        return ('static void imp_%d(Ctx *c)\n{\n    (void)c;\n'
                '    guest_missing_import("%s");\n}' % (index, name))
    ret, types = signature
    floats = 0
    integers = 0
    args = []
    for t in types:
        if t == 'float':
            args.append('fp_s(c->v[%d])' % floats)
            floats += 1
        elif t == 'double':
            args.append('fp_d(c->v[%d])' % floats)
            floats += 1
        else:
            # AAPCS64 counts the integer arguments on their own, so a float before
            # this one does not use up an integer register
            args.append('(%s)c->x[%d]' % (t, integers))
            integers += 1
    call = '%s(%s)' % (name, ', '.join(args))
    if ret == 'void':
        body = '    %s;\n    c->x[0] = 0;' % call
    elif ret == 'float':
        body = '    c->v[0] = fp_to_s(%s);\n    c->vh[0] = 0;' % call
    elif ret == 'double':
        body = '    c->v[0] = fp_to_d(%s);\n    c->vh[0] = 0;' % call
    else:
        body = '    c->x[0] = (uint64_t)%s;' % call
    return ('extern %s %s(%s);\n'
            'static void imp_%d(Ctx *c)\n{\n%s\n}'
            % (ret, name, ', '.join('%s a%d' % (t, i) for i, t in enumerate(types)),
               index, body))


def imports_source(imports, signatures, plt0_slot, exporters=None):
    """The C that answers the module's import table with the runtime's functions."""
    slots = [slot for slot, _ in imports]
    exporters = exporters or {}
    libc = probe_libc({n for _, n in imports if n not in signatures and n not in exporters})
    bodies = []
    for i, (_, name) in enumerate(imports):
        bodies.append(_bridge(i, name, signatures.get(name), libc, exporters.get(name)))
    lines = ['#include "runtime.h"', '#include "nn_stub.h"'] + \
            ['#include <%s>' % h for h in LIBC_HEADERS] + [
             '',
             'void guest_missing_import(const char *name);', '',
             '\n\n'.join(bodies), '',
             'static const uint64_t g_slots[%d] = {' % len(slots),
             '    ' + ', '.join('%#x' % s for s in slots),
             '};', '',
             'static const GuestFn g_imports[%d] = {' % len(imports),
             '    ' + ', '.join('imp_%d' % i for i in range(len(imports))),
             '};', '',
             '/* The resolver thunk: the caller leaves the address of the slot it wants '
             'in x16, and that slot names the function to call. */',
             'static void import_resolver(Ctx *c)',
             '{',
             '    uint64_t slot = c->x[16];',
             '    for (size_t i = 0; i < %d; i++)' % len(imports),
             '        if (g_slots[i] == slot) {',
             '            g_imports[i](c);',
             '            return;',
             '        }',
             '    guest_missing_import("the import resolver was asked for a slot that is '
             'not an import");',
             '}', '',
             'void register_imports(void)',
             '{',
             '    for (size_t i = 0; i < %d; i++) {' % len(imports),
             '        dispatch_register(%#xULL + i, g_imports[i]);' % IMPORT_BASE,
             '        *(uint64_t *)guest_ptr(g_slots[i]) = %#xULL + i;' % IMPORT_BASE,
             '    }',
             ('    *(uint64_t *)guest_ptr(%#xULL) = %#xULL + %d;\n'
              '    dispatch_register(%#xULL + %d, import_resolver);'
              % (plt0_slot, IMPORT_BASE, len(imports), IMPORT_BASE, len(imports)))
             if plt0_slot else '    (void)import_resolver;',
             '}', '']
    return '\n'.join(lines)


def modules_source(extras, main_ranges=None, missing_map=None, main_exports=None):
    """The C that puts the images of the other modules where their code expects them.

    extras is a list of (module name, base, image blob segments, lifted bodies). The
    segments say where each module's bytes go: the code at its own addresses plus the
    base, and the data where its `adrp` instructions look for it.
    """
    if not extras:
        lines = ['#include "runtime.h"', '']
        for low, high in main_ranges or ():
            lines.append('void f_%x(Ctx *c);' % low)
            lines.append('void f_%x_at(Ctx *c, uint64_t at);' % low)
        lines += ['', 'int load_extras(const char *main_image)',
                  '{ (void)main_image; return 1; }', '', 'void register_extras(void)', '{']
        for low, high in main_ranges or ():
            lines.append('    dispatch_register(%#x, f_%x);' % (low, low))
            lines.append('    dispatch_register_entry(%#x, %#x, f_%x_at);' % (low, high, low))
        lines += ['}', '']
        return '\n'.join(lines)
    lines = ['#include "runtime.h"', '#include <stdio.h>', '#include <string.h>', '']
    for low, high in main_ranges or ():
        # the bodies of the main module live in the lifted C, which this file only
        # registers: it needs their declarations
        lines.append('void f_%x(Ctx *c);' % low)
        lines.append('void f_%x_at(Ctx *c, uint64_t at);' % low)
    lines.append('')
    for name, base, _, bodies in extras:
        lines.append('/* %s */' % name)
        for at in sorted(bodies):
            lines.append('void f_%x(Ctx *c);' % (base + at))
        called = set()
        for body in bodies.values():
            called |= set(re.findall(r'\b(f_[0-9a-f]+)\(c\)', body))
        for decl in sorted(called - {'f_%x' % (base + at) for at in bodies}):
            lines.append('void %s(Ctx *c);' % decl)
        lines.append('')
        lines.append('\n\n'.join(bodies[at] for at in sorted(bodies)))
        lines.append('')
    if missing_map:
        # an import of another module that nothing answers: the slot gets a stub that
        # stops the program with the name, instead of pointing nowhere
        lines += ['', '/* the imports of the other modules that nothing provides */',
                  'void guest_missing_import(const char *name);', '']
        for k, name in enumerate(sorted(missing_map)):
            lines.append('static void missing_%d(Ctx *c)' % k)
            if name == 'nnosGetDefaultUserExceptionStackForApplication':
                lines.append('{ if (c->x[0]) *(uint64_t *)guest_ptr(c->x[0]) = 0; c->x[0] = 0; }')
            elif name == 'glslc_GetAllocator':
                lines.append('{ c->x[0] = 0x1f802000ULL; }')
            elif name == 'multimedia_GetAllocator':
                lines.append('{ c->x[0] = 0x1f803000ULL; }')
            elif name in ('glslc_Alloc', 'multimedia_Alloc') and main_exports and 'malloc' in main_exports:
                lines.append('{ call_at(c, %#x); }' % main_exports['malloc'])
            elif name == 'multimedia_AllocAlign' and main_exports and 'malloc' in main_exports:
                lines.append('{ call_at(c, %#x); }' % main_exports['malloc'])
            elif name in ('glslc_Free', 'multimedia_Free') and main_exports and 'free' in main_exports:
                lines.append('{ call_at(c, %#x); }' % main_exports['free'])
            elif name in ('glslc_Realloc', 'multimedia_Realloc') and main_exports and 'realloc' in main_exports:
                lines.append('{ call_at(c, %#x); }' % main_exports['realloc'])
            elif main_exports and name in main_exports:
                lines.append('{ call_at(c, %#x); }' % main_exports[name])
            else:
                lines.append('{ (void)c; guest_missing_import("%s"); }' % name)
        lines.append('')
    files = []
    segments = []
    for name, base, segs, _ in extras:
        files.append('image_%s.bin' % name)
        for at, offset, size in segs:
            segments.append('    { %d, %#x, %#x, %#x },   /* %s */'
                            % (len(files) - 1, base + at, offset, size, name))
    lines += ['static const char *g_files[] = {%s};'
              % ', '.join('"%s"' % f for f in files), '',
              'static const struct { int file; uint64_t at, offset, size; } g_segments[] = {',
              '\n'.join(segments), '};', '',
              '/* the directory of the main image, with a file name added to it */',
              'static void beside(const char *main_image, const char *name, char *out, size_t n)',
              '{',
              '    const char *slash = strrchr(main_image, \'/\');',
              '    const char *other = strrchr(main_image, \'\\\\\');',
              '    if (!slash || (other && other > slash))',
              '        slash = other;',
              '    size_t dir = slash ? (size_t)(slash - main_image) + 1 : 0;',
              '    snprintf(out, n, "%.*s%s", (int)dir, main_image, name);',
              '}', '',
              'int load_extras(const char *main_image)',
              '{',
              '    static unsigned char buf[1 << 16];',
              '    char path[1024];',
              '    for (size_t i = 0; i < sizeof g_segments / sizeof g_segments[0]; i++) {',
              '        beside(main_image, g_files[g_segments[i].file], path, sizeof path);',
              '        FILE *f = fopen(path, "rb");',
              '        if (!f) {',
              '            printf("the image %s does not open\\n", path);',
              '            return 0;',
              '        }',
              '        if (fseek(f, (long)g_segments[i].offset, SEEK_SET) != 0) {',
              '            fclose(f);', '            return 0;', '        }',
              '        uint64_t left = g_segments[i].size, at = g_segments[i].at;',
              '        while (left > 0) {',
              '            size_t want = left < sizeof buf ? (size_t)left : sizeof buf;',
              '            if (fread(buf, 1, want, f) != want) {',
              '                fclose(f);',
              '                return 0;',
              '            }',
              '            memcpy(guest_ptr(at), buf, want);',
              '            at += want;',
              '            left -= want;',
              '        }',
              '        fclose(f);',
              '    }',
              '    return 1;',
              '}', '',
              'void register_extras(void)',
              '{']
    if main_ranges:
        # every body of the main module, including the ones lifted on their own: a call
        # can arrive at any address inside one of them, so each registers its range
        lines.append('    /* the bodies of the main module, by the range they cover */')
        for low, high in main_ranges:
            lines.append('    dispatch_register(%#x, f_%x);' % (low, low))
            lines.append('    dispatch_register_entry(%#x, %#x, f_%x_at);'
                         % (low, high, low))
    for name, base, _, bodies in extras:
        lines.append('    /* %s */' % name)
        for at in sorted(bodies):
            lines.append('    dispatch_register(%#x, f_%x);' % (base + at, base + at))
    for k, name in enumerate(sorted(missing_map or {})):
        lines.append('    dispatch_register(%#x, missing_%d);'
                     % (missing_map[name], k))
    lines += ['}', '']
    return '\n'.join(lines)


def function_ranges(c_text, elf_path):
    """The address and the end of every function body in the lifted text.

    A function .eh_frame describes has the size it states there, which runs past the
    first `ret` when the compiler put a shared block after it. A body lifted on its own
    has no such record, so its end is the instruction it leaves on.
    """
    d = Path(elf_path).read_bytes()
    text_off, text_end = _text_section(d)
    known = {start: len(words) * 4 for start, words in module_functions(elf_path)[0]}
    ranges = []
    for name in _defined(c_text):
        at = int(name[2:], 16)
        if at in known:
            ranges.append((at, at + known[at]))
            continue
        i = at
        while i < text_end and i - at < 4096 * 4:
            w = struct.unpack_from('<I', d, text_off + i)[0]
            i += 4
            if w == 0xd65f03c0 or (w & 0xfffffc1f) in (0xd61f0000, 0xd63f0000):
                break
        ranges.append((at, i))
    return sorted(ranges)


def _lift_body(d, text_off, text_end, at, lifter):
    """The C for the body that starts at an address, up to the instruction it leaves on."""
    words = []
    i = at
    while i < text_end and len(words) < 4096:
        w = struct.unpack_from('<I', d, text_off + i)[0]
        words.append(w)
        i += 4
        # a body ends at `ret`, and at a jump through a register: an import thunk is
        # five instructions (`ldr` then `br`) and the code after it is the next thunk
        if w == 0xd65f03c0 or (w & 0xfffffc1f) in (0xd61f0000, 0xd63f0000):
            break
    if not words:
        return None
    return lifter.render(lifter.lift_function(at, words))


def fill_code_gaps(c_text, elf_path):
    """Lift the code that sits between the functions .eh_frame lists.

    .eh_frame does not describe every function: a callback handed to another module,
    or a small helper the compiler placed after the last described function, has no
    entry and no direct call, so nothing lifts it and a call to its address stops the
    run. Those bodies sit in the gaps between described functions, so each gap is
    scanned: a word that lifts, followed by code that ends in `ret` before the gap
    does, is taken as a function and lifted from its start.
    """
    d = Path(elf_path).read_bytes()
    text_off, text_end = _text_section(d)
    starts = sorted(set(_function_starts(str(elf_path), d, text_off)))
    if not starts:
        return c_text, 0

    def word(at):
        return struct.unpack_from('<I', d, text_off + at)[0]

    # where the described functions end: at their `ret`, or at the next start
    covered = []
    for n, start in enumerate(starts):
        limit = starts[n + 1] if n + 1 < len(starts) else text_end
        i = start
        while i < limit:
            i += 4
            if word(i - 4) == 0xd65f03c0:
                break
        covered.append((start, i))
    gaps = []
    prev = 0x1000
    for start, end in covered:
        if start > prev:
            gaps.append((prev, start))
        prev = max(prev, end)
    if prev < text_end:
        gaps.append((prev, text_end))

    have = {int(name[2:], 16) for name in _defined(c_text)}
    lifter = Lifter()
    bodies = []
    for low, high in gaps:
        if high - low < 8:
            continue
        i = low
        while i + 4 <= high:
            if word(i) == 0:
                i += 4
                continue
            if not lifter.lift_function(i, [word(i)]).ok:
                i += 4
                continue
            j = i
            while j + 4 <= high and j - i < 4096 and word(j) != 0xd65f03c0:
                j += 4
            if j + 4 > high or word(j) != 0xd65f03c0:
                i += 4
                continue
            if i not in have:
                body = _lift_body(d, text_off, text_end, i, lifter)
                if body:
                    bodies.append(body)
                    have.add(i)
            i = j + 4
    if not bodies:
        return c_text, 0
    return c_text + '\n\n' + '\n\n'.join(bodies), len(bodies)


def fill_data_pointers(c_text, elf_path, image, segments, cap=6000):
    """Lift the code a pointer in the module's own data names.

    A vtable or a table of callbacks names a function by address, and not every such
    function has an entry in .eh_frame or a direct call of its own, so nothing has
    lifted it yet. The pointers are read from the image after relocation, which is
    where a module's own addresses appear as their real values.
    """
    d = Path(elf_path).read_bytes()
    text_off, text_end = _text_section(d)
    have = {int(name[2:], 16) for name in _defined(c_text)}
    found = set()
    for _, offset, size in segments:
        stop = offset + (size & ~7)
        for k, (value,) in enumerate(struct.iter_unpack('<Q', image[offset:stop])):
            if value % 4 == 0 and 0x1000 <= value < text_end and value not in have:
                found.add(value)
    lifter = Lifter()
    bodies = []
    for at in sorted(found)[:cap]:
        body = _lift_body(d, text_off, text_end, at, lifter)
        if body:
            bodies.append(body)
    if len(found) > cap:
        print('  %d code pointers, lifting the first %d' % (len(found), cap))
    if not bodies:
        return c_text, 0
    return c_text + '\n\n' + '\n\n'.join(bodies), len(bodies)


def fill_missing_calls(c_text, elf_path, rounds=12):
    """Lift the functions a direct call names but the function list did not have.

    The module's function list comes from .eh_frame, which does not name every entry:
    a block a jump table or a tail call reaches can sit inside another function's
    range. A direct call to one of those has no body, so it is lifted here, and the
    bodies it names are lifted in turn, until nothing is missing.
    """
    d = Path(elf_path).read_bytes()
    text_off, text_size = _text_section(d)
    lifter = Lifter()
    cur = c_text
    added = 0
    for _ in range(rounds):
        used = set(re.findall(r'\bf_[0-9a-f]+\b', cur))
        missing = sorted(used - _defined(cur))
        if not missing:
            break
        bodies = []
        for name in missing:
            at = int(name[2:], 16)
            if at >= text_size:
                continue
            body = _lift_body(d, text_off, text_size, at, lifter)
            if not body:
                continue
            bodies.append(body)
            added += 1
        if not bodies:
            break
        cur += '\n\n' + '\n\n'.join(bodies)
    return cur, added


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('elf')
    ap.add_argument('--limit', type=int, default=0)
    ap.add_argument('--keep', help='write the files here instead of a temporary directory')
    ap.add_argument('--timeout', type=int, default=30)
    ap.add_argument('--runtime', action='store_true',
                    help='link the runtime of the SDK, so its imports are answered')
    ap.add_argument('--no-imports', action='store_true',
                    help='leave the import table alone, to see where a call stops')
    ap.add_argument('--show-missing', action='store_true',
                    help='list the imports nothing provides')
    ap.add_argument('--reuse', help='use the lifted C in this directory instead of '
                    'lifting the module again')
    ap.add_argument('--lift-only', action='store_true',
                    help='write the lifted C and stop, before compiling it')
    ap.add_argument('--entries', help='JSON of the extra addresses to lift, by module')
    ap.add_argument('--reuse-images', action='store_true',
                    help='keep the images in --keep instead of writing them again')
    args = ap.parse_args()
    extra_entries, entry_count = read_entries(args.entries, Path(args.elf))
    if entry_count:
        print('%d extra addresses to lift, from %s' % (entry_count, args.entries))

    elf = Path(args.elf)
    entry = entry_point(str(elf), args.limit)
    if args.reuse:
        c_text = Path(args.reuse, 'lifted.c').read_text(encoding='utf-8')
        if c_text.startswith('#include "runtime.h"'):
            c_text = c_text[len('#include "runtime.h"'):]
        unsupported, tables, added = [], [], 0
    else:
        text_off, text_size = _text_section(Path(elf).read_bytes())
        entries = entry_addresses(elf.parent, 0, text_size)
        print('%d addresses in the code are named by a relocation' % len(entries))
        c_text, unsupported, tables = lift_module(str(elf), args.limit, entries)
        c_text, added = fill_missing_calls(c_text, str(elf))
    imports = [] if args.no_imports else read_imports(str(elf))
    index = module_symbols(elf.parent) if imports else {}
    signatures = read_stub_signatures(index) if imports else {}
    have = sum(1 for _, n in imports if n in signatures)
    libc = probe_libc({n for _, n in imports if n not in signatures}) \
        if imports else set()
    host = sum(1 for _, n in imports if n not in signatures and n in libc)

    # the imports that are functions of the other modules: they are lifted at the base
    # their module gets, and the image of that module is put there as well
    exporters = {}
    extras = []
    if imports:
        wanted = {}
        for _, name in imports:
            if name in signatures or name in libc:
                continue
            if name in index and index[name][0] != elf.stem:
                if index[name][2] == 2:  # only lift functions
                    wanted.setdefault(index[name][0], set()).add(index[name][1])
        # a module can import its own export (a thunk of its own): that function is in
        # the module itself, at its own address
        defined = _defined(c_text)
        for _, name in imports:
            if name in signatures or name in libc or name in exporters:
                continue
            if name in index and index[name][0] == elf.stem:
                if 'f_%x' % index[name][1] in defined:
                    exporters[name] = index[name][1]
        module_bases = {}
        for k, module in enumerate(sorted(wanted)):
            path = elf.parent / (module + '.elf')
            base = 0x04000000 + 0x04000000 * k
            module_bases[module] = base
            blob, segs = load_segments(str(path))
            bodies = lift_from_module(str(path), base, sorted(wanted[module]))
            extras.append((module, base, segs, bodies))
            for _, name in imports:
                if (name in signatures or name in libc) and (name not in index or index[name][2] != 1):
                    continue
                if name in index and index[name][0] == module:
                    exporters[name] = base + index[name][1]
    print('%s: entry %#x, %d jump tables, %d instructions not lifted, %d extra '
          'functions lifted' % (elf.stem, entry, len(tables), len(unsupported), added))
    if extras:
        print('%d imports from other modules: %s'
              % (len(exporters), ', '.join('%s %d functions at %#x'
                                           % (m, len(b), base)
                                           for m, base, _, b in extras)))
    if imports:
        print('%d imports: %d from the SDK stub, %d from the host C library, %d from '
              'other modules, %d that nothing provides'
              % (len(imports), have, host, len(exporters),
                 len(imports) - have - host - len(exporters)))
        missing = [n for _, n in imports
                   if n not in signatures and n not in libc and n not in exporters]
        if missing and args.show_missing:
            print('  not provided:')
            for name in missing[:40]:
                print('   %s' % name)
            if len(missing) > 40:
                print('   ... and %d more' % (len(missing) - 40))

    image, segments = load_segments(str(elf))
    # every imported name, as the address the dispatch table knows: the runtime's
    # bridge for this module's slot, or the lifted function of the module that owns it
    import_map = {name: IMPORT_BASE + i for i, (_, name) in enumerate(imports)}
    import_map.update(exporters)

    # Symbols named by relocations or imports defined in other modules (like math constants,
    # vtables, typeinfo, float constants) point directly into that module's loaded data.
    if imports:
        for name in _relocation_names(str(elf), segments):
            if name in index:
                mod, val, st_type = index[name]
                if mod in module_bases:
                    if st_type == 1 or name not in import_map:
                        import_map[name] = module_bases[mod] + val

    # A symbol can be named by a relocation without being in the table of imports:
    # the C library's own functions (the personality routine of the C++ exceptions,
    # for one) are named that way, because the linker put their address in the
    # data. The runtime has a stub for them, so they get an address of their own,
    # past the slots of the imports.
    extra_names = []
    for name in sorted(_relocation_names(str(elf), segments)):
        if name in import_map:
            continue
        if name not in signatures and name not in libc:
            continue
        extra_names.append(name)
    if extra_names:
        print('%d symbols named by a relocation are not in the import table' %
              len(extra_names))
        for k, name in enumerate(extra_names):
            import_map[name] = EXTRA_BASE + k
    relocation_missing = set()
    image, applied = apply_relocations(str(elf), 0, image, segments, imports,
                                       relocation_missing, import_map)
    if applied:
        print('%d relocations applied%s'
              % (applied, (', %d imported symbols stay unresolved'
                           % len(relocation_missing)) if relocation_missing else ''))

    # The imports of the other modules that neither their own image nor the import
    # table of the program can answer. Each gets an address whose stub reports the
    # name, so the call stops there by name rather than jumping nowhere.
    missing_names = set()
    for module, base, _, _ in extras:
        missing_names |= imported_names(str(elf.parent / (module + '.elf')))
    missing_names -= set(import_map)
    missing_map = {name: MISSING_BASE + k
                   for k, name in enumerate(sorted(missing_names))}
    if missing_map:
        print('%d imports of the other modules nothing provides: %s%s'
              % (len(missing_map), ', '.join(sorted(missing_map)[:5]),
                 ' ...' if len(missing_map) > 5 else ''))

    tmp_ctx = None
    if args.keep:
        tmp = Path(args.keep)
        tmp.mkdir(parents=True, exist_ok=True)
    else:
        tmp_ctx = tempfile.TemporaryDirectory()
        tmp = Path(tmp_ctx.name)

    c_text, pointed = fill_data_pointers(c_text, str(elf), image, segments)
    c_text, gapped = fill_code_gaps(c_text, str(elf))
    if pointed or gapped:
        # those bodies call functions of their own, which may have no body yet
        c_text, more = fill_missing_calls(c_text, str(elf))
        print('%d functions lifted from code pointers in the data, %d from the gaps '
              'between the described functions, %d more from their calls'
              % (pointed, gapped, more))
    asked = [at for at in extra_entries.get(elf.stem, ())
             if 'f_%x' % at not in _defined(c_text)]
    if asked:
        d = Path(elf).read_bytes()
        text_off, text_size = _text_section(d)
        lifter = Lifter()
        bodies = [body for body in (_lift_body(d, text_off, text_size, at, lifter)
                                    for at in asked) if body]
        if bodies:
            c_text += '\n\n' + '\n\n'.join(bodies)
            c_text, more = fill_missing_calls(c_text, str(elf))
            print('%d functions of %s lifted from the addresses the run stopped at'
                  % (len(bodies), elf.stem))
    (tmp / 'runtime.h').write_text((HERE / 'runtime.h').read_text(encoding='utf-8'),
                                   encoding='utf-8')
    lifted_out = tmp / 'lifted.c'
    if not (args.reuse and lifted_out.exists() and not pointed and not gapped and not asked):
        lifted_out.write_text('#include "runtime.h"\n' + c_text.strip('\n') + '\n',
                              encoding='utf-8')
    (tmp / 'image.bin').write_bytes(image)
    plt0_slot = min(s for s, _ in imports) - 8 if imports and min(s for s, _ in imports) >= 8 else 0
    (tmp / 'imports.c').write_text(
        imports_source(imports, signatures, plt0_slot, exporters) if imports else
        '#include "runtime.h"\nvoid register_imports(void) {}\n',
        encoding='utf-8')
    unresolved = set()
    for module, base, segs, _ in extras:
        image_path = tmp / ('image_%s.bin' % module)
        if args.reuse_images and image_path.exists():
            continue
        path = str(elf.parent / (module + '.elf'))
        blob, _ = load_segments(path)
        blob, _ = apply_relocations(path, base, blob, segs, read_imports(path),
                                    unresolved, import_map, missing_map)
        image_path.write_bytes(blob)
    if unresolved:
        print('the other modules import %d functions that main does not: %s'
              % (len(unresolved), ', '.join(sorted(unresolved)[:5])))

    # an address a table in the module's data names has no export and no call, so the
    # lift of its exports never reached it: it is lifted here, at its module's base
    grown = []
    for module, base, segs, bodies in extras:
        path = str(elf.parent / (module + '.elf'))
        asked = [at for at in extra_entries.get(module, ()) if at not in bodies]
        added = 0
        if asked:
            for at, text in lift_from_module(path, base, asked,
                                             cap=len(asked) + len(bodies) + 1000).items():
                if at not in bodies:
                    bodies[at] = text
                    added += 1
        if added:
            print('%s: %d functions lifted from the addresses the run stopped at'
                  % (module, added))
        grown.append((module, base, segs, bodies))
    extras = grown

    main_exports = {name: off for name, info in index.items() if info[0] == elf.stem for off in (info[1],)}
    (tmp / 'modules.c').write_text(
        modules_source(extras, function_ranges(c_text, str(elf)), missing_map, main_exports),
        encoding='utf-8')
    startup_call = ''
    if 'nnosInitialize' in index:
        os_mod, os_off = index['nnosInitialize'][:2]
        for m_name, m_base, _, _ in extras:
            if m_name == os_mod:
                startup_call += ('c.x[0] = 0x80000001ULL; c.x[1] = 0;\n        '
                                 'call_at(&c, 0x%x);\n        '
                                 'c.x[0] = 0; c.x[1] = 0;\n        '
                                 % (m_base + os_off))
                if '_ZN2nn2os30InitializeVirtualAddressMemoryEv' in index:
                    vamm_mod, vamm_off = index['_ZN2nn2os30InitializeVirtualAddressMemoryEv'][:2]
                    if vamm_mod == m_name:
                        startup_call += ('call_at(&c, 0x%x);\n        '
                                         'c.x[0] = 0; c.x[1] = 0;\n        '
                                         % (m_base + vamm_off))
                break
    if 'nninitStartup' in index and index['nninitStartup'][0] == elf.stem:
        startup_at = index['nninitStartup'][1]
        startup_call += ('extern void f_%x(Ctx *c);\n        f_%x(&c);\n        '
                         % (startup_at, startup_at))

    main_call = ''
    if 'nnMain' in index and index['nnMain'][0] == elf.stem:
        main_at = index['nnMain'][1]
        main_call = ('\n        printf("calling nnMain (f_%x)\\n"); fflush(stdout);\n'
                     '        c.x[0] = 0; c.x[1] = 0;\n'
                     '        extern void f_%x(Ctx *c);\n'
                     '        f_%x(&c);' % (main_at, main_at, main_at))

    (tmp / 'harness.c').write_text(
        HARNESS % {'module': elf.stem, 'entry_fn': 'f_%x' % entry,
                   'startup_call': startup_call,
                   'main_call': main_call,
                   'mem_size': '1400000000ULL', 'stack': '1ff00000',
                   'segments': '\n'.join('    { %#x, %#x, %#x },' % s
                                         for s in segments)},
        encoding='utf-8')

    if args.lift_only:
        if not args.keep:
            print('--lift-only writes the C only with --keep, or it would be thrown away')
            return 1
        print('the lifted C is in %s' % tmp)
        return 0

    exe = tmp / (elf.stem + '.exe')
    sources = [str(tmp / 'lifted.c'), str(tmp / 'harness.c'),
               str(tmp / 'imports.c'), str(tmp / 'modules.c'),
               str(HERE / 'dispatch.c'), str(HERE / 'memory.c'),
               str(HERE / 'guestlibc.c')]
    includes = ['-I', str(tmp), '-I', str(HERE)]
    links = []
    if args.runtime:
        root = HERE.parent.parent
        rt, nn = root / 'runtime', root / 'runtime' / 'nn'
        nvn = root / 'runtime' / 'nvn'
        extra = [rt / 'audio' / 'audio.c', nn / 'nn_stubs.c', nn / 'nn_stubs_impl.c',
                 nn / 'nnfs.c', nn / 'nnhid.c', nn / 'nnaudio.c',
                 nvn / 'nvn.c', nvn / 'nvn_builder.c', nvn / 'nvn_objects.c',
                 nvn / 'nvn_cmd.c', nvn / 'nvn_replay.c', nvn / 'nvn_vk_shader.c',
                 nvn / 'nvn_vk.c', rt / 'window.c']
        sources += [str(p) for p in extra if p.exists()]
        for k in ('runtime', 'runtime/nn', 'runtime/nvn'):
            includes += ['-I', str(root / k)]
        sdl = Path(r'd:/Games/onetwoswitch-recomp/deps/SDL3')
        vulkan = Path(r'd:/Games/onetwoswitch-recomp/deps/'
                      r'Vulkan-Headers/include')
        if sdl.exists():
            includes += ['-I', str(sdl / 'include')]
            links += ['-L', str(sdl / 'lib' / 'x64'), '-lSDL3']
        if vulkan.exists():
            includes += ['-I', str(vulkan)]
    p = subprocess.run([CLANG, '-std=c11', '-O1', '-w', '-include', 'stdbool.h',
                        '-DVK_USE_PLATFORM_WIN32_KHR', '-DVK_NO_PROTOTYPES',
                        *includes, *sources, '-o', str(exe), *links],
                       capture_output=True, text=True)
    if p.returncode != 0:
        print('the lifted module does not link:')
        print((p.stdout + p.stderr)[:2000])
        return 1
    print('linked the module into %s' % exe.name)
    if args.runtime:
        import shutil
        lib = Path(r'd:/Games/onetwoswitch-recomp/deps/SDL3/lib/x64')
        if lib.exists():
            for name in os.listdir(lib):
                if name.lower().endswith('.dll'):
                    shutil.copy(str(lib / name), str(tmp / name))

    try:
        p = subprocess.run([str(exe), str(tmp / 'image.bin')], capture_output=True,
                           text=True, timeout=args.timeout)
    except subprocess.TimeoutExpired:
        print('the program did not finish in %d seconds' % args.timeout)
        return 1
    print(p.stdout.strip())
    if p.stderr.strip():
        print('stderr: %s' % p.stderr.strip()[:800])
    if args.keep:
        print('the files are in %s' % tmp)
    elif tmp_ctx:
        tmp_ctx.cleanup()
    return 0


if __name__ == '__main__':
    sys.exit(main())
