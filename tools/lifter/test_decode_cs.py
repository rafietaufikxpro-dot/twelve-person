"""Tests for the AArch64 decoder, on hand-written instruction words.

Every word below was produced by the aarch64 assembler (see asm_ref.py) for this test;
no game code is used, as the project rules require.

Run: python tools/lifter/test_decode_cs.py
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from decode_cs import Unsupported, decode

# (name, word, expected mnemonic, expected fields)
CASES = [
    ('add x0, x1, #1', 0x91000420, 'add', {'rd': 0, 'rn': 1, 'imm': 1, 'width': 64}),
    ('add x0, x1, #0x1000', 0x91400420, 'add', {'rd': 0, 'rn': 1, 'imm': 0x1000}),
    ('sub x2, x3, #5', 0xd1001462, 'sub', {'rd': 2, 'rn': 3, 'imm': 5}),
    ('add w0, w1, #1', 0x11000420, 'add', {'rd': 0, 'rn': 1, 'imm': 1, 'width': 32}),
    ('sub w2, w3, #5', 0x51001462, 'sub', {'rd': 2, 'rn': 3, 'imm': 5, 'width': 32}),

    ('ldr x0, [x1, #8]', 0xf9400420, 'ldr', {'rd': 0, 'rn': 1, 'imm': 8, 'memory': True, 'width': 64}),
    ('str x0, [x1, #16]', 0xf9000820, 'str', {'rd': 0, 'rn': 1, 'imm': 16, 'memory': True, 'width': 64}),
    ('ldr w0, [x1, #4]', 0xb9400420, 'ldr', {'rd': 0, 'rn': 1, 'imm': 4, 'memory': True, 'width': 32}),
    # the forms that change the register the address comes from
    ('ldr x0, [x1], #8', 0xf8408420, 'ldr', {'rd': 0, 'rn': 1, 'imm': 0, 'extra': 8,
                                             'writeback': 'post', 'memory': True}),
    ('ldr x0, [x1, #8]!', 0xf8408c20, 'ldr', {'rd': 0, 'rn': 1, 'imm': 8,
                                              'writeback': True, 'memory': True}),
    ('str x0, [x1], #16', 0xf8010420, 'str', {'rd': 0, 'rn': 1, 'imm': 0, 'extra': 16,
                                              'writeback': 'post', 'memory': True}),
    ('str x0, [x1, #16]!', 0xf8010c20, 'str', {'rd': 0, 'rn': 1, 'imm': 16,
                                               'writeback': True, 'memory': True}),
    ('stp x0, x1, [x2, #16]!', 0xa9810440, 'stp', {'rd': 0, 'rn': 2, 'rm': 1, 'imm': 16,
                                                  'writeback': True, 'memory': True}),
    ('ldr x0, [x1, x2]', 0xf8626820, 'ldr', {'rd': 0, 'rn': 1, 'rm': 2, 'memory': True}),
    ('str x0, [x1, x2]', 0xf8226820, 'str', {'rd': 0, 'rn': 1, 'rm': 2, 'memory': True}),
    ('stp x0, x1, [x2, #16]', 0xa9010440, 'stp', {'rd': 0, 'rn': 2, 'rm': 1, 'imm': 16, 'memory': True}),
    ('ldp x0, x1, [x2], #16', 0xa8c10440, 'ldp', {'rd': 0, 'rn': 2, 'rm': 1, 'imm': 0, 'extra': 16, 'writeback': 'post', 'memory': True}),
    # x29 and x30 are printed by Capstone as "fp" and "lr": the width has to come
    # from the register id, or a prologue's pair is read as two 32-bit accesses
    ('stp x29, x30, [sp, #-16]!', 0xa9bf7bfd, 'stp', {'rd': 29, 'rn': 31, 'rm': 30, 'imm': -16,
                                                     'width': 64, 'writeback': True, 'memory': True}),
    ('ldp x29, x30, [sp], #16', 0xa8c17bfd, 'ldp', {'rd': 29, 'rn': 31, 'rm': 30, 'imm': 0,
                                                   'extra': 16, 'width': 64, 'writeback': 'post',
                                                   'memory': True}),
    ('stp w29, w30, [sp, #-8]!', 0x29bf7bfd, 'stp', {'rd': 29, 'rn': 31, 'rm': 30, 'imm': -8,
                                                    'width': 32, 'writeback': True, 'memory': True}),
    ('ldp w29, w30, [sp], #8', 0x28c17bfd, 'ldp', {'rd': 29, 'rn': 31, 'rm': 30, 'imm': 0,
                                                  'extra': 8, 'width': 32, 'writeback': 'post',
                                                  'memory': True}),
    ('add x29, sp, #0x80', 0x910203fd, 'add', {'rd': 29, 'rn': 31, 'imm': 0x80, 'width': 64}),
    ('mov x29, sp', 0x910003fd, 'movreg', {'rd': 29, 'rm': 31, 'width': 64}),
    ('ldr x29, [x0]', 0xf940001d, 'ldr', {'rd': 29, 'rn': 0, 'width': 64, 'memory': True}),
    ('str x30, [x0]', 0xf900001e, 'str', {'rd': 30, 'rn': 0, 'width': 64, 'memory': True}),
    ('adrp x29, +0', 0x9000001d, 'adrp', {'rd': 29, 'width': 64}),
    ('cbz x29, +0', 0xb400001d, 'cbz', {'rd': 29, 'width': 64, 'target': 0}),
    ('ldrb w0, [x1, #4]', 0x39401020, 'ldrb', {'rd': 0, 'rn': 1, 'imm': 4, 'memory': True, 'mem_width': 8}),
    ('strb w0, [x1, #4]', 0x39001020, 'strb', {'rd': 0, 'rn': 1, 'imm': 4, 'memory': True, 'mem_width': 8}),
    ('ldrh w0, [x1, #4]', 0x79400820, 'ldrh', {'rd': 0, 'rn': 1, 'imm': 4, 'memory': True, 'mem_width': 16}),
    ('ldrsh x0, [x1, #2]', 0x79800420, 'ldrsh', {'rd': 0, 'rn': 1, 'imm': 2, 'memory': True, 'signed': True}),
    ('ldrsw x0, [x1]', 0xb9800020, 'ldrsw', {'rd': 0, 'rn': 1, 'memory': True, 'signed': True, 'width': 64}),

    ('bl +0', 0x94000000, 'bl', {'target': 0}),
    ('b +0', 0x14000000, 'b', {'target': 0}),
    ('ret', 0xd65f03c0, 'ret', {'rn': 30}),
    ('b.eq +0', 0x54000000, 'b.eq', {'cond': 0, 'target': 0}),
    ('b.ne +0', 0x54000001, 'b.ne', {'cond': 1, 'target': 0}),
    ('cbz x0, +0', 0xb4000000, 'cbz', {'rd': 0, 'target': 0, 'width': 64}),
    ('cbz w0, +0', 0x34000000, 'cbz', {'rd': 0, 'target': 0, 'width': 32}),
    ('cbnz w0, +0', 0x35000000, 'cbnz', {'rd': 0, 'target': 0, 'width': 32}),
    ('tbz w0, #3, +0', 0x36180000, 'tbz', {'rd': 0, 'imm': 3, 'target': 0}),
    ('tbz x0, #63, +0', 0xb6f80000, 'tbz', {'rd': 0, 'imm': 63, 'target': 0}),
    ('br x0', 0xd61f0000, 'br', {'rn': 0}),
    ('blr x0', 0xd63f0000, 'blr', {'rn': 0}),

    ('movz x0, #0x1234', 0xd2824680, 'movz', {'rd': 0, 'imm': 0x1234, 'shift': 0}),
    ('movn x0, #0xff', 0x92801fe0, 'movn', {'rd': 0, 'imm': 0xff}),
    ('movk x0, #0x55, lsl #16', 0xf2a00aa0, 'movk', {'rd': 0, 'imm': 0x55}),
    ('orr x0, x1, #0xff', 0xb2401c20, 'orr', {'rd': 0, 'rn': 1, 'imm': 0xff}),
    ('and x0, x1, #0xff', 0x92401c20, 'and', {'rd': 0, 'rn': 1, 'imm': 0xff}),
    ('eor x0, x1, #0xff', 0xd2401c20, 'eor', {'rd': 0, 'rn': 1, 'imm': 0xff}),
    ('ands x0, x1, #0xff', 0xf2401c20, 'ands', {'rd': 0, 'rn': 1, 'imm': 0xff}),

    ('add x0, x1, x2', 0x8b020020, 'add', {'rd': 0, 'rn': 1, 'rm': 2}),
    ('sub x0, x1, x2', 0xcb020020, 'sub', {'rd': 0, 'rn': 1, 'rm': 2}),
    ('add w0, w1, w2', 0x0b020020, 'add', {'rd': 0, 'rn': 1, 'rm': 2, 'width': 32}),
    ('add x0, x1, x2, lsl #3', 0x8b020c20, 'add', {'rd': 0, 'rn': 1, 'rm': 2, 'shift': 3}),
    ('sub x0, x1, x2, lsr #4', 0xcb421020, 'sub', {'rd': 0, 'rn': 1, 'rm': 2, 'shift': 4}),

    ('adr x0, +0', 0x10000000, 'adr', {'rd': 0}),
    ('adrp x0, +0', 0x90000000, 'adrp', {'rd': 0}),

    ('svc #0', 0xd4000001, 'svc', {'imm': 0}),
    ('brk #0', 0xd4200000, 'brk', {'imm': 0}),
    ('nop', 0xd503201f, 'nop', {}),
]


def run():
    failed = 0
    for name, word, mnemonic, fields in CASES:
        try:
            ins = decode(word)
        except Unsupported as e:
            print('FAIL %-32s decoder raised: %s' % (name, e))
            failed += 1
            continue
        if ins.mnemonic != mnemonic:
            print('FAIL %-32s mnemonic %r, expected %r' % (name, ins.mnemonic, mnemonic))
            failed += 1
            continue
        bad = []
        for k, v in fields.items():
            got = getattr(ins, k)
            if got != v:
                bad.append('%s=%r (expected %r)' % (k, got, v))
        if bad:
            print('FAIL %-32s %s' % (name, '; '.join(bad)))
            failed += 1
        else:
            print('ok   %-32s -> %s %s' % (name, ins.mnemonic, ins.text))

    print()
    print('%d cases, %d failed' % (len(CASES), failed))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(run())
