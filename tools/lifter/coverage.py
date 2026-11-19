"""Try to lift a real module and report how much of it the lifter covers.

This measures the lifter, not the game: the words come from the user's own dump, but
nothing about the game's code is written out. The report says which instruction forms
are still missing and how often they occur, so the next lifter step is chosen from data.

Usage:
    python tools/lifter/coverage.py <elf> [--limit N]
"""
import argparse
import collections
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))

from decode_cs import Unsupported, get_decoder
from lift import Lifter

sys.path.insert(0, str(HERE.parent.parent))
from nro import Nro


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('elf')
    ap.add_argument('--limit', type=int, default=0, help='only look at the first N words')
    args = ap.parse_args()

    d = Path(args.elf).read_bytes()
    decoder = get_decoder()
    lifter = Lifter()

    from nso2elf import OFF
    text_off, text_size = _text_section(d)

    # The instruction stream is the function bodies, not the whole .text: the code and
    # the data live side by side there. The function starts come from the module's
    # .eh_frame_hdr, which the dump's NRO reader can find.
    starts = _function_starts(args.elf, d, text_off)
    if not starts:
        print('no function list for %s' % args.elf)
        return 1

    # Each function runs from its start to its ret, but a function that ends in a tail
    # call has no ret; it stops where the next function begins, so no instruction is
    # counted twice.
    words = []
    starts = sorted(set(starts))
    for n, start in enumerate(starts):
        limit = starts[n + 1] if n + 1 < len(starts) else text_size
        i = start
        while i < limit:
            w = struct.unpack_from('<I', d, text_off + i)[0]
            words.append((i, w))
            if w == 0xd65f03c0:      # ret: the usual end of a function
                break
            i += 4
            if args.limit and len(words) >= args.limit:
                break
        if args.limit and len(words) >= args.limit:
            break

    decoded = 0
    unsupported = collections.Counter()
    examples = {}
    for at, word in words:
        try:
            ins = decoder.decode(word, at)
        except Unsupported as e:
            key = str(e).split("'")[1] if "'" in str(e) else str(e)
            unsupported[key] += 1
            examples.setdefault(key, at)
            continue
        decoded += 1
        fn = lifter.lift_function(at, [word])
        if not fn.ok:
            key = 'lift: ' + (fn.unsupported[0][1].split("'")[1]
                              if "'" in fn.unsupported[0][1] else fn.unsupported[0][1])
            unsupported[key] += 1
            examples.setdefault(key, at)

    total = len(words)
    print('%s: %d instructions' % (Path(args.elf).name, total))
    print('decoded %d (%.1f%%), lifted without complaint %d (%.1f%%)'
          % (decoded, 100.0 * decoded / total,
             decoded - sum(v for k, v in unsupported.items() if k.startswith('lift:')),
             100.0 * (decoded - sum(v for k, v in unsupported.items() if k.startswith('lift:'))) / total))
    print()
    print('forms still missing (by how often they occur):')
    for name, count in unsupported.most_common(25):
        print('  %-28s %6d  first at 0x%x' % (name, count, examples[name]))


def _function_starts(elf_path, d, text_off):
    """The function starts of the module this ELF was built from."""
    # the ELF sits next to the module it came from; the module knows its own functions
    name = Path(elf_path).stem
    dump = Path(elf_path).parents[2] / 'game_data'
    nro_dir = dump / 'romfs' / 'nro' / 'NX_Release'
    if nro_dir.is_dir():
        p = nro_dir / (name + '.nro')
        if p.exists():
            return Nro(p).eh_frame_functions()
    exefs = dump / 'exefs'
    if exefs.is_dir():
        p = exefs / name
        if p.exists():
            from probe_dump import Nso
            n = Nso(p)
            # the .eh_frame_hdr of an NSO: its functions are the FDE starts
            return _eh_frame_functions(n.image, n.eh_start)
    return []


def _eh_frame_functions(img, hdr):
    """The function starts listed in a .eh_frame_hdr."""
    from nro import read_encoded
    if not hdr or hdr + 4 >= len(img):
        return []
    _, ptr_enc, cnt_enc, tbl_enc = img[hdr:hdr + 4]
    off = hdr + 4
    _, sz = read_encoded(img, off, ptr_enc, hdr)
    off += sz
    count, sz = read_encoded(img, off, cnt_enc, hdr)
    off += sz
    starts = []
    for _ in range(count):
        loc, sz = read_encoded(img, off, tbl_enc, hdr)
        off += sz
        _, sz = read_encoded(img, off, tbl_enc, hdr)
        off += sz
        starts.append(loc)
    return starts


def _text_section(d):
    """The .text section's file offset and size, read from the section table."""
    e_shoff = struct.unpack_from('<Q', d, 40)[0]
    e_shentsize = struct.unpack_from('<H', d, 58)[0]
    e_shnum = struct.unpack_from('<H', d, 60)[0]
    e_shstrndx = struct.unpack_from('<H', d, 62)[0]
    str_off = struct.unpack_from('<Q', d, e_shoff + e_shstrndx * e_shentsize + 24)[0]
    for i in range(e_shnum):
        o = e_shoff + i * e_shentsize
        name_off = struct.unpack_from('<I', d, o)[0]
        end = d.index(b'\0', str_off + name_off)
        name = d[str_off + name_off:end].decode('latin-1')
        if name == '.text':
            offset = struct.unpack_from('<Q', d, o + 24)[0]
            size = struct.unpack_from('<Q', d, o + 32)[0]
            return offset, size
    raise SystemExit('no .text section in %s' % d)


if __name__ == '__main__':
    sys.exit(main())
