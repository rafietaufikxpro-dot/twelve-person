"""Look at how the decoder reads the load and store forms that change the base.

A load or a store can change the register it reads the address from: the form
before the access (`ldr x0, [x1, #8]!`) and the form after it
(`ldr x0, [x1], #8`). The words come from the real assembler, not from the dump.

Usage:
    python tools/lifter/probe_writeback.py
"""
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from asm_ref import assemble
from decode_cs import get_decoder

PROGRAMS = [
    'ldr x8, [x20], #8',        # after: the base takes the address plus the step
    'ldr x8, [x20, #8]!',       # before: the base takes the address
    'str x9, [x20], #16',
    'str x9, [x20, #16]!',
    'ldrb w8, [x20], #1',
    'ldrb w8, [x20, #1]!',
    'ldr x8, [x20, #8]',        # without a change of the base
    'ldr x8, [x20, x21]',
    'ldp x0, x1, [x2], #16',
]


def main():
    decoder = get_decoder()
    for line in PROGRAMS:
        got = assemble([line])
        if not got:
            print('%-24s the assembler gave nothing' % line)
            continue
        word, text = got[0]
        try:
            ins = decoder.decode(word, 0x1000)
        except Exception as e:
            print('%-24s 0x%08x  the decoder does not know it: %s'
                  % (line, word, e))
            continue
        print('%-24s 0x%08x  %-10s writeback=%-6r imm=%-5s rn=%s'
              % (line, word, ins.mnemonic, ins.writeback, ins.imm, ins.rn))


if __name__ == '__main__':
    main()
