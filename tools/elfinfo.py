"""Print the ELF header and section table of a file, to check what we built."""
import struct
import sys


def main(path):
    d = open(path, 'rb').read()
    print('%s  %d bytes' % (path, len(d)))
    assert d[:4] == b'\x7fELF', 'not an ELF'
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx) = struct.unpack_from(
        '<HHIQQQIHHHHHH', d, 16)
    print('type %d machine %d entry 0x%x' % (e_type, e_machine, e_entry))
    print('phoff %d phnum %d shoff %d shnum %d shstrndx %d' % (e_phoff, e_phnum, e_shoff, e_shnum, e_shstrndx))

    print()
    print('program headers:')
    for i in range(e_phnum):
        o = e_phoff + i * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from(
            '<IIQQQQQQ', d, o)
        print('  %d type %d flags %d off 0x%x vaddr 0x%x filesz 0x%x memsz 0x%x align 0x%x'
              % (i, p_type, p_flags, p_offset, p_vaddr, p_filesz, p_memsz, p_align))

    print()
    shstr = e_shoff + e_shstrndx * e_shentsize
    str_off, str_size = struct.unpack_from('<QQ', d, shstr + 24)

    print('section headers:')
    for i in range(e_shnum):
        o = e_shoff + i * e_shentsize
        sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link, sh_info, sh_align, sh_entsize = \
            struct.unpack_from('<IIQQQQIIQQ', d, o)
        name = ''
        if sh_name:
            end = d.index(b'\0', str_off + sh_name)
            name = d[str_off + sh_name:end].decode('latin-1')
        flag = ''
        if sh_type != 8 and sh_size == 0:
            flag = '  <-- ZERO SIZE'
        print('  %2d %-12s type %-2d flags 0x%-3x addr 0x%-10x off 0x%-10x size 0x%-10x link %d info %d align %d entsize %d%s'
              % (i, name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link, sh_info, sh_align, sh_entsize, flag))

    print()
    print('file size 0x%x; last section ends at 0x%x' % (len(d), max(
        struct.unpack_from('<QQ', d, e_shoff + i * e_shentsize + 24)[0]
        + struct.unpack_from('<Q', d, e_shoff + i * e_shentsize + 32)[0]
        for i in range(e_shnum) if struct.unpack_from('<Q', d, e_shoff + i * e_shentsize + 32)[0]
        and struct.unpack_from('<I', d, e_shoff + i * e_shentsize + 4)[0] != 8)))


if __name__ == '__main__':
    main(sys.argv[1])
