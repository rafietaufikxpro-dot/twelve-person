"""Lift a small hand-written program to C and compile it, to check the lifted code runs.

The program is written in assembly by hand for this test (no game code), lifted with our
lifter, compiled with the host compiler and run; the result is checked against what the
program should compute.

Run: python tools/lifter/test_compile.py
"""
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from lift import Lifter

AS = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-as.exe'
OBJDUMP = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-objdump.exe'
CLANG = r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/llvm-mingw/bin/clang.exe'

# The program: it computes a small sum in a register and stores it in memory.
#   x0 = 1
#   x1 = 2
#   x0 = x0 + x1        -> 3
#   x0 = x0 + #10       -> 13
#   [x2] = x0           -> memory at x2 holds 13
#   x0 = 0
#   ret
PROGRAM = [
    'movz x0, #1',
    'movz x1, #2',
    'add x0, x0, x1',
    'add x0, x0, #10',
    'str x0, [x2]',
    'movz x0, #0',
    'ret',
]

# A second program: a loop that counts down, to check the branches and the flags.
# The label makes the branch point back to the loop, the way the assembler does it.
LOOP = [
    'movz x0, #5',
    'movz x1, #0',
    'top:',
    'add x1, x1, x0',
    'sub x0, x0, #1',
    'cmp x0, #0',
    'b.ne top',
    'str x1, [x2]',
    'movz x0, #0',
    'ret',
]

# A third program: a float, to check the float helpers.
FLOAT = [
    'fmov s0, #1.5',
    'fmov s1, #2.5',
    'fadd s0, s0, s1',
    'fcvtzs w0, s0',
    'str w0, [x2]',
    'movz x0, #0',
    'ret',
]


# A fourth program: the vector forms, to check the helpers that were added for the
# big module: a lane copied into every lane, an integer add of all four lanes, a
# comparison against zero, and a read of the last lane (which lives in the upper
# half of the register).
VECTOR = [
    'mov w0, #3',
    'dup v0.4s, w0',           # every lane of v0 holds 3
    'dup v1.4s, v0.s[0]',      # every lane of v1 holds the first lane of v0
    'add v2.4s, v1.4s, v0.4s',  # every lane of v2 holds 6
    'cmeq v3.4s, v0.4s, #0',   # all ones where v0 is zero
    'umov w3, v0.s[0]',        # the first lane of v0 into a register
    'umov w4, v2.s[0]',        # the first lane of v2 into a register
    'umov w5, v2.s[3]',        # the last lane: the upper 64 bits
    'str w3, [x2]',
    'str w4, [x2, #4]',
    'str w5, [x2, #8]',
    'movz x0, #0',
    'ret',
]


# A fifth program: the float lanes, built from the bits of 1.5f so the values are
# the ones the hardware would add.
VECTOR_FLOAT = [
    'movz w0, #0',
    'movk w0, #0x3fc0, lsl #16',   # the bits of 1.5f
    'dup v0.4s, w0',
    'fadd v1.4s, v0.4s, v0.4s',    # 3.0f in every lane
    'umov w3, v1.s[0]',
    'umov w4, v1.s[3]',
    'str w3, [x2]',
    'str w4, [x2, #4]',
    'movz x0, #0',
    'ret',
]


# A sixth program: the lane forms item 5 was missing - addv, cnt, shl, xtn - and a
# 128-bit load and store, which used to lose the upper half.
SIMD_LANES = [
    'mov w0, #0x0101',
    'dup v0.8h, w0',
    'addv h1, v0.8h',          # 8 * 0x0101 = 0x0808
    'umov w3, v1.h[0]',
    'str w3, [x2]',
    'mov w0, #0x0f',
    'dup v2.16b, w0',
    'cnt v3.16b, v2.16b',      # four bits per byte
    'umov w4, v3.b[15]',       # a lane of the upper half
    'str w4, [x2, #8]',
    'mov w0, #0x1234',
    'movk w0, #0x5678, lsl #16',
    'dup v4.4s, w0',
    'shl v5.4s, v4.4s, #4',    # 0x23456780
    'umov w5, v5.s[3]',
    'str w5, [x2, #16]',
    'xtn v6.8b, v0.8h',        # the low byte of every 0x0101
    'umov w6, v6.b[7]',
    'str w6, [x2, #24]',
    'ldr q7, [x2]',
    'str q7, [x2, #32]',       # the whole register, both halves
    # a source written as one lane: 1.0 + 1.0 * 2.0 = 3.0 in every lane
    'movz w0, #0',
    'movk w0, #0x3f80, lsl #16',
    'dup v8.4s, w0',
    'movz w1, #0',
    'movk w1, #0x4000, lsl #16',
    'dup v9.4s, w1',
    'fmla v8.4s, v8.4s, v9.s[3]',
    'umov w7, v8.s[3]',
    'str w7, [x2, #48]',
    'movz x0, #0',
    'ret',
]


# A program for the forms only the SDK modules use: the saturating add, the absolute
# difference, the sum across the lanes, the shift-and-accumulate, the bitwise test, the
# largest lane, the polynomial and the long multiply, the constant in every lane, the
# widening convert, and two rounds of AES.
SDK_SIMD = [
    'mov w0, #0xff',
    'dup v0.16b, w0',
    'mov w1, #2',
    'dup v1.16b, w1',
    'uqadd v2.16b, v0.16b, v1.16b',   # clipped at 0xff, not wrapped to 0x01
    'umov w3, v2.b[15]',
    'str w3, [x2]',                   # 0xff
    'mov w0, #0x10',
    'dup v3.16b, w0',
    'mov w1, #5',
    'dup v4.16b, w1',
    'uabd v5.16b, v3.16b, v4.16b',
    'umov w3, v5.b[0]',
    'str w3, [x2, #4]',               # 0x0b
    'mov w0, #1',
    'dup v6.16b, w0',
    'uaddlv h7, v6.8b',               # eight ones
    'umov w3, v7.h[0]',
    'str w3, [x2, #8]',               # 8
    'mov w0, #0x100',
    'dup v8.4s, w0',
    'mov w1, #1',
    'dup v9.4s, w1',
    'usra v9.4s, v8.4s, #4',          # 1 + 0x10
    'umov w3, v9.s[0]',
    'str w3, [x2, #12]',              # 0x11
    'mov w0, #0x0c',
    'dup v10.4s, w0',
    'mov w1, #0x04',
    'dup v11.4s, w1',
    'cmtst v12.4s, v10.4s, v11.4s',   # the bits do meet
    'umov w3, v12.s[0]',
    'str w3, [x2, #16]',              # 0xffffffff
    'mov w0, #3',
    'dup v13.4s, w0',
    'mov w0, #9',
    'mov v13.s[2], w0',
    'smaxv s14, v13.4s',
    'umov w3, v14.s[0]',
    'str w3, [x2, #20]',              # 9
    'mov x0, #2',
    'dup v15.2d, x0',
    'mov x1, #3',
    'dup v16.2d, x1',
    'pmull v17.1q, v15.1d, v16.1d',   # 2 * 3 in the polynomial field
    'umov x3, v17.d[0]',
    'str x3, [x2, #24]',              # 6
    'mov w0, #2',
    'dup v18.2s, w0',
    'mov w1, #3',
    'dup v19.2s, w1',
    'smull v20.2d, v18.2s, v19.2s',
    'umov x3, v20.d[1]',
    'str x3, [x2, #32]',              # 6
    'movi v21.4s, #0',
    'orr v21.4s, #0x90, lsl #24',
    'umov w3, v21.s[1]',
    'str w3, [x2, #40]',              # 0x90000000
    'movz w0, #0',
    'movk w0, #0x3fc0, lsl #16',      # 1.5f
    'dup v22.2s, w0',
    'fcvtl v23.2d, v22.2s',
    'umov x3, v23.d[1]',
    'str x3, [x2, #48]',              # 1.5 as a double
    'movi v24.16b, #0',
    'aese v24.16b, v24.16b',          # SubBytes(0) in every byte
    'umov w3, v24.b[0]',
    'str w3, [x2, #56]',              # 0x63
    'movi v25.16b, #0',
    'mov w0, #1',
    'mov v25.b[0], w0',
    'aesmc v25.16b, v25.16b',         # MixColumns of (1,0,0,0)
    'umov w3, v25.b[0]',
    'str w3, [x2, #60]',              # 0x02
    # the widening and the halving forms, and a checksum
    'mov w0, #0x10',
    'dup v26.8b, w0',
    'mov w1, #5',
    'dup v27.8b, w1',
    'uaddl v28.8h, v26.8b, v27.8b',
    'umov w3, v28.h[7]',
    'str w3, [x2, #64]',              # 0x15
    'uabdl v29.8h, v26.8b, v27.8b',
    'umov w3, v29.h[0]',
    'str w3, [x2, #68]',              # 0x0b
    'mov x0, #1',
    'dup v1.2d, x0',
    'mov w0, #2',
    'dup v2.2s, w0',
    'mov w1, #3',
    'dup v3.2s, w1',
    'smlal v1.2d, v2.2s, v3.2s',
    'umov x3, v1.d[0]',
    'str x3, [x2, #72]',              # 1 + 6
    'mov w0, #0x10',
    'dup v4.16b, w0',
    'mov w1, #6',
    'dup v5.16b, w1',
    'uhadd v6.16b, v4.16b, v5.16b',
    'umov w3, v6.b[15]',
    'str w3, [x2, #80]',              # 0x0b
    'shll v7.8h, v26.8b, #8',
    'umov w3, v7.h[0]',
    'str w3, [x2, #84]',              # 0x300
    'movz w0, #0',
    'mov w1, #0x61',
    'crc32b w0, w0, w1',
    'str w0, [x2, #88]',              # crc32 of "a" from zero (zlib agrees)
    'movz x0, #0',
    'ret',
]


# A fifth program: SIMD NEON bitwise & integer operations (mvn, bsl, mneg, csetm)
VECTOR_MORE = [
    'mov x4, #3',
    'mov x5, #4',
    'mneg x3, x4, x5',
    'cmp x4, #3',
    'csetm x6, eq',
    'mvn v0.16b, v1.16b',
    'bsl v0.16b, v1.16b, v2.16b',
    'str x3, [x2]',
    'str x6, [x2, #8]',
    'movz x0, #0',
    'ret',
]


def assemble(lines):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        asm = tmp / 'a.s'
        asm.write_text('.arch armv8-a+crypto+crc\n.text\n' + '\n'.join(lines) + '\n',
                       encoding='utf-8')
        obj = tmp / 'a.o'
        p = subprocess.run([AS, '-o', str(obj), str(asm)], capture_output=True, text=True)
        if p.returncode != 0:
            raise RuntimeError('as failed: ' + p.stderr)
        p = subprocess.run([OBJDUMP, '-d', str(obj)], capture_output=True, text=True)
        words = []
        for line in p.stdout.splitlines():
            line = line.strip()
            if not line or ':' not in line:
                continue
            _, _, rest = line.partition(':')
            parts = rest.split()
            if len(parts) >= 2:
                try:
                    words.append(int(parts[0], 16))
                except ValueError:
                    continue
        return words


def check_many(name, program, expects):
    """Lift a program, compile it, run it and check several values it stored."""
    words = assemble(program)
    print('%s: assembled %d instructions' % (name, len(words)))

    lifter = Lifter()
    fn = lifter.lift_function(0x1000, words)
    if not fn.ok:
        print('  the lifter reported unsupported instructions: %s' % fn.unsupported)
        return False
    c = lifter.render(fn)
    print(c)
    print()

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / 'runtime.h').write_text((HERE / 'runtime.h').read_text(encoding='utf-8'), encoding='utf-8')
        # the values are checked as bytes, so a value that is written in the upper
        # half of a word can be checked too
        checks = '\n'.join(
            '    if (((unsigned char *)mem)[%d] != %d) { '
            'printf("byte %%d is %%u, it should be %d\\n", %d, '
            '(unsigned int)((unsigned char *)mem)[%d]); bad++; }'
            % (i, v & 0xff, v, i, i)
            for i, v in expects)
        (tmp / 'lifted.c').write_text(
            '#include "runtime.h"\n#include <stdio.h>\n\n'
            'void svc_0(Ctx *c) { (void)c; }\n'
            'void call_at(void *ctx, uint64_t address) { (void)ctx; (void)address; }\n'
            'void call_indirect(void *ctx, uint64_t target) { (void)ctx; (void)target; }\n'
            'void guest_bad_call(uint64_t address) { (void)address; }\n\n'
            + c + '\n\n'
            'int main(void) {\n'
            '    Ctx c;\n'
            '    uint64_t mem[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};\n'
            '    int bad = 0;\n'
            '    c.x[2] = (uint64_t)(uintptr_t)mem;\n'
            '    f_1000(&c);\n'
            + checks + '\n'
            '    printf("stored=%llu,%llu\\n", (unsigned long long)mem[0], '
            '(unsigned long long)mem[1]);\n'
            '    return bad ? 1 : 0;\n'
            '}\n', encoding='utf-8')
        exe = tmp / 'lifted.exe'
        p = subprocess.run([CLANG, '-std=c11', '-Wall', '-Wextra', '-Wno-unused-parameter',
                            '-I', str(HERE), str(tmp / 'lifted.c'),
                            str(HERE / 'memory.c'), '-o', str(exe)],
                           capture_output=True, text=True)
        if p.returncode != 0:
            print('  the C does not compile:')
            print(p.stderr[:1500])
            return False
        p = subprocess.run([str(exe)], capture_output=True, text=True)
        print('  the program says: %s' % p.stdout.strip())
        if p.returncode != 0:
            return False
        return True


def check(name, program, expect, mem_index=0):
    """Lift a program, compile it, run it and check the value it stored."""
    words = assemble(program)
    print('%s: assembled %d instructions' % (name, len(words)))

    lifter = Lifter()
    fn = lifter.lift_function(0x1000, words)
    if not fn.ok:
        print('  the lifter reported unsupported instructions: %s' % fn.unsupported)
        return False
    c = lifter.render(fn)
    if name != 'the first program':
        print(c)
        print()

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / 'runtime.h').write_text((HERE / 'runtime.h').read_text(encoding='utf-8'), encoding='utf-8')
        (tmp / 'lifted.c').write_text(
            '#include "runtime.h"\n#include <stdio.h>\n\n'
            'void svc_0(Ctx *c) { (void)c; }\n'
            'void call_at(void *ctx, uint64_t address) { (void)ctx; (void)address; }\n'
            'void call_indirect(void *ctx, uint64_t target) { (void)ctx; (void)target; }\n'
            'void guest_bad_call(uint64_t address) { (void)address; }\n\n'
            + c + '\n\n'
            'int main(void) {\n'
            '    Ctx c;\n'
            '    uint64_t mem[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};\n'
            '    c.x[2] = (uint64_t)(uintptr_t)mem;\n'
            '    f_1000(&c);\n'
            '    printf("stored=%llu\\n", (unsigned long long)mem[INDEX]);\n'
            '    return mem[INDEX] == EXPECT ? 0 : 1;\n'
            '}\n', encoding='utf-8')
        text = (tmp / 'lifted.c').read_text(encoding='utf-8')
        text = text.replace('INDEX', str(mem_index)).replace('EXPECT', str(expect))
        (tmp / 'lifted.c').write_text(text, encoding='utf-8')
        exe = tmp / 'lifted.exe'
        p = subprocess.run([CLANG, '-std=c11', '-Wall', '-Wextra', '-Wno-unused-parameter',
                            '-I', str(HERE), str(tmp / 'lifted.c'),
                            str(HERE / 'memory.c'), '-o', str(exe)],
                           capture_output=True, text=True)
        if p.returncode != 0:
            print('  the lifted C did not compile:\n%s' % (p.stdout + p.stderr))
            return False
        if p.stderr.strip():
            print('  compiler warnings:\n%s' % p.stderr)
        p = subprocess.run([str(exe)], capture_output=True, text=True)
        print('  the program says: %s' % p.stdout.strip())
        if p.returncode != 0:
            print('  the program exited with %d' % p.returncode)
            return False
    return True


def main():
    ok = True
    ok &= check('the first program', PROGRAM, 13)
    ok &= check('the loop', LOOP, 15)
    ok &= check('the float', FLOAT, 4)
    # the first value is the lane 0 of v0 (3), the second is the lane 0 of v2,
    # which holds 9.0f, so its bits are what is stored
    ok &= check_many('the vectors', VECTOR,
                     [(0, 3), (4, 6), (8, 6)])
    ok &= check_many('the float lanes', VECTOR_FLOAT,
                     [(0, 0x00), (1, 0x00), (2, 0x40), (3, 0x40),
                      (4, 0x00), (5, 0x00), (6, 0x40), (7, 0x40)])
    ok &= check_many('the lane forms', SIMD_LANES,
                     [(0, 0x08), (1, 0x08), (8, 4),
                      (16, 0x40), (17, 0x23), (18, 0x81), (19, 0x67), (24, 1),
                      (32, 0x08), (33, 0x08), (40, 4),
                      (48, 0x00), (49, 0x00), (50, 0x40), (51, 0x40)])
    ok &= check_many('the SIMD/NEON operations', VECTOR_MORE,
                     [(0, 0xf4), (1, 0xff), (8, 0xff), (9, 0xff)])
    ok &= check_many('the SDK vector forms', SDK_SIMD,
                     [(0, 0xff), (4, 0x0b), (8, 8), (12, 0x11),
                      (16, 0xff), (17, 0xff), (18, 0xff), (19, 0xff), (20, 9),
                      (24, 6), (25, 0), (32, 6), (33, 0),
                      (40, 0), (41, 0), (42, 0), (43, 0x90),
                      (54, 0xf8), (55, 0x3f), (56, 0x63), (60, 0x02),
                      (64, 0x15), (68, 0x0b), (72, 7), (80, 0x0b),
                      (84, 0x00), (85, 0x10),
                      (88, 0xce), (89, 0x51), (90, 0xb5), (91, 0x3a)])
    if ok:
        print()
        print('the lifted code compiles and computes the right values')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
