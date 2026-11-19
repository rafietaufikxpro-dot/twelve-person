"""Check that the stub defines exactly the symbols the game imports.

The game asks the runtime for a set of symbols by their mangled names. The stub has
to define all of them, or the game will not link; and it should not define anything
the game does not ask for, or a mistake in the reader of the imports goes unnoticed.

The check is done with the toolchain's own tools: the symbols the game imports are
read from the modules, the symbols the stub defines are read from the object file
that was compiled from it, and the two sets are compared.

Run: python tools/sdk/check_stubs.py
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))

from imports import all_modules

NM = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-nm.exe'
# the object file is compiled for the target, so the toolchain's own nm can read it
OBJECT = Path(r'D:/Games/onetwoswitch-recomp/build/nn_stubs_a64.o')


def defined_symbols():
    """The symbols the stub's object file defines."""
    p = subprocess.run([NM, '-g', '--defined-only', str(OBJECT)],
                       capture_output=True, text=True)
    out = set()
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[1] in ('T', 'D', 'B', 'R', 'W'):
            out.add(parts[2])
    return out


def main():
    wanted = set()
    for name, module in all_modules():
        for entry in module.imports():
            wanted.add(entry[0])

    # the symbols of the SDK namespaces are the ones the stub is for, and so are
    # the symbols that are not C++ (the C API of the SDK and the loader of NVN)
    sdk = {s for s in wanted
           if s.startswith('_ZN2nn') or s.startswith('_ZN3nn') or not s.startswith('_Z')}
    sdk.discard('nnMain')
    # the C library the host already has is not stubbed
    libc = set(Path(r'D:/Games/onetwoswitch-recomp/config/libc_symbols.txt')
               .read_text(encoding='utf-8').split())
    sdk -= libc

    have = defined_symbols()
    stub = {s for s in have
            if s.startswith('_ZN2nn') or s.startswith('_ZN3nn') or not s.startswith('_Z')}

    missing = sorted(sdk - stub)
    extra = sorted(stub - sdk)

    print('the game imports %d symbols' % len(wanted))
    print('of those, %d are from the SDK' % len(sdk))
    print('the stub defines %d symbols from the SDK' % len(stub))
    print()
    if missing:
        print('%d symbols are missing:' % len(missing))
        for symbol in missing[:40]:
            print('  %s' % symbol)
    else:
        print('every symbol the game imports is defined')
    if extra:
        print()
        print('%d symbols are defined that the game does not import:' % len(extra))
        for symbol in extra[:20]:
            print('  %s' % symbol)

    return 1 if missing else 0


if __name__ == '__main__':
    sys.exit(main())
