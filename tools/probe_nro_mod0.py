"""Locate the MOD0 header inside an NRO and dump the dynamic info it points at."""
import re
import struct
import sys
from pathlib import Path

DT_NULL, DT_NEEDED, DT_PLTRELSZ, DT_HASH, DT_STRTAB, DT_SYMTAB, DT_RELA, DT_RELASZ = 0, 1, 2, 4, 5, 6, 7, 8
DT_STRSZ, DT_JMPREL = 10, 23
DT_RELRSZ, DT_RELR, DT_GNU_HASH = 0x23, 0x24, 0x6FFFFEF5


def main(root):
    nro_dir = Path(root) / 'romfs' / 'nro' / 'NX_Release'
    p = sorted(nro_dir.glob('*.nro'))[0]
    d = p.read_bytes()
    print('%s  %d bytes' % (p.name, len(d)))

    pos = [m.start() for m in re.finditer(b'MOD0', d)]
    print('MOD0 magic at:', [hex(x) for x in pos])
    if not pos:
        return
    mod0 = pos[0]
    print('mod0 at 0x%x' % mod0)
    for i in range(8):
        v = struct.unpack_from('<i', d, mod0 + 4 + i * 4)[0]
        print('  rel[%d] -> 0x%x' % (i, mod0 + v))

    def u64(off):
        return struct.unpack_from('<Q', d, off)[0]

    def u32(off):
        return struct.unpack_from('<I', d, off)[0]

    dynamic = mod0 + struct.unpack_from('<i', d, mod0 + 4)[0]
    dyn = {}
    needed = []
    off = dynamic
    while True:
        tag, val = u64(off), u64(off + 8)
        off += 16
        if tag == DT_NULL:
            break
        if tag == DT_NEEDED:
            needed.append(val)
        dyn.setdefault(tag, val)
    print()
    print('dynamic at 0x%x' % dynamic)
    for t in sorted(dyn):
        print('  tag %-3d 0x%x  value 0x%x' % (t, t, dyn[t]))

    def cstr(off):
        end = d.index(b'\0', off)
        return d[off:end].decode('utf-8', 'replace')

    strtab = dyn.get(DT_STRTAB, 0)
    print()
    print('needed:', [cstr(strtab + n) for n in needed])

    # symbol count
    if DT_HASH in dyn:
        nsyms = u32(dyn[DT_HASH] + 4)
    elif DT_GNU_HASH in dyn:
        h = dyn[DT_GNU_HASH]
        nbuckets, symoffset, bloom = u32(h), u32(h + 4), u32(h + 8)
        buckets = h + 16 + bloom * 8
        last = max([u32(buckets + 4 * i) for i in range(nbuckets)] + [0])
        chains = buckets + 4 * nbuckets
        while not u32(chains + 4 * (last - symoffset)) & 1:
            last += 1
        nsyms = last + 1
    else:
        nsyms = 0
    print('symtab 0x%x  nsyms %d' % (dyn.get(DT_SYMTAB, 0), nsyms))

    st = dyn.get(DT_SYMTAB, 0)
    for i in range(min(nsyms, 12)):
        o = st + i * 24
        name, info, other, shndx = struct.unpack_from('<IBBH', d, o)
        value, size = struct.unpack_from('<QQ', d, o + 8)
        print('   sym %-40s shndx %-4d value 0x%x' % (cstr(strtab + name) if name else '', shndx, value))


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'game_data')
