"""AArch64 instruction decoding for the lifter, on top of Capstone.

Capstone is a tested disassembler, so the operand kinds (register, immediate, memory)
come from it instead of from our own bit-field guesses; the lifter then turns them into
C. We keep our own thin layer on top because the lifter needs more than the text form:
the register numbers, the immediate value and the memory operand as separate fields.

Capstone prints a few mnemonics in its own words, so this layer maps them back:
  - "mov" covers movn/movz (the word says which one)
  - "b.eq" and friends stay as they are, and the condition number is taken from them
The shift of an immediate (add #1, lsl #12) is folded into the value here.

Tests use hand-written instruction words (test_decode_cs.py), not game code.
"""
import re

import capstone
import capstone.arm64

# Capstone gives every register its own id, and the ids are not in one block, so they
# are looked up by name. The value is (kind, register number), with 31 the stack pointer.
GP_REGS = {}
for _i in range(31):
    GP_REGS[getattr(capstone.arm64, 'ARM64_REG_X%d' % _i)] = ('x', _i)
    GP_REGS[getattr(capstone.arm64, 'ARM64_REG_W%d' % _i)] = ('w', _i)
GP_REGS[capstone.arm64.ARM64_REG_SP] = ('x', 31)
GP_REGS[capstone.arm64.ARM64_REG_WSP] = ('w', 31)
# the zero register reads as 0; a write to it is dropped
ZERO_REGS = {capstone.arm64.ARM64_REG_XZR, capstone.arm64.ARM64_REG_WZR}


def _reg_width(reg):
    """64 or 32 bits, from the register itself rather than from its printed name.

    Capstone prints x29 as "fp", x30 as "lr" and the stack pointer as "sp", so a
    name that starts with "x" is not a reliable sign of a 64-bit register: every
    prologue's `stp x29, x30, [sp, ...]` would be read as two 32-bit stores.
    """
    if reg in (capstone.arm64.ARM64_REG_XZR, capstone.arm64.ARM64_REG_SP):
        return 64
    if reg in (capstone.arm64.ARM64_REG_WZR, capstone.arm64.ARM64_REG_WSP):
        return 32
    return 64 if GP_REGS.get(reg, ('x', 0))[0] == 'x' else 32

# the vector registers: every size is a view of the same 128-bit register, so the
# value is (kind, register number), with the number the index of the V register.
VEC_REGS = {}
for _kind, _prefix in (('v', 'V'), ('d', 'D'), ('s', 'S'), ('q', 'Q'),
                        ('h', 'H'), ('b', 'B')):
    for _i in range(32):
        _id = getattr(capstone.arm64, 'ARM64_REG_%s%d' % (_prefix, _i), None)
        if _id is not None:
            VEC_REGS[_id] = (_kind, _i)

# the names of the system registers, by Capstone's id for them, so a `mrs` says which
# register it reads instead of a number
SYSREGS = {}
for _name in dir(capstone.arm64):
    if _name.startswith('ARM64_SYSREG_'):
        SYSREGS[getattr(capstone.arm64, _name)] = _name[len('ARM64_SYSREG_'):].lower()

COND_NAMES = ['eq', 'ne', 'hs', 'lo', 'mi', 'pl', 'vs', 'vc',
              'hi', 'ls', 'ge', 'lt', 'gt', 'le', 'al', 'nv']

# Capstone's condition ids, and the name each one stands for
COND_MAP = {}
for _name in COND_NAMES:
    _id = getattr(capstone.arm64, 'ARM64_CC_' + _name.upper(), None)
    if _id is not None:
        COND_MAP[_id] = _name


def _cond_name(cc):
    return COND_MAP.get(cc, 'al')

# the move-wide forms: Capstone calls movn and movz both "mov". The opc field sits at
# bits 30:29: 00 = MOVN, 10 = MOVZ, 11 = MOVK (checked against the assembler).
MOVE_WIDE = {0b00: 'movn', 0b10: 'movz', 0b11: 'movk'}

SHIFT_MAP = {
    capstone.arm64.ARM64_SFT_LSL: 'lsl',
    capstone.arm64.ARM64_SFT_LSR: 'lsr',
    capstone.arm64.ARM64_SFT_ASR: 'asr',
    capstone.arm64.ARM64_SFT_ROR: 'ror',
}


class Unsupported(Exception):
    pass


class Insn:
    """One decoded instruction: the fields the lifter needs."""

    __slots__ = ('word', 'address', 'mnemonic', 'op', 'rd', 'rn', 'rm', 'imm',
                 'shift', 'shift_type', 'width', 'cond', 'target', 'memory',
                 'signed', 'text', 'writeback', 'index', 'mem_width', 'extra',
                 'ext', 'fp_rd', 'fp_rn', 'fp_rm', 'fp_kind', 'fp_ops',
                 'fp_lane', 'fp_size', 'fp_es', 'fp_count', 'sysreg')

    def __init__(self, **kw):
        for k in self.__slots__:
            setattr(self, k, kw.get(k))
        if self.width is None:
            self.width = 64

    def __repr__(self):
        return '<Insn %s %s @0x%x>' % (self.mnemonic, self.text, self.address or 0)


class Decoder:
    def __init__(self):
        self.cs = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_LITTLE_ENDIAN)
        self.cs.detail = True

    def decode(self, word, address=0):
        """Decode one 32-bit instruction word at a guest address."""
        insns = list(self.cs.disasm(bytes(word.to_bytes(4, 'little')), address, 1))
        if not insns:
            if word == 0xe7ffdefe:
                ins = Insn()
                ins.address = address
                ins.mnemonic = ins.op = 'udf'
                ins.text = 'udf #0xdefe'
                ins.imm = 0xdefe
                return ins
            raise Unsupported('no capstone decoding for 0x%08x' % word)
        ci = insns[0]
        if ci.id == 0:
            raise Unsupported('invalid instruction 0x%08x' % word)
        try:
            return self._decode(ci, word, address)
        except Unsupported:
            raise
        except Exception as e:
            # a shape the decoder did not expect: it is reported, never guessed at
            raise Unsupported('%s: %s' % (type(e).__name__, e))

    def _decode(self, ci, word, address):
        """Fill in an instruction from what Capstone made of it."""

        mnemonic = ci.mnemonic.lower()
        ins = Insn(word=word, address=address, mnemonic=mnemonic, op=mnemonic, text=ci.op_str)
        ops = ci.operands

        if mnemonic == 'mov':
            # Capstone prints several things as "mov": movn, movz, the register move
            # (which is orr with the zero register) and the orr with a constant.
            # The operands tell them apart.
            if len(ops) > 1 and ops[1].type == capstone.arm64.ARM64_OP_REG:
                if ops[0].reg in VEC_REGS and ops[1].reg in VEC_REGS:
                    if '[' in ci.op_str:
                        # a move of one vector lane into another vector lane (INS element)
                        mnemonic = 'insvec'
                        ins.mnemonic = ins.op = 'insvec'
                    else:
                        # a move of a whole vector register
                        mnemonic = 'movvec'
                        ins.mnemonic = ins.op = 'movvec'
                elif ops[0].reg in VEC_REGS:
                    # a move into one lane of a vector register
                    mnemonic = 'inslane'
                    ins.mnemonic = ins.op = 'inslane'
                elif ops[1].reg in VEC_REGS:
                    # a move of a lane of a vector register into a general purpose
                    # one: the instruction is umov or smov. The size of the lane and
                    # which lane it is sit in the instruction word.
                    mnemonic = 'umov'
                    ins.mnemonic = ins.op = 'umov'
                    # The lane and the size of it are in the text Capstone wrote:
                    # "w1, v0.s[0]" says a single-precision lane 0.
                    import re as _re
                    m = _re.search(r'\.([bhsd])\[(0x[0-9a-fA-F]+|\d+)\]', ci.op_str)
                    if m:
                        ins.fp_lane = int(m.group(2), 0)
                        ins.fp_size = {'b': 8, 'h': 16, 's': 32, 'd': 64}[m.group(1)]
                    else:
                        ins.fp_lane = 0
                        ins.fp_size = 64
                else:
                    mnemonic = 'movreg'
                    ins.mnemonic = ins.op = 'movreg'
            elif len(ops) > 1 and ops[1].type == capstone.arm64.ARM64_OP_IMM:
                # an orr with a constant, which the hardware calls mov
                if (word >> 29) & 0b11 == 0b01:
                    mnemonic = 'orr'
                    ins.mnemonic = ins.op = 'orr'
                else:
                    mnemonic = MOVE_WIDE.get((word >> 29) & 0b11)
                    if mnemonic is None:
                        raise Unsupported('move wide form 0x%08x' % word)
                    ins.mnemonic = ins.op = mnemonic
        elif mnemonic in ('mrs', 'msr'):
            # one operand is the system register, the other the general purpose one;
            # the two forms name them in opposite orders
            for o in ops:
                if o.type == capstone.arm64.ARM64_OP_REG:
                    ins.rd = self._reg(o.reg)
                elif o.type == capstone.arm64.ARM64_OP_SYS:
                    ins.sysreg = SYSREGS.get(o.reg, '0x%x' % o.reg)
            if ins.sysreg is None:
                raise Unsupported('%s without a system register' % mnemonic)
        elif mnemonic.startswith('b.'):
            ins.op = 'bcond'
            cond = mnemonic[2:]
            if cond not in COND_NAMES:
                raise Unsupported('condition %r' % cond)
            ins.cond = COND_NAMES.index(cond)
            ins.target = ops[0].imm

        # the register the result goes to, and its width
        if ops and ops[0].type == capstone.arm64.ARM64_OP_REG:
            ins.width = _reg_width(ops[0].reg)

        if mnemonic in ('add', 'sub', 'and', 'orr', 'eor', 'ands', 'bic',
                        'orn', 'bics', 'eon'):
            # the bitwise forms also work on vector registers
            if ops and ops[0].type == capstone.arm64.ARM64_OP_REG and ops[0].reg in VEC_REGS:
                self._decode_vector_bits(ins, ci, ops)
                return ins
            ins.rd = self._reg(ops[0].reg)
            if len(ops) > 1 and ops[1].type == capstone.arm64.ARM64_OP_REG:
                ins.rn = self._reg(ops[1].reg)
            elif len(ops) == 2 and ops[1].type == capstone.arm64.ARM64_OP_IMM:
                # mov rd, #<bitmask-imm> (alias of orr rd, xzr, #imm)
                ins.rn = -1
                ins.imm = ops[1].imm
            if len(ops) > 2:
                if ops[2].type == capstone.arm64.ARM64_OP_REG:
                    ins.rm = self._reg(ops[2].reg)
                    if ops[2].ext:
                        ins.ext = ops[2].ext
                    if ops[2].shift.type:
                        ins.shift = ops[2].shift.value
                        ins.shift_type = SHIFT_MAP.get(
                            ops[2].shift.type, 'lsl')
                elif ops[2].type == capstone.arm64.ARM64_OP_IMM:
                    # an immediate may carry a shift (add #1, lsl #12)
                    value = ops[2].imm
                    if ops[2].shift.type:
                        ins.shift = ops[2].shift.value
                        ins.shift_type = SHIFT_MAP.get(
                            ops[2].shift.type, 'lsl')
                        value <<= ins.shift
                    ins.imm = value

        elif mnemonic in ('ldr', 'str', 'ldrb', 'strb', 'ldrh', 'strh',
                          'ldrsb', 'ldrsh', 'ldrsw', 'ldur', 'stur',
                          'ldurb', 'ldurh', 'ldursw', 'sturb', 'sturh', 'ldursb', 'ldursh'):
            ins.memory = True
            if ops[0].type == capstone.arm64.ARM64_OP_REG and ops[0].reg in VEC_REGS:
                # a load or store of a vector register
                ins.fp_kind, ins.fp_rd = VEC_REGS[ops[0].reg]
                ins.mem_width = {'b': 8, 'h': 16, 's': 32, 'd': 64, 'q': 128,
                                  'v': 128}[ins.fp_kind]
                if len(ops) > 1 and ops[1].type == capstone.arm64.ARM64_OP_MEM:
                    ins.rn = self._reg(ops[1].mem.base)
                    ins.imm = ops[1].mem.disp
                    if ops[1].mem.index:
                        ins.index = self._reg(ops[1].mem.index)
                        ins.rm = ins.index
                        if ops[1].shift.type:
                            ins.shift = ops[1].shift.value
                            ins.shift_type = 'lsl'
                        if ops[1].ext:
                            ins.ext = ops[1].ext
                    if len(ops) > 2 and ops[2].type == capstone.arm64.ARM64_OP_IMM:
                        ins.writeback = 'post'
                        ins.extra = ops[2].imm
                    elif '!' in ins.text:
                        ins.writeback = True
                ins.width = 64
                return ins
            ins.signed = mnemonic in ('ldrsb', 'ldrsh', 'ldrsw', 'ldursw', 'ldursb', 'ldursh')
            # how many bits the memory access moves; the destination may be wider.
            # Capstone prints the byte and halfword forms under their own names, so the
            # mnemonic tells the size; a plain "ldr" moves a whole register.
            if mnemonic in ('ldrb', 'strb', 'ldrsb', 'ldurb', 'sturb', 'ldxrb', 'ldursb'):
                ins.mem_width = 8
            elif mnemonic in ('ldrh', 'strh', 'ldrsh', 'ldurh', 'sturh', 'ldxrh', 'ldursh'):
                ins.mem_width = 16
            elif mnemonic in ('ldrsw', 'ldursw'):
                ins.mem_width = 32
                ins.width = 64
            else:
                ins.mem_width = 64 if ins.width == 64 else 32
            ins.rd = self._reg(ops[0].reg)
            if len(ops) > 1 and ops[1].type == capstone.arm64.ARM64_OP_MEM:
                ins.rn = self._reg(ops[1].mem.base)
                ins.imm = ops[1].mem.disp
                if ops[1].mem.index:
                    ins.index = self._reg(ops[1].mem.index)
                    ins.rm = ins.index
                    if ops[1].shift.type:
                        ins.shift = ops[1].shift.value
                        ins.shift_type = 'lsl'
                    if ops[1].ext:
                        ins.ext = ops[1].ext
                # A load or a store can change the register the address comes from.
                # The form after the access (ldr x0, [x1], #8) gives the step as a
                # third operand; the form before it (ldr x0, [x1, #8]!) puts the
                # step in the displacement and marks it with a ! in the text.
                if len(ops) > 2 and ops[2].type == capstone.arm64.ARM64_OP_IMM:
                    # the form after the access: the access is at the base itself,
                    # and the base takes the base plus the step
                    ins.writeback = 'post'
                    ins.extra = ops[2].imm
                    ins.imm = ops[1].mem.disp
                elif '!' in ins.text:
                    ins.writeback = True

        elif mnemonic in ('ldp', 'stp', 'ldpsw'):
            ins.memory = True
            if mnemonic == 'ldpsw':
                ins.signed = True
                ins.mem_width = 32
                ins.width = 64
            if ops[0].reg in VEC_REGS:
                # a pair of vector registers
                ins.fp_kind, ins.fp_rd = VEC_REGS[ops[0].reg]
                ins.fp_rm = VEC_REGS[ops[1].reg][1]
                ins.mem_width = 64 if ins.fp_kind == 'd' else 128
                ins.rn = self._reg(ops[2].mem.base)
                ins.imm = ops[2].mem.disp
                if len(ops) > 3 and ops[3].type == capstone.arm64.ARM64_OP_IMM:
                    ins.writeback = 'post'
                    ins.extra = ops[3].imm
                elif '!' in ins.text:
                    ins.writeback = True
                return ins
            ins.rd = self._reg(ops[0].reg)
            ins.rm = self._reg(ops[1].reg)
            ins.rn = self._reg(ops[2].mem.base)
            ins.imm = ops[2].mem.disp
            if len(ops) > 3 and ops[3].type == capstone.arm64.ARM64_OP_IMM:
                # the form after the access: the access is at the base itself, and
                # the base takes the base plus the step
                ins.writeback = 'post'
                ins.extra = ops[3].imm
            elif '!' in ins.text:
                # the form before the access: the base takes the address
                ins.writeback = True

        elif mnemonic in ('smaddl', 'umaddl', 'smsubl', 'umsubl',
                          'smaddl2', 'umaddl2', 'smsubl2', 'umsubl2'):
            # the multiply with a long accumulator: the sources are 32-bit
            ins.rd = self._reg(ops[0].reg)
            ins.rn = self._reg(ops[1].reg)
            ins.rm = self._reg(ops[2].reg)
            ins.extra = self._reg(ops[3].reg) if len(ops) > 3 else None
            ins.width = 64

        elif mnemonic in ('smull', 'umull', 'smull2', 'umull2',
                          'smlal', 'umlal', 'smlal2', 'umlal2') and \
                ops[0].type == capstone.arm64.ARM64_OP_REG and ops[0].reg in VEC_REGS:
            # the vector form of the long multiply: the lanes of the sources are
            # half as wide as the lanes of the destination
            self._decode_float(ins, ci, ops)

        elif mnemonic in ('mul', 'madd', 'msub', 'smull', 'umull', 'sdiv', 'udiv', 'mneg'):
            ins.rd = self._reg(ops[0].reg)
            ins.rn = self._reg(ops[1].reg)
            ins.rm = self._reg(ops[2].reg)
            if len(ops) > 3:
                ins.extra = self._reg(ops[3].reg)

        elif mnemonic in ('smulh', 'umulh'):
            # the signed and unsigned high multiply: two multiplies, the high halves
            ins.rd = self._reg(ops[0].reg)
            ins.rn = self._reg(ops[1].reg)
            ins.rm = self._reg(ops[2].reg)

        elif mnemonic in ('lsl', 'lsr', 'asr', 'ror'):
            ins.rd = self._reg(ops[0].reg)
            ins.rn = self._reg(ops[1].reg)
            if len(ops) > 2 and ops[2].type == capstone.arm64.ARM64_OP_REG:
                ins.rm = self._reg(ops[2].reg)
            elif len(ops) > 2 and ops[2].type == capstone.arm64.ARM64_OP_IMM:
                ins.imm = ops[2].imm

        elif mnemonic == 'cmp':
            ins.rn = self._reg(ops[0].reg)
            if len(ops) > 1 and ops[1].type == capstone.arm64.ARM64_OP_REG:
                ins.rm = self._reg(ops[1].reg)
                if ops[1].ext:
                    ins.ext = ops[1].ext
                if ops[1].shift.type:
                    ins.shift = ops[1].shift.value
                    ins.shift_type = SHIFT_MAP.get(
                        ops[1].shift.type, 'lsl')
            elif len(ops) > 1 and ops[1].type == capstone.arm64.ARM64_OP_IMM:
                value = ops[1].imm
                if ops[1].shift.type:
                    ins.shift = ops[1].shift.value
                    ins.shift_type = SHIFT_MAP.get(
                        ops[1].shift.type, 'lsl')
                    value <<= ins.shift
                ins.imm = value

        elif mnemonic in ('ccmp', 'ccmn'):
            # the compare that only happens when the condition holds
            ins.rn = self._reg(ops[0].reg)
            if len(ops) > 1 and ops[1].type == capstone.arm64.ARM64_OP_REG:
                ins.rm = self._reg(ops[1].reg)
            elif len(ops) > 1 and ops[1].type == capstone.arm64.ARM64_OP_IMM:
                ins.imm = ops[1].imm
            ins.extra = ops[2].imm if len(ops) > 2 and ops[2].type == capstone.arm64.ARM64_OP_IMM else 0
            ins.cond = COND_NAMES.index(_cond_name(ci.cc)) if ci.cc in COND_MAP else 0

        elif mnemonic in ('tst', 'mvn', 'neg', 'negw', 'negs'):
            if ops and ops[0].reg in VEC_REGS:
                self._decode_float(ins, ci, ops)
            else:
                ins.rd = self._reg(ops[0].reg)
                if len(ops) > 1 and ops[1].type == capstone.arm64.ARM64_OP_REG:
                    ins.rn = self._reg(ops[1].reg)
                    if ops[1].shift.type:
                        ins.shift = ops[1].shift.value
                        ins.shift_type = SHIFT_MAP.get(
                            ops[1].shift.type, 'lsl')
                else:
                    ins.rn = None
                if len(ops) > 1 and ops[1].type == capstone.arm64.ARM64_OP_IMM:
                    ins.imm = ops[1].imm

        elif mnemonic in ('adds', 'subs', 'ands', 'ccmn', 'cmp', 'cmn'):
            # the flag-setting forms: the result may go to the register or only to the
            # flags. The forms that keep no result have two operands, the others three.
            if mnemonic in ('cmp', 'cmn'):
                # a compare: the first operand is the value, the second the other one
                ins.rn = self._reg(ops[0].reg)
                if len(ops) > 1 and ops[1].type == capstone.arm64.ARM64_OP_REG:
                    ins.rm = self._reg(ops[1].reg)
                    if ops[1].ext:
                        ins.ext = ops[1].ext
                    if ops[1].shift.type:
                        ins.shift = ops[1].shift.value
                        ins.shift_type = SHIFT_MAP.get(
                            ops[1].shift.type, 'lsl')
                elif len(ops) > 1 and ops[1].type == capstone.arm64.ARM64_OP_IMM:
                    value = ops[1].imm
                    if ops[1].shift.type:
                        ins.shift = ops[1].shift.value
                        ins.shift_type = SHIFT_MAP.get(
                            ops[1].shift.type, 'lsl')
                        value <<= ins.shift
                    ins.imm = value
            else:
                ins.rd = self._reg(ops[0].reg)
                ins.rn = self._reg(ops[1].reg)
                if len(ops) > 2:
                    if ops[2].type == capstone.arm64.ARM64_OP_REG:
                        ins.rm = self._reg(ops[2].reg)
                        if ops[2].ext:
                            ins.ext = ops[2].ext
                        if ops[2].shift.type:
                            ins.shift = ops[2].shift.value
                            ins.shift_type = SHIFT_MAP.get(
                                ops[2].shift.type, 'lsl')
                    elif ops[2].type == capstone.arm64.ARM64_OP_IMM:
                        value = ops[2].imm
                        if ops[2].shift.type:
                            ins.shift = ops[2].shift.value
                            ins.shift_type = SHIFT_MAP.get(
                                ops[2].shift.type, 'lsl')
                            value <<= ins.shift
                        ins.imm = value

        elif mnemonic in ('csel', 'csinc', 'csinv', 'csneg', 'csincs', 'csinvs'):
            # the conditional select, with the condition on the instruction
            ins.rd = self._reg(ops[0].reg)
            ins.rn = self._reg(ops[1].reg)
            ins.rm = self._reg(ops[2].reg) if len(ops) > 2 else None
            ins.cond = COND_NAMES.index(_cond_name(ci.cc)) if ci.cc in COND_MAP else 0
            if ins.rm is None:
                # the csinc form with no second register adds one
                ins.rm = None
                ins.extra = 1
            ins.rd = self._reg(ops[0].reg)
            ins.rn = self._reg(ops[1].reg)
            ins.rm = self._reg(ops[2].reg)
            ins.cond = COND_NAMES.index(_cond_name(ci.cc)) if ci.cc in COND_MAP else 0

        elif mnemonic == 'cset':
            ins.rd = self._reg(ops[0].reg)
            ins.cond = COND_NAMES.index(_cond_name(ci.cc)) if ci.cc in COND_MAP else 0

        elif mnemonic in ('sxtw', 'sxtb', 'sxth', 'uxtw', 'uxtb', 'uxth'):
            ins.rd = self._reg(ops[0].reg)
            ins.rn = self._reg(ops[1].reg)

        elif mnemonic in ('ldar', 'ldarb', 'ldarh', 'stlr', 'stlrb', 'stlrh',
                          'strb', 'strh',
                          'ldaxr', 'ldaxrb', 'ldaxrh', 'stlxr', 'stlxrb', 'stlxrh',
                          'ldxr', 'ldxrb', 'ldxrh', 'stxr', 'stxrb', 'stxrh'):
            ins.memory = True
            if mnemonic.endswith('b'):
                ins.mem_width = 8
            elif mnemonic.endswith('h'):
                ins.mem_width = 16
            else:
                ins.mem_width = 64 if ins.width == 64 else 32
            # the exclusive forms are "ldxr rd, [rn]" and "stxr rs, rt, [rn]"
            if (mnemonic.startswith('stx') or mnemonic.startswith('stlx')) and len(ops) > 2:
                ins.rd = self._reg(ops[1].reg)       # the value to store
                ins.rm = self._reg(ops[0].reg)       # the status register
                ins.width = _reg_width(ops[1].reg)
                if not (mnemonic.endswith('b') or mnemonic.endswith('h')):
                    ins.mem_width = ins.width
            else:
                ins.rd = self._reg(ops[0].reg)
            for o in ops:
                if o.type == capstone.arm64.ARM64_OP_MEM:
                    ins.rn = self._reg(o.mem.base)
                    ins.imm = o.mem.disp

        elif mnemonic in ('clz', 'cls', 'rbit', 'rev', 'rev16', 'rev32'):
            if ops and ops[0].reg in VEC_REGS:
                # the vector forms of the reversing instructions
                self._decode_float(ins, ci, ops)
            else:
                ins.rd = self._reg(ops[0].reg)
                ins.rn = self._reg(ops[1].reg)

        elif mnemonic in ('neg', 'negs', 'negw'):
            ins.rd = self._reg(ops[0].reg)
            ins.rn = self._reg(ops[1].reg)

        elif mnemonic in ('cinc', 'cincs', 'cneg', 'cnegs', 'cinv', 'cinvs'):
            ins.rd = self._reg(ops[0].reg)
            ins.rn = self._reg(ops[1].reg)
            ins.rm = self._reg(ops[2].reg) if len(ops) > 2 else None
            ins.cond = COND_NAMES.index(_cond_name(ci.cc)) if ci.cc in COND_MAP else 0

        elif mnemonic in ('ubfx', 'sbfx', 'ubfiz', 'sbfiz', 'bfi', 'bfxil', 'lsl', 'lsr', 'asr'):
            ins.rd = self._reg(ops[0].reg)
            ins.rn = self._reg(ops[1].reg)
            ins.imm = ops[2].imm if len(ops) > 2 and ops[2].type == capstone.arm64.ARM64_OP_IMM else 0
            ins.extra = ops[3].imm if len(ops) > 3 and ops[3].type == capstone.arm64.ARM64_OP_IMM else 0

        elif mnemonic in ('fmov', 'fadd', 'fsub', 'fmul', 'fdiv', 'fneg', 'fabs',
                          'fsqrt', 'frintm', 'frintn', 'frintp', 'frintz', 'frinta', 'fcvt',
                          'scvtf', 'ucvtf', 'fcvtzs', 'fcvtzu', 'fmadd', 'fmsub',
                          'fcmp', 'fcmpe', 'fccmp', 'fccmpe', 'fcsel', 'fcvtas', 'fcvtau',
                          'fmin', 'fmax', 'fminnm', 'fmaxnm', 'fminp', 'fmaxp',
                          'faddp', 'fmulp', 'fsubp', 'fdivp', 'fnmul', 'fabd',
                          'fcvtpu', 'fcvtps',
                          'cmeq', 'cmgt', 'cmge', 'cmhi', 'cmhs', 'cmlo', 'cmlt',
                          'fcmeq', 'fcmgt', 'fcmge', 'fcmle', 'fcmlt',
                          'dup', 'ins', 'umov', 'smov', 'movi', 'mvni',
                          'tbl', 'tbx', 'fmla', 'fmls', 'frecps', 'frecpe',
                          'frsqrts', 'frsqrte', 'bsl', 'zip1', 'zip2', 'sshll', 'ushll',
                          'xtn', 'xtn2', 'shl', 'sshr', 'ushr', 'ushl', 'addp', 'addv',
                          'uzp1', 'uzp2', 'trn1', 'trn2', 'bit', 'bif', 'cnt',
                          'rev64', 'fcvtms', 'fcvtmu', 'fnmsub', 'fnmadd',
                          'ld1', 'ld2', 'ld3', 'ld4', 'st1', 'st2', 'st3', 'st4', 'ld1r',
                          'aese', 'aesd', 'aesmc', 'aesimc',
                          'sha1h', 'sha1c', 'sha1p', 'sha1m', 'sha1su0', 'sha1su1',
                          'sha256h', 'sha256h2', 'sha256su0', 'sha256su1',
                          'pmull', 'pmull2',
                          'sqadd', 'uqadd', 'sqsub', 'uqsub', 'sabd', 'uabd',
                          'smax', 'smin', 'umax', 'umin',
                          'smaxv', 'sminv', 'umaxv', 'uminv',
                          'saddlv', 'uaddlv', 'usra', 'ssra',
                          'sqrshrn', 'sqrshrn2', 'uqrshrn', 'uqrshrn2',
                          'sqshrn', 'sqshrn2', 'uqshrn', 'uqshrn2',
                          'shrn', 'shrn2', 'rshrn', 'rshrn2',
                          'ushll2', 'sshll2', 'fcvtl', 'fcvtl2', 'cmtst',
                          'uaddl', 'uaddl2', 'saddl', 'saddl2',
                          'uabdl', 'uabdl2', 'sabdl', 'sabdl2',
                          'smlal', 'smlal2', 'umlal', 'umlal2',
                          'uhadd', 'shadd', 'urhadd', 'srhadd', 'shll', 'shll2',
                          'frintx', 'frinti', 'fcvtn'):
            self._decode_float(ins, ci, ops)

        elif mnemonic == 'ext':
            # the bytes of one register taken from another
            self._decode_float(ins, ci, ops)

        elif mnemonic in ('b', 'bl'):
            ins.target = ops[0].imm


        elif ins.op == 'bcond':
            ins.target = ops[0].imm

        elif mnemonic in ('cbz', 'cbnz'):
            ins.rd = self._reg(ops[0].reg)
            ins.target = ops[1].imm
            ins.width = _reg_width(ops[0].reg)

        elif mnemonic in ('tbz', 'tbnz'):
            ins.rd = self._reg(ops[0].reg)
            ins.imm = ops[1].imm
            ins.target = ops[2].imm

        elif mnemonic in ('br', 'blr', 'ret'):
            if ops and ops[0].type == capstone.arm64.ARM64_OP_REG:
                ins.rn = self._reg(ops[0].reg)
            if mnemonic == 'ret':
                ins.rn = 30

        elif mnemonic.startswith('crc32'):
            # the checksum takes a general purpose accumulator, a value and returns
            # a 32-bit result. The width of the value is in the mnemonic: b, h, w, x.
            ins.rd = self._reg(ops[0].reg)
            ins.rn = self._reg(ops[1].reg)
            ins.rm = self._reg(ops[2].reg)
            ins.width = 32
            ins.mem_width = {'b': 8, 'h': 16, 'w': 32, 'x': 64}[mnemonic[-1]]

        elif mnemonic in ('svc', 'brk', 'hlt'):
            ins.imm = ops[0].imm if ops else 0

        elif mnemonic in ('adr', 'adrp'):
            ins.rd = self._reg(ops[0].reg)
            if mnemonic == 'adr':
                ins.imm = ops[1].imm - address
            else:
                ins.imm = ops[1].imm - (address & ~0xFFF)

        elif mnemonic == 'movreg':
            ins.rd = self._reg(ops[0].reg)
            ins.rm = self._reg(ops[1].reg)

        elif mnemonic == 'movvec':
            ins.fp_kind, ins.fp_rd = VEC_REGS[ops[0].reg]
            ins.fp_rn = VEC_REGS[ops[1].reg][1]
            ins.mem_width = 128

        elif mnemonic == 'insvec':
            ins.fp_kind, ins.fp_rd = VEC_REGS[ops[0].reg]
            ins.fp_rn = VEC_REGS[ops[1].reg][1]
            lanes = re.findall(r'\.([bhsd])\}?\[(0x[0-9a-fA-F]+|\d+)\]', ci.op_str)
            if ins.fp_kind in ('b', 'h', 's', 'd'):
                # Scalar DUP <V><d>, <Vn>.<T>[<index>] (Capstone prints "mov s6, v0.s[1]")
                ins.fp_size = {'b': 8, 'h': 16, 's': 32, 'd': 64}[lanes[0][0]] if lanes else {'b': 8, 'h': 16, 's': 32, 'd': 64}[ins.fp_kind]
                ins.fp_lane = 0
                ins.imm = int(lanes[0][1], 0) if lanes else 0
            elif lanes:
                ins.fp_size = {'b': 8, 'h': 16, 's': 32, 'd': 64}[lanes[0][0]]
                ins.fp_lane = int(lanes[0][1], 0)
                ins.imm = int(lanes[1][1], 0) if len(lanes) > 1 else 0
            else:
                ins.fp_size = 32
                ins.fp_lane = 0
                ins.imm = 0

        elif mnemonic == 'inslane':
            # a move of one lane into a vector register
            ins.fp_kind, ins.fp_rd = VEC_REGS[ops[0].reg]
            ins.rn = self._reg(ops[1].reg)
            ins.width = _reg_width(ops[1].reg)
            lane = re.search(r'\.([bhsd])\}?\[(0x[0-9a-fA-F]+|\d+)\]', ci.op_str)
            if lane:
                ins.fp_size = {'b': 8, 'h': 16, 's': 32, 'd': 64}[lane.group(1)]
                ins.fp_lane = int(lane.group(2), 0)
            else:
                ins.fp_size = 32
                ins.fp_lane = 0
            ins.imm = ins.fp_lane

        elif mnemonic in ('movz', 'movn', 'movk'):
            ins.rd = self._reg(ops[0].reg)
            # the halfword sits in the instruction word. Capstone reports the alias
            # form ("mov w0, #-1" for movn #0), so the field is read from the word.
            ins.imm = (word >> 5) & 0xffff
            # the halfword the immediate goes into sits at bits 22:21
            ins.shift = ((word >> 21) & 0b11) * 16

        elif mnemonic == 'csetm':
            ins.rd = self._reg(ops[0].reg)
            ins.cond = COND_NAMES.index(_cond_name(ci.cc)) if ci.cc in COND_MAP else 0
            ins.width = _reg_width(ops[0].reg)

        elif mnemonic == 'udf':
            ins.imm = ops[0].imm if ops else 0

        elif mnemonic == 'clrex':
            pass

        elif mnemonic in ('ldxp', 'ldaxp', 'stxp', 'stlxp'):
            ins.memory = True
            if mnemonic.startswith('st'):
                ins.extra = self._reg(ops[0].reg)    # the status register
                ins.rd = self._reg(ops[1].reg)
                ins.rm = self._reg(ops[2].reg)
                ins.width = _reg_width(ops[1].reg)
            else:
                ins.rd = self._reg(ops[0].reg)
                ins.rm = self._reg(ops[1].reg)
                ins.width = _reg_width(ops[0].reg)
            ins.mem_width = ins.width
            for o in ops:
                if o.type == capstone.arm64.ARM64_OP_MEM:
                    ins.rn = self._reg(o.mem.base)
                    ins.imm = o.mem.disp

        elif mnemonic == 'extr':
            ins.rd = self._reg(ops[0].reg)
            ins.rn = self._reg(ops[1].reg)
            ins.rm = self._reg(ops[2].reg)
            ins.imm = ops[3].imm if len(ops) > 3 else 0

        elif mnemonic in ('adc', 'adcs', 'sbc', 'sbcs'):
            ins.rd = self._reg(ops[0].reg)
            ins.rn = self._reg(ops[1].reg)
            ins.rm = self._reg(ops[2].reg)

        elif mnemonic in ('ngc', 'ngcs'):
            ins.rd = self._reg(ops[0].reg)
            ins.rm = self._reg(ops[1].reg)

        elif mnemonic in ('nop', 'prfm', 'prfum', 'dmb', 'dsb', 'isb', 'sev', 'sevl',
                          'wfe', 'wfi', 'yield', 'hint', 'bti', 'csdb', 'esb', 'psb',
                          'dc', 'ic'):
            pass                     # hints, cache maintenance and barriers: the lifter drops them

        elif mnemonic in ('mrs', 'msr'):
            pass                     # the system register was read above

        else:
            raise Unsupported('mnemonic %r not handled yet' % mnemonic)

        return ins

    def _parse_shape(self, ins, ci):
        """The shape of the lanes, from the text Capstone wrote.

        "v0.4s" says four single-precision lanes, "v0.16b" sixteen byte ones, and
        "v0.s[2]" names one lane of a single-precision register. The lifter needs the
        numbers to work on every lane of a whole register, not on the first two.
        """
        shape = re.search(r'\.(\d+)([bhsdq])', ci.op_str)
        if shape:
            ins.fp_count = int(shape.group(1))
            ins.fp_es = {'b': 8, 'h': 16, 's': 32, 'd': 64, 'q': 128}[shape.group(2)]
        # a single lane: "v0.s[2]", and in a group "{v0.s}[2]"
        lane = re.search(r'\.([bhsd])\}?\[(0x[0-9a-fA-F]+|\d+)\]', ci.op_str)
        if lane:
            ins.fp_es = {'b': 8, 'h': 16, 's': 32, 'd': 64}[lane.group(1)]
            ins.fp_lane = int(lane.group(2), 0)

    def _freg(self, reg):
        """The vector register of a Capstone register id, as (kind, number)."""
        if reg not in VEC_REGS:
            raise Unsupported('register %r is not a vector one' % reg)
        return VEC_REGS[reg]

    def _decode_vector_bits(self, ins, ci, ops):
        """The bitwise forms that work on whole vector registers."""
        out = []
        for o in ops:
            if o.type == capstone.arm64.ARM64_OP_REG and o.reg in VEC_REGS:
                out.append(('vec',) + VEC_REGS[o.reg])
            elif o.type == capstone.arm64.ARM64_OP_REG:
                out.append(('gp', self._reg(o.reg)))
            elif o.type == capstone.arm64.ARM64_OP_IMM:
                out.append(('imm', o.imm))
            else:
                out.append(('other', o.type))
        ins.fp_ops = out
        vec = [o for o in out if o[0] == 'vec']
        if not vec:
            raise Unsupported('no vector register in %r' % ins.text)
        ins.fp_kind = vec[0][1]
        ins.fp_rd = vec[0][2]
        self._parse_shape(ins, ci)
        # the constant of a vector immediate form may carry a shift: "orr v2.4s,
        # #0x90, lsl #24" says the lane value is 0x90 << 24
        for i, o in enumerate(out):
            if o[0] == 'imm':
                ins.imm = o[1]
                if ops[i].shift.type:
                    ins.shift = ops[i].shift.value
        if len(vec) > 1:
            ins.fp_rn = vec[1][2]
        if len(vec) > 2:
            ins.fp_rm = vec[2][2]

    def _decode_float(self, ins, ci, ops):
        """The floating point and vector forms.

        The operands are kept as they came: a vector register as ('vec', kind, number),
        a general purpose one as ('gp', number), a constant as ('imm', value). The
        lifter reads them per form, because each form uses them in its own order.
        """
        out = []
        for o in ops:
            if o.type == capstone.arm64.ARM64_OP_REG:
                if o.reg in VEC_REGS:
                    out.append(('vec',) + VEC_REGS[o.reg])
                else:
                    out.append(('gp', self._reg(o.reg)))
            elif o.type == capstone.arm64.ARM64_OP_IMM:
                out.append(('imm', o.imm))
            elif o.type == capstone.arm64.ARM64_OP_FP:
                out.append(('imm', o.fp))
            elif o.type == capstone.arm64.ARM64_OP_MEM:
                out.append(('mem', o))
            else:
                out.append(('other', o.type))

        if not any(o[0] == 'vec' for o in out):
            raise Unsupported('no vector register in %r' % ins.text)

        ins.fp_ops = out
        first_vec = next(o for o in out if o[0] == 'vec')
        ins.fp_kind = first_vec[1]
        ins.fp_rd = first_vec[2]

        self._parse_shape(ins, ci)

        # the immediate operand of the forms that take one (a shift amount, the byte
        # of ext, the table index, or movi/mvni with lsl/msl)
        for i, o in enumerate(out):
            if o[0] == 'imm':
                ins.imm = o[1]
                if ops[i].shift.type:
                    ins.shift = ops[i].shift.value
                    ins.shift_type = ('msl' if ops[i].shift.type == capstone.arm64.ARM64_SFT_MSL
                                      else SHIFT_MAP.get(ops[i].shift.type, 'lsl'))

        # the general purpose register that takes part, if any
        for i, o in enumerate(out):
            if o[0] == 'gp':
                ins.width = _reg_width(ops[i].reg)
                if i == 0:
                    ins.rd = o[1]
                else:
                    ins.rn = o[1]
                break

        # the second and third vector registers
        vec = [o for o in out if o[0] == 'vec']
        if len(vec) > 1:
            ins.fp_rn = vec[1][2]
        if len(vec) > 2:
            ins.fp_rm = vec[2][2]

        if ins.mnemonic == 'fcsel':
            ins.cond = COND_NAMES.index(_cond_name(ci.cc)) if ci.cc in COND_MAP else 0

        if ins.mnemonic in ('fcmp', 'fcmpe', 'fccmp', 'fccmpe'):
            # the operands are the two values; the second one may be the constant zero
            ins.fp_rm = ins.fp_rn
            ins.fp_rn = ins.fp_rd
            for o in out:
                if o[0] == 'imm':
                    ins.imm = o[1]
            if ci.cc in COND_MAP:
                ins.cond = COND_NAMES.index(_cond_name(ci.cc))

    def _reg(self, reg):
        """The register number of a Capstone register id."""
        if reg in ZERO_REGS:
            return -1                # the zero register
        if reg not in GP_REGS:
            raise Unsupported('register %r is not a general purpose one' % reg)
        return GP_REGS[reg][1]

    def _is_sp(self, reg):
        return reg in (capstone.arm64.ARM64_REG_SP, capstone.arm64.ARM64_REG_WSP)


_DECODER = None


def get_decoder():
    global _DECODER
    if _DECODER is None:
        _DECODER = Decoder()
    return _DECODER


def decode(word, address=0):
    return get_decoder().decode(word, address)
