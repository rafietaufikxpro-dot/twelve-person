"""Collect the SDK functions the game needs, and group them by namespace.

The imports of the game modules are C++ symbols, mangled by the Itanium ABI: the
name says the namespace and the class. This reads them all and groups them, so the
runtime can be written against the list of what is really called.

The symbol names are read from the user's own dump; nothing about the game's code is
written out, only the counts and the names of the functions it asks the SDK for.

Run: python tools/sdk/imports.py
"""
import collections
import os
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE.parent.parent / 'tools'))

from nro import Nro
from probe_dump import Nso

GAME = Path(r'D:/Games/onetwoswitch-recomp/game_data')

# The Itanium mangling: _ZN followed by a chain of length-prefixed names, then the
# end of the name and the rest of the symbol. The names are the namespace, the class
# and the function, in that order.
def demangle(name):
    """The namespace, the class and the function of a mangled symbol, or None.

    The name is read the way the ABI writes it: each part comes with its length in
    front of it, and the chain ends when the length is zero.
    """
    if not name.startswith('_ZN'):
        return None
    i = 3
    parts = []
    while i < len(name):
        # the length is a number in decimal
        j = i
        while j < len(name) and name[j].isdigit():
            j += 1
        if j == i:
            break
        length = int(name[i:j])
        if length == 0:
            i = j
            break
        if j + length > len(name):
            return None
        parts.append(name[j:j + length])
        i = j + length
        # a nested name has a digit for each extra level
        if i < len(name) and name[i].isdigit():
            continue
        break
    if len(parts) < 2:
        return None
    if len(parts) == 2:
        return parts[0], '', parts[1]
    return parts[0], parts[1], parts[2]


def all_modules():
    """The modules of the game: the ExeFS ones and the NRO ones."""
    out = []
    exefs = GAME / 'exefs'
    if exefs.is_dir():
        for p in sorted(exefs.iterdir()):
            if p.suffix == '.npdm':
                continue
            out.append((p.name, Nso(p)))
    nro_dir = GAME / 'romfs' / 'nro' / 'NX_Release'
    if nro_dir.is_dir():
        for p in sorted(nro_dir.glob('*.nro')):
            out.append((p.stem, Nro(p)))
    return out


def main():
    modules = all_modules()
    if os.environ.get('MANGLED'):
        # the mangled names, so the runtime can define the symbols the game asks for
        wanted = set()
        for name, module in modules:
            for entry in module.imports():
                wanted.add(entry[0])
        for symbol in sorted(wanted):
            parts = demangle(symbol)
            if not parts:
                continue
            ns, cls, meth = parts
            print('%s\t%s\t%s' % (symbol, ns, meth))
        return
    wanted = collections.Counter()      # the symbol, and how many modules want it
    demangled = {}                      # the symbol, and its namespace and class
    by_namespace = collections.Counter()  # the namespace, and how many functions
    plain = collections.Counter()       # the C symbols

    for name, module in modules:
        for entry in module.imports():
            symbol = entry[0]
            wanted[symbol] += 1
            parts = demangle(symbol)
            if parts:
                ns, cls, meth = parts
                demangled[symbol] = parts
                by_namespace['%s::%s' % (ns, cls)] += 1
            else:
                plain[symbol] += 1

    print('%d modules' % len(modules))
    print('%d distinct symbols are imported' % len(wanted))
    print()
    print('the SDK namespaces (nn::), by how many functions:')
    sdk = [(ns, c) for ns, c in by_namespace.items() if ns.startswith('nn::')]
    for ns, count in sorted(sdk, key=lambda kv: -kv[1]):
        print('  %5d  %s' % (count, ns))
    print('  %5d  in %d namespaces' % (sum(c for _, c in sdk), len(sdk)))
    print()
    # the namespaces item 6 covers: memory, threads, mutexes and time
    for want in ('nn::os', 'nn::time', 'nn::mem', 'nn::lmem'):
        names = sorted(set('%s::%s' % (ns, meth)
                           for ns, cls, meth in demangled.values()
                           if '%s::%s' % (ns, cls) == want))
        print('--- %s: %d functions' % (want, len(names)))
        for n in names:
            print('      %s' % n)
    print()
    print('the namespaces the game uses, by how many functions:')
    for ns, count in by_namespace.most_common(12):
        print('  %5d  %s' % (count, ns))
    print()
    print()
    print('--- the modules that provide the SDK: what they export ---')
    for name, module in modules:
        exports = module.exports()
        sdk_exports = [e[0] for e in exports if 'nn' in e[0] or 'os' in e[0]]
        if sdk_exports:
            print('  %-12s %d exports, %d of them nn::' % (name, len(exports), len(sdk_exports)))
    print()
    if os.environ.get('SIGS'):
        # the name, the types and the number of arguments, for the SDK namespaces
        from demangle import demangle as read_symbol
        for symbol, (ns, cls, meth) in sorted(demangled.items()):
            if not ns.startswith('nn::'):
                continue
            info = read_symbol(symbol)
            if not info:
                print('%s\t%s' % (symbol, meth))
                continue
            name, ret, args = info
            print('%s\t%s\t%s\t%s' % (symbol, meth, ret, ','.join(args)))
        return

    print('the C symbols (not C++):')
    for symbol, count in plain.most_common(20):
        print('  %5d  %s' % (count, symbol))


if __name__ == '__main__':
    main()
