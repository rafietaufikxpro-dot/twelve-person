"""AArch64 -> C lifter: the first working subset of roadmap item 3.

Each guest function becomes a C function that works on a register context:

    void f_<addr>(Ctx *c);

The guest's memory is mapped at its own address, so a guest pointer is a host pointer and
the lifted code can just dereference it.

This first version covers the forms roadmap item 3 names: add, sub, ldr, str, bl, ret and
b.cond, plus the neighbours they need (movz/movn/movk, adr/adrp, cbz/cbnz, tbz/tbnz,
ldp/stp, the logical immediates and the branch-register forms). A form the lifter does not
know raises Unsupported, so an unsupported instruction is never silently mistranslated.

The tests (test_lift.py) use hand-written instruction words, not game code.
"""
import re
import struct
from dataclasses import dataclass, field

from decode_cs import Unsupported, decode

# the C type of a register: 64-bit or 32-bit
X = 'uint64_t'
W = 'uint32_t'

# the C operator of each mnemonic
C_OP = {'add': '+', 'sub': '-', 'and': '&', 'orr': '|', 'eor': '^',
        'orn': '|', 'eon': '^'}

# the C operator of each shift; the ARM names are not the C ones
C_SHIFT = {'lsl': '<<', 'lsr': '>>', 'asr': '>>', 'ror': 'ror'}

# the C test for each ARM condition code, against the flags in c->nzcv
CONDITION_C = [
    '(c->nzcv & FLAG_Z) != 0',                # eq
    '(c->nzcv & FLAG_Z) == 0',                # ne
    '(c->nzcv & FLAG_C) != 0',                # cs (hs)
    '(c->nzcv & FLAG_C) == 0',                # cc (lo)
    '(c->nzcv & FLAG_N) != 0',                # mi
    '(c->nzcv & FLAG_N) == 0',                # pl
    '(c->nzcv & FLAG_V) != 0',                # vs
    '(c->nzcv & FLAG_V) == 0',                # vc
    '((c->nzcv & FLAG_C) != 0 && (c->nzcv & FLAG_Z) == 0)',    # hi
    '((c->nzcv & FLAG_C) == 0 || (c->nzcv & FLAG_Z) != 0)',     # ls
    '((c->nzcv & FLAG_N) == (c->nzcv & FLAG_V))',               # ge
    '((c->nzcv & FLAG_N) != (c->nzcv & FLAG_V))',               # lt
    '((c->nzcv & FLAG_Z) == 0 && (c->nzcv & FLAG_N) == (c->nzcv & FLAG_V))',   # gt
    '((c->nzcv & FLAG_Z) != 0 || (c->nzcv & FLAG_N) != (c->nzcv & FLAG_V))',   # le
    '1',                                      # al
    '1',                                      # nv
]


class Ctx:
    """The guest register context; the field names match the generated C."""

    def __init__(self, x=None, sp=0, pc=0, nzcv=0):
        self.x = x or [0] * 31
        self.sp = sp
        self.pc = pc
        self.nzcv = nzcv


@dataclass
class Function:
    """One lifted guest function."""
    address: int
    name: str = ''
    body: list = field(default_factory=list)
    calls: list = field(default_factory=list)
    unsupported: list = field(default_factory=list)
    labels: list = field(default_factory=list)   # the addresses a branch points at
    size: int = 0                               # how many bytes the function covers
    end: int = 0                               # the address the function ends at
    skip: set = field(default_factory=set)     # the instructions the tables replace
    tables: dict = field(default_factory=dict)  # the jump tables it uses, by address

    @property
    def ok(self):
        return not self.unsupported


class Lifter:
    """Turns instruction words into C statements."""

    def __init__(self, ctx_type='Ctx'):
        self.ctx_type = ctx_type
        self.funcs = {}

    # ---- helpers
    def reg(self, n, width=64):
        """The C expression for a guest register."""
        if n is None or n < 0:
            return '0'               # the zero register
        if n == 31:
            return 'c->sp' if width == 64 else '(uint32_t)c->sp'
        return 'c->x[%d]' % n

    def store(self, n, width=64):
        """The C statement that writes a register; a write to the zero register is dropped."""
        if n is None or n < 0:
            return None
        return self.reg(n, width)

    def dst(self, n, width=64):
        """The register a value is written to, or None when the write goes nowhere."""
        return self.store(n, width)

    def imm(self, value):
        """The C expression for an immediate value."""
        if value is None:
            return '0'
        if value < 0:
            return '(uint64_t)%d' % value
        return '0x%x' % value

    def type_for(self, width):
        return X if width == 64 else W

    def sp(self, width=64):
        """The C expression for the guest's stack pointer."""
        return 'c->sp' if width == 64 else '(uint32_t)c->sp'

    # ---- lifting one instruction
    def lift(self, ins, fn):
        """Return the C statement for one instruction, or None for a no-op."""
        m = ins.mnemonic

        if m == 'nop':
            return None

        if m.startswith('crc32'):
            return self.lift_crc32(ins)

        # the forms that name a whole register are lifted lane by lane, so all 128
        # bits are written and not just the low half
        if ins.fp_ops:
            lane_stmt = self.lift_vector_q(ins, fn)
            if lane_stmt is not None:
                return lane_stmt

        if m in ('add', 'sub'):
            return self.lift_addsub(ins, fn)

        if m in ('and', 'orr', 'eor', 'orn', 'eon'):
            if ins.fp_rd is not None:
                return self.lift_vector_bits(ins, fn)
            return self.lift_logic(ins, fn)

        if m in ('clz', 'cls', 'rbit', 'rev', 'rev16', 'rev32'):
            return self.lift_bits(ins, fn)

        if m in ('bic', 'bics'):
            return self.lift_bic(ins, fn)

        if m in ('movz', 'movn', 'movk'):
            return self.lift_move_wide(ins, fn)

        if m == 'movreg':
            return self.lift_movreg(ins, fn)

        if m == 'movvec':
            # a move of a whole register: both halves when it is the 128-bit view, and
            # the high half cleared when it is not, as a write of D does
            if ins.mem_width == 128:
                return ('c->v[%d] = c->v[%d];\nc->vh[%d] = c->vh[%d];'
                        % (ins.fp_rd, ins.fp_rn, ins.fp_rd, ins.fp_rn))
            return ('c->v[%d] = c->v[%d];\nc->vh[%d] = 0;'
                    % (ins.fp_rd, ins.fp_rn, ins.fp_rd))

        if m == 'inslane':
            # a move of one lane into a vector register, in either half of it
            return ('vecq_ins_lane(&c->v[%d], &c->vh[%d], (uint64_t)%s, %d, %d);'
                    % (ins.fp_rd, ins.fp_rd, self.reg(ins.rn, ins.width),
                       ins.fp_size or 32, ins.fp_lane or 0))

        if m == 'cmp':
            return self.lift_cmp(ins, fn)

        if m in ('adds', 'subs', 'ands', 'ccmn', 'cmn'):
            return self.lift_flags(ins, fn)

        if m == 'clrex':
            # clears the exclusive monitor; the runtime runs one thread at a time
            return None

        if m in ('csel', 'csinc', 'csinv', 'csneg'):
            return self.lift_csel(ins, fn)

        if m in ('ccmp', 'ccmn'):
            return self.lift_ccmp(ins, fn)

        if m == 'ext':
            return self.lift_ext(ins, fn)

        if m == 'cset':
            return self.lift_cset(ins, fn)

        if m in ('sxtw', 'sxtb', 'sxth', 'uxtw', 'uxtb', 'uxth'):
            return self.lift_extend(ins, fn)

        if m in ('neg', 'negs', 'negw'):
            return self.lift_neg(ins, fn)

        if m in ('cinc', 'cincs', 'cneg', 'cnegs', 'cinv', 'cinvs'):
            return self.lift_cinc(ins, fn)

        if m in ('ubfx', 'sbfx', 'ubfiz', 'sbfiz', 'bfi', 'bfxil'):
            return self.lift_bitfield(ins, fn)

        if m in ('ldar', 'ldarb', 'ldarh', 'stlr', 'strb', 'strh',
                 'ldaxr', 'ldaxrb', 'ldaxrh', 'stlxr', 'stlxrb', 'stlxrh',
                 'ldxr', 'ldxrb', 'ldxrh', 'stxr', 'stxrb', 'stxrh'):
            return self.lift_atomic(ins, fn)

        if m in ('lsl', 'lsr', 'asr', 'ror'):
            return self.lift_shift(ins, fn)

        if m in ('mul', 'madd', 'msub', 'smull', 'umull', 'sdiv', 'udiv',
                 'smulh', 'umulh', 'mneg'):
            return self.lift_mul(ins, fn)

        if m in ('smaddl', 'umaddl', 'smsubl', 'umsubl',
                 'smaddl2', 'umaddl2', 'smsubl2', 'umsubl2'):
            return self.lift_mul_long(ins, fn)

        if m in ('tst', 'mvn', 'neg', 'negw', 'negs'):
            if ins.fp_rd is not None:
                return self.lift_vector_op(ins, fn)
            return self.lift_logic_flags(ins, fn)

        if m in ('fmov', 'fadd', 'fsub', 'fmul', 'fdiv', 'fneg', 'fabs',
                 'fsqrt', 'frintm', 'frintn', 'frintp', 'frintz', 'frinta', 'fcvt',
                 'scvtf', 'ucvtf', 'fcvtzs', 'fcvtzu', 'fmadd', 'fmsub',
                 'fcmp', 'fcmpe', 'fccmp', 'fccmpe', 'fcvtas', 'fcvtau', 'fcsel',
                 'fmin', 'fmax', 'fminnm', 'fmaxnm', 'fminp', 'fmaxp',
                 'faddp', 'fmulp', 'fsubp', 'fdivp',
                 'fnmul', 'fabd', 'fcvtpu', 'fcvtps',
                 'fcvtms', 'fcvtmu', 'fnmsub', 'fnmadd', 'frintx', 'frinti'):
            return self.lift_float(ins, fn)

        if m in ('cmeq', 'cmgt', 'cmge', 'cmhi', 'cmhs', 'cmlo', 'cmlt',
                 'fcmeq', 'fcmgt', 'fcmge', 'fcmle', 'fcmlt',
                 'dup', 'ins', 'umov', 'smov', 'movi', 'mvni',
                 'tbl', 'tbx', 'fmla', 'fmls', 'frecps', 'frecpe',
                 'frsqrts', 'frsqrte', 'bsl', 'zip1', 'zip2', 'mvn', 'neg', 'sshll', 'ushll'):
            return self.lift_vector_op(ins, fn)

        if m in ('ld1', 'ld2', 'ld3', 'ld4', 'st1', 'st2', 'st3', 'st4', 'ld1r'):
            return self.lift_vector_group(ins, fn)

        if m in ('ldr', 'str', 'ldrb', 'strb', 'ldrh', 'strh',
                 'ldrsb', 'ldrsh', 'ldrsw', 'ldur', 'stur',
                 'ldurb', 'ldurh', 'ldursw', 'sturb', 'sturh', 'ldursb', 'ldursh'):
            return self.lift_mem(ins, fn)

        if m == 'csetm':
            return self.lift_csetm(ins, fn)

        if m == 'udf':
            return self.lift_udf(ins, fn)

        if m in ('ldp', 'stp', 'ldpsw'):
            return self.lift_pair(ins, fn)

        if m == 'bl':
            callee = 'f_%x' % ins.target
            fn.calls.append(ins.target)
            return '%s(c);' % callee

        if m == 'b':
            # a branch to an address outside the function is a tail call: it goes
            # through the runtime and never comes back to this function
            return self.goto_or_call(fn, ins.target)

        if m == 'ret':
            return 'return;'

        if m.startswith('b.') or ins.op == 'bcond':
            # the condition is tested against the guest flags
            return self.lift_cond(ins, fn)

        if m in ('cbz', 'cbnz'):
            test = '(%s == 0)' % self.reg(ins.rd, ins.width)
            if m == 'cbnz':
                test = '(%s != 0)' % self.reg(ins.rd, ins.width)
            return self.cond_or_call(fn, test, ins.target)

        if m in ('tbz', 'tbnz'):
            bit = '((%s >> %d) & 1)' % (self.reg(ins.rd), ins.imm)
            test = '(%s == 0)' % bit if m == 'tbz' else '(%s != 0)' % bit
            return self.cond_or_call(fn, test, ins.target)

        if m == 'adr':
            return '%s = (uint64_t)0x%x;' % (self.reg(ins.rd), ins.address + ins.imm)

        if m == 'adrp':
            base = ins.address & ~0xFFF
            return '%s = (uint64_t)0x%x;' % (self.reg(ins.rd), base + ins.imm)

        if m == 'svc':
            # the guest's system call: the runtime handles it
            # the system call of the guest: the number says which one it is
            return 'guest_svc(c, 0x%x);' % ins.imm

        if m == 'blr':
            # An indirect call: the target comes from a register at run time. The
            # link register holds the address to come back to, so it is set first.
            fn.calls.append(None)
            return ('c->x[30] = (uint64_t)0x%x;\n'
                    'call_indirect(c, %s);' % (ins.address + 4, self.reg(ins.rn)))

        if m == 'br':
            # a jump table: the switch has one case per entry
            table = fn.tables.get(ins.address)
            if table is not None:
                return self.lift_jump_table(ins, fn, table)
            # Any other jump through a register goes through the runtime, which
            # knows every function of the program. It is a jump, not a call: the
            # function it goes to returns to the caller of this one, so the jump
            # does not come back here.
            fn.calls.append(None)
            return 'jump_indirect(c, %s);\nreturn;' % self.reg(ins.rn)

        raise Unsupported('cannot lift %r at 0x%x' % (ins.mnemonic, ins.address))

    def lift_addsub(self, ins, fn):
        t = self.type_for(ins.width)
        rd = self.store(ins.rd, ins.width)
        if rd is None:
            return None
        if ins.rd == 31:
            # the stack pointer: the value is an address, and the address the guest
            # uses is not the host's, so it is translated back
            if ins.rm is not None:
                value = '(%s %s %s)' % (self.reg(ins.rn, ins.width),
                                        C_OP[ins.mnemonic], self.reg(ins.rm, ins.width))
            else:
                value = '(%s %s %s)' % (self.reg(ins.rn, ins.width),
                                        C_OP[ins.mnemonic], self.imm(ins.imm))
            return '%s = (uint64_t)(%s);' % (rd, value)
        if ins.rm is not None:
            rm = self.reg(ins.rm, ins.width)
            if ins.shift:
                if ins.shift_type == 'ror':
                    # C has no rotate operator, so the runtime does it
                    rm = 'rotate_%s(%s, %d)' % ('64' if ins.width == 64 else '32',
                                                rm, ins.shift)
                else:
                    rm = '(%s %s %d)' % (rm, C_SHIFT[ins.shift_type or 'lsl'],
                                         ins.shift)
            value = '(%s %s %s)' % (self.reg(ins.rn, ins.width), C_OP[ins.mnemonic], rm)
        else:
            value = '(%s %s %s)' % (self.reg(ins.rn, ins.width), C_OP[ins.mnemonic],
                                    self.imm(ins.imm))
        return '%s = (%s)%s;' % (rd, t, value)

    def lift_movreg(self, ins, fn):
        rd = self.store(ins.rd, ins.width)
        value = '(%s)' % self.reg(ins.rm, ins.width)
        if rd is None:
            return None
        return '%s = (%s)%s;' % (rd, self.type_for(ins.width), value)

    def lift_cmp(self, ins, fn):
        """A compare sets the condition flags; the flags live in the context.

        The helper takes the two values, not their difference: the difference would
        overflow and the flags of a compare are not the flags of a subtraction.
        """
        if ins.rm is not None:
            rhs = self.reg(ins.rm, ins.width)
        else:
            rhs = self.imm(ins.imm)
        t = self.type_for(ins.width)
        return 'c->nzcv = flags_set_%s((%s)%s, (%s)%s);' % (
            '64' if ins.width == 64 else '32',
            t, self.reg(ins.rn, ins.width), t, rhs)

    def lift_flags(self, ins, fn):
        """A form that sets the condition flags (adds, subs, ands, ccmn)."""
        op = {'adds': '+', 'subs': '-', 'ands': '&', 'ccmn': '+',
              'cmn': '+'}.get(ins.mnemonic, '+')
        if ins.rm is not None:
            rhs = self.reg(ins.rm, ins.width)
        else:
            rhs = self.imm(ins.imm)
        t = self.type_for(ins.width)
        value = '(%s %s %s)' % (self.reg(ins.rn, ins.width), op, rhs)
        rd = self.store(ins.rd, ins.width)
        lines = []
        if rd is not None and ins.mnemonic != 'cmn':
            lines.append('%s = (%s)%s;' % (rd, t, value))
        if ins.mnemonic == 'cmn':
            value = '(0 - %s)' % value
        width = '64' if ins.width == 64 else '32'
        if ins.mnemonic == 'tst':
            # the test sets the flags of one value; there is no second one
            lines.append('c->nzcv = flags_test_%s((%s)(%s));' % (width, t, value))
        else:
            lines.append('c->nzcv = flags_set_%s((%s)(%s), (%s)(%s));'
                         % (width, t, value, t, value))
        return '\n'.join(lines)

    def lift_csel(self, ins, fn):
        """A conditional select: pick one of two registers by the condition."""
        rd = self.store(ins.rd, ins.width)
        if rd is None:
            return None
        if ins.rm is not None:
            other = self.reg(ins.rm, ins.width)
        else:
            other = '0'
        if ins.mnemonic == 'csinc':
            # the one that adds one
            other = '(%s + 1)' % self.reg(ins.rn, ins.width)
        elif ins.mnemonic == 'csinv':
            other = '(~%s)' % self.reg(ins.rn, ins.width)
        elif ins.mnemonic == 'csneg':
            other = '(0 - %s)' % self.reg(ins.rn, ins.width)
        return '%s = (%s)(%s ? %s : %s);' % (rd, self.type_for(ins.width),
                                             CONDITION_C[ins.cond],
                                             self.reg(ins.rn, ins.width),
                                             other)

    def lift_ccmp(self, ins, fn):
        """The compare that only happens when the condition holds."""
        if ins.rm is not None:
            rhs = self.reg(ins.rm, ins.width)
        else:
            rhs = self.imm(ins.imm)
        t = self.type_for(ins.width)
        width = '64' if ins.width == 64 else '32'
        value = '(%s - %s)' % (self.reg(ins.rn, ins.width), rhs)
        return ('if (%s) c->nzcv = flags_set_%s((%s)%s, (%s)%s);'
                % (CONDITION_C[ins.cond], width, t, value, t, value))

    def lift_ext(self, ins, fn):
        """The bytes of one register taken from another."""
        shift = ins.imm or 0
        # the bytes of the first register come first, then the ones of the second
        return ('c->v[%d] = (c->v[%d] >> %d) | (c->v[%d] << %d);'
                % (ins.fp_rd, ins.fp_rn, shift, ins.fp_rm, 128 - shift))

    def lift_cset(self, ins, fn):
        """A conditional set: 1 or 0 by the condition."""
        rd = self.store(ins.rd, ins.width)
        if rd is None:
            return None
        return '%s = (%s)(%s ? 1 : 0);' % (rd, self.type_for(ins.width), CONDITION_C[ins.cond])

    def lift_extend(self, ins, fn):
        """A sign or zero extension of a register."""
        rd = self.store(ins.rd, ins.width)
        if rd is None:
            return None
        src = self.reg(ins.rn, ins.width)
        if ins.mnemonic == 'sxtw':
            value = '(int64_t)(int32_t)%s' % src
        elif ins.mnemonic == 'sxtb':
            value = '(int64_t)(int8_t)%s' % src
        elif ins.mnemonic == 'sxth':
            value = '(int64_t)(int16_t)%s' % src
        elif ins.mnemonic == 'uxtw':
            value = '(uint64_t)(uint32_t)%s' % src
        elif ins.mnemonic == 'uxtb':
            value = '(uint64_t)(uint8_t)%s' % src
        else:
            value = '(uint64_t)(uint16_t)%s' % src
        return '%s = (uint64_t)%s;' % (rd, value)

    def lift_atomic(self, ins, fn):
        """An atomic or acquire/release load or store.

        The exclusive forms also write a status register, saying whether the access
        went through; the runtime runs one thread at a time, so it always does.
        """
        addr = self.address_expr(ins)
        mt = self.mem_type(ins)
        status = self.dst(ins.rm, ins.width) if ins.rm is not None else None
        if ins.mnemonic.startswith('st'):
            # a store from the zero register stores zeros
            src = '0' if self.dst(ins.rd, ins.width) is None else self.reg(ins.rd, ins.width)
            lines = ['*(%s *)(%s) = (%s)%s;' % (mt, addr, mt, src)]
            if status is not None:
                lines.append('%s = 0;' % status)
            return '\n'.join(lines)
        value = '*(const %s *)(%s)' % (mt, addr)
        dst = self.dst(ins.rd, ins.width)
        if dst is None:
            # a load into the zero register still accesses the memory, but the value
            # is thrown away; the status register of an exclusive load is kept
            lines = ['(void)%s;' % value]
        else:
            lines = ['%s = (%s)%s;' % (dst, self.type_for(ins.width), value)]
        if status is not None:
            lines.append('%s = 0;' % status)
        return '\n'.join(lines)

    def lift_mul_long(self, ins, fn):
        """The multiply with a long accumulator: the sources are 32-bit, the result 64."""
        rd = self.store(ins.rd, 64)
        if rd is None:
            return None
        signed = ins.mnemonic.startswith('s')
        sub = 'sub' in ins.mnemonic
        src = '(int64_t)(int32_t)%s' if signed else '(uint64_t)(uint32_t)%s'
        a = src % self.reg(ins.rn, 32)
        b = src % self.reg(ins.rm, 32)
        acc = self.reg(ins.extra, 64) if ins.extra is not None else '0'
        op = '-' if sub else '+'
        return '%s = (uint64_t)((%s * %s) %s %s);' % (rd, a, b, op, acc)

    def lift_logic_flags(self, ins, fn):
        """The logical forms that only set the flags."""
        if ins.mnemonic == 'mvn':
            value = '(~%s)' % (self.reg(ins.rn, ins.width) if ins.rn is not None
                               else self.imm(ins.imm))
        elif ins.mnemonic.startswith('neg'):
            value = '(0 - %s)' % (self.reg(ins.rn, ins.width) if ins.rn is not None
                                  else self.imm(ins.imm))
        else:
            # tst: the two values tested against each other
            if ins.rn is not None:
                value = '(%s & %s)' % (self.reg(ins.rd, ins.width),
                                       self.reg(ins.rn, ins.width))
            else:
                value = '(%s & %s)' % (self.reg(ins.rd, ins.width), self.imm(ins.imm))
        lines = []
        if ins.mnemonic == 'neg' or ins.mnemonic == 'negw':
            lines.append('%s = (%s)%s;' % (self.reg(ins.rd, ins.width),
                                           self.type_for(ins.width), value))
        width = '64' if ins.width == 64 else '32'
        if ins.mnemonic == 'tst':
            # the test sets the flags of one value; there is no second one
            lines.append('c->nzcv = flags_test_%s(%s);' % (width, value))
        else:
            lines.append('c->nzcv = flags_set_%s(%s, %s);' % (width, value, value))
        return '\n'.join(lines)

    def lift_neg(self, ins, fn):
        """The negation: the result goes into the register, and only the form with
        the s at the end also sets the flags."""
        rd = self.store(ins.rd, ins.width)
        if rd is None:
            return None
        value = '(0 - %s)' % self.reg(ins.rn, ins.width)
        lines = ['%s = (%s)%s;' % (rd, self.type_for(ins.width), value)]
        if ins.mnemonic == 'negs':
            # the flags come from the result compared with itself
            width = '64' if ins.width == 64 else '32'
            lines.append('c->nzcv = flags_set_%s((%s)(%s), (%s)(%s));'
                         % (width, value, value, value, value))
        return '\n'.join(lines)

    def lift_cinc(self, ins, fn):
        """A conditional increment: add one when the condition holds."""
        rd = self.store(ins.rd, ins.width)
        if rd is None:
            return None
        if ins.mnemonic.startswith('cneg'):
            step = '-1'
        elif ins.mnemonic.startswith('cinv'):
            step = '~%s' % self.reg(ins.rm, ins.width)
        else:
            step = '1'
        return '%s = (%s)(%s ? (%s + %s) : %s);' % (
            rd, self.type_for(ins.width), CONDITION_C[ins.cond],
            self.reg(ins.rn, ins.width), step, self.reg(ins.rn, ins.width))

    def lift_bitfield(self, ins, fn):
        """A bitfield move: extract or insert a run of bits."""
        rd = self.store(ins.rd, ins.width)
        if rd is None:
            return None
        t = self.type_for(ins.width)
        width = ins.imm
        pos = ins.extra
        mask = ((1 << width) - 1) if width < 64 else 0xffffffffffffffff
        if ins.mnemonic in ('ubfx', 'sbfx'):
            value = '((%s >> %d) & 0x%x)' % (self.reg(ins.rn, ins.width), pos, mask)
            if ins.mnemonic == 'sbfx':
                value = '((int64_t)(%s << %d)) >> %d' % (value, 64 - width, 64 - width)
        elif ins.mnemonic in ('ubfiz', 'sbfiz'):
            value = '((%s & 0x%x) << %d)' % (self.reg(ins.rn, ins.width), mask, pos)
        elif ins.mnemonic == 'bfi':
            value = '((%s & ~((%s)0x%x << %d)) | ((%s & 0x%x) << %d))' % (
                rd, t, mask, pos, self.reg(ins.rn, ins.width), mask, pos)
        else:      # bfxil
            value = '((%s & ~((%s)0x%x << %d)) | ((%s & 0x%x) << %d))' % (
                rd, t, mask, pos, self.reg(ins.rn, ins.width), mask, pos)
        return '%s = (%s)%s;' % (rd, t, value)

    def _base_of(self, mop):
        """The register number of a Capstone memory operand's base."""
        from decode_cs import GP_REGS
        if mop.mem.base not in GP_REGS:
            raise Unsupported('memory base %r' % mop.mem.base)
        return GP_REGS[mop.mem.base][1]

    def vecreg(self, n):
        """The C expression for a vector register, as its raw bits."""
        return 'c->v[%d]' % n

    def lift_float(self, ins, fn):
        """The floating point forms.

        The vector registers hold their raw bits, so a float move copies bits and the
        arithmetic reads and writes them through the float helpers of the runtime.
        """
        m = ins.mnemonic
        ops = ins.fp_ops or []
        vec = [o for o in ops if o[0] == 'vec']
        gp = [o for o in ops if o[0] == 'gp']
        imm = [o for o in ops if o[0] == 'imm']

        def vreg(n):
            return 'c->v[%d]' % n

        def kind_of(n):
            """The size of a vector register, as the letter the runtime helper uses."""
            for o in vec:
                if o[2] == n:
                    return o[1]
            return 'd'

        dst = vreg(ins.fp_rd)

        if m == 'fmov':
            if imm and not vec[1:]:
                # a float constant into a vector register
                k = kind_of(ins.fp_rd)
                c_type = 'float' if k == 's' else 'double'
                value = imm[0][1]
                return '%s = fp_to_%s((%s)%s);' % (dst, k, c_type, value)
            if gp and not vec[1:]:
                # a general purpose register to a vector register
                src = self.reg(gp[0][1], ins.width)
                return '%s = (%s)%s;' % (dst, self.type_for(ins.width), src)
            if gp and vec:
                # a vector register to a general purpose register
                src = vreg(vec[0][2])
                return '%s = (%s)%s;' % (self.reg(gp[0][1], ins.width),
                                         self.type_for(ins.width), src)
            # a vector register to a vector register
            if len(vec) < 2:
                raise Unsupported('fmov without a source register')
            return '%s = %s;' % (dst, vreg(vec[1][2]))

        if m in ('fcmp', 'fcmpe'):
            a = vreg(ins.fp_rn)
            if ins.fp_rm is None:
                b = '0.0'
            else:
                b = 'fp_%s(%s)' % (kind_of(ins.fp_rm), vreg(ins.fp_rm))
            return 'c->nzcv = flags_set_float(fp_%s(%s), %s);' % (kind_of(ins.fp_rn), a, b)

        if m in ('fccmp', 'fccmpe'):
            a = vreg(ins.fp_rn)
            if ins.fp_rm is None:
                b = '0.0'
            else:
                b = 'fp_%s(%s)' % (kind_of(ins.fp_rm), vreg(ins.fp_rm))
            nzcv = ((ins.imm or 0) & 0xF) << 60
            cmp_call = 'flags_set_float(fp_%s(%s), %s)' % (kind_of(ins.fp_rn), a, b)
            return 'if (%s) c->nzcv = %s; else c->nzcv = (c->nzcv & ~0xF000000000000000ULL) | 0x%xULL;' % (
                CONDITION_C[ins.cond], cmp_call, nzcv)

        # the unary forms: one source
        if m in ('fneg', 'fabs', 'fsqrt', 'frintm', 'frintn', 'frintp', 'frintz',
                 'frinta', 'frintx', 'frinti'):
            k = kind_of(vec[1][2])
            return '%s = fp_%s_%s(%s);' % (dst, m, k, vreg(vec[1][2]))

        # the convert to float from an integer
        if m in ('scvtf', 'ucvtf'):
            k = kind_of(ins.fp_rd)
            src = self.reg(gp[0][1], ins.width) if gp else '0'
            cast = '(double)(int64_t)%s' if m == 'scvtf' else '(double)(uint64_t)%s'
            return '%s = fp_to_%s(%s);' % (dst, k, cast % src)

        # the convert from float to an integer
        if m in ('fcvtzs', 'fcvtzu', 'fcvtas', 'fcvtau', 'fcvtpu', 'fcvtps',
                 'fcvtms', 'fcvtmu'):
            k = kind_of(vec[0][2])
            src = 'fp_%s(%s)' % (k, vreg(vec[0][2]))
            if m in ('fcvtpu', 'fcvtps'):
                round_fn = 'ceil' if k == 'd' else 'ceilf'
                src = '%s(%s)' % (round_fn, src)
            if m in ('fcvtms', 'fcvtmu'):
                # the round toward minus infinity
                round_fn = 'floor' if k == 'd' else 'floorf'
                src = '%s(%s)' % (round_fn, src)
            signed = m in ('fcvtzs', 'fcvtas', 'fcvtps', 'fcvtms')
            if gp:
                # the result goes into the general purpose register
                cast = 'int64_t' if signed else 'uint64_t'
                return '%s = (%s)(%s)%s;' % (self.reg(gp[0][1], ins.width),
                                             self.type_for(ins.width), cast, src)
            return '%s = fp_to_%s(%s);' % (dst, k, src)

        # a convert between float sizes
        if m == 'fcvt':
            kd = kind_of(ins.fp_rd)
            ks = kind_of(vec[1][2])
            return '%s = fp_convert_%s_%s(%s);' % (dst, kd, ks, vreg(vec[1][2]))

        # the arithmetic forms: two sources
        if m in ('fadd', 'fsub', 'fmul', 'fdiv', 'fnmul', 'fabd'):
            k = kind_of(ins.fp_rd)
            return '%s = fp_%s_%s(%s, %s);' % (dst, m, k, vreg(vec[1][2]), vreg(vec[2][2]))

        if m in ('fmin', 'fmax', 'fminnm', 'fmaxnm', 'fminp', 'fmaxp',
                 'faddp', 'fmulp', 'fsubp', 'fdivp'):
            k = kind_of(ins.fp_rd)
            if len(vec) == 2:
                return '%s = fp_%s_pair_%s(%s);' % (dst, m, k, vreg(vec[1][2]))
            return '%s = fp_%s_%s(%s, %s);' % (dst, m, k, vreg(vec[1][2]), vreg(vec[2][2]))

        if m == 'fcsel':
            return '%s = (%s ? %s : %s);' % (dst, CONDITION_C[ins.cond],
                                             vreg(vec[1][2]), vreg(vec[2][2]))

        if m in ('fmadd', 'fmsub', 'fnmadd', 'fnmsub'):
            # Rd, Rn, Rm, Ra: the product of the middle two is fused with the last
            k = kind_of(ins.fp_rd)
            if len(vec) < 4:
                raise Unsupported('%s without four registers' % m)
            return '%s = fp_%s_%s(%s, %s, %s);' % (dst, m, k, vreg(vec[1][2]),
                                                   vreg(vec[2][2]), vreg(vec[3][2]))

        raise Unsupported('float form %r not handled yet' % m)

    # ---- the forms that work on the whole 128-bit register ----

    def qform(self, ins):
        """True when the lanes of this instruction fill the whole register."""
        return (ins.fp_count or 0) * (ins.fp_es or 0) >= 128

    def vq(self, n):
        """The two halves of a vector register, as the lane helpers take them."""
        return '&c->v[%d], &c->vh[%d]' % (n, n)

    # The forms that need the whole register even when the destination is 64 bits:
    # xtn narrows 128 bits into 64, addv adds a whole register into one lane.
    Q_ALWAYS = ('xtn', 'xtn2', 'addp', 'addv', 'uzp1', 'uzp2', 'trn1', 'trn2',
                'rev64', 'rev32', 'rev16', 'cnt', 'shl', 'sshr', 'ushr', 'ushl',
                'bit', 'bif', 'uaddlv', 'saddlv', 'sha1h',
                'sqrshrn', 'sqrshrn2', 'uqrshrn', 'uqrshrn2', 'sqshrn', 'sqshrn2',
                'uqshrn', 'uqshrn2', 'shrn', 'shrn2', 'rshrn', 'rshrn2',
                'fcvtl', 'fcvtl2', 'smull', 'umull', 'smull2', 'umull2',
                'pmull', 'pmull2', 'uaddl', 'uaddl2', 'saddl', 'saddl2',
                'uabdl', 'uabdl2', 'sabdl', 'sabdl2',
                'smlal', 'smlal2', 'umlal', 'umlal2',
                'uhadd', 'shadd', 'urhadd', 'srhadd', 'shll', 'shll2', 'fcvtn')

    Q_FP3 = {'fmla': 'VQ_FMLA', 'fmls': 'VQ_FMLS', 'fadd': 'VQ_FADD',
             'fsub': 'VQ_FSUB', 'fmul': 'VQ_FMUL', 'fdiv': 'VQ_FDIV',
             'fmax': 'VQ_FMAX', 'fmin': 'VQ_FMIN', 'fmaxnm': 'VQ_FMAXNM',
             'fminnm': 'VQ_FMINNM', 'fabd': 'VQ_FABD'}
    Q_FP2 = {'fneg': 'VQ_FNEG', 'fabs': 'VQ_FABS', 'fsqrt': 'VQ_FSQRT',
             'frintm': 'VQ_FRINTM', 'frintn': 'VQ_FRINTN', 'frintp': 'VQ_FRINTP',
             'frintz': 'VQ_FRINTZ', 'frinta': 'VQ_FRINTA', 'frintx': 'VQ_FRINTX',
             'frinti': 'VQ_FRINTI'}
    Q_ADDL = {'uaddl': (0, 0), 'uaddl2': (0, 1), 'saddl': (1, 0), 'saddl2': (1, 1)}
    Q_ABDL = {'uabdl': (0, 0), 'uabdl2': (0, 1), 'sabdl': (1, 0), 'sabdl2': (1, 1)}
    Q_MLAL = {'smlal': (1, 0), 'smlal2': (1, 1), 'umlal': (0, 0), 'umlal2': (0, 1)}
    Q_HADD = {'uhadd': 0, 'shadd': 0, 'urhadd': 1, 'srhadd': 1}
    Q_INT3 = {'and': 'VQ_AND', 'orr': 'VQ_ORR', 'eor': 'VQ_EOR',
              'orn': 'VQ_ORN', 'eon': 'VQ_EON', 'bsl': 'VQ_BSL',
              'bit': 'VQ_BIT', 'bif': 'VQ_BIF', 'add': 'VQ_ADD', 'sub': 'VQ_SUB',
              'smax': 'VQ_SMAX', 'smin': 'VQ_SMIN', 'umax': 'VQ_UMAX',
              'umin': 'VQ_UMIN'}
    Q_AES = {'aese': (0, 1), 'aesd': (1, 1), 'aesmc': (0, 0), 'aesimc': (1, 0)}
    Q_SAT = {'sqadd': 'VQ_SQADD', 'uqadd': 'VQ_UQADD',
             'sqsub': 'VQ_SQSUB', 'uqsub': 'VQ_UQSUB'}
    Q_ABD = {'sabd': 'VQ_SABD', 'uabd': 'VQ_UABD'}
    Q_SHRN = {'sqrshrn': 'VQ_SQRSHRN', 'sqrshrn2': 'VQ_SQRSHRN2',
              'uqrshrn': 'VQ_UQRSHRN', 'uqrshrn2': 'VQ_UQRSHRN2',
              'sqshrn': 'VQ_SQSHRN', 'sqshrn2': 'VQ_SQSHRN2',
              'uqshrn': 'VQ_UQSHRN', 'uqshrn2': 'VQ_UQSHRN2',
              'shrn': 'VQ_SHRN', 'shrn2': 'VQ_SHRN2',
              'rshrn': 'VQ_RSHRN', 'rshrn2': 'VQ_RSHRN2'}
    Q_INT_IMM = {'and': 'VQ_IMM_AND', 'orr': 'VQ_IMM_ORR',
                 'eor': 'VQ_IMM_EOR', 'bic': 'VQ_IMM_BIC'}
    Q_CMP = {'cmeq': 'VQ_CMEQ', 'cmgt': 'VQ_CMGT', 'cmge': 'VQ_CMGE',
             'cmhi': 'VQ_CMHI', 'cmhs': 'VQ_CMHS', 'cmlo': 'VQ_CMLO',
             'cmlt': 'VQ_CMLT', 'cmle': 'VQ_CMLE', 'cmtst': 'VQ_CMTST',
             'fcmeq': 'VQ_FCMEQ',
             'fcmgt': 'VQ_FCMGT', 'fcmge': 'VQ_FCMGE', 'fcmlt': 'VQ_FCMLT',
             'fcmle': 'VQ_FCMLE'}
    Q_PERM = {'zip1': 'VQ_ZIP1', 'zip2': 'VQ_ZIP2', 'uzp1': 'VQ_UZP1',
              'uzp2': 'VQ_UZP2', 'trn1': 'VQ_TRN1', 'trn2': 'VQ_TRN2',
              'ext': 'VQ_EXT', 'rev64': 'VQ_REV64', 'rev32': 'VQ_REV32',
              'rev16': 'VQ_REV16'}
    Q_SHIFT = {'shl': 'VQ_SHL', 'sshr': 'VQ_SSHR', 'ushr': 'VQ_USHR',
               'ushl': 'VQ_USHL', 'usra': 'VQ_USRA', 'ssra': 'VQ_SSRA'}
    Q_REDUCE = {'addp': 'VQ_ADDP', 'addv': 'VQ_ADDV', 'cnt': 'VQ_CNT',
                'smaxv': 'VQ_SMAXV', 'umaxv': 'VQ_UMAXV',
                'sminv': 'VQ_SMINV', 'uminv': 'VQ_UMINV',
                'saddlv': 'VQ_SADDLV', 'uaddlv': 'VQ_UADDLV'}

    def lift_vector_q(self, ins, fn):
        """The forms that work on all 128 bits of the registers they name.

        Every helper here takes the two halves of a register through pointers, so the
        lanes above the first 64 bits are written too. The element size and the number
        of lanes come from the decoded instruction, not from a guess. A source written
        as one lane (v18.s[1]) is first copied into every lane of a scratch register,
        which is what the hardware's "by element" forms do.
        """
        prelude = []
        stmt = self._lift_vector_q(ins, prelude)
        if stmt is None:
            return None
        if prelude:
            return '{ ' + ' '.join(prelude) + ' ' + stmt + ' }'
        return stmt

    def lane_operands(self, ins):
        """Which vector operands are written as one lane, by their place in the text."""
        lane_of = {}
        index = 0
        for chunk in ins.text.split(','):
            chunk = chunk.strip()
            # a vector operand is written as v/s/d/h/b/q and a number; the general
            # purpose ones are w/x and do not take part here
            if not re.match(r'^[vsdhbq]\d', chunk):
                continue
            m = re.search(r'\.([bhsd])\}?\[(\d+)\]', chunk)
            if m:
                lane_of[index] = ({'b': 8, 'h': 16, 's': 32, 'd': 64}[m.group(1)],
                                  int(m.group(2)))
            index += 1
        return lane_of

    def _lift_vector_q(self, ins, prelude):
        """The lane-by-lane form of one instruction, or None when it is another one."""
        m = ins.mnemonic
        ops = ins.fp_ops or []
        vec = [o for o in ops if o[0] == 'vec']
        gp = [o for o in ops if o[0] == 'gp']
        if not vec:
            return None
        lane_of = self.lane_operands(ins)
        # a form whose lanes are known is lifted lane by lane, whatever the width of
        # the register it names; the ones without a shape keep the value helpers
        if not lane_of and not (ins.fp_es and ins.fp_count) and m not in self.Q_ALWAYS:
            return None

        es = ins.fp_es or (64 if vec[0][1] == 'd' else 32)
        scalar = vec[0][1] in ('b', 'h', 's', 'd')
        count = ins.fp_count or (1 if scalar else 128 // es)
        d = self.vq(vec[0][2])

        def src(i):
            """The register of operand i, or a copy of its named lane in every lane."""
            o = vec[i]
            if i in lane_of:
                lane_es, lane = lane_of[i]
                tmp = '_lane%d' % i
                prelude.append('uint64_t %s[2] = {0, 0};' % tmp)
                prelude.append(
                    'vecq_dup_lane(&%s[0], &%s[1], &c->v[%d], &c->vh[%d], %d, %d, %d);'
                    % (tmp, tmp, o[2], o[2], lane_es, 128 // lane_es, lane))
                return '&%s[0], &%s[1]' % (tmp, tmp)
            return self.vq(o[2])

        if m in self.Q_FP3:
            if len(vec) < 3:
                return None
            return 'vecq_fp3(%s, %s, %s, %d, %d, %s);' % (
                d, src(1), src(2), es, count, self.Q_FP3[m])

        if m in self.Q_FP2:
            if len(vec) < 2:
                return None
            return 'vecq_fp2(%s, %s, %d, %d, %s);' % (
                d, src(1), es, count, self.Q_FP2[m])

        # ---- the crypto extensions ----
        if m in self.Q_AES:
            inverse, add_key = self.Q_AES[m]
            if len(vec) < 2:
                return None
            if add_key:
                # the state is the destination; the only source is the round key
                return 'vecq_aes(%s, NULL, 0, %s, %d, 1);' % (d, src(1), inverse)
            return 'vecq_aes(%s, %s, NULL, 0, %d, 0);' % (d, src(1), inverse)

        if m == 'sha1h':
            return 'vecq_sha1h(%s, %s);' % (d, src(1))

        if m in ('sha1c', 'sha1p', 'sha1m'):
            if len(vec) < 3:
                return None
            return 'vecq_sha1x(%s, %s, %s, %d);' % (
                d, src(1), src(2), {'sha1c': 1, 'sha1p': 2, 'sha1m': 3}[m])

        if m == 'sha1su0':
            return 'vecq_sha1su0(%s, %s, %s);' % (d, src(1), src(2))

        if m == 'sha1su1':
            return 'vecq_sha1su1(%s, %s);' % (d, src(1))

        if m in ('sha256h', 'sha256h2'):
            if len(vec) < 3:
                return None
            return 'vecq_sha256h(%s, %s, %s, %d);' % (
                d, src(1), src(2), 1 if m == 'sha256h2' else 0)

        if m == 'sha256su0':
            return 'vecq_sha256su0(%s, %s);' % (d, src(1))

        if m == 'sha256su1':
            return 'vecq_sha256su1(%s, %s, %s);' % (d, src(1), src(2))

        # ---- the saturating forms and the absolute difference ----
        if m in self.Q_SAT:
            if len(vec) < 3:
                return None
            return 'vecq_sat3(%s, %s, %s, %d, %d, %s);' % (
                d, src(1), src(2), es, count, self.Q_SAT[m])

        if m in self.Q_ABD:
            if len(vec) < 3:
                return None
            return 'vecq_abd3(%s, %s, %s, %d, %d, %s);' % (
                d, src(1), src(2), es, count, self.Q_ABD[m])

        # ---- the long multiply: the sources are half as wide as the destination ----
        if m in ('smull', 'umull', 'smull2', 'umull2'):
            if len(vec) < 3:
                return None
            return 'vecq_mull(%s, %s, %s, %d, %d, %s, %d);' % (
                d, src(1), src(2), es // 2, count,
                'VQ_SMULL' if m.startswith('s') else 'VQ_UMULL',
                1 if m.endswith('2') else 0)

        if m in ('pmull', 'pmull2'):
            # the product of two lanes is twice as wide, so the sources' lane is half
            # of the one the destination names
            if len(vec) < 3:
                return None
            return 'vecq_pmull(%s, %s, %s, %d, %d, %d);' % (
                d, src(1), src(2), es // 2, count, 1 if m == 'pmull2' else 0)

        if m in self.Q_ADDL:
            sign, high = self.Q_ADDL[m]
            if len(vec) < 3:
                return None
            return 'vecq_addl(%s, %s, %s, %d, %d, %d, %d);' % (
                d, src(1), src(2), es // 2, count, sign, high)

        if m in self.Q_ABDL:
            sign, high = self.Q_ABDL[m]
            if len(vec) < 3:
                return None
            return 'vecq_abdl(%s, %s, %s, %d, %d, %d, %d);' % (
                d, src(1), src(2), es // 2, count, sign, high)

        if m in self.Q_MLAL:
            sign, high = self.Q_MLAL[m]
            if len(vec) < 3:
                return None
            return 'vecq_mlal(%s, %s, %s, %d, %d, %d, %d);' % (
                d, src(1), src(2), es // 2, count, sign, high)

        if m in self.Q_HADD:
            if len(vec) < 3:
                return None
            return 'vecq_hadd(%s, %s, %s, %d, %d, %d);' % (
                d, src(1), src(2), es, count, self.Q_HADD[m])

        if m in ('shll', 'shll2'):
            # the source shifted into twice the width: the amount is the width itself
            return 'vecq_widen(%s, %s, %d, %d, %d, 0, %d);' % (
                d, src(1), es // 2, count, es // 2, 1 if m == 'shll2' else 0)

        if m == 'fcvtn':
            # the double-precision lanes narrowed to single
            if es != 32:
                raise Unsupported('fcvtn from a size other than single')
            return 'vecq_fcvtn(%s, %s, %d);' % (d, src(1), count)

        if m in ('fcvtl', 'fcvtl2'):
            if es != 64:
                # half precision is not a lane size this runtime has
                raise Unsupported('fcvtl from half precision')
            return 'vecq_fcvtl(%s, %s, %d, %d, %d);' % (
                d, src(1), es, count, 1 if m == 'fcvtl2' else 0)

        # ---- the narrowing shifts ----
        if m in self.Q_SHRN:
            # the source lane is twice as wide as the destination's; the "2" forms
            # write the upper half of the destination
            n = count // 2 if m.endswith('2') else count
            return 'vecq_shrn(%s, %s, %d, %d, %s, %d);' % (
                d, src(1), es * 2, n, self.Q_SHRN[m], ins.imm or 0)

        if m in ('fmadd', 'fmsub', 'fnmadd', 'fnmsub'):
            if len(vec) < 4:
                return None
            neg_add = 1 if m in ('fnmadd', 'fnmsub') else 0
            neg_mul = 1 if m in ('fmsub', 'fnmadd') else 0
            return 'vecq_fma4(%s, %s, %s, %s, %d, %d, %d, %d);' % (
                d, src(1), src(2), src(3), es, count, neg_add, neg_mul)

        if m in ('mvn', 'neg'):
            # one source, and the other operand is the source again
            return 'vecq_int3(%s, %s, %s, %d, %d, %s);' % (
                d, src(1), src(1), es, count, 'VQ_NOT' if m == 'mvn' else 'VQ_NEG')

        if m in self.Q_INT_IMM and not any(o[0] == 'vec' for o in ops[1:]) and \
                any(o[0] == 'imm' for o in ops):
            # the destination is the only register: the constant sits in every lane
            value = (ins.imm or 0) << (getattr(ins, 'shift', 0) or 0)
            return 'vecq_int_imm(%s, %s, 0x%xULL, %d, %d, %s);' % (
                d, self.vq(vec[0][2]), value, es, count, self.Q_INT_IMM[m])

        if m in self.Q_INT3:
            if len(vec) < 3:
                return None
            return 'vecq_int3(%s, %s, %s, %d, %d, %s);' % (
                d, src(1), src(2), es, count, self.Q_INT3[m])

        if m in self.Q_CMP:
            if len(vec) == 2:
                # a compare against zero: the second register is not there
                return 'vecq_cmp(%s, %s, NULL, 0, %d, %d, %s);' % (
                    d, src(1), es, count, self.Q_CMP[m])
            return 'vecq_cmp(%s, %s, %s, %d, %d, %s);' % (
                d, src(1), src(2), es, count, self.Q_CMP[m])

        if m in self.Q_PERM:
            imm = ins.imm or 0
            b = src(2) if len(vec) > 2 else src(1)
            return 'vecq_perm(%s, %s, %s, %d, %d, %s, %d);' % (
                d, src(1), b, es, count, self.Q_PERM[m], imm)

        if m in ('xtn', 'xtn2'):
            # the destination names the narrow lane, the source lane is twice as wide.
            # xtn2 fills the upper half of the destination, so the source has half as
            # many lanes as the destination names.
            n = count if m == 'xtn' else count // 2
            return 'vecq_narrow(%s, %s, %d, %d, %d);' % (
                d, src(1), es * 2, n, 1 if m == 'xtn2' else 0)

        if m in ('sshll', 'ushll', 'sshll2', 'ushll2'):
            # the destination names the wide lane, the source lane is half as wide
            return 'vecq_widen(%s, %s, %d, %d, %d, %d, %d);' % (
                d, src(1), es // 2, count, ins.imm or 0,
                1 if m.startswith('s') else 0, 1 if m.endswith('2') else 0)

        if m in ('usra', 'ssra'):
            # the shifted source added into the destination
            return 'vecq_sra(%s, %s, %d, %d, %s, %d);' % (
                d, src(1), es, count, self.Q_SHIFT[m], ins.imm or 0)

        if m in self.Q_SHIFT:
            if m == 'ushl':
                if len(vec) < 3:
                    return None
                return 'vecq_shift(%s, %s, %s, %d, %d, %s, 0);' % (
                    d, src(1), src(2), es, count, self.Q_SHIFT[m])
            return 'vecq_shift(%s, %s, NULL, 0, %d, %d, %s, %d);' % (
                d, src(1), es, count, self.Q_SHIFT[m], ins.imm or 0)

        if m in self.Q_REDUCE:
            if m == 'addp' and len(vec) > 2:
                return 'vecq_reduce(%s, %s, %s, %d, %d, %s);' % (
                    d, src(1), src(2), es, count, self.Q_REDUCE[m])
            lane_es = 8 if m == 'cnt' else es
            return 'vecq_reduce(%s, %s, NULL, 0, %d, %d, %s);' % (
                d, src(1), lane_es, count, self.Q_REDUCE[m])

        if m == 'dup':
            if gp:
                return 'vecq_dup_gp(%s, (uint64_t)%s, %d, %d);' % (
                    d, self.reg(gp[0][1], ins.width), es, count)
            if len(vec) < 2:
                return None
            # the lane of a dup is named by the instruction itself
            return 'vecq_dup_lane(%s, %s, %d, %d, %d);' % (
                d, self.vq(vec[1][2]), es, count, ins.fp_lane or 0)

        return None

    def lift_crc32(self, ins):
        """The checksum forms: the bytes of the value folded into the accumulator."""
        m = ins.mnemonic
        bits = {'b': 8, 'h': 16, 'w': 32, 'x': 64}[m[-1]]
        poly_c = 1 if m[5] == 'c' else 0
        return ('c->x[%d] = (uint32_t)vecq_crc32((uint32_t)c->x[%d], '
                '(uint64_t)c->x[%d], %d, %d);'
                % (ins.rd, ins.rn, ins.rm, bits, poly_c))

    def lift_vector_op(self, ins, fn):
        """The vector forms that are not float arithmetic.

        These work on the whole register; the runtime helper of the same name does the
        work on the lanes.
        """
        m = ins.mnemonic
        ops = ins.fp_ops or []
        vec = [o for o in ops if o[0] == 'vec']
        if not vec:
            raise Unsupported('%s without a vector register' % m)
        dst = 'c->v[%d]' % vec[0][2]
        args = ', '.join('c->v[%d]' % o[2] for o in vec)
        if m == 'umov' or m == 'smov':
            # a move of a lane into a general purpose register
            gp = [o for o in ops if o[0] == 'gp']
            if not gp:
                raise Unsupported('%s without a general purpose register' % m)
            # the lane that is read: the source is the vector register, and the
            # size and the lane are in the instruction word
            source = vec[-1][2]
            size = ins.fp_es or ins.fp_size or 32
            lane = ins.fp_lane or 0
            dst = self.reg(gp[0][1], ins.width)
            get = 'vecq_get_lane(&c->v[%d], &c->vh[%d], %d, %d)' % (
                source, source, size, lane)
            if m == 'smov':
                # smov signs the lane before it widens it into the register
                st = {8: 'int8_t', 16: 'int16_t', 32: 'int32_t', 64: 'int64_t'}[size]
                return '%s = (%s)(%s)%s;' % (dst, self.type_for(ins.width), st, get)
            return '%s = (%s)%s;' % (dst, self.type_for(ins.width), get)
        if m == 'dup':
            # a lane copied into every lane
            gp = [o for o in ops if o[0] == 'gp']
            if gp:
                # the source is a general purpose register: the value is put into
                # every lane of the destination
                return '%s = vec_dup_gp%s(%s, %s);' % (
                    dst, self.arity(len(vec)), args,
                    self.reg(gp[0][1], ins.width))
            return '%s = vec_dup_%s%s(%s);' % (dst, vec[0][1],
                                              self.arity(len(vec)), args)
        if m == 'ins':
            return '%s = vec_ins_%s%s(%s);' % (dst, vec[0][1],
                                              self.arity(len(vec)), args)
        if m == 'mvn':
            return '%s = vec_mvn%s(%s);' % (dst, self.arity(len(vec)), args)
        if m == 'neg':
            return '%s = vec_neg%s(%s);' % (dst, self.arity(len(vec)), args)
        if m in ('sshll', 'ushll'):
            imm = 0
            for o in ops:
                if o[0] == 'imm': imm = o[1]
            src = vec[1][2] if len(vec) > 1 else vec[0][2]
            return '%s = vec_%s(c->v[%d], %d);' % (dst, m, src, imm)
        return '%s = vec_%s%s(%s);' % (dst, m, self.arity(len(vec)), args)

    def arity(self, count):
        """The suffix of the helper that takes this many operands.

        ARM64's vector instructions have one, two or three operands, and the
        runtime has one function for each of them.
        """
        if count < 1:
            count = 1
        if count > 4:
            count = 4
        return str(count)

    def lift_vector_group(self, ins, fn):
        """A load or store of a group of vector registers.

        ld1/st1 move the registers one after the other; ld2/ld3/ld4 and st2/st3/st4
        move the lanes gathered: one element of every register per position. A single
        lane (ld1 {v0.s}[1]) moves one element.
        """
        ops = ins.fp_ops or []
        vec = [o for o in ops if o[0] == 'vec']
        if not vec:
            raise Unsupported('%s without a vector register' % ins.mnemonic)
        mem = [o for o in ops if o[0] == 'mem']
        if not mem:
            raise Unsupported('%s without a memory operand' % ins.mnemonic)
        # the memory operand tells the base register and the offset
        mop = mem[0][1]
        base = self.reg(self._base_of(mop))
        addr = '%s + %d' % (base, mop.mem.disp) if mop.mem.disp else base
        if ins.mnemonic == 'ld1r':
            return 'c->v[%d] = vec_dup_gp2(0, *(const uint32_t *)(%s));' % (vec[0][2], addr)

        es = ins.fp_es or 8
        esz = es // 8
        count = ins.fp_count or (16 // esz)
        store = ins.mnemonic.startswith('st')
        lines = []

        if re.search(r'\.[bhsd]\}?\[', ins.text):
            # one lane of one register
            lane = ins.fp_lane or 0
            r = vec[0][2]
            t = {1: 'uint8_t', 2: 'uint16_t', 4: 'uint32_t', 8: 'uint64_t'}[esz]
            if store:
                lines.append('*(%s *)(%s) = (%s)vecq_get_lane(&c->v[%d], &c->vh[%d], %d, %d);'
                             % (t, addr, t, r, r, es, lane))
            else:
                lines.append('vecq_ins_lane(&c->v[%d], &c->vh[%d], '
                             '(uint64_t)*(const %s *)(%s), %d, %d);'
                             % (r, r, t, addr, es, lane))
            return '\n'.join(lines)

        n = len(vec)
        if ins.mnemonic in ('ld1', 'st1') or n == 1:
            step = max(8, count * esz)
            for i, o in enumerate(vec):
                r = o[2]
                if store:
                    lines.append('*(uint64_t *)(%s + %d) = c->v[%d];' % (addr, i * step, r))
                    if step >= 16:
                        lines.append('*(uint64_t *)(%s + %d) = c->vh[%d];'
                                     % (addr, i * step + 8, r))
                else:
                    lines.append('c->v[%d] = *(const uint64_t *)(%s + %d);' % (r, addr, i * step))
                    if step >= 16:
                        lines.append('c->vh[%d] = *(const uint64_t *)(%s + %d);'
                                     % (r, addr, i * step + 8))
                    else:
                        lines.append('c->vh[%d] = 0;' % r)
            return '\n'.join(lines)

        # the interleaved groups: the lane i of register r sits at place i * n + r
        t = {1: 'uint8_t', 2: 'uint16_t', 4: 'uint32_t', 8: 'uint64_t'}[esz]
        for i in range(count):
            for r_i, o in enumerate(vec):
                r = o[2]
                off = (i * n + r_i) * esz
                if store:
                    lines.append('*(%s *)(%s + %d) = (%s)vecq_get_lane(&c->v[%d], &c->vh[%d], %d, %d);'
                                 % (t, addr, off, t, r, r, es, i))
                else:
                    lines.append('vecq_ins_lane(&c->v[%d], &c->vh[%d], '
                                 '(uint64_t)*(const %s *)(%s + %d), %d, %d);'
                                 % (r, r, t, addr, off, es, i))
        if not store and count * esz < 16:
            for o in vec:
                lines.append('c->vh[%d] = 0;' % o[2])
        return '\n'.join(lines)

    def lift_shift(self, ins, fn):
        """A shift by a register or by a constant."""
        rd = self.store(ins.rd, ins.width)
        if rd is None:
            return None
        op = C_SHIFT[ins.mnemonic]
        if ins.rm is not None:
            amount = self.reg(ins.rm, ins.width)
        else:
            amount = '%d' % (ins.imm or 0)
        if ins.mnemonic == 'ror':
            # C has no rotate operator, so the runtime does it
            value = 'rotate_%s(%s, %s)' % ('64' if ins.width == 64 else '32',
                                           self.reg(ins.rn, ins.width), amount)
        else:
            value = '(%s %s %s)' % (self.reg(ins.rn, ins.width), op, amount)
        return '%s = (%s)%s;' % (rd, self.type_for(ins.width), value)

    def lift_mul(self, ins, fn):
        rd = self.store(ins.rd, ins.width)
        if rd is None:
            return None
        if ins.mnemonic == 'mul':
            value = '(%s * %s)' % (self.reg(ins.rn, ins.width), self.reg(ins.rm, ins.width))
        elif ins.mnemonic in ('smulh', 'umulh'):
            # the high half of the product: the runtime helper does the 64-bit multiply
            sign = 'signed' if ins.mnemonic == 'smulh' else 'unsigned'
            value = 'mul_high_%s(%s, %s)' % (sign, self.reg(ins.rn, ins.width),
                                              self.reg(ins.rm, ins.width))
        elif ins.mnemonic in ('madd', 'msub'):
            sign = '+' if ins.mnemonic == 'madd' else '-'
            value = '(%s %s %s * %s)' % (self.reg(ins.rn, ins.width), sign,
                                        self.reg(ins.rm, ins.width),
                                        self.reg(ins.extra, ins.width) if ins.extra else '0')
        elif ins.mnemonic in ('sdiv', 'udiv'):
            signed = ins.mnemonic == 'sdiv'
            a = ('(int64_t)%s' if signed else '%s') % self.reg(ins.rn, ins.width)
            b = ('(int64_t)%s' if signed else '%s') % self.reg(ins.rm, ins.width)
            value = '(%s / %s)' % (a, b)
        elif ins.mnemonic == 'mneg':
            a = self.reg(ins.rn, ins.width)
            b = self.reg(ins.rm, ins.width)
            value = '-(%s * %s)' % (a, b)
        elif ins.mnemonic in ('smull', 'umull'):
            # the multiply with a long result: the sources are 32-bit, the result 64
            signed = ins.mnemonic == 'smull'
            src = '(int64_t)(int32_t)%s' if signed else '(uint64_t)(uint32_t)%s'
            a = src % self.reg(ins.rn, 32)
            b = src % self.reg(ins.rm, 32)
            return '%s = (uint64_t)(%s * %s);' % (rd, a, b)
        else:
            fn.unsupported.append((ins.address, ins.text))
            return '/* unsupported: %s */' % ins.text
        return '%s = (%s)%s;' % (rd, self.type_for(ins.width), value)

    def lift_csetm(self, ins, fn):
        rd = self.store(ins.rd, ins.width)
        if rd is None:
            return None
        cond = CONDITION_C[ins.cond]
        mask = '0xffffffffffffffffULL' if ins.width == 64 else '0xffffffffU'
        return '%s = (%s) ? %s : 0;' % (rd, cond, mask)

    def lift_udf(self, ins, fn):
        return '/* udf #%d */ guest_bad_call(0x%x); return;' % (ins.imm, ins.address)

    def lift_bic(self, ins, fn):
        """The bits that are clear: the result is the source with some bits removed."""
        rd = self.store(ins.rd, ins.width)
        if rd is None:
            return None
        if ins.rm is not None:
            rhs = self.reg(ins.rm, ins.width)
        else:
            rhs = self.imm(ins.imm)
        shift = ins.shift or 0
        value = '(%s & ~(%s << %d))' % (self.reg(ins.rn, ins.width), rhs, shift)
        return '%s = (%s)%s;' % (rd, self.type_for(ins.width), value)

    def lift_vector_bits(self, ins, fn):
        """The bitwise forms that work on whole vector registers."""
        op = C_OP[ins.mnemonic]
        vec = [o for o in (ins.fp_ops or []) if o[0] == 'vec']
        if len(vec) < 3:
            raise Unsupported('%s without two vector registers' % ins.mnemonic)
        a = self.vecreg(vec[1][2])
        b = self.vecreg(vec[2][2])
        if ins.mnemonic == 'orn':
            value = '(%s | (~%s))' % (a, b)
        elif ins.mnemonic == 'eon':
            value = '(%s ^ (~%s))' % (a, b)
        else:
            value = '(%s %s %s)' % (a, op, b)
        return '%s = %s;' % (self.vecreg(ins.fp_rd), value)

    def lift_bits(self, ins, fn):
        """The bit counting and reversing forms."""
        rd = self.store(ins.rd, ins.width)
        if rd is None:
            return None
        src = self.reg(ins.rn, ins.width)
        t = self.type_for(ins.width)
        if ins.mnemonic == 'clz':
            value = '(%s ? __builtin_clzll(%s) : %d)' % (src, src, ins.width)
        elif ins.mnemonic == 'cls':
            value = '(%s ? __builtin_clzll((%s) << 1) : %d)' % (src, src, ins.width)
        elif ins.mnemonic == 'rbit':
            value = '__builtin_bitreverse64(%s)' % src
        elif ins.mnemonic == 'rev':
            value = '__builtin_bswap64(%s)' % src
        elif ins.mnemonic == 'rev32':
            value = '(__builtin_bswap32((uint32_t)%s) | ((uint64_t)__builtin_bswap32((uint32_t)(%s >> 32)) << 32))' % (src, src)
        else:
            value = '((%s >> 8) | (%s << 8))' % (src, src)
        return '%s = (%s)%s;' % (rd, t, value)

    def lift_logic(self, ins, fn):
        t = self.type_for(ins.width)
        rd = self.store(ins.rd, ins.width)
        op = C_OP.get(ins.mnemonic)
        if op is None:
            raise Unsupported('no C operator for %r' % ins.mnemonic)
        if ins.rm is not None:
            rhs = self.reg(ins.rm, ins.width)
        else:
            rhs = self.imm(ins.imm)
        if rd is None:
            return None
        left = self.reg(ins.rn, ins.width)
        if ins.mnemonic == 'orn':
            # the inverted or: the source is inverted first
            value = '(%s | (~%s))' % (left, rhs)
        elif ins.mnemonic == 'eon':
            value = '(%s ^ (~%s))' % (left, rhs)
        else:
            value = '(%s %s %s)' % (left, op, rhs)
        return '%s = (%s)%s;' % (rd, t, value)

    def lift_move_wide(self, ins, fn):
        t = self.type_for(ins.width)
        rd = self.reg(ins.rd, ins.width)
        if ins.mnemonic == 'movn':
            # movn inverts the bits of the immediate
            value = '(~%s)' % self.imm(ins.imm)
        elif ins.mnemonic == 'movz':
            value = self.imm(ins.imm)
        else:                       # movk keeps the other bits and replaces one half
            value = '((%s & ~((%s)0x%x << %d)) | ((%s)0x%x << %d))' % (
                rd, t, 0xffff, ins.shift, t, ins.imm, ins.shift)
        if ins.width == 32:
            return '%s = (%s)(uint32_t)%s;' % (rd, t, value)
        return '%s = (%s)%s;' % (rd, t, value)

    def lift_mem(self, ins, fn):
        addr = self.address_expr(ins)
        if ins.fp_rd is not None:
            return self.lift_vec_mem(ins, addr)
        mt = self.mem_type(ins)
        out = []
        if ins.mnemonic.startswith(('str', 'stur')):
            # a store from the zero register stores zeros; register 31 here is xzr,
            # not the stack pointer
            src = '0' if ins.rd is None else self.reg(ins.rd, ins.width)
            out.append('*(%s *)(%s) = (%s)%s;' % (mt, addr, mt, src))
        else:
            # a load: the memory holds ins.mem_width bits, the destination gets
            # ins.width
            rd = self.store(ins.rd, ins.width)
            if rd is not None:
                value = '*(const %s *)(%s)' % (mt, addr)
                t = self.type_for(ins.width)
                if ins.signed:
                    st = {8: 'int8_t', 16: 'int16_t',
                          32: 'int32_t', 64: 'int64_t'}[ins.mem_width]
                    out.append('%s = (%s)(%s)%s;' % (rd, t, st, value))
                else:
                    out.append('%s = (%s)%s;' % (rd, t, value))
        if ins.writeback:
            # the base register takes the address the access worked on (before) or
            # the address plus the step (after)
            out.append('%s = (uint64_t)(%s);'
                       % (self.reg(ins.rn), self.writeback_expr(ins)))
        if not out:
            return None
        return '\n'.join(out)

    def lift_vec_pair(self, ins):
        """A pair load or store of two vector registers."""
        addr = self.address_expr(ins)
        step = 8 if ins.mem_width == 64 else 16
        if ins.fp_rm is None:
            raise Unsupported('a pair without a second register')
        lines = []
        for n, reg in ((0, ins.fp_rd), (step, ins.fp_rm)):
            if ins.mnemonic.startswith('st'):
                lines.append('*(uint64_t *)(%s + %d) = c->v[%d];' % (addr, n, reg))
                if step == 16:
                    lines.append('*(uint64_t *)(%s + %d) = c->vh[%d];'
                                 % (addr, n + 8, reg))
            else:
                lines.append('c->v[%d] = *(const uint64_t *)(%s + %d);' % (reg, addr, n))
                if step == 16:
                    lines.append('c->vh[%d] = *(const uint64_t *)(%s + %d);'
                                 % (reg, addr, n + 8))
        return '\n'.join(lines)

    def lift_vec_mem(self, ins, addr):
        """A load or store of a vector register."""
        width = ins.mem_width
        if width == 128:
            # a 128-bit register is two halves, and both of them are moved
            if ins.mnemonic.startswith('str'):
                return ('*(uint64_t *)(%s) = c->v[%d];\n'
                        '*(uint64_t *)(%s + 8) = c->vh[%d];'
                        % (addr, ins.fp_rd, addr, ins.fp_rd))
            return ('c->v[%d] = *(const uint64_t *)(%s);\n'
                    'c->vh[%d] = *(const uint64_t *)(%s + 8);'
                    % (ins.fp_rd, addr, ins.fp_rd, addr))
        t = {8: 'uint8_t', 16: 'uint16_t', 32: 'uint32_t', 64: 'uint64_t'}[width]
        if ins.mnemonic.startswith('str'):
            return '*(%s *)(%s) = (%s)c->v[%d];' % (t, addr, t, ins.fp_rd)
        # a load of the D/S/H/B view clears the rest of the register, as the hardware
        # does when it writes less than the whole V one
        return 'c->v[%d] = (%s)*(const %s *)(%s);\nc->vh[%d] = 0;' % (
            ins.fp_rd, t, t, addr, ins.fp_rd)

    def lift_pair(self, ins, fn):
        if ins.fp_rd is not None:
            return self.lift_vec_pair(ins)

        addr = self.address_expr(ins)
        t = self.type_for(ins.width)
        if ins.mnemonic == 'stp':
            out = []
            if ins.rd is not None and ins.rd >= 0:
                out.append('*(%s *)(%s) = (%s)%s;'
                           % (t, addr, t, self.reg(ins.rd, ins.width)))
            if ins.rm is not None and ins.rm >= 0:
                out.append('*(%s *)(%s + %d) = (%s)%s;'
                           % (t, addr, ins.width // 8, t, self.reg(ins.rm, ins.width)))
            if ins.writeback:
                # the writeback puts a guest address in the base register
                out.append('%s = (uint64_t)(%s);'
                           % (self.reg(ins.rn), self.writeback_expr(ins)))
            return '\n'.join(out)
        if ins.mnemonic == 'ldpsw':
            # the pair load with sign extension: the memory holds 32-bit values
            step = 4
            st = 'int32_t'
        else:
            step = ins.width // 8
            st = t
        out = []
        rd = self.store(ins.rd, ins.width)
        if rd is not None:
            out.append('%s = (%s)*(const %s *)(%s);' % (rd, t, st, addr))
        rm = self.store(ins.rm, ins.width)
        if rm is not None:
            out.append('%s = (%s)*(const %s *)(%s + %d);'
                       % (rm, t, st, addr, step))
        if ins.writeback:
            out.append('%s = (uint64_t)(%s);'
                       % (self.reg(ins.rn), self.writeback_expr(ins)))
        return '\n'.join(out)

    def writeback_expr(self, ins):
        """The C expression for the address a writeback puts in the base register.

        The writeback is either before the access (the address it works on) or after
        it (the address plus the step).
        """
        if ins.writeback == 'post':
            # the access was at the base itself; the base takes the base plus the step
            return '%s + %s' % (self.guest_address(ins), self.imm(ins.extra))
        return self.guest_address(ins)

    def guest_address(self, ins):
        """The C expression for the guest's own address of a load or a store."""
        base = self.reg(ins.rn)
        if ins.index is not None:
            return '%s + %s' % (base, self.reg(ins.index))
        if ins.imm:
            return '%s + %s' % (base, self.imm(ins.imm))
        return base

    def address_expr(self, ins):
        """The C expression for the address a load or store works on.

        The guest's addresses are translated to the host's, because the host cannot
        always give out the addresses the guest uses.
        """
        base = self.reg(ins.rn)
        if ins.index is not None:
            offset = '%s + %s' % (base, self.reg(ins.index))
        elif ins.imm:
            offset = '%s + %s' % (base, self.imm(ins.imm))
        else:
            offset = base
        return 'guest_ptr(%s)' % offset

    def mem_type(self, ins):
        return {8: 'uint8_t', 16: 'uint16_t', 32: 'uint32_t', 64: 'uint64_t'}[ins.mem_width]

    def lift_jump_table(self, ins, fn, table):
        """A jump table: a switch with one case per entry of the table.

        The index is the register the table was read with, and each case goes to the
        address the entry points at. The default case is the branch the bounds check
        sends the index to.

        The entries were read when the table was found, so the switch does not read
        the table again: the guest's memory is not mapped while the code is lifted.
        The instructions that read the table are left out for the same reason.
        """
        index = self.reg(table.index, 32)
        lines = ['switch (%s) {' % index]
        for n, target in enumerate(table.entries):
            if target is None:
                continue
            lines.append('case %d: %s' % (n, self.goto_or_call(fn, target)))
        if table.default is not None:
            lines.append('default: %s' % self.goto_or_call(fn, table.default))
        else:
            lines.append('default: call_indirect(c, 0x%x); return;' % ins.address)
        lines.append('}')
        return '\n'.join(lines)

    def goto_or_call(self, fn, target):
        """The C for a jump to an address: a goto inside the function, a call outside."""
        # A target that lies inside the function's own range gets a label, even when
        # the instructions there come after the ret: the case blocks of a jump table
        # are laid out that way, and each of them ends with its own ret.
        if fn.address <= target < fn.end:
            if target not in fn.labels:
                fn.labels.append(target)
            return 'goto L_%x;' % target
        fn.calls.append(target)
        return 'call_at(c, 0x%x); return;' % target

    def cond_or_call(self, fn, test, target):
        """A conditional branch to an address: a goto inside, a call outside."""
        if not (fn.address <= target < fn.end):
            fn.calls.append(target)
            return 'if (%s) call_at(c, 0x%x);' % (test, target)
        if target not in fn.labels:
            fn.labels.append(target)
        return 'if (%s) goto L_%x;' % (test, target)

    def lift_cond(self, ins, fn):
        """A conditional branch: test the guest's condition flags.

        The flags sit in c->nzcv as N Z C V, from bit 63 down, which is the order the
        ARM condition codes read them.
        """
        test = CONDITION_C[ins.cond]
        # a branch to a label outside this function goes through the runtime, which
        # knows the whole program; a branch inside stays a plain goto
        return self.cond_or_call(fn, test, ins.target)

    # ---- lifting a whole function
    def lift_function(self, address, words, tables=None, entries=()):
        """Lift the instruction words of one function.

        tables maps the address of a branch to the jump table it uses, as the
        jumptables module found it.

        entries are addresses the rest of the program names as code: a relocation or
        a pointer can point at a block inside the function, which then needs a label
        of its own even when no branch of this function reaches it.
        """
        fn = Function(address=address, name='f_%x' % address)
        fn.size = len(words) * 4
        fn.end = address + fn.size
        fn.tables = tables or {}
        # an address the program names as code gets a label, so the switch that enters
        # the body can start there
        for at in entries:
            if address < at < fn.end and at not in fn.labels:
                fn.labels.append(at)
        # the instructions that read a jump table are left out: the switch replaces
        # them, and the guest's memory is not mapped while the code is lifted
        for table in fn.tables.values():
            fn.skip.update(table.reads)
        for i, word in enumerate(words):
            at = address + i * 4
            if at in fn.skip:
                continue
            try:
                ins = decode(word, at)
            except Unsupported as e:
                fn.unsupported.append((at, str(e)))
                fn.body.append((at, '/* unsupported at 0x%x: %s */' % (at, e)))
                continue
            try:
                stmt = self.lift(ins, fn)
            except Unsupported as e:
                fn.unsupported.append((at, str(e)))
                stmt = '/* unsupported at 0x%x: %s */' % (at, e)
            except Exception as e:
                # a form the lifter did not expect: it is reported, never guessed at
                fn.unsupported.append((at, '%s: %s' % (type(e).__name__, e)))
                stmt = '/* unsupported at 0x%x: %s */' % (at, e)
            fn.body.append((at, stmt))
        self.funcs[address] = fn
        return fn

    def render(self, fn, declare=None):
        """The C text of one lifted function.

        Every statement keeps the address of the instruction it came from, so the
        labels a branch points at land in the right place.

        declare lists the functions that are called but not defined here; they are
        declared before the body, because C wants to know them first.
        """
        out = []
        for name in declare or []:
            out.append('void %s(Ctx *c);' % name)
        if declare:
            out.append('')
        # A guest can jump to any address inside a function, not only its start: a
        # shared epilogue block or a tail-merged case block has no entry of its own.
        # The body lives in one function that takes the address to enter at, and the
        # name the rest of the module calls starts at the top.
        out.append('void %s_at(Ctx *c, uint64_t at) {' % fn.name)
        labels = set(fn.labels)
        out.append('    switch (at) {')
        for at in sorted(labels):
            out.append('    case 0x%x: goto L_%x;' % (at, at))
        out.append('    }')
        out.append('    if (at != 0x%x) { guest_bad_call(at); return; }' % fn.address)
        for at, stmt in fn.body:
            if at in labels:
                out.append('L_%x:' % at)
            if stmt:
                out.append('    ' + stmt)
        # a label at the very end of the function has no statement of its own
        for at in sorted(labels):
            if not any(a == at for a, _ in fn.body):
                out.append('L_%x: ;' % at)
        out.append('}')
        out.append('')
        out.append('void %s(Ctx *c) { %s_at(c, 0x%x); }'
                   % (fn.name, fn.name, fn.address))
        return '\n'.join(out)

    def declarations(self, functions):
        """The forward declarations the module needs.

        A function can call one that comes later in the file, so every function is
        declared before any of them is defined.
        """
        return ['void %s(Ctx *c);' % fn.name for fn in functions]
