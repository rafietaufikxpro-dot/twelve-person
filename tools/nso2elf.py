"""Convert a dumped NSO into an ELF that Ghidra can load.

Ghidra cannot load NSO files, and the SwitchLoader extension available here is built for
Ghidra 12.1.2 while the installed Ghidra is 12.1.4. So we build the ELF ourselves: the
module image goes in at its guest addresses, and the section headers describe the pieces
Ghidra needs to find (.text, .rodata, .data, .bss, .dynsym, .dynstr, .dynamic, relocations).

The image is mapped at address 0, so guest addresses and file offsets differ by one
constant (OFF); the runtime maps the real base later.
"""
import struct
import sys
from pathlib import Path

from probe_dump import Nso

OFF = 0x1000           # file offset of the image (keeps the ELF header page-aligned)
SHT_NULL, SHT_PROGBITS, SHT_STRTAB, SHT_RELA, SHT_HASH = 0, 1, 3, 4, 5
SHT_DYNAMIC, SHT_NOBITS, SHT_DYNSYM = 6, 8, 11
SHF_WRITE, SHF_ALLOC, SHF_EXECINSTR = 0x1, 0x2, 0x4
PT_LOAD, PT_DYNAMIC = 1, 2
PF_X, PF_W, PF_R = 1, 2, 4
DT_NULL, DT_NEEDED, DT_PLTRELSZ, DT_HASH, DT_STRTAB, DT_SYMTAB = 0, 1, 2, 4, 5, 6
DT_RELA, DT_RELASZ, DT_STRSZ = 7, 8, 10
DT_JMPREL = 23
DT_GNU_HASH = 0x6FFFFEF5
DT_RELRSZ, DT_RELR = 0x23, 0x24


class Sections:
    """Section table builder. add() returns the final ELF section index (0 is the null one)."""

    def __init__(self):
        self.items = []      # (name, type, flags, addr, offset, size, link, info, align, entsize)
        self.names = b'\0'

    def add(self, name, stype, flags, addr, offset, size, link=0, info=0, align=1, entsize=0):
        if size == 0:
            return 0       # Ghidra rejects zero-length sections
        ni = len(self.names)
        self.names += name.encode() + b'\0'
        self.items.append((ni, stype, flags, addr, offset, size, link, info, align, entsize))
        return len(self.items)   # ELF index: 1 for the first real section


def _gnu_hash_size(img, addr, dyn):
    """Size of the GNU hash table: its header, bloom filter, buckets and chain array."""
    nbuckets, symoffset, bloom_size = struct.unpack_from('<III', img, addr)
    buckets = addr + 16 + bloom_size * 8
    chains = buckets + 4 * nbuckets
    last = max([struct.unpack_from('<I', img, buckets + 4 * i)[0] for i in range(nbuckets)] + [0])
    if last < symoffset:
        # no chain reaches past symoffset: the table is the header, the filter and the buckets
        end = chains
    else:
        end = chains + 4 * (last - symoffset)
        while not struct.unpack_from('<I', img, end)[0] & 1:
            end += 4
        end += 4
    # the chain array ends before whatever table follows it
    starts = [v for k, v in dyn.items()
              if k in (DT_STRTAB, DT_SYMTAB, DT_RELA, DT_JMPREL, DT_HASH) and v > addr]
    if starts:
        end = min(end, min(starts))
    end = max(end, addr)
    return end - addr


def build(nso, out_path):
    out_path = Path(out_path)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    img = bytes(nso.image)
    text_addr, text_size = nso.text
    ro_addr, ro_size = nso.rodata
    data_addr, data_size = nso.data
    bss_size = nso.bss_size

    dyn = nso.dyn
    strtab = dyn.get(DT_STRTAB, 0)
    strsz = dyn.get(DT_STRSZ, 0)
    symtab = dyn.get(DT_SYMTAB, 0)
    nsyms = len(nso.syms)
    symsz = nsyms * 24
    hash_addr = dyn.get(DT_HASH, 0)
    hash_size = 0
    if hash_addr:
        nbucket, nchain = struct.unpack_from('<II', img, hash_addr)
        hash_size = 8 + 4 * (nbucket + nchain)
    gnu_hash_addr = dyn.get(DT_GNU_HASH, 0)
    gnu_hash_size = _gnu_hash_size(img, gnu_hash_addr, dyn) if gnu_hash_addr else 0
    rela_addr = dyn.get(DT_RELA, 0)
    rela_size = dyn.get(DT_RELASZ, 0)
    jmprel_addr = dyn.get(DT_JMPREL, 0)
    jmprel_size = dyn.get(DT_PLTRELSZ, 0)
    relr_addr = dyn.get(DT_RELR, 0)
    relr_size = dyn.get(DT_RELRSZ, 0)
    dynamic_addr = nso.dynamic

    # the dynamic table is copied as it is: the image sits at address 0, so its values
    # (strtab, symtab, relocation tables) already are the addresses the ELF wants
    dyn_bytes = bytearray()
    off = dynamic_addr
    while True:
        tag, val = struct.unpack_from('<QQ', img, off)
        off += 16
        dyn_bytes += struct.pack('<QQ', tag, val)
        if tag == DT_NULL:
            break

    ew = Sections()
    dynstr_i = ew.add('.dynstr', SHT_STRTAB, SHF_ALLOC, strtab, OFF + strtab, strsz, align=1)
    dynsym_i = ew.add('.dynsym', SHT_DYNSYM, SHF_ALLOC, symtab, OFF + symtab, symsz,
                      link=dynstr_i, info=1, align=8, entsize=24)
    hash_i = ew.add('.hash', SHT_HASH, SHF_ALLOC, hash_addr, OFF + hash_addr, hash_size,
                    link=dynsym_i, align=8, entsize=4)
    ghash_i = ew.add('.gnu.hash', SHT_PROGBITS, SHF_ALLOC, gnu_hash_addr, OFF + gnu_hash_addr,
                     gnu_hash_size, link=dynsym_i, align=8)
    rela_i = ew.add('.rela.dyn', SHT_RELA, SHF_ALLOC, rela_addr, OFF + rela_addr, rela_size,
                    link=dynsym_i, align=8, entsize=24)
    jmprel_i = ew.add('.rela.plt', SHT_RELA, SHF_ALLOC, jmprel_addr, OFF + jmprel_addr, jmprel_size,
                      link=dynsym_i, align=8, entsize=24)
    relr_i = ew.add('.relr.dyn', SHT_PROGBITS, SHF_ALLOC, relr_addr, OFF + relr_addr, relr_size,
                    align=8)
    dyn_i = ew.add('.dynamic', SHT_DYNAMIC, SHF_ALLOC, dynamic_addr, OFF + dynamic_addr,
                   len(dyn_bytes), link=dynstr_i, align=8, entsize=16)
    text_i = ew.add('.text', SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, text_addr, OFF + text_addr,
                    text_size, align=16)
    ro_i = ew.add('.rodata', SHT_PROGBITS, SHF_ALLOC, ro_addr, OFF + ro_addr, ro_size, align=16)
    data_i = ew.add('.data', SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, data_addr, OFF + data_addr,
                    data_size, align=16)
    bss_i = ew.add('.bss', SHT_NOBITS, SHF_ALLOC | SHF_WRITE, data_addr + data_size,
                   OFF + data_addr + data_size, bss_size, align=16)

    # ---- lay the file out: the image, then the section header string table, then the headers
    body = bytearray(OFF + len(img))
    body[OFF:OFF + len(img)] = img
    body[dynamic_addr:dynamic_addr + len(dyn_bytes)] = dyn_bytes

    shstr_off = len(body)
    shstr_name_off = len(ew.names)
    ew.names += b'.shstrtab\0'
    body += ew.names
    shoff = (len(body) + 7) & ~7
    body += bytes(shoff - len(body))

    ehsize = 64
    phentsize = 56
    phoff = ehsize
    ph = b''
    # text+rodata in one executable segment, data and bss in their own writable ones
    ph += struct.pack('<IIQQQQQQ', PT_LOAD, PF_R | PF_X, OFF, 0, 0,
                      ro_addr + ro_size, ro_addr + ro_size, 0x1000)
    ph += struct.pack('<IIQQQQQQ', PT_LOAD, PF_R | PF_W, OFF + data_addr, data_addr, data_addr,
                      data_size, data_addr + data_size, 0x1000)
    ph += struct.pack('<IIQQQQQQ', PT_LOAD, PF_R | PF_W, OFF + data_addr + data_size,
                      data_addr + data_size, data_addr + data_size,
                      bss_size, data_addr + data_size + bss_size, 0x1000)
    ph += struct.pack('<IIQQQQQQ', PT_DYNAMIC, PF_R | PF_W, OFF + dynamic_addr, dynamic_addr,
                      dynamic_addr, len(dyn_bytes), len(dyn_bytes), 8)
    phnum = len(ph) // phentsize

    shentsize = 64
    shnum = len(ew.items) + 2          # null + our sections + .shstrtab
    shstrndx = shnum - 1

    eh = b'\x7fELF\x02\x01\x01' + bytes(9)
    eh += struct.pack('<HHIQQQIHHHHHH', 2, 183, 1, 0, phoff, shoff, 0, ehsize, phentsize, phnum,
                      shentsize, shnum, shstrndx)

    out = bytearray(eh + ph)
    out += bytes(OFF - len(out))
    out += body[OFF:]

    sh = b'\0' * 64
    for (ni, stype, flags, addr, offset, size, link, info, align, entsize) in ew.items:
        sh += struct.pack('<IIQQQQIIQQ', ni, stype, flags, addr, offset, size, link, info, align, entsize)
    sh += struct.pack('<IIQQQQIIQQ', shstr_name_off, SHT_STRTAB, 0, 0, shstr_off,
                      len(ew.names), 0, 0, 1, 0)
    out += sh

    out_path.write_bytes(bytes(out))
    return {
        'text': (text_addr, text_size), 'rodata': (ro_addr, ro_size),
        'data': (data_addr, data_size), 'bss': bss_size,
        'dynsym': (symtab, nsyms), 'dynstr': (strtab, strsz),
        'dynamic': (dynamic_addr, len(dyn_bytes)),
        'rela': (rela_addr, rela_size), 'jmprel': (jmprel_addr, jmprel_size),
        'hash': (hash_addr, hash_size), 'gnu_hash': (gnu_hash_addr, gnu_hash_size),
        'relr': (relr_addr, relr_size),
        'imports': len(nso.imports()), 'exports': len(nso.exports()),
        'needed': nso.needed,
    }


def main(argv):
    if len(argv) < 3:
        print('usage: nso2elf.py <nso> <out.elf>')
        return 1
    nso = Nso(argv[1])
    info = build(nso, argv[2])
    print('%-12s -> %s' % (Path(argv[1]).name, argv[2]))
    print('   text 0x%x+0x%x  ro 0x%x+0x%x  data 0x%x+0x%x  bss 0x%x'
          % (*info['text'], *info['rodata'], *info['data'], info['bss']))
    print('   dynsym %d entries  dynstr %d bytes  imports %d  exports %d'
          % (info['dynsym'][1], info['dynstr'][1], info['imports'], info['exports']))
    print('   rela 0x%x+0x%x  jmprel 0x%x+0x%x  hash 0x%x+0x%x  gnu_hash 0x%x+0x%x  relr 0x%x+0x%x'
          % (*info['rela'], *info['jmprel'], *info['hash'], *info['gnu_hash'], *info['relr']))
    print('   needed: %d entries' % len(info['needed']))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
