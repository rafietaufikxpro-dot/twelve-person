"""Tests for the C library bridge: the generated C and the guest's printf/scanf.

The generated bridge is checked as text (a pointer has to be translated, a float has
to come from a vector register), and guestlibc.c is compiled and run against a small
context with the guest's memory at address 0.

Run: python tools/lifter/test_guestlibc.py
"""
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from run_module import CLANG, _libc_bridge

PROGRAM = r'''
#include "runtime.h"

#include <stdio.h>
#include <string.h>

uint64_t g_guest_base = 0;

static int failures;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("FAILED: %s\n", what);
        failures++;
    }
}

int main(void)
{
    Ctx c;
    GuestArgs a;
    char out[256];
    char scanned[64];
    int number = 0;
    double real = 0;

    memset(&c, 0, sizeof c);

    /* snprintf(buf, size, "%s %d %x", "hi", -5, 0x2a) */
    c.x[0] = (uint64_t)(uintptr_t)out;
    c.x[1] = sizeof out;
    c.x[2] = (uint64_t)(uintptr_t)"%s %d %x";
    c.x[3] = (uint64_t)(uintptr_t)"hi";
    c.x[4] = (uint64_t)(int64_t)-5;
    c.x[5] = 0x2a;
    guest_args_direct(&a, &c, 3);
    int n = guest_format(out, sizeof out, (const char *)c.x[2], &a);
    check("the string, integer and hex", strcmp(out, "hi -5 2a") == 0);
    check("the length of the format", n == 8);

    /* a double comes from a vector register */
    c.v[0] = fp_to_d(2.5);
    c.x[2] = (uint64_t)(uintptr_t)"%.2f";
    guest_args_direct(&a, &c, 3);
    n = guest_format(out, sizeof out, (const char *)c.x[2], &a);
    check("the double", strcmp(out, "2.50") == 0);

    /* width and precision on a string */
    c.x[2] = (uint64_t)(uintptr_t)"[%6.2s]";
    c.x[3] = (uint64_t)(uintptr_t)"abcdef";
    guest_args_direct(&a, &c, 3);
    guest_format(out, sizeof out, (const char *)c.x[2], &a);
    check("the width and precision of a string", strcmp(out, "[    ab]") == 0);

    /* a pointer is printed as the guest's own address */
    c.x[2] = (uint64_t)(uintptr_t)"%p";
    c.x[3] = 0x1234;
    guest_args_direct(&a, &c, 3);
    guest_format(out, sizeof out, (const char *)c.x[2], &a);
    check("the pointer", strcmp(out, "0x1234") == 0);

    /* sscanf("42 -7 hi", "%d %d %s", &number, &number2, scanned) */
    int number2 = 0;
    c.x[0] = (uint64_t)(uintptr_t)"42 -7 hi";
    c.x[1] = (uint64_t)(uintptr_t)"%d %d %s";
    c.x[2] = (uint64_t)(uintptr_t)&number;
    c.x[3] = (uint64_t)(uintptr_t)&number2;
    c.x[4] = (uint64_t)(uintptr_t)scanned;
    guest_args_direct(&a, &c, 2);
    n = guest_scan((const char *)c.x[0], (const char *)c.x[1], &a);
    check("the three fields", n == 3);
    check("the first integer", number == 42);
    check("the second integer", number2 == -7);
    check("the string", strcmp(scanned, "hi") == 0);

    /* sscanf("1.5", "%lf", &real) */
    c.x[0] = (uint64_t)(uintptr_t)"1.5";
    c.x[1] = (uint64_t)(uintptr_t)"%lf";
    c.x[2] = (uint64_t)(uintptr_t)&real;
    guest_args_direct(&a, &c, 2);
    n = guest_scan((const char *)c.x[0], (const char *)c.x[1], &a);
    check("the double field", n == 1 && real == 1.5);

    /* a va_list: two integers saved in the register area */
    uint64_t saved[2] = {11, 22};
    struct { uint64_t stack, gr_top, vr_top; int32_t gr_offs, vr_offs; } va;
    va.stack = 0;
    va.gr_top = (uint64_t)(uintptr_t)(saved + 2);
    va.vr_top = 0;
    va.gr_offs = -16;
    va.vr_offs = 0;
    c.x[3] = (uint64_t)(uintptr_t)&va;
    guest_args_va(&a, &c, c.x[3]);
    n = guest_format(out, sizeof out, "%d %d", &a);
    check("the va_list", strcmp(out, "11 22") == 0);

    printf("%d failures\n", failures);
    return failures != 0;
}
'''


def main():
    bridge = _libc_bridge(0, 'memcpy')
    if 'guest_ptr' not in bridge or 'guest_addr' not in bridge:
        print('FAILED: memcpy does not translate its pointers')
        return 1
    bridge = _libc_bridge(0, 'sinf')
    if 'fp_s(c->v[0])' not in bridge or 'fp_to_s' not in bridge:
        print('FAILED: sinf does not use the vector register')
        return 1
    bridge = _libc_bridge(0, 'snprintf')
    if 'guest_args_direct' not in bridge or 'guest_format' not in bridge:
        print('FAILED: snprintf does not read the guest arguments')
        return 1

    tmp = Path(tempfile.mkdtemp(prefix='guestlibc_'))
    source = tmp / 'test.c'
    source.write_text(PROGRAM, encoding='utf-8')
    exe = tmp / 'test.exe'
    p = subprocess.run([CLANG, '-std=c11', '-O1', '-w', '-include', 'stdbool.h',
                        '-I', str(HERE), str(HERE / 'guestlibc.c'), str(source),
                        '-o', str(exe)],
                       capture_output=True, text=True)
    if p.returncode != 0:
        print('the test does not build:')
        print((p.stdout + p.stderr)[:3000])
        return 1
    p = subprocess.run([str(exe)], capture_output=True, text=True)
    out = (p.stdout + p.stderr).strip()
    if out:
        print(out)
    print('ok   the guest C library' if p.returncode == 0 else 'the guest C library failed')
    return 0 if p.returncode == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
