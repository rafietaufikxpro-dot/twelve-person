"""Work out the NRO0 header layout empirically: print u32 fields and match them to the file."""
import struct
import sys
from pathlib import Path


def main(root):
    nro_dir = Path(root) / 'romfs' / 'nro' / 'NX_Release'
    p = sorted(nro_dir.glob('*.nro'))[0]
    d = p.read_bytes()
    print('%s  %d bytes (0x%x)' % (p.name, len(d), len(d)))
    magic = d.find(b'NRO0')
    print('NRO0 magic at 0x%x' % magic)
    for off in range(magic, 0xa0, 4):
        print('  0x%02x  0x%08x  %d' % (off, struct.unpack_from('<I', d, off)[0],
                                         struct.unpack_from('<I', d, off)[0]))

    # where does executable code start? look for the first AArch64 prologue
    print()
    print('first 8 words after the header:')
    for off in range(0x80, 0x80 + 0x40, 4):
        w = struct.unpack_from('<I', d, off)[0]
        print('  0x%02x  0x%08x' % (off, w))


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'game_data')
