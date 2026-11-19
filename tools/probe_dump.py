"""Read the ExeFS of a dump: title id, module build ids, segments, symbols, version tags.

The NSO parsing is adapted from LAS Recomp tools/nso.py @ da35b83 (MIT, (c) 2026 Peiikai),
as used by D:/totk-pc-recomp (MIT).
"""
import hashlib
import re
import struct
import sys
from collections import Counter
from pathlib import Path

import lz4.block

DT_NULL, DT_NEEDED, DT_PLTRELSZ, DT_HASH, DT_STRTAB, DT_SYMTAB, DT_RELA, DT_RELASZ = 0, 1, 2, 4, 5, 6, 7, 8
DT_STRSZ, DT_JMPREL = 10, 23
DT_RELRSZ, DT_RELR, DT_GNU_HASH = 0x23, 0x24, 0x6FFFFEF5
R_AARCH64_RELATIVE = 1027


def npdm_info(path):
    """The dumped main.npdm is an META blob, not NPDM0. The title id sits at a fixed offset."""
    d = path.read_bytes()
    out = {'magic': d[:4].decode('latin-1'), 'size': len(d)}
    m = re.search(rb'([0-9A-F]{32})', d)
    out['title_id_hex'] = m.group(1).decode() if m else None
    return out


class Nso:
    def __init__(self, path):
        raw = Path(path).read_bytes()
        assert raw[:4] == b'NSO0', path
        self.path = str(path)
        self.flags = struct.unpack_from('<I', raw, 0xC)[0]
        self.build_id = raw[0x40:0x60].rstrip(b'\0').hex()
        segs = []
        for i in range(3):
            file_off, mem_off, dec_size = struct.unpack_from('<III', raw, 0x10 + i * 0x10)
            comp_size = struct.unpack_from('<I', raw, 0x60 + i * 4)[0]
            data = raw[file_off:file_off + comp_size]
            if self.flags & (1 << i):
                data = lz4.block.decompress(data, uncompressed_size=dec_size)
            segs.append((mem_off, data))
        self.bss_size = struct.unpack_from('<I', raw, 0x3C)[0]
        self.text = (segs[0][0], len(segs[0][1]))
        self.rodata = (segs[1][0], len(segs[1][1]))
        self.data = (segs[2][0], len(segs[2][1]))
        end = segs[2][0] + len(segs[2][1]) + self.bss_size
        self.size = (end + 0xFFF) & ~0xFFF
        img = bytearray(self.size)
        for off, d in segs:
            img[off:off + len(d)] = d
        self.image = img
        self._parse_mod0()

    def u32(self, off):
        return struct.unpack_from('<I', self.image, off)[0]

    def u64(self, off):
        return struct.unpack_from('<Q', self.image, off)[0]

    def _parse_mod0(self):
        mod0 = self.u32(4)
        assert self.image[mod0:mod0 + 4] == b'MOD0'
        rel = lambda i: mod0 + struct.unpack_from('<i', self.image, mod0 + 4 + i * 4)[0]
        self.dynamic, self.bss_start, self.bss_end = rel(0), rel(1), rel(2)
        self.eh_start, self.eh_end, self.module_obj = rel(3), rel(4), rel(5)
        dyn, needed = {}, []
        off = self.dynamic
        while True:
            tag, val = self.u64(off), self.u64(off + 8)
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
                name, info, other, shndx = struct.unpack_from('<IBBH', self.image, o)
                value, size = struct.unpack_from('<QQ', self.image, o + 8)
                self.syms.append((self.cstr(self.strtab + name), info, shndx, value, size))
        self.relocs = []
        for base_tag, size_tag in ((DT_RELA, DT_RELASZ), (DT_JMPREL, DT_PLTRELSZ)):
            if base_tag in dyn:
                b, n = dyn[base_tag], dyn[size_tag] // 24
                for i in range(n):
                    r_off, r_info, r_add = struct.unpack_from('<QQq', self.image, b + i * 24)
                    self.relocs.append((r_off, r_info & 0xFFFFFFFF, r_info >> 32, r_add))
        if DT_RELR in dyn:
            where = 0
            for i in range(dyn[DT_RELRSZ] // 8):
                e = self.u64(dyn[DT_RELR] + i * 8)
                if e & 1 == 0:
                    self.relocs.append((e, R_AARCH64_RELATIVE, 0, self.u64(e)))
                    where = e + 8
                    continue
                for k in range(63):
                    if e >> (k + 1) & 1:
                        a = where + k * 8
                        self.relocs.append((a, R_AARCH64_RELATIVE, 0, self.u64(a)))
                where += 63 * 8

    def symbol_count(self):
        dyn = self.dyn
        if DT_HASH in dyn:
            return self.u32(dyn[DT_HASH] + 4)
        if DT_GNU_HASH not in dyn:
            return 0
        h = dyn[DT_GNU_HASH]
        nbuckets, symoffset, bloom_size = self.u32(h), self.u32(h + 4), self.u32(h + 8)
        buckets = h + 16 + bloom_size * 8
        last = max([self.u32(buckets + 4 * i) for i in range(nbuckets)] + [0])
        if last < symoffset:
            return symoffset
        chains = buckets + 4 * nbuckets
        while not self.u32(chains + 4 * (last - symoffset)) & 1:
            last += 1
        return last + 1

    def cstr(self, off):
        end = self.image.index(b'\0', off)
        return self.image[off:end].decode('utf-8', 'replace')

    def imports(self):
        return [s for s in self.syms if s[0] and s[2] == 0]

    def exports(self):
        return [s for s in self.syms if s[0] and s[2] != 0]


def strings(data, minlen=6):
    pat = re.compile(rb'[\x20-\x7e]{%d,}' % minlen)
    return [m.group().decode('latin-1') for m in pat.finditer(data)]


def main(root):
    root = Path(root)
    exefs = root / 'exefs'
    for p in sorted(exefs.iterdir()):
        if p.name == 'main.npdm':
            info = npdm_info(p)
            print('%-10s %s bytes  magic %s' % (p.name, info['size'], info['magic']))
            continue
        n = Nso(p)
        print('%-10s %9d bytes  build id %s' % (p.name, p.stat().st_size, n.build_id))
        print('           flags 0x%02x  image 0x%x' % (n.flags, n.size))
        print('           text 0x%x+0x%x  ro 0x%x+0x%x  data 0x%x+0x%x  bss 0x%x'
              % (*n.text, *n.rodata, *n.data, n.bss_size))
        print('           needed %s' % n.needed)
        print('           syms %d  imports %d  exports %d  relocs %s'
              % (len(n.syms), len(n.imports()), len(n.exports()),
                 dict(Counter(r[1] for r in n.relocs))))
        print('           sha256 %s' % hashlib.sha256(p.read_bytes()).hexdigest())

    # version tags live in the SDK module's uncompressed data
    sdk = exefs / 'sdk'
    if sdk.exists():
        n = Nso(sdk)
        found = set()
        for s in strings(bytes(n.image), 8):
            for m in re.finditer(r'(Nintendo(?:SDK|Sdk)_[\w.-]+)', s):
                found.add(m.group(1))
        print()
        print('SDK version tags found in sdk:')
        for t in sorted(found):
            print('   ', t)


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'game_data')
