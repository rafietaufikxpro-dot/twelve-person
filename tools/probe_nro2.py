"""Work out the NRO0 header layout by checking each candidate field against the file bytes."""
import re
import struct
import sys
from pathlib import Path


def main(root):
    nro_dir = Path(root) / 'romfs' / 'nro' / 'NX_Release'
    p = sorted(nro_dir.glob('*.nro'))[0]
    d = p.read_bytes()
    print('%s  %d bytes (0x%x)' % (p.name, len(d), len(d)))

    print('APIINFO magic at:', [hex(i) for i in range(len(d) - 8) if d[i:i + 8] == b'APIINFO\x00\x00'][:5])
    print('module id region 0x40..0x60:', d[0x40:0x60].hex())

    print()
    print('hypothesis A: 3 segments of (file_offset, size) at 0x20')
    for i in range(3):
        off, size = struct.unpack_from('<II', d, 0x20 + i * 8)
        print('  seg%d file 0x%06x size 0x%06x  end 0x%06x' % (i, off, size, off + size))

    print()
    print('hypothesis B: 3 segments of (file_offset, memory_offset, size) at 0x20')
    for i in range(3):
        foff, moff, size = struct.unpack_from('<III', d, 0x20 + i * 12)
        print('  seg%d file 0x%06x mem 0x%06x size 0x%06x' % (i, foff, moff, size))

    print()
    print('tail fields 0x60..0x84')
    for off in range(0x60, 0x84, 4):
        print('  0x%02x  0x%08x' % (off, struct.unpack_from('<I', d, off)[0]))

    print()
    print('ASCII runs (>=8) with offsets, first 12:')
    n = 0
    for m in re.finditer(rb'[\x20-\x7e]{8,}', d):
        print('  0x%06x  %s' % (m.start(), m.group()[:60].decode('latin-1')))
        n += 1
        if n >= 12:
            break


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'game_data')
