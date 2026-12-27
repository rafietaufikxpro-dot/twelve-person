"""Recognise the jump tables in a guest function.

Clang lowers a dense switch to a bounds check, a table load and an add to an anchor:

    adrp x9, table          the table's page
    add  x9, x9, #off       the table's address
    adr  x10, anchor        the anchor the entries are counted from
    ldrb w11, [x9, x8]      one byte of the table
    add  x10, x10, x11, lsl #2   the anchor plus the entry times four
    br   x10

Some code uses a table of 32-bit offsets instead of a table of bytes. Both are found
here, by watching what each register holds while the function is read from top to
bottom.

A register can hold:
    ('const', value)          a known address
    ('table', base, index)    the value loaded from a table, base is the table's address
    ('anchor', base, inner)   an anchor plus the value of another register

The bounds of the table are not known from these instructions alone, so the table is
read from the module image up to the first entry that does not look like an address.

Run: python tools/lifter/jumptables.py <elf> [--limit N]
"""
import struct
from pathlib import Path

from decode_cs import Unsupported, get_decoder


class Value:
    """What a register holds, as far as the table search knows."""
    __slots__ = ('kind', 'value', 'index', 'inner', 'width', 'scale', 'read_at')

    def __init__(self, kind, value=None, index=None, inner=None, width=64, read_at=None):
        self.kind = kind          # 'const', 'table' or 'anchor'
        self.value = value        # the address, for 'const'
        self.index = index        # the index register, for 'table'
        self.inner = inner        # the value added to the anchor, for 'anchor'
        self.width = width        # the width of the table entry, in bits
        self.scale = 4            # what an entry is multiplied by
        self.read_at = read_at    # the instruction address that loaded this table entry

    def __repr__(self):
        if self.kind == 'const':
            return 'const 0x%x' % self.value
        if self.kind == 'table':
            return 'table 0x%x[%d] (%d bits)' % (self.value, self.index, self.width)
        return 'anchor 0x%x + %r' % (self.value, self.inner)


class JumpTable:
    """One jump table: where it is, how wide its entries are and how it is read."""
    __slots__ = ('address', 'base', 'index', 'width', 'anchor', 'entries', 'branch',
                 'scale', 'count', 'default', 'reads')

    def __init__(self, address, base, index, width, anchor, branch):
        self.address = address    # where the table is read
        self.base = base          # the table's address
        self.index = index        # the register that holds the index
        self.width = width        # the width of an entry, in bits
        self.anchor = anchor      # the address the entries are counted from, or None
        self.entries = []         # the targets, once they are read
        self.branch = branch      # the address of the branch that uses the table
        self.scale = 4            # what an entry is multiplied by
        self.count = 0            # how many entries the table has
        self.default = None       # where the branch goes when the index is too big
        self.reads = []           # the addresses of the instructions that read it

    def __repr__(self):
        return ('JumpTable(at 0x%x, base 0x%x, index x%d, %d bits, anchor %s)'
                % (self.address, self.base, self.index, self.width,
                   '0x%x' % self.anchor if self.anchor is not None else 'none'))


def _page(value):
    """The page an adrp points at."""
    return value & ~0xFFF


class TableFinder:
    """Finds the jump tables of one function.

    The function's instructions are read from top to bottom and what each register
    holds is remembered, so the branch at the end can be matched against the pattern.
    """

    def __init__(self, decoder=None):
        self.decoder = decoder or get_decoder()
        self.reads = []       # the addresses of the instructions that read a table

    def find(self, words, address):
        """The jump tables of the function whose words start at address.

        words is a list of (address, word) pairs, in the order the guest runs them.
        """
        regs = {}
        tables = []
        bounds = {}             # reg -> (limit, default_target) from cmp + b.hi/hs/gt/ge
        pending_cmp = None      # (reg, imm) from the immediately preceding cmp reg, #imm
        switch_bounds = {}      # target_addr -> (reg, limit) from cmp + b.ls/le/lo/lt
        pending = None          # the table a branch would use, before its branch
        self.reads = []         # the instructions that read a table, in this function

        for at, word in words:
            try:
                ins = self.decoder.decode(word, at)
            except Unsupported:
                continue
            m = ins.mnemonic

            if m == 'adr':
                regs[ins.rd] = Value('const', ins.address + ins.imm)
                pending = None

            elif m == 'adrp':
                regs[ins.rd] = Value('const', _page(ins.address + ins.imm))

            elif m in ('add', 'adds'):
                # the shift on the second operand says what an entry is multiplied by
                scale = 1
                if ins.rm is not None and ins.shift_type == 'lsl' and ins.shift:
                    scale = 1 << ins.shift
                self._handle_add(ins, regs, scale)

            elif m in ('ldr', 'ldur'):
                self._handle_load(ins, regs, at)

            elif m in ('ldrb', 'ldrsb', 'ldrh', 'ldrsh', 'ldrsw'):
                self._handle_load(ins, regs, at)

            elif m.startswith('b.') or ins.op == 'bcond':
                cond = m[2:] if m.startswith('b.') else ''
                if pending_cmp is not None:
                    reg, imm = pending_cmp
                    # Range-out branches (hi/gt/hs/ge): target is the default case
                    if cond in ('hi', 'gt', 'hs', 'ge', 'cs'):
                        cnt = imm + 1 if cond in ('hi', 'gt') else imm
                        bounds[reg] = (cnt, ins.target)
                    # Range-in branches (ls/le/lo/lt): target is the switch block itself
                    elif cond in ('ls', 'le', 'lo', 'lt', 'cc'):
                        cnt = imm + 1 if cond in ('ls', 'le') else imm
                        if ins.target is not None:
                            switch_bounds[ins.target] = (reg, cnt)
                    pending_cmp = None

            elif m in ('br', 'blr'):
                value = regs.get(ins.rn)
                table = self._table_of(value, regs, at, ins.mnemonic)
                if table is not None:
                    # Prefer an explicit range-in branch targeting this switch block
                    matched = None
                    for tgt, (reg, cnt) in switch_bounds.items():
                        if reg == table.index and tgt <= at <= tgt + 64:
                            matched = cnt
                            break
                    if matched is not None:
                        table.count = matched
                    else:
                        limit = bounds.pop(table.index, None)
                        if limit is not None:
                            table.count = limit[0]
                            table.default = limit[1]
                    tables.append(table)
                pending = None

            elif m == 'cmp':
                # the bounds check: what the index is compared against
                if ins.rm is None and ins.imm is not None:
                    pending_cmp = (ins.rn, ins.imm)
                else:
                    pending_cmp = None

            elif m in ('movz', 'movn', 'movk', 'movreg'):
                # a move changes what the register holds
                if m == 'movk':
                    pass                    # a movk keeps the other bits
                elif m == 'movreg':
                    regs[ins.rd] = regs.get(ins.rm, Value('const', 0))
                else:
                    regs[ins.rd] = Value('const', ins.imm)

            else:
                # any other instruction may change the register, so it is forgotten
                for reg in (ins.rd, ins.rn, ins.rm):
                    if reg is not None and reg >= 0:
                        regs.pop(reg, None)

        return tables

    def _handle_add(self, ins, regs, scale=None):
        """An add may build the table's address or the anchor."""
        left = regs.get(ins.rn)
        right = regs.get(ins.rm) if ins.rm is not None else None

        # the anchor plus the value of a table entry
        if left is not None and left.kind == 'const' and right is not None and right.kind == 'table':
            value = Value('anchor', left.value, inner=right)
            value.scale = scale or 4
            regs[ins.rd] = value
            return

        # the table's page plus the offset
        if left is not None and left.kind == 'const' and ins.imm:
            regs[ins.rd] = Value('const', left.value + ins.imm)
            return

        # the anchor plus the value of another register
        if left is not None and left.kind == 'const' and right is not None:
            regs[ins.rd] = Value('anchor', left.value, inner=right)
            return

        regs.pop(ins.rd, None)

    def _handle_load(self, ins, regs, at):
        """A load may read one entry of a table."""
        base = regs.get(ins.rn)
        if base is None or base.kind != 'const':
            regs.pop(ins.rd, None)
            return

        if ins.index is None:
            regs.pop(ins.rd, None)
            return

        # the width of the entry comes from the form of the load
        width = {8: 8, 16: 16, 32: 32, 64: 64}.get(ins.mem_width, 64)
        regs[ins.rd] = Value('table', base.value, index=ins.index, width=width, read_at=at)
        self.reads.append(at)

    def _table_of(self, value, regs, at, mnemonic):
        """The jump table a branch uses, if the register holds one."""
        if value is None:
            return None
        if value.kind == 'anchor':
            inner = value.inner
            if inner is not None and inner.kind == 'table':
                table = JumpTable(at, inner.value, inner.index, inner.width,
                                  value.value, at)
                table.scale = getattr(value, 'scale', 4)
                if inner.read_at is not None:
                    table.reads = [inner.read_at]
                return table
            # the anchor plus an index that is not from a table: a plain jump
            return None
        if value.kind == 'table':
            # a table of full addresses: the branch goes straight to the entry
            table = JumpTable(at, value.value, value.index, value.width, None, at)
            if value.read_at is not None:
                table.reads = [value.read_at]
            return table
        return None


def read_entries(image, base, width, limit=4096):
    """The entries of a table, read from the module image.

    The image is the file, and the table's address is a guest address, so the caller
    must have mapped it; see Image.read.
    """
    entries = []
    if width == 8:
        for i in range(limit):
            off = base + i
            if off + 1 > len(image):
                break
            entries.append(image[off])
        return entries
    if width == 16:
        for i in range(limit):
            off = base + i * 2
            if off + 2 > len(image):
                break
            entries.append(struct.unpack_from('<H', image, off)[0])
        return entries
    step = 8 if width == 64 else 4
    for i in range(limit):
        off = base + i * step
        if off + step > len(image):
            break
        if step == 8:
            entries.append(struct.unpack_from('<Q', image, off)[0])
        else:
            entries.append(struct.unpack_from('<I', image, off)[0])
    return entries


class Image:
    """The module image, so a guest address can be read.

    The ELF keeps the image at address 0 with the file offset a little ahead, so the
    mapping between the two is what this class holds.
    """

    def __init__(self, path):
        self.data = Path(path).read_bytes()
        self.sections = []          # (address, size, file offset)
        e_shoff = struct.unpack_from('<Q', self.data, 40)[0]
        e_shentsize = struct.unpack_from('<H', self.data, 58)[0]
        e_shnum = struct.unpack_from('<H', self.data, 60)[0]
        e_shstrndx = struct.unpack_from('<H', self.data, 62)[0]
        str_off = struct.unpack_from('<Q', self.data,
                                      e_shoff + e_shstrndx * e_shentsize + 24)[0]
        for i in range(e_shnum):
            o = e_shoff + i * e_shentsize
            name_off = struct.unpack_from('<I', self.data, o)[0]
            end = self.data.index(b'\0', str_off + name_off)
            name = self.data[str_off + name_off:end].decode('latin-1')
            addr = struct.unpack_from('<Q', self.data, o + 16)[0]
            off = struct.unpack_from('<Q', self.data, o + 24)[0]
            size = struct.unpack_from('<Q', self.data, o + 32)[0]
            if size and name != '.shstrtab':
                self.sections.append((name, addr, size, off))

    def offset_of(self, address):
        """The file offset of a guest address, or None if it is not in the file."""
        for name, addr, size, off in self.sections:
            if addr <= address < addr + size:
                return off + (address - addr)
        return None

    def read(self, address, width):
        """The value at a guest address, read with the given width."""
        off = self.offset_of(address)
        if off is None:
            return None
        if off + width > len(self.data):
            return None
        if width == 1:
            return self.data[off]
        if width == 2:
            return struct.unpack_from('<H', self.data, off)[0]
        if width == 4:
            return struct.unpack_from('<I', self.data, off)[0]
        return struct.unpack_from('<Q', self.data, off)[0]
