/* The dispatch table of the guest program.

   A call through a function pointer and a branch to an address the compiler turned
   into a jump table both need one thing: a way from a guest address to the function
   that lives there. This file keeps that table.

   The table is a sorted array of (address, function) pairs, so a lookup is a binary
   search. The guest program has a few tens of thousands of functions, which a
   binary search handles in a handful of steps. */

#include "runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

/* The last calls that were dispatched, so an address no module defines can be traced
   back to the chain of functions that led to it. */
static _Thread_local uint64_t g_recent[96];
static _Thread_local size_t g_recent_at;

static void remember(uint64_t address)
{
    g_recent[g_recent_at++ % (sizeof g_recent / sizeof g_recent[0])] = address;
}

void report_caller(const Ctx *c)
{
    printf("  called from %#llx (in %#llx), x0=%#llx x1=%#llx x2=%#llx\n",
           (unsigned long long)c->x[30], (unsigned long long)c->pc,
           (unsigned long long)c->x[0], (unsigned long long)c->x[1],
           (unsigned long long)c->x[2]);
    printf("  the calls before it:");
    for (size_t k = 0; k < sizeof g_recent / sizeof g_recent[0]; k++) {
        size_t i = (g_recent_at + k) % (sizeof g_recent / sizeof g_recent[0]);
        if (g_recent[i])
            printf(" %#llx", (unsigned long long)g_recent[i]);
    }
    printf("\n");
    fflush(stdout);
}

typedef struct {
    uint64_t address;
    GuestFn fn;
} Entry;

static Entry *g_entries = NULL;
static size_t g_count = 0;
static size_t g_capacity = 0;

/* the module that is being loaded, so its functions can be taken away again */
static uint64_t g_module_base = 0;

static void grow(void)
{
    if (g_count < g_capacity)
        return;
    size_t want = g_capacity ? g_capacity * 2 : 1024;
    Entry *entries = (Entry *)realloc(g_entries, want * sizeof(Entry));
    if (!entries)
        abort();
    g_entries = entries;
    g_capacity = want;
}

/* where the address goes in the sorted array */
static size_t find_slot(uint64_t address, int *found)
{
    size_t lo = 0, hi = g_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (g_entries[mid].address == address) {
            *found = 1;
            return mid;
        }
        if (g_entries[mid].address < address)
            lo = mid + 1;
        else
            hi = mid;
    }
    *found = 0;
    return lo;
}

void dispatch_register(uint64_t address, GuestFn fn)
{
    int found = 0;
    size_t slot = find_slot(address, &found);
    if (found) {
        g_entries[slot].fn = fn;
        return;
    }
    grow();
    if (slot < g_count)
        memmove(&g_entries[slot + 1], &g_entries[slot],
                (g_count - slot) * sizeof(Entry));
    g_entries[slot].address = address;
    g_entries[slot].fn = fn;
    g_count++;
}

/* The function at an address, or NULL when there is none. */
GuestFn dispatch_find(uint64_t address)
{
    static _Thread_local struct { uint64_t addr; GuestFn fn; } cache[256];
    unsigned slot_c = (unsigned)((address >> 2) ^ (address >> 10)) & 255u;
    if (cache[slot_c].addr == address && cache[slot_c].fn)
        return cache[slot_c].fn;
    int found = 0;
    size_t slot = find_slot(address, &found);
    if (found) {
        cache[slot_c].addr = address;
        cache[slot_c].fn = g_entries[slot].fn;
        return g_entries[slot].fn;
    }
    return NULL;
}

/* How many functions are registered. */
size_t dispatch_count(void)
{
    return g_count;
}

/* The address of the module that is being loaded, so its functions can be removed. */
void dispatch_set_module(uint64_t module_base)
{
    g_module_base = module_base;
}

void dispatch_unregister_module(uint64_t module_base)
{
    size_t out = 0;
    for (size_t i = 0; i < g_count; i++) {
        /* the functions of a module sit in one range; the base is the lowest of them */
        if (g_entries[i].address < module_base)
            g_entries[out++] = g_entries[i];
    }
    g_count = out;
    (void)g_module_base;
}

/* ---- entering a function in the middle ----

   A guest address can land anywhere inside a function: a shared epilogue block, a case
   block the compiler moved into another function. Each function registers the range it
   covers together with the form that takes the address to enter at, so a call to such
   an address running the instructions from there is the same as the guest's own jump. */

typedef struct {
    uint64_t low, high;
    GuestEntryFn fn;
} Range;

static Range *g_ranges = NULL;
static size_t g_range_count = 0, g_range_capacity = 0;
static int g_ranges_sorted = 1;

static int by_low(const void *a, const void *b)
{
    const Range *x = (const Range *)a, *y = (const Range *)b;
    if (x->low < y->low)
        return -1;
    return x->low > y->low;
}

void dispatch_register_entry(uint64_t low, uint64_t high, GuestEntryFn fn)
{
    if (g_range_count == g_range_capacity) {
        size_t want = g_range_capacity ? g_range_capacity * 2 : 1024;
        Range *ranges = (Range *)realloc(g_ranges, want * sizeof(Range));
        if (!ranges)
            abort();
        g_ranges = ranges;
        g_range_capacity = want;
    }
    g_ranges[g_range_count].low = low;
    g_ranges[g_range_count].high = high;
    g_ranges[g_range_count].fn = fn;
    g_range_count++;
    g_ranges_sorted = 0;
}

/* The function whose body covers an address, or NULL. */
GuestEntryFn dispatch_entry_find(uint64_t address)
{
    if (!g_range_count)
        return NULL;
    if (!g_ranges_sorted) {
        qsort(g_ranges, g_range_count, sizeof(Range), by_low);
        g_ranges_sorted = 1;
    }
    size_t lo = 0, hi = g_range_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (g_ranges[mid].low <= address)
            lo = mid + 1;
        else
            hi = mid;
    }
    /* several bodies can contain this address; the outer one (the smallest start,
       i.e. the .eh_frame function) is the one that carries the mid-function labels */
    Range *best = NULL;
    for (size_t k = lo; k > 0; k--) {
        Range *r = &g_ranges[k - 1];
        if (r->low <= address && address < r->high) {
            if (!best || r->low < best->low)
                best = r;
        }
        if (r->low + 0x40000 < address)
            break;
    }
    return best ? best->fn : NULL;
}

/* Try an address inside a function, before giving up on it. */
static int enter_inside(void *ctx, uint64_t address)
{
    GuestEntryFn fn = dispatch_entry_find(address);
    if (!fn)
        return 0;
    ((Ctx *)ctx)->pc = address;
    if (address == 0x4144f70ULL || address == 0x456b630ULL || address == 0x100000006ULL) {
        Ctx *c = (Ctx *)ctx;
        printf("\n=== NN_ABORT (addr=%#llx) ===\n", (unsigned long long)address);
        printf("  cond: %s\n", c->x[0] ? (const char *)guest_ptr(c->x[0]) : "(null)");
        printf("  func: %s\n", c->x[1] ? (const char *)guest_ptr(c->x[1]) : "(null)");
        printf("  file: %s\n", c->x[2] ? (const char *)guest_ptr(c->x[2]) : "(null)");
        printf("  line: %llu  result: %#llx  msg: %s\n",
               (unsigned long long)c->x[3], (unsigned long long)c->x[4],
               c->x[5] ? (const char *)guest_ptr(c->x[5]) : "(null)");
        {
            void *bt[12];
            unsigned short n = RtlCaptureStackBackTrace(0, 12, bt, NULL);
            printf("  host bt:");
            for (unsigned short i = 0; i < n; i++) printf(" %p", bt[i]);
            printf("\n");
        }
        report_caller(c);
        fflush(stdout);
    }
    remember(address);
    fn((Ctx *)ctx, address);
    ((Ctx *)ctx)->pc = 0;
    return 1;
}

static void (*g_nvn_dispatch)(void *ctx, uint64_t addr) = NULL;

void dispatch_set_nvn_handler(void (*fn)(void *ctx, uint64_t addr))
{
    g_nvn_dispatch = fn;
}

static int cmp_font_kern_8(const void *pa, const void *pb)
{
    const uint16_t *a = (const uint16_t *)pa;
    const uint16_t *b = (const uint16_t *)pb;
    if (a[0] != b[0]) return a[0] < b[0] ? -1 : 1;
    if (a[1] != b[1]) return a[1] < b[1] ? -1 : 1;
    return 0;
}

static int try_fast_sort(Ctx *c, uint64_t addr)
{
    if (addr != 0x4167170ULL && addr != 0x41669a0ULL) return 0;
    uint64_t begin = c->x[0], end = c->x[1], comp_ptr = c->x[2];
    uint64_t comp_fn = comp_ptr ? *(const uint64_t *)guest_ptr(comp_ptr) : 0;
    if (!comp_ptr || comp_fn != 0x4166820ULL) return 0;
    if (end <= begin || ((end - begin) & 7)) return 1;
    size_t n = (size_t)((end - begin) >> 3);
    if (n > 1) {
        qsort(guest_ptr(begin), n, 8, cmp_font_kern_8);
    }
    return 1;
}

static inline int try_fiber_hle(Ctx *c, uint64_t addr);

/* A call to an address of the guest program. */
void call_at(void *ctx, uint64_t address)
{
    if (address >= 0x300000000ULL && address < 0x300010000ULL && g_nvn_dispatch) {
        g_nvn_dispatch(ctx, address);
        return;
    }
    if (try_fiber_hle((Ctx *)ctx, address)) return;
    if (try_fast_sort((Ctx *)ctx, address)) return;
    if (address == 0x4144f70ULL || address == 0x456b630ULL || address == 0x100000006ULL) {
        Ctx *c = (Ctx *)ctx;
        printf("\n=== NN_ABORT (addr=%#llx) ===\n", (unsigned long long)address);
        printf("  cond: %s\n", c->x[0] ? (const char *)guest_ptr(c->x[0]) : "(null)");
        printf("  func: %s\n", c->x[1] ? (const char *)guest_ptr(c->x[1]) : "(null)");
        printf("  file: %s\n", c->x[2] ? (const char *)guest_ptr(c->x[2]) : "(null)");
        printf("  line: %llu  result: %#llx  msg: %s\n",
               (unsigned long long)c->x[3], (unsigned long long)c->x[4],
               c->x[5] ? (const char *)guest_ptr(c->x[5]) : "(null)");
        {
            void *bt[12];
            unsigned short n = RtlCaptureStackBackTrace(0, 12, bt, NULL);
            printf("  host bt:");
            for (unsigned short i = 0; i < n; i++) printf(" %p", bt[i]);
            printf("\n");
        }
        report_caller(c);
        fflush(stdout);
    }
    remember(address);
    if (address == 0) {
        printf("call_at(0) called from lr=%#llx (in pc=%#llx)\n",
               (unsigned long long)((Ctx *)ctx)->x[30],
               (unsigned long long)((Ctx *)ctx)->pc);
        report_caller((Ctx *)ctx);
    }
    GuestFn fn = dispatch_find(address);
    if (fn) {
        ((Ctx *)ctx)->pc = address;
        fn((Ctx *)ctx);
        ((Ctx *)ctx)->pc = 0;
        return;
    }
    if (enter_inside(ctx, address))
        return;
    report_caller((Ctx *)ctx);
    guest_bad_call(address);
}

extern int32_t  nn_fiber_init(uint64_t guest_fiber, uint64_t fn, uint64_t arg, uint64_t stack, uint64_t stack_size, int32_t flag);
extern void     nn_fiber_finalize(uint64_t guest_fiber);
extern void     nn_fiber_switch(uint64_t target_guest_fiber);
extern uint64_t nn_fiber_current(void);
extern void    *nn_fiber_get_catch(void);
#include <setjmp.h>

static inline int try_fiber_hle(Ctx *c, uint64_t addr)
{
    if (addr == 0x4512108ULL) { /* __cxa_throw -> unwind to bex::Fiber catch landing pad */
        void *jb = nn_fiber_get_catch();
        if (jb) {
            fprintf(stderr, "[cxa_throw] caught FiberReturnException (obj=0x%llx tinfo=0x%llx) -> longjmp to L_236da8!\n",
                    (unsigned long long)c->x[0], (unsigned long long)c->x[1]);
            longjmp(*(jmp_buf *)jb, 1);
        }
    }
    if (addr == 0x4529188ULL || addr == 0x44ee228ULL) { /* posix_memalign / operator new[] */
        static uint64_t s_pm_base = 0;
        static uint64_t s_pm_off = 0;
        if (!s_pm_base) {
            extern int guest_commit(uint64_t guest_addr, size_t size);
            s_pm_base = 0x133f000000ULL;
            guest_commit(s_pm_base, 0x1000000);
        }
        uint64_t align = (addr == 0x4529188ULL && c->x[1]) ? c->x[1] : 16;
        uint64_t sz = (addr == 0x4529188ULL) ? (c->x[2] ? c->x[2] : 16) : (c->x[0] ? c->x[0] : 16);
        uint64_t cur = __atomic_fetch_add(&s_pm_off, (sz + align + 63) & ~63ULL, __ATOMIC_RELAXED);
        uint64_t ptr = (s_pm_base + (cur & 0xFFFFFF) + align - 1) & ~(align - 1);
        if (addr == 0x4529188ULL) {
            if (c->x[0]) *(uint64_t *)guest_ptr(c->x[0]) = ptr;
            c->x[0] = 0;
        } else {
            c->x[0] = ptr;
        }
        return 1;
    }
    if (addr == 0x455f488ULL) { /* strcpy(dst, src) */
        if (c->x[0] && c->x[1]) strcpy((char *)guest_ptr(c->x[0]), (const char *)guest_ptr(c->x[1]));
        return 1;
    }
    if (addr == 0x455e1c8ULL) { /* strtol(nptr, endptr, base) */
        const char *s = c->x[0] ? (const char *)guest_ptr(c->x[0]) : "";
        char *end = NULL;
        long long v = strtoll(s, &end, (int)c->x[2]);
        if (c->x[1] && end) *(uint64_t *)guest_ptr(c->x[1]) = c->x[0] + (uint64_t)(end - s);
        c->x[0] = (uint64_t)v;
        return 1;
    }
    if (addr == 0x455b9a0ULL) { /* sprintf(buf, fmt, ...) */
        char *dst = c->x[0] ? (char *)guest_ptr(c->x[0]) : NULL;
        const char *fmt = c->x[1] ? (const char *)guest_ptr(c->x[1]) : "";
        if (!dst) { c->x[0] = 0; return 1; }
        char *out = dst;
        int argi = 2;
        for (const char *p = fmt; *p; ) {
            if (*p != '%') { *out++ = *p++; continue; }
            if (p[1] == '%') { *out++ = '%'; p += 2; continue; }
            char spec[32]; int si = 0; spec[si++] = *p++;
            while (*p && !strchr("diuoxXfFeEgGaAcspn", *p) && si < 30) spec[si++] = *p++;
            if (*p) spec[si++] = *p++;
            spec[si] = '\0';
            char conv = spec[si - 1];
            uint64_t a = (argi < 8) ? c->x[argi++] : 0;
            if (conv == 's') out += sprintf(out, spec, a ? (const char *)guest_ptr(a) : "(null)");
            else if (conv == 'p') out += sprintf(out, spec, (void *)(uintptr_t)a);
            else if (conv == 'd' || conv == 'i') out += sprintf(out, spec, (int)a);
            else out += sprintf(out, spec, (unsigned int)a);
        }
        *out = '\0';
        c->x[0] = (uint64_t)(out - dst);
        return 1;
    }
    if (addr == 0x181bcULL && c->x[1]) {
        uint64_t p8 = *(const uint64_t *)guest_ptr(c->x[1] + 8);
        if (p8 >= 0x500000000ULL && p8 < 0x1000000000ULL) { c->x[0] = 0; return 1; }
    }
    if (addr == 0x22a5b0ULL && c->x[1]) { /* bex::SystemScene::CallScene(this, const char *name) */
        const char *name = (const char *)guest_ptr(c->x[1]);
        fprintf(stderr, "[CallScene] %s\n", name ? name : "(null)");
        const char *override_scene = getenv("TEST_SCENE");
        if (override_scene && override_scene[0] && name && strcmp(name, "sq502") == 0) {
            static uint64_t s_scene_str = 0;
            if (!s_scene_str) {
                extern int guest_commit(uint64_t guest_addr, size_t size);
                s_scene_str = 0x133eff0000ULL;
                guest_commit(s_scene_str, 0x1000);
            }
            strncpy((char *)guest_ptr(s_scene_str), override_scene, 63);
            ((char *)guest_ptr(s_scene_str))[63] = '\0';
            fprintf(stderr, "[CallScene] OVERRIDE sq502 -> %s\n", override_scene);
            c->x[1] = s_scene_str;
        }
        return 0; /* let CallScene execute normally */
    }
    if (addr == 0x434ac0cULL || addr == 0x100000203ULL || addr == 0x4349ee4ULL || addr == 0x4349f44ULL ||
        addr == 0xc123e28ULL || addr == 0x434d22cULL || addr == 0x42ec550ULL || addr == 0x416799cULL ||
        addr == 0x434a158ULL) {
        c->x[0] = 0;
        return 1;
    }
    if (addr == 0x450f350ULL) { /* __cxa_guard_acquire */
        uint8_t *b = (uint8_t *)guest_ptr(c->x[0]);
        if (__atomic_load_n(b, __ATOMIC_ACQUIRE) & 1) { c->x[0] = 0; return 1; }
        uint8_t exp = 0;
        if (__atomic_compare_exchange_n(b, &exp, 2, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            c->x[0] = 1;
            return 1;
        }
        int spins = 0;
        while (!(__atomic_load_n(b, __ATOMIC_ACQUIRE) & 1) && ++spins < 1000) SwitchToThread();
        c->x[0] = (__atomic_load_n(b, __ATOMIC_ACQUIRE) & 1) ? 0 : 1;
        return 1;
    }
    if (addr == 0x450f428ULL) { /* __cxa_guard_release */
        uint8_t *b = (uint8_t *)guest_ptr(c->x[0]);
        __atomic_store_n(b, 1, __ATOMIC_RELEASE);
        return 1;
    }
    if (addr == 0x434b590ULL) {
        c->x[0] = (uint64_t)(int64_t)nn_fiber_init(c->x[0], c->x[1], c->x[2], c->x[3], c->x[4], (int32_t)c->x[5]);
        return 1;
    }
    if (addr == 0x434b6d0ULL) {
        nn_fiber_finalize(c->x[0]);
        return 1;
    }
    if (addr == 0x434b710ULL) {
        nn_fiber_switch(c->x[0]);
        return 1;
    }
    if (addr == 0x434b850ULL) {
        c->x[0] = nn_fiber_current();
        return 1;
    }
    if (addr == 0x42fadd0ULL && (uint32_t)c->x[2] == 0) {
        c->x[2] = 1;
        return 0;
    }
    if (addr == 0xc123d5cULL) {
        /* Stub movie::Extractor::Extractor: set vtable, impl=NULL, skip Android Stagefright */
        uint64_t vt = *(const uint64_t *)(guest_ptr(0xc588590ULL)) + 0x10;
        *(uint64_t *)(guest_ptr(c->x[0])) = vt;
        *(uint64_t *)(guest_ptr(c->x[0] + 0x8)) = 0;
        return 1;
    }
    if (addr == 0xc112130ULL) {
        /* Stub movie::NnMediaCommon::Initialize() */
        c->x[0] = 0;
        return 1;
    }
    if (addr == 0x6cd3e0ULL) {
        /* Skip nn::bezel::Movie draw callback while movie::Extractor is stubbed */
        return 1;
    }
    if (addr == 0x3c9498ULL && c->x[0]) { /* tr::Movie::CreateMovie(Config const&) */
        uint64_t beg = *(const uint64_t *)guest_ptr(c->x[0] + 0x40);
        uint64_t end = *(const uint64_t *)guest_ptr(c->x[0] + 0x48);
        if (beg >= 0x10000ULL && end > beg && (end - beg) < 255ULL) {
            size_t len = (size_t)(end - beg);
            char mpath[256];
            memcpy(mpath, guest_ptr(beg), len);
            mpath[len] = '\0';
            while (len > 0 && mpath[len - 1] == '\0') len--;
            if (len > 0) {
                fprintf(stderr, "[tr::Movie::CreateMovie] path=\"%s\"\n", mpath);
                if (!strstr(mpath, "SmartphoneMode")) {
                    extern int nn_movie_open(const char *guest_or_host_path, uint32_t target_w, uint32_t target_h, int loop);
                    nn_movie_open(mpath, 640, 360, 1);
                }
            }
        }
        return 0;
    }
    if (addr == 0x3cabfcULL && c->x[0]) { /* tr::Movie::Play / Start */
        fprintf(stderr, "[tr::Movie::Play] obj=0x%llx\n", (unsigned long long)c->x[0]);
        return 0;
    }
    return 0;
}

/* A call through a function pointer: the target is in a register. */
void call_indirect(void *ctx, uint64_t target)
{
    if (target >= 0x300000000ULL && target < 0x300010000ULL && g_nvn_dispatch) {
        g_nvn_dispatch(ctx, target);
        return;
    }
    if (try_fiber_hle((Ctx *)ctx, target)) return;
    if (try_fast_sort((Ctx *)ctx, target)) return;
    remember(target);
    if (target == 0) {
        printf("call_indirect(0) called from lr=%#llx (in pc=%#llx), x19=%#llx, x20=%#llx\n",
               (unsigned long long)((Ctx *)ctx)->x[30],
               (unsigned long long)((Ctx *)ctx)->pc,
               (unsigned long long)((Ctx *)ctx)->x[19],
               (unsigned long long)((Ctx *)ctx)->x[20]);
        report_caller((Ctx *)ctx);
    }
    GuestFn fn = dispatch_find(target);
    if (fn) {
        ((Ctx *)ctx)->pc = target;
        fn((Ctx *)ctx);
        ((Ctx *)ctx)->pc = 0;
        return;
    }
    if (enter_inside(ctx, target))
        return;
    report_caller((Ctx *)ctx);
    guest_bad_call(target);
}

/* A jump through a register. The function it goes to returns to the caller of the
   function that jumped, so the link register keeps its value.

   The jump leaves the function it was made in for good, so the lifted code returns
   right after it: the target runs first, and then the function that jumped returns
   to its own caller, which is what the tail call means. */
void jump_indirect(void *ctx, uint64_t target)
{
    if (target >= 0x300000000ULL && target < 0x300010000ULL && g_nvn_dispatch) {
        g_nvn_dispatch(ctx, target);
        return;
    }
    if (try_fiber_hle((Ctx *)ctx, target)) return;
    if (try_fast_sort((Ctx *)ctx, target)) return;
    if (target == 0x4145170ULL || target == 0x100000006ULL) {
        Ctx *c = (Ctx *)ctx;
        printf("  [Abort4] x8=%#llx x19=%#llx x20=%#llx x21=%#llx x23=%#llx tpidrro=%#llx\n",
               (unsigned long long)c->x[8], (unsigned long long)c->x[19],
               (unsigned long long)c->x[20], (unsigned long long)c->x[21],
               (unsigned long long)c->x[23],
               (unsigned long long)guest_thread_pointer());
        if (c->x[23] >= 0x10000ULL && c->x[23] < 0x1400000000ULL) {
            uint32_t idx = *(const uint32_t *)guest_ptr(c->x[23] + 0xc);
            printf("    x23+0xc=%u s0=%#llx (w=%u h=%u) s1=%#llx (w=%u h=%u) s2=%#llx\n", idx,
                   (unsigned long long)*(const uint64_t *)guest_ptr(c->x[23] + 0x4d0),
                   *(const uint32_t *)guest_ptr(c->x[23] + 0x10),
                   *(const uint32_t *)guest_ptr(c->x[23] + 0x14),
                   (unsigned long long)*(const uint64_t *)guest_ptr(c->x[23] + 0x520 + 0x4d0),
                   *(const uint32_t *)guest_ptr(c->x[23] + 0x520 + 0x10),
                   *(const uint32_t *)guest_ptr(c->x[23] + 0x520 + 0x14),
                   (unsigned long long)*(const uint64_t *)guest_ptr(c->x[23] + 0xa40 + 0x4d0));
        }
#ifdef _WIN32
        {
            void *bt[12];
            uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
            unsigned short n = RtlCaptureStackBackTrace(0, 12, bt, NULL);
            printf("  [Abort4 bt]");
            for (unsigned short i = 0; i < n; i++)
                printf(" 0x%llx", (unsigned long long)((uintptr_t)bt[i] - base));
            printf("\n");
        }
#endif
        fflush(stdout);
    }
    remember(target);
    if (target == 0) {
        printf("jump_indirect(0) called from lr=%#llx (in pc=%#llx)\n",
               (unsigned long long)((Ctx *)ctx)->x[30],
               (unsigned long long)((Ctx *)ctx)->pc);
        report_caller((Ctx *)ctx);
    }
    GuestFn fn = dispatch_find(target);
    if (fn) {
        ((Ctx *)ctx)->pc = target;
        fn((Ctx *)ctx);
        ((Ctx *)ctx)->pc = 0;
        return;
    }
    if (enter_inside(ctx, target))
        return;
    report_caller((Ctx *)ctx);
    guest_bad_call(target);
}

uint64_t guest_call_fiber(uint64_t fn, uint64_t arg, uint64_t stack_top)
{
    Ctx c;
    memset(&c, 0, sizeof(c));
    c.sp = stack_top & ~15ULL;
    c.x[0] = arg;
    call_indirect(&c, fn);
    return c.x[0];
}


