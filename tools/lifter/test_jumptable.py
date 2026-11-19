"""Test the jump table lifting: the program is written, lifted, compiled and run.

The test program is written in assembly by hand, in the pattern clang uses for a
dense switch: a bounds check, a table of byte offsets and a branch through the
anchor. No game code is used here, as the project rules require.

The program is run once per index, and the value it returns is checked against what
the assembly says it should be.

Run: python tools/lifter/test_jumptable.py
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))

from jump_table_test import assemble_jump_table, expected_values
from lift import Lifter
from jumptables import Image, TableFinder

AS = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-as.exe'
OBJDUMP = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-objdump.exe'
LINK = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-ld.exe'
CLANG = r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/llvm-mingw/bin/clang.exe'

BASE = 0x1000


def build_image(tmp):
    """Assemble and link the test program.

    The link matters: it resolves the relocation of the table, so the adrp in the
    program points at the table's real address.
    """
    source = tmp / 'a.s'
    source.write_text(assemble_jump_table(), encoding='utf-8')
    obj = tmp / 'a.o'
    p = subprocess.run([AS, '-o', str(obj), str(source)], capture_output=True, text=True)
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


def run(words, index, tmp):
    """Lift the program, compile it and run it with the given index."""
    # the jump table is found the same way the module pipeline finds it
    pairs = [(BASE + i * 4, w) for i, w in enumerate(words)]
    finder = TableFinder()
    tables = finder.find(pairs, BASE)
    if not tables:
        return None, 'no jump table found'

    table = tables[0]
    if os.environ.get('SHOW_C'):
        print('the words: %d, the addresses %s' % (
            len(words), [hex(BASE + i * 4) for i in range(len(words))]))
    if os.environ.get('SHOW_C'):
        print('the table: %r' % table)
        print('the reads: %s' % [hex(a) for a in table.reads])
    # the entries are read from the object file, where the table sits at a known spot
    entries = table_entries(tmp, table)
    if os.environ.get('SHOW_C'):
        print('the entries read: %s' % [hex(e) for e in entries])
    table.entries = entries
    table.count = len(entries)

    lifter = Lifter()
    fn = lifter.lift_function(BASE, words, {table.branch: table})
    if not fn.ok:
        return None, 'not lifted: %s' % fn.unsupported
    c = lifter.render(fn)

    (tmp / 'lifted.c').write_text(
        '#include "runtime.h"\n#include <stdio.h>\n\n'
        'void svc_0(Ctx *c) { (void)c; }\n'
        'void call_at(void *ctx, uint64_t a) { (void)ctx; (void)a; }\n'
        'void guest_bad_call(uint64_t a) { (void)a; }\n'
        'void call_indirect(void *ctx, uint64_t a) { (void)ctx; (void)a; }\n\n'
        + c + '\n\n'
        'int main(void) {\n'
        '    Ctx c;\n'
        '    c.x[8] = INDEX;\n'
        '    f_1000(&c);\n'
        '    printf("%llu\\n", (unsigned long long)c.x[0]);\n'
        '    return 0;\n'
        '}\n'.replace('INDEX', str(index)), encoding='utf-8')
    exe = tmp / 'lifted.exe'
    p = subprocess.run([CLANG, '-std=c11', '-Wall', '-Wextra', '-Wno-unused-parameter',
                        '-I', str(HERE), str(tmp / 'lifted.c'), '-o', str(exe)],
                       capture_output=True, text=True)
    if p.returncode != 0:
        return None, 'did not compile:\n' + p.stdout + p.stderr
    p = subprocess.run([str(exe)], capture_output=True, text=True)
    if os.environ.get('SHOW_C'):
        text = (tmp / 'lifted.c').read_text(encoding='utf-8')
        print(text[text.rindex('L_1040:'):text.index('int main')])
    if p.returncode != 0:
        return None, 'the program exited with %d: %s' % (p.returncode, p.stderr)
    if not p.stdout.strip():
        return None, 'the program printed nothing'
    return int(p.stdout.strip()), None


def table_entries(tmp, table):
    """The entries of the test program's table, read from the linked file.

    The table's address is known, so the bytes are read there; the file is a plain
    ELF, so the section that holds it is found first.
    """
    from jumptables import Image
    image = Image(tmp / 'a.elf')
    entries = []
    for i in range(16):
        value = image.read(table.base + i, 1)
        if value is None:
            break
        entries.append(table.anchor + value * table.scale)
    return entries


def main():
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        words, obj = build_image(tmp)
        print('assembled %d instructions' % len(words))

        expected = expected_values()
        for index, want in expected.items():
            got, why = run(words, index, tmp)
            if why:
                print('FAIL index %d: %s' % (index, why))
                failed += 1
                continue
            if got != want:
                print('FAIL index %d: got %r, wanted %r' % (index, got, want))
                failed += 1
                continue
            print('ok   index %d -> %d' % (index, got))

    print()
    print('%d cases, %d failed' % (len(expected), failed))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
