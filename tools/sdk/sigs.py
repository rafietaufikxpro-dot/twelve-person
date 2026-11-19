"""Work out the signature of every SDK function the game imports.

Two sources are put together:
  - the mangled name, which says the namespace, the class and the types of the
    arguments, and
  - the call sites in the game, which say how many arguments the function is called
    with.

The number of arguments from the call sites tells which of the types in the name is
the return type: a function that gives something back has one more type than it has
arguments.

Run: python tools/sdk/sigs.py [--ns nn::os]
"""
import argparse
import collections
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE.parent / 'lifter'))

from callsites import calls_in_module
from demangle import demangle as read_symbol
from imports import all_modules
from imports import demangle as split_name

ELF_DIR = Path(r'D:/Games/onetwoswitch-recomp/build/elf')


def argument_counts():
    """The largest number of arguments each call target was seen with."""
    counts = collections.Counter()
    for elf in sorted(ELF_DIR.glob('*.elf')):
        try:
            for at, target, args in calls_in_module(elf):
                counts[target] = max(counts[target], args)
        except Exception:
            continue
    return counts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--ns', default='', help='only the namespaces that start with this')
    ap.add_argument('--counts', action='store_true',
                    help='read the call sites again, which takes a while')
    args = ap.parse_args()
    print('the symbols are read from config/sdk_symbols.tsv', file=sys.stderr)

    wanted = set()
    for name, module in all_modules():
        for entry in module.imports():
            wanted.add(entry[0])

    counts = {}
    cache = Path(r'D:/Games/onetwoswitch-recomp/build/argcounts.txt')
    if args.counts or not cache.exists():
        print('reading the call sites, this takes a while...')
        counts = argument_counts()
        cache.write_text(''.join('%d %d\n' % kv for kv in sorted(counts.items())),
                         encoding='utf-8')
    else:
        for line in cache.read_text(encoding='utf-8').splitlines():
            target, n = line.split()
            counts[int(target)] = int(n)

    rows = []
    for symbol in sorted(wanted):
        parts = split_name(symbol)
        if not parts:
            continue
        ns, cls, meth = parts
        if args.ns and not ('%s::%s' % (ns, cls)).startswith(args.ns):
            continue
        info = read_symbol(symbol)
        if not info:
            rows.append((symbol, meth, '?', '?', '?'))
            continue
        name, ret, types = info
        rows.append((symbol, meth, ret, ','.join(types), len(types)))

    print('%d symbols' % len(rows))
    print()
    for symbol, meth, ret, types, n in rows:
        print('%s\\t%s\\t%s\\t%s' % (symbol, meth, ret, types))


if __name__ == '__main__':
    main()
