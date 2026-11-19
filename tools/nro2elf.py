"""Convert a dumped NRO module into an ELF that Ghidra can load.

Same shape as nso2elf.py, but for the NRO files in romfs/nro/NX_Release: the game ships
its minigame modules as NRO/NRR pairs and main loads them by name at run time.

An NRO's three segments are (file offset, size) pairs; the text segment starts at file
offset 0 and holds the 0x80-byte header before the code.
"""
import struct
import sys
from pathlib import Path

from nro import Nro
from nso2elf import OFF, PF_R, PF_W, PF_X, PT_DYNAMIC, PT_LOAD, SHT_DYNAMIC, SHT_DYNSYM
from nso2elf import SHT_HASH, SHT_NOBITS, SHT_PROGBITS, SHT_RELA, SHT_STRTAB
from nso2elf import SHF_ALLOC, SHF_EXECINSTR, SHF_WRITE
from nso2elf import DT_HASH, DT_JMPREL, DT_NULL, DT_PLTRELSZ, DT_RELA, DT_RELASZ
from nso2elf import DT_STRSZ, DT_STRTAB, DT_SYMTAB, DT_GNU_HASH, Sections


def build(nro, out_path):
    out_path = Path(out_path)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    img = bytes(nro.image())
    dyn = nro.dyn

    strtab = dyn.get(DT_STRTAB, 0)
    strsz = dyn.get(DT_STRSZ, 0)
    symtab = dyn.get(DT_SYMTAB, 0)
    nsyms = len(nro.syms)
    symsz = nsyms * 24
    hash_addr = dyn.get(DT_HASH, 0)
    hash_size = 0
    if hash_addr:
        nbucket, nchain = struct.unpack_from('<II', img, hash_addr)
        hash_size = 8 + 4 * (nbucket + nchain)
    rela_addr = dyn.get(DT_RELA, 0)
    rela_size = dyn.get(DT_RELASZ, 0)
    jmprel_addr = dyn.get(DT_JMPREL, 0)
    jmprel_size = dyn.get(DT_PLTRELSZ, 0)
    dynamic_addr = nro.dynamic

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
    rela_i = ew.add('.rela.dyn', SHT_RELA, SHF_ALLOC, rela_addr, OFF + rela_addr, rela_size,
                    link=dynsym_i, align=8, entsize=24)
    jmprel_i = ew.add('.rela.plt', SHT_RELA, SHF_ALLOC, jmprel_addr, OFF + jmprel_addr, jmprel_size,
                      link=dynsym_i, align=8, entsize=24)
    dyn_i = ew.add('.dynamic', SHT_DYNAMIC, SHF_ALLOC, dynamic_addr, OFF + dynamic_addr,
                   len(dyn_bytes), link=dynstr_i, align=8, entsize=16)

    # the three file segments, in memory order: text, rodata, data
    text_off, text_size = nro.segs[0]
    ro_off, ro_size = nro.segs[1]
    data_off, data_size = nro.segs[2]
    text_i = ew.add('.text', SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, text_off, OFF + text_off,
                    text_size, align=16)
    ro_i = ew.add('.rodata', SHT_PROGBITS, SHF_ALLOC, ro_off, OFF + ro_off, ro_size, align=16)
    data_i = ew.add('.data', SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, data_off, OFF + data_off,
                    data_size, align=16)
    if nro.bss_size:
        ew.add('.bss', SHT_NOBITS, SHF_ALLOC | SHF_WRITE, data_off + data_size,
               OFF + data_off + data_size, nro.bss_size, align=16)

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
    ph += struct.pack('<IIQQQQQQ', PT_LOAD, PF_R | PF_X, OFF, 0, 0,
                      ro_off + ro_size, ro_off + ro_size, 0x1000)
    ph += struct.pack('<IIQQQQQQ', PT_LOAD, PF_R | PF_W, OFF + data_off, data_off, data_off,
                      data_size, data_off + data_size, 0x1000)
    if nro.bss_size:
        ph += struct.pack('<IIQQQQQQ', PT_LOAD, PF_R | PF_W, OFF + data_off + data_size,
                          data_off + data_size, data_off + data_size,
                          nro.bss_size, data_off + data_size + nro.bss_size, 0x1000)
    ph += struct.pack('<IIQQQQQQ', PT_DYNAMIC, PF_R | PF_W, OFF + dynamic_addr, dynamic_addr,
                      dynamic_addr, len(dyn_bytes), len(dyn_bytes), 8)
    phnum = len(ph) // phentsize

    shentsize = 64
    shnum = len(ew.items) + 2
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
        'text': (text_off, text_size), 'rodata': (ro_off, ro_size),
        'data': (data_off, data_size), 'bss': nro.bss_size,
        'syms': nsyms, 'imports': len(nro.imports()), 'exports': len(nro.exports()),
        'funcs': len(nro.eh_frame_functions()),
    }


def main(argv):
    if len(argv) < 3:
        print('usage: nro2elf.py <nro> <out.elf>')
        return 1
    nro = Nro(argv[1])
    info = build(nro, argv[2])
    print('%-14s -> %s' % (Path(argv[1]).name, argv[2]))
    print('   text 0x%x+0x%x  ro 0x%x+0x%x  data 0x%x+0x%x  bss 0x%x'
          % (*info['text'], *info['rodata'], *info['data'], info['bss']))
    print('   syms %d (imp %d exp %d)  funcs from .eh_frame_hdr %d'
          % (info['syms'], info['imports'], info['exports'], info['funcs']))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
