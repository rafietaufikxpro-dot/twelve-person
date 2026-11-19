"""Read an NRO module from the dump: header, segments, MOD0 and dynamic info.

An NRO is the standalone form of a Switch program: the game ships its 24 minigame modules
as NRO/NRR pairs in romfs/nro/NX_Release, and main loads them by name at run time.

Layout, read from the bytes of this dump:
  0x00  reserved[0x10]
  0x10  "NRO0"
  0x14  version
  0x18  file size
  0x1c  flags
  0x20  three segments of (file offset, size): text, rodata, data
  0x38  bss size
  0x3c  reserved
  0x40  module id[0x20]
  0x60  .dynstr offset, size
  0x68  .dynsym offset, size
  0x70  hash offset, size
  0x78  api info offset, size
  0x80  code starts (the header is part of the text segment)
"""
import re
import struct
from pathlib import Path

import lz4.block

DT_NULL, DT_NEEDED, DT_PLTRELSZ, DT_HASH, DT_STRTAB, DT_SYMTAB, DT_RELA, DT_RELASZ = 0, 1, 2, 4, 5, 6, 7, 8
DT_STRSZ, DT_JMPREL = 10, 23
DT_RELRSZ, DT_RELR, DT_GNU_HASH = 0x23, 0x24, 0x6FFFFEF5
R_AARCH64_RELATIVE = 1027


def read_encoded(img, off, enc, pc_base):
    """One DWARF pointer encoding, as used by .eh_frame_hdr."""
    fmt, app = enc & 0x0F, enc & 0x70
    if fmt == 0x0B:      # sdata4
        v, size = struct.unpack_from('<i', img, off)[0], 4
    elif fmt == 0x03:    # udata4
        v, size = struct.unpack_from('<I', img, off)[0], 4
    elif fmt == 0x0C:    # sdata8
        v, size = struct.unpack_from('<q', img, off)[0], 8
    elif fmt == 0x04:    # udata8
        v, size = struct.unpack_from('<Q', img, off)[0], 8
    else:
        raise ValueError('unsupported pointer encoding 0x%02x' % enc)
    if app == 0x10:      # pcrel
        v += off
    elif app == 0x30:    # datarel
        v += pc_base
    return v, size


class Nro:
    def __init__(self, path):
        self.path = Path(path)
        d = self.path.read_bytes()
        if d[0x10:0x14] != b'NRO0':
            raise ValueError('%s: not an NRO' % path)
        self.data = d
        self.version, self.size, self.flags = struct.unpack_from('<III', d, 0x14)
        self.segs = []
        for i in range(3):
            off, size = struct.unpack_from('<II', d, 0x20 + i * 8)
            self.segs.append((off, size))
        self.bss_size = struct.unpack_from('<I', d, 0x38)[0]
        self.module_id = d[0x40:0x60].hex()
        self.dynstr_off, self.dynstr_size = struct.unpack_from('<II', d, 0x60)
        self.dynsym_off, self.dynsym_size = struct.unpack_from('<II', d, 0x68)
        self.hash_off, self.hash_size = struct.unpack_from('<II', d, 0x70)
        self.api_off, self.api_size = struct.unpack_from('<II', d, 0x78)
        self._parse_mod0()

    # ---- the module image: segments in memory order, text at 0
    def image(self):
        out = bytearray(self.size)
        for off, size in self.segs:
            out[off:off + size] = self.data[off:off + size]
        return out

    def _parse_mod0(self):
        d = self.data
        pos = d.find(b'MOD0')
        if pos < 0:
            raise ValueError('%s: no MOD0' % self.path)
        self.mod0 = pos
        rel = lambda i: pos + struct.unpack_from('<i', d, pos + 4 + i * 4)[0]
        self.dynamic, self.bss_start, self.bss_end = rel(0), rel(1), rel(2)
        self.eh_start, self.eh_end, self.module_obj = rel(3), rel(4), rel(5)

        img = self.image()
        u64 = lambda o: struct.unpack_from('<Q', img, o)[0]
        dyn, needed = {}, []
        off = self.dynamic
        while True:
            tag, val = u64(off), u64(off + 8)
            off += 16
            if tag == DT_NULL:
                break
            if tag == DT_NEEDED:
                needed.append(val)
            dyn.setdefault(tag, val)
        self.dyn = dyn
        self.strtab = dyn.get(DT_STRTAB, 0)
        self.needed = [self.cstr(self.strtab + n) for n in needed]
        self.syms = []
        nsyms = self.symbol_count()
        if nsyms and DT_SYMTAB in dyn:
            st = dyn[DT_SYMTAB]
            for i in range(nsyms):
                o = st + i * 24
                name, info, other, shndx = struct.unpack_from('<IBBH', img, o)
                value, size = struct.unpack_from('<QQ', img, o + 8)
                self.syms.append((self.cstr(self.strtab + name), info, shndx, value, size))
        self.relocs = []
        for base_tag, size_tag in ((DT_RELA, DT_RELASZ), (DT_JMPREL, DT_PLTRELSZ)):
            if base_tag in dyn:
                b, n = dyn[base_tag], dyn[size_tag] // 24
                for i in range(n):
                    r_off, r_info, r_add = struct.unpack_from('<QQq', img, b + i * 24)
                    self.relocs.append((r_off, r_info & 0xFFFFFFFF, r_info >> 32, r_add))

    def symbol_count(self):
        dyn = self.dyn
        if DT_HASH in dyn:
            return struct.unpack_from('<I', self.image(), dyn[DT_HASH] + 4)[0]
        if DT_GNU_HASH not in dyn:
            return 0
        img = self.image()
        u32 = lambda o: struct.unpack_from('<I', img, o)[0]
        h = dyn[DT_GNU_HASH]
        nbuckets, symoffset, bloom_size = u32(h), u32(h + 4), u32(h + 8)
        buckets = h + 16 + bloom_size * 8
        last = max([u32(buckets + 4 * i) for i in range(nbuckets)] + [0])
        if last < symoffset:
            return symoffset
        chains = buckets + 4 * nbuckets
        while not u32(chains + 4 * (last - symoffset)) & 1:
            last += 1
        return last + 1

    def cstr(self, off):
        end = self.data.index(b'\0', off)
        return self.data[off:end].decode('utf-8', 'replace')

    def imports(self):
        return [s for s in self.syms if s[0] and s[2] == 0]

    def exports(self):
        return [s for s in self.syms if s[0] and s[2] != 0]

    def eh_frame_functions(self):
        """Function starts from .eh_frame_hdr's binary search table."""
        img = self.image()
        hdr = self.eh_start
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


def main(root):
    nro_dir = Path(root) / 'romfs' / 'nro' / 'NX_Release'
    files = sorted(nro_dir.glob('*.nro'))
    print('%d NRO modules' % len(files))
    print()
    for p in files:
        n = Nro(p)
        funcs = n.eh_frame_functions()
        print('%-14s %8d bytes  text 0x%x+0x%x  bss 0x%x  syms %d (imp %d exp %d)  funcs %d'
              % (p.name, p.stat().st_size, n.segs[0][0], n.segs[0][1], n.bss_size,
                 len(n.syms), len(n.imports()), len(n.exports()), len(funcs)))
        print('               module id %s' % n.module_id)
        print('               needed: %s' % (n.needed or '[]'))


if __name__ == '__main__':
    import sys
    main(sys.argv[1] if len(sys.argv) > 1 else 'game_data')
