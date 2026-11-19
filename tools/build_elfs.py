"""Convert every module of the dump to ELF: the ExeFS NSOs and the NRO game modules.

Usage:
    python tools/build_elfs.py [--dump game_data] [--out build/elf]

The result is what Ghidra reads (tools/ghidra_export.py takes these files).
"""
import argparse
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--dump', default=str(ROOT / 'game_data'))
    ap.add_argument('--out', default=str(ROOT / 'build' / 'elf'))
    args = ap.parse_args()

    dump = Path(args.dump)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    py = sys.executable

    made = []

    # the ExeFS modules
    exefs = dump / 'exefs'
    for nso in sorted(exefs.iterdir()):
        if nso.name in ('main.npdm',) or not nso.is_file():
            continue
        dst = out / (nso.name + '.elf')
        p = subprocess.run([py, str(HERE / 'nso2elf.py'), str(nso), str(dst)],
                           capture_output=True, text=True, errors='replace')
        if p.returncode != 0:
            print('%s: FAILED\n%s' % (nso.name, p.stderr[-2000:]))
            continue
        made.append(dst)
        print(p.stdout.strip())

    # the NRO game modules
    nro_dir = dump / 'romfs' / 'nro' / 'NX_Release'
    if nro_dir.is_dir():
        for nro in sorted(nro_dir.glob('*.nro')):
            dst = out / (nro.stem + '.elf')
            p = subprocess.run([py, str(HERE / 'nro2elf.py'), str(nro), str(dst)],
                               capture_output=True, text=True, errors='replace')
            if p.returncode != 0:
                print('%s: FAILED\n%s' % (nro.name, p.stderr[-2000:]))
                continue
            made.append(dst)
            print(p.stdout.strip())

    print()
    print('%d ELF files in %s' % (len(made), out))
    return 0


if __name__ == '__main__':
    sys.exit(main())
