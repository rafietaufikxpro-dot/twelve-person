"""Look at one instruction of a module and say why the lifter does not take it.

The coverage report says which forms are missing, but not what they look like. This
script prints the instruction text and the error for the addresses given, so the
form can be recognised.

Usage:
    python tools/lifter/probe_form.py <elf> <address> [<address> ...]
"""
import argparse
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))

from decode_cs import Unsupported, get_decoder
from lift import Lifter


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('elf')
    ap.add_argument('addresses', nargs='+')
    args = ap.parse_args()

    d = Path(args.elf).read_bytes()
    decoder = get_decoder()
    lifter = Lifter()

    # the .text section: the instruction stream lives there
    from coverage import _text_section
    text_off, text_size = _text_section(d)

    for a in args.addresses:
        addr = int(a, 0)
        word = struct.unpack_from('<I', d, text_off + addr)[0]
        print('=== 0x%x: word 0x%08x' % (addr, word))
        try:
            ins = decoder.decode(word, addr)
        except Unsupported as e:
            print('  the decoder does not know it: %s' % e)
            continue
        print('  text:    %s' % ins.text)
        print('  fields:  width=%s fp_kind=%s fp_rd=%s fp_rn=%s fp_rm=%s '
              'fp_lane=%s fp_size=%s rd=%s rn=%s rm=%s imm=%s shift=%s' %
              (ins.width, ins.fp_kind, ins.fp_rd, ins.fp_rn, ins.fp_rm,
               ins.fp_lane, ins.fp_size, ins.rd, ins.rn, ins.rm, ins.imm,
               ins.shift))
        try:
            fn = lifter.lift_function(addr, [word])
        except Unsupported as e:
            print('  the lifter does not know it: %s' % e)
            continue
        if not fn.ok:
            for where, msg in fn.unsupported:
                print('  the lifter does not know it: %s' % msg)
        else:
            print('  the lifter takes it')


if __name__ == '__main__':
    main()
