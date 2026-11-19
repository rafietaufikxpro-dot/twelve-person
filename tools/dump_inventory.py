"""Collect the module inventory of the dump into one JSON file under config/.

What it records per module: build id, segment layout, symbol counts, the imports it needs
and (for the NRO game modules) the function starts found in .eh_frame_hdr. Nothing derived
from the game's code is written here, only addresses and names.
"""
import argparse
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))

from nro import Nro
from probe_dump import Nso


def nso_entry(path):
    n = Nso(path)
    return {
        'kind': 'nso',
        'file': path.name,
        'build_id': n.build_id,
        'size': n.size,
        'text': {'vaddr': n.text[0], 'size': n.text[1]},
        'rodata': {'vaddr': n.rodata[0], 'size': n.rodata[1]},
        'data': {'vaddr': n.data[0], 'size': n.data[1]},
        'bss_size': n.bss_size,
        'symbols': len(n.syms),
        'imports': len(n.imports()),
        'exports': len(n.exports()),
        'needed': n.needed,
        'eh_frame': [n.eh_start, n.eh_end],
    }


def nro_entry(path):
    n = Nro(path)
    funcs = n.eh_frame_functions()
    return {
        'kind': 'nro',
        'file': path.name,
        'module_id': n.module_id,
        'size': n.size,
        'segments': [{'file_offset': off, 'size': size} for off, size in n.segs],
        'bss_size': n.bss_size,
        'symbols': len(n.syms),
        'imports': len(n.imports()),
        'exports': len(n.exports()),
        'functions': len(funcs),
        'function_starts': funcs,
        'needed': n.needed,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--dump', default=str(ROOT / 'game_data'))
    ap.add_argument('--out', default=str(ROOT / 'config' / 'modules.json'))
    args = ap.parse_args()

    dump = Path(args.dump)
    out = {}
    out['exefs'] = {}
    for p in sorted((dump / 'exefs').iterdir()):
        if p.name == 'main.npdm' or not p.is_file():
            continue
        out['exefs'][p.name] = nso_entry(p)

    out['nro'] = {}
    nro_dir = dump / 'romfs' / 'nro' / 'NX_Release'
    if nro_dir.is_dir():
        for p in sorted(nro_dir.glob('*.nro')):
            out['nro'][p.stem] = nro_entry(p)

    dst = Path(args.out)
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text(json.dumps(out, indent=1) + '\n', encoding='utf-8')
    print('wrote %s (%d ExeFS modules, %d NRO modules)'
          % (dst, len(out['exefs']), len(out['nro'])))


if __name__ == '__main__':
    sys.exit(main())
