"""Lift a whole module: its functions, its jump tables and its indirect branches.

The jump tables are found first, because a branch through a table needs to know the
table before its function is lifted. The entries are read from the module image and
turned into the targets the switch goes to.

Run: python tools/lifter/lift_module.py <elf> [--out <file.c>] [--limit N]
"""
import argparse
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))

from coverage import _function_starts, _text_section
from decode_cs import Unsupported, get_decoder
from jumptables import Image, TableFinder
from lift import Lifter


def module_functions(elf_path):
    """The functions of a module: (entry address, the words of the function).

    A function runs from its entry to its ret, but a function that ends in a tail
    call has no ret; it stops where the next function begins.
    """
    elf = Path(elf_path)
    d = elf.read_bytes()
    text_off, text_size = _text_section(d)
    starts = sorted(set(_function_starts(str(elf), d, text_off)))

    functions = []
    for n, start in enumerate(starts):
        limit = starts[n + 1] if n + 1 < len(starts) else text_size
        # The function covers everything up to the next one, not just up to its first
        # ret: the case blocks of a jump table are laid out after the branch that
        # uses the table, each of them with its own ret.
        words = []
        i = start
        while i < limit:
            words.append(struct.unpack_from('<I', d, text_off + i)[0])
            i += 4
        functions.append((start, words))
    return functions, d, text_off, text_size


def find_tables(elf_path, functions, image):
    """The jump tables of every function, by the address of the branch that uses one."""
    finder = TableFinder()
    tables = {}
    for start, words in functions:
        pairs = [(start + i * 4, w) for i, w in enumerate(words)]
        for table in finder.find(pairs, start):
            _fill_table(table, image)
            if table.entries:
                tables[table.branch] = table
    return tables


def module_tables(elf_path):
    """The jump tables of a module, with their entries read."""
    functions, d, text_off, text_size = module_functions(elf_path)
    image = Image(elf_path)
    return find_tables(elf_path, functions, image), image


def _fill_table(table, image):
    """Read the entries of a table and work out where they point.

    The bounds check says how many entries there are; the entries that point outside
    the module's code mean the table ended earlier than that.
    """
    limit = table.count or 64
    entries = []
    for i in range(limit):
        value = image.read(table.base + i * (table.width // 8), table.width // 8)
        if value is None:
            break
        if table.anchor is not None:
            target = table.anchor + value * table.scale
        else:
            if value == 0:
                break
            target = value
        # a target outside the module's code means the table ended
        if image.offset_of(target) is None and not (0 < target < 0x200000):
            break
        entries.append(target)
    table.entries = entries
    table.count = len(entries)


def lift_module(elf_path, limit=0, entries=()):
    """The lifted C of a whole module, and what the lifter could not do.

    The output has the functions and, after them, the table that tells the runtime
    which function lives at which address.
    """
    functions, d, text_off, text_size = module_functions(elf_path)
    image = Image(elf_path)
    tables = find_tables(elf_path, functions, image)

    lifter = Lifter()
    out = []
    unsupported = []
    names = []
    lifted = []
    for start, words in functions:
        if limit and len(lifted) >= limit:
            break
        fn = lifter.lift_function(start, words, tables, entries)
        lifted.append(fn)
        names.append((start, fn.name))
        unsupported.extend(fn.unsupported)

    # Every function is declared first, because one can call another that comes
    # later, and a call can reach a function of another module.
    called = set()
    for fn in lifted:
        for target in fn.calls:
            if target is not None:
                called.add('f_%x' % target)
    own = set(fn.name for fn in lifted)
    for name in sorted(called - own):
        out.append('void %s(Ctx *c);' % name)
    for line in lifter.declarations(lifted):
        out.append(line)
    out.append('')
    for fn in lifted:
        out.append(lifter.render(fn))
        out.append('')

    # the table the runtime needs to find the functions by their address
    out.append('void register_module_%s(void)\n{' % Path(elf_path).stem)
    for fn in lifted:
        out.append('    dispatch_register(0x%x, %s);' % (fn.address, fn.name))
        # the range the body covers, so an address inside it can be entered too
        out.append('    dispatch_register_entry(0x%x, 0x%x, %s_at);'
                   % (fn.address, fn.address + fn.size, fn.name))
    out.append('}')

    return '\n\n'.join(out), unsupported, tables


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('elf', nargs='?')
    ap.add_argument('--out')
    ap.add_argument('--limit', type=int, default=0)
    ap.add_argument('--check', action='store_true',
                    help='compile the result, to see whether it is valid C')
    ap.add_argument('--all', action='store_true',
                    help='lift every module in the build directory and check each one')
    args = ap.parse_args()

    if args.all:
        return check_all(args.limit)
    if not args.elf:
        ap.error('an ELF file is needed, or --all')

    c, unsupported, tables = lift_module(args.elf, args.limit)
    if args.out:
        Path(args.out).write_text(c, encoding='utf-8')
        print('wrote %s (%d bytes)' % (args.out, len(c)))
    elif not args.check:
        print(c)
    print()
    print('%d jump tables, %d instructions not lifted' % (len(tables), len(unsupported)))

    if args.check:
        return check(c, args.out)
    return 0


def check_all(limit=0):
    """Lift every module and compile each one."""
    elf_dir = HERE.parents[1] / 'build' / 'elf'
    failed = 0
    total = 0
    for elf in sorted(elf_dir.glob('*.elf')):
        try:
            c, unsupported, tables = lift_module(str(elf), limit)
        except Exception as e:
            print('%-14s could not be lifted: %s' % (elf.stem, e))
            failed += 1
            continue
        total += 1
        ok = check(c, None, quiet=True)
        print('%-14s %8d bytes  %4d jump tables  %5d not lifted  %s'
              % (elf.stem, len(c), len(tables), len(unsupported),
                 'ok' if ok == 0 else 'FAILED'))
        if ok != 0:
            failed += 1
    print()
    print('%d modules, %d failed' % (total, failed))
    return 1 if failed else 0


def check(c, out_path, quiet=False):
    """Compile the lifted C, to see whether it is valid."""
    import subprocess
    import tempfile
    clang = r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/llvm-mingw/bin/clang.exe'
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / 'module.c').write_text(
            '#include "runtime.h"\n' + c + '\n', encoding='utf-8')
        p = subprocess.run([clang, '-std=c11', '-fsyntax-only',
                            '-I', str(HERE), str(tmp / 'module.c')],
                           capture_output=True, text=True)
        if p.returncode != 0:
            lines = p.stderr.splitlines()
            errors = [i for i, l in enumerate(lines) if 'error:' in l]
            if not quiet:
                print('the C does not compile: %d errors' % len(errors))
            for i in errors[:8 if not quiet else 2]:
                # the line the compiler points at, with the source
                print('   %s' % lines[i].strip())
                for j in range(i + 1, min(i + 4, len(lines))):
                    if '|' in lines[j]:
                        print('   %s' % lines[j].strip())
            return 1
        if not quiet:
            print('the C compiles')
    return 0


if __name__ == '__main__':
    sys.exit(main())
