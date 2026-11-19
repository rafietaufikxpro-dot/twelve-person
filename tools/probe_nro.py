"""Dump the headers of the NRO/NRR files in romfs/nro, and the MOD0/dynamic layout inside them."""
import struct
import sys
from pathlib import Path


def hexdump(b, n=0x100):
    for off in range(0, min(len(b), n), 16):
        chunk = b[off:off + 16]
        text = ''.join(chr(c) if 32 <= c < 127 else '.' for c in chunk)
        print('  %04x  %-47s  %s' % (off, ' '.join('%02x' % c for c in chunk), text))


def main(root):
    nro_dir = Path(root) / 'romfs' / 'nro' / 'NX_Release'
    files = sorted(nro_dir.glob('*.nro'))
    print('%d NRO files' % len(files))
    print()
    print('== header of', files[0].name)
    d = files[0].read_bytes()
    hexdump(d, 0x100)

    print()
    print('== header of', files[0].with_suffix('.nrr').name)
    r = files[0].with_suffix('.nrr').read_bytes()
    hexdump(r, 0x80)

    print()
    print('== per file')
    for p in files:
        d = p.read_bytes()
        magic = d[:4]
        ver, hdrsize, flags = struct.unpack_from('<III', d, 4)
        segs = []
        for i in range(3):
            foff, moff, size = struct.unpack_from('<III', d, 0x10 + i * 0x10)
            segs.append((foff, moff, size))
        bss = struct.unpack_from('<I', d, 0x40)[0]
        module_id = d[0x44:0x64].hex()
        print('%-14s %8d bytes  magic %s hdr 0x%x flags 0x%x bss 0x%x' %
              (p.name, len(d), magic.decode('latin-1'), hdrsize, flags, bss))
        for i, (foff, moff, size) in enumerate(segs):
            print('    seg%d file 0x%06x vaddr 0x%08x size 0x%06x' % (i, foff, moff, size))
        print('    module id %s' % module_id)


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'game_data')
