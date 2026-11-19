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

/* The last calls that were dispatched, so an address no module defines can be traced
   back to the chain of functions that led to it. */
static uint64_t g_recent[32];
static size_t g_recent_at;

static void remember(uint64_t address)
{
    g_recent[g_recent_at++ % (sizeof g_recent / sizeof g_recent[0])] = address;
}

static void report_caller(const Ctx *c)
{
    fprintf(stderr, "  called from %#llx (in %#llx), x0=%#llx x1=%#llx x2=%#llx\n",
            (unsigned long long)c->x[30], (unsigned long long)c->pc,
            (unsigned long long)c->x[0], (unsigned long long)c->x[1],
            (unsigned long long)c->x[2]);
    fprintf(stderr, "  the calls before it:");
    for (size_t k = 0; k < sizeof g_recent / sizeof g_recent[0]; k++) {
        size_t i = (g_recent_at + k) % (sizeof g_recent / sizeof g_recent[0]);
        if (g_recent[i])
            fprintf(stderr, " %#llx", (unsigned long long)g_recent[i]);
    }
    fprintf(stderr, "\n");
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
    int found = 0;
    size_t slot = find_slot(address, &found);
    return found ? g_entries[slot].fn : NULL;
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
    remember(address);
    fn((Ctx *)ctx, address);
    ((Ctx *)ctx)->pc = 0;
    return 1;
}

/* A call to an address of the guest program. */
void call_at(void *ctx, uint64_t address)
{
    GuestFn fn = dispatch_find(address);
    if (fn) {
        ((Ctx *)ctx)->pc = address;
        remember(address);
        fn((Ctx *)ctx);
        ((Ctx *)ctx)->pc = 0;
        return;
    }
    if (enter_inside(ctx, address))
        return;
    report_caller((Ctx *)ctx);
    guest_bad_call(address);
}

/* A call through a function pointer: the target is in a register. */
void call_indirect(void *ctx, uint64_t target)
{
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

