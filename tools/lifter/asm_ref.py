"""Print the encoding of each instruction form, to check the decoder against the assembler.

Uses the devkitPro aarch64 assembler (aarch64-none-elf-as) and objdump, so the words come
from a real assembler, not from my reading of the ARM ARM.

Run: python tools/lifter/asm_ref.py
"""
import subprocess
import sys
import tempfile
from pathlib import Path

AS = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-as.exe'
OBJDUMP = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-objdump.exe'

# (instruction, expected mnemonic)
PROGRAMS = {
    'add_imm': ['add x0, x1, #1', 'add x0, x1, #0x1000', 'sub x2, x3, #5',
                'add w0, w1, #1', 'sub w2, w3, #5', 'add x0, x1, #0'],
    'ldr_str': ['ldr x0, [x1, #8]', 'str x0, [x1, #16]', 'ldr w0, [x1, #4]',
                'ldr x0, [x1, x2]', 'str x0, [x1, x2]', 'stp x0, x1, [x2, #16]',
                'ldp x0, x1, [x2], #16', 'ldr x0, [x1, #8]!', 'ldrb w0, [x1, #4]',
                'strb w0, [x1, #4]', 'ldrh w0, [x1, #4]', 'ldrsh x0, [x1, #2]'],
    'branch': ['bl label', 'b label', 'ret', 'b.eq label', 'b.ne label',
               'cbz x0, label', 'cbnz w0, label', 'tbz w0, #3, label',
               'tbnz x0, #5, label', 'br x0', 'blr x0'],
    'logic': ['movz x0, #0x1234', 'movn x0, #0xff', 'movk x0, #0x55, lsl #16',
              'orr x0, x1, #0xff', 'and x0, x1, #0xff', 'eor x0, x1, #0xff',
              'ands x0, x1, #0xff'],
    'reg': ['add x0, x1, x2', 'sub x0, x1, x2', 'add w0, w1, w2',
            'add x0, x1, x2, lsl #3', 'sub x0, x1, x2, lsr #4'],
    'pc': ['adr x0, label', 'adrp x0, label', 'ldr x0, label', 'nop'],
    'sys': ['svc #0', 'brk #0'],
}

GROUPS = {
    'move_wide': ['movn w0, #0xff', 'movn x0, #0xff',
                  'movz w0, #0x1234', 'movz x0, #0x1234',
                  'movk w0, #0x55', 'movk x0, #0x55',
                  'movk x0, #0x55, lsl #16', 'movk x0, #0x55, lsl #32'],
    'shift_imm': ['add x0, x1, x2, lsl #0', 'add x0, x1, x2, lsl #1',
                  'add x0, x1, x2, lsl #63', 'add x0, x1, x2, lsr #0',
                  'add x0, x1, x2, lsr #1', 'add x0, x1, x2, lsr #63',
                  'add x0, x1, x2, asr #1', 'add x0, x1, x2, ror #1'],
    'branch_bits': ['cbz w0, l', 'cbz x0, l', 'cbnz w0, l', 'cbnz x0, l',
                    'tbz w0, #0, l', 'tbz w0, #31, l', 'tbz x0, #32, l',
                    'tbz x0, #63, l'],
    'loadstore': ['ldrb w0, [x1]', 'ldrh w0, [x1]', 'ldr w0, [x1]',
                  'ldr x0, [x1]', 'ldrsw x0, [x1]', 'ldrsh x0, [x1]',
                  'ldrsb x0, [x1]', 'ldrsh w0, [x1]', 'ldrb w0, [x1, #1]'],
    'misc': ['nop', 'ret', 'brk #0', 'svc #0', 'adr x0, l', 'adrp x0, l'],
}


def assemble(lines):
    """Assemble the lines and return (word, mnemonic) per instruction."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        asm = tmp / 'a.s'
        asm.write_text('.text\n' + '\n'.join(lines) + '\n', encoding='utf-8')
        obj = tmp / 'a.o'
        p = subprocess.run([AS, '-o', str(obj), str(asm)], capture_output=True, text=True)
        if p.returncode != 0:
            raise RuntimeError('as failed: ' + p.stderr)
        p = subprocess.run([OBJDUMP, '-d', str(obj)], capture_output=True, text=True)
        out = []
        for line in p.stdout.splitlines():
            line = line.strip()
            if not line or ':' not in line:
                continue
            head, _, rest = line.partition(':')
            parts = rest.split()
            # objdump prints "   0:\t91000420\tadd\tx0, x1, #0x1"
            if len(parts) >= 2:
                try:
                    word = int(parts[0], 16)
                except ValueError:
                    continue
                out.append((word, ' '.join(parts[1:])))
        return out


def main():
    for name, lines in sorted(list(PROGRAMS.items()) + list(GROUPS.items())):
        print('== %s' % name)
        try:
            got = assemble(lines)
        except RuntimeError as e:
            print('   %s' % e)
            continue
        for (word, text), src in zip(got, lines):
            print('   0x%08x  %-32s   %s' % (word, src, text))
        if len(got) != len(lines):
            print('   (%d of %d instructions)' % (len(got), len(lines)))
        print()


if __name__ == '__main__':
    sys.exit(main())
