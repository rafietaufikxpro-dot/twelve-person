"""Make the header with the names of NVN the game asks for.

The names are read from the game's own strings, in every module, so the list is what
the game really uses. The header is a table of the names, which the runtime gives
out one by one when the game asks for them.

Run: python tools/nvn/make_names.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
STRINGS = ROOT / 'build' / 'ghidra_out'
OUT = ROOT / 'runtime' / 'nvn' / 'nvn_names.h'


def main():
    names = set()
    if STRINGS.is_dir():
        for path in STRINGS.glob('*-strings.tsv'):
            for line in path.read_text(encoding='utf-8', errors='replace').splitlines():
                parts = line.split('\t')
                if len(parts) < 3:
                    continue
                for name in re.findall(r'\bnvn[A-Z][A-Za-z0-9]{2,}', parts[2]):
                    names.add(name)

    if not names:
        print('no names were found in %s' % STRINGS)
        return 1

    names = sorted(names)
    out = ['/* The names of NVN the game asks for.',
           ' *',
           " * They were read from the game's own strings, so this is what the game really",
           ' * uses. The file is made by tools/nvn/make_names.py',
           ' */',
           '#ifndef NVN_NAMES_H',
           '#define NVN_NAMES_H',
           '',
           '#define NVN_NAME_COUNT %d' % len(names),
           '',
           'static const char *const nvn_names[NVN_NAME_COUNT] = {']
    for name in names:
        out.append('    "%s",' % name)
    out.append('};')
    out.append('')
    out.append('#endif /* NVN_NAMES_H */')

    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text('\n'.join(out) + '\n', encoding='utf-8')
    print('wrote %s (%d names)' % (OUT, len(names)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
