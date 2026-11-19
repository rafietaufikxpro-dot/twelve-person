"""Test the indirect branches: a call and a jump through a function pointer.

The test program is written in assembly by hand: it loads a function pointer and
calls it, then loads another and jumps to it. The runtime's dispatch table is what
makes both work, so the test fills that table and checks the program reaches the
right function.

No game code is used here, as the project rules require.

Run: python tools/lifter/test_indirect.py
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))

from lift import Lifter

AS = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-as.exe'
OBJDUMP = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-objdump.exe'
LINK = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-ld.exe'
CLANG = r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/llvm-mingw/bin/clang.exe'

BASE = 0x1000
TABLE = 0x1028       # where the guest's code puts the table of pointers

# The program: it calls a function through a pointer, then jumps to another one.
# The pointers live in a table, so the test can point them at the functions.
PROGRAM = """
.text
.globl f
f:
    adrp    x9, pointers
    add     x9, x9, :lo12:pointers
    ldr     x8, [x9]
    blr     x8
    ldr     x8, [x9, #8]
    br      x8

.globl target_call
target_call:
    movz    x0, #0x11
    ret

.globl target_jump
target_jump:
    movz    x0, #0x22
    ret

.section .rodata
.align  3
pointers:
    .quad   target_call
    .quad   target_jump
"""


def assemble(tmp):
    """Assemble and link the test program."""
    (tmp / 'a.s').write_text(PROGRAM, encoding='utf-8')
    obj = tmp / 'a.o'
    p = subprocess.run([AS, '-o', str(obj), str(tmp / 'a.s')], capture_output=True, text=True)
    if p.returncode != 0:
        raise RuntimeError('as failed: ' + p.stderr)
    elf = tmp / 'a.elf'
    p = subprocess.run([LINK, '-Ttext=0x%x' % BASE, '-Tdata=0x100000', '-e', 'f',
                        '-o', str(elf), str(obj)], capture_output=True, text=True)
    if p.returncode != 0:
        raise RuntimeError('ld failed: ' + p.stderr)

    p = subprocess.run([OBJDUMP, '-d', str(elf)], capture_output=True, text=True)
    words = []
    for line in p.stdout.splitlines():
        line = line.strip()
        if ':' not in line:
            continue
        head, _, rest = line.partition(':')
        parts = rest.split()
        if len(parts) >= 2:
            try:
                words.append(int(parts[0], 16))
            except ValueError:
                continue
    return words, elf


def main():
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        words, elf = assemble(tmp)
        print('assembled %d instructions' % len(words))

        lifter = Lifter()
        fn = lifter.lift_function(BASE, words)
        if not fn.ok:
            print('FAIL the lifter did not finish: %s' % fn.unsupported)
            return 1
        c = lifter.render(fn)
        print()
        print(c)
        print()

        # the test's own functions, which the pointers point at
        extra = '''
void target_call(Ctx *c) { c->x[0] = (uint64_t)0x11; }
void target_jump(Ctx *c) { c->x[0] = (uint64_t)0x22; }

'''
        (tmp / 'lifted.c').write_text(
            '#include "runtime.h"\n#include <stdio.h>\n\n'
            'void svc_0(Ctx *c) { (void)c; }\n'
            'void guest_bad_call(uint64_t a) { printf("bad call 0x%llx\\n", (unsigned long long)a); }\n'
            + extra + '\n'
            + c + '\n\n'
            'int main(void) {\n'
            '    Ctx c;\n'
            '    /* the guest memory, placed at the address the guest code uses */\n'
            '    uint64_t *memory = (uint64_t *)guest_map(0x1000, 0x10000);\n'
            '    if (!memory) { printf("no memory\\n"); return 1; }\n'
            '    /* the guest address 0x1028 lands at memory + 0x28, because the\n'
            '       offset was set so that the guest address 0x1000 lands at memory */\n'
            '    uint64_t *table = (uint64_t *)((char *)memory + 0x28);\n'
            '    table[0] = 0x1030;\n'
            '    table[1] = 0x1038;\n'
            '    c.x[0] = (uint64_t)(uintptr_t)memory;\n'
            '    dispatch_register(0x1000, f_1000);\n'
            '    dispatch_register(0x1030, target_call);\n'
            '    dispatch_register(0x1038, target_jump);\n'

            '    f_1000(&c);\n'
            '    printf("value=%llu\\n", (unsigned long long)c.x[0]);\n'
            '    return c.x[0] == 0x22 ? 0 : 1;\n'
            '}\n'.replace('%%llu', '%llu'), encoding='utf-8')

        exe = tmp / 'lifted.exe'
        p = subprocess.run([CLANG, '-std=c11', '-Wall', '-Wextra', '-Wno-unused-parameter',
                            '-I', str(HERE), str(tmp / 'lifted.c'),
                            str(HERE / 'dispatch.c'), str(HERE / 'memory.c'),
                            '-o', str(exe)],
                           capture_output=True, text=True)
        if p.returncode != 0:
            print('FAIL the lifted code did not compile:\\n%s' % (p.stdout + p.stderr))
            return 1
        if p.stderr.strip():
            print('the compiler said:\\n%s' % p.stderr)

        p = subprocess.run([str(exe)], capture_output=True, text=True)
        print('the program says: %s' % p.stdout.strip())
        if p.returncode != 0:
            print('FAIL the program exited with %d' % p.returncode)
            failed += 1
        else:
            print('ok   the call and the jump through a pointer both worked')

    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
