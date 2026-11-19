"""Count the indirect branches and the jump tables of every module.

The numbers say how much of the game's control flow the lifter now understands: a
jump table becomes a switch, and a call through a function pointer goes through the
runtime's dispatch table.

Run: python tools/lifter/probe_indirect_all.py
"""
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))

from coverage import _function_starts, _text_section
from decode_cs import Unsupported, get_decoder
from jumptables import Image, TableFinder

ELF_DIR = HERE.parents[1] / 'build' / 'elf'


def main():
    decoder = get_decoder()
    finder = TableFinder()
    total_br = total_blr = total_tables = 0
    total_functions = 0

    for elf in sorted(ELF_DIR.glob('*.elf')):
        d = elf.read_bytes()
        try:
            text_off, text_size = _text_section(d)
            starts = sorted(set(_function_starts(str(elf), d, text_off)))
        except Exception:
            print('%-14s could not be read' % elf.stem)
            continue

        br = blr = tables = 0
        for n, start in enumerate(starts):
            limit = starts[n + 1] if n + 1 < len(starts) else text_size
            words = []
            i = start
            while i < limit:
                w = struct.unpack_from('<I', d, text_off + i)[0]
                words.append((i, w))
                i += 4
            for at, w in words:
                try:
                    ins = decoder.decode(w, at)
                except Unsupported:
                    continue
                if ins.mnemonic == 'br':
                    br += 1
                elif ins.mnemonic == 'blr':
                    blr += 1
            tables += len(finder.find(words, start))

        total_br += br
        total_blr += blr
        total_tables += tables
        total_functions += len(starts)
        print('%-14s %5d functions  %5d br  %5d blr  %4d jump tables'
              % (elf.stem, len(starts), br, blr, tables))

    print()
    print('%d functions, %d br, %d blr, %d jump tables'
          % (total_functions, total_br, total_blr, total_tables))


if __name__ == '__main__':
    sys.exit(main())
