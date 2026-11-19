"""Print Capstone's operand structure for a few instruction words, to get the fields right."""
import sys

import capstone
import capstone.arm64

WORDS = {
    'add x0, x1, #1': 0x91000420,
    'add x0, x1, #0x1000': 0x91400420,
    'ldr x0, [x1, #8]': 0xf9400420,
    'ldr w0, [x1, #4]': 0xb9400420,
    'ldp x0, x1, [x2], #16': 0xa8c10440,
    'ldp x0, x1, [x2, #16]': 0xa9010440,
    'b.eq +0': 0x54000000,
    'movz x0, #0x1234': 0xd2824680,
    'movn x0, #0xff': 0x92801fe0,
    'movk x0, #0x55, lsl #16': 0xf2a00aa0,
    'add x0, x1, x2, lsl #3': 0x8b020c20,
}

TYPES = {getattr(capstone.arm64, n): n for n in dir(capstone.arm64) if n.startswith('ARM64_OP_')}
SHIFTS = {getattr(capstone.arm64, n): n for n in dir(capstone.arm64) if n.startswith('ARM64_SFT_')}

cs = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_LITTLE_ENDIAN)
cs.detail = True

for name, word in WORDS.items():
    ins = list(cs.disasm(bytes(word.to_bytes(4, 'little')), 0x1000, 1))[0]
    print('%-28s %-10s cc=%d' % (name, ins.mnemonic, ins.cc))
    for i, o in enumerate(ins.operands):
        kind = TYPES.get(o.type, o.type)
        extra = ''
        if o.type == capstone.arm64.ARM64_OP_REG:
            extra = 'reg=%s' % ins.reg_name(o.reg)
            if o.shift.type:
                extra += ' shift=%s value=%d' % (SHIFTS.get(o.shift.type), o.shift.value)
        elif o.type == capstone.arm64.ARM64_OP_IMM:
            extra = 'imm=%d' % o.imm
        elif o.type == capstone.arm64.ARM64_OP_MEM:
            extra = 'base=%s index=%s disp=%d' % (ins.reg_name(o.mem.base),
                                                  ins.reg_name(o.mem.index) if o.mem.index else '-',
                                                  o.mem.disp)
        print('    op%d %-8s %s' % (i, kind, extra))
    print()
