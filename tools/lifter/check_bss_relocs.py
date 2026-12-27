"""Check relocations targeting the BSS area (0x125f618 onwards) where init_array zeros are."""
import struct
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).parent))
from run_module import load_segments, _sections, _section_list

elf_path = 'build/elf/main.elf'
d = Path(elf_path).read_bytes()

# Segments
image, segments = load_segments(elf_path)
print('Segments:')
for at, off, sz in segments:
    print('  vaddr=0x%x blob_off=0x%x size=0x%x end_vaddr=0x%x' % (at, off, sz, at+sz))

# Check relocations targeting 0x125ed40 - 0x125f610 (the zero entries in init_array)
# These are entries [113] onwards starting at 0x125f0c8
print()
print('Relocations targeting init_array zero range (0x125f0c8 - 0x125f610):')

e_shoff = struct.unpack_from('<Q', d, 40)[0]
e_shnum = struct.unpack_from('<H', d, 60)[0]
e_shentsize = struct.unpack_from('<H', d, 58)[0]

count = 0
for i in range(e_shnum):
    base = e_shoff + i * e_shentsize
    sh_type = struct.unpack_from('<I', d, base+4)[0]
    sh_offset = struct.unpack_from('<Q', d, base+24)[0]
    sh_size = struct.unpack_from('<Q', d, base+32)[0]
    if sh_type not in (4, 9):
        continue
    entsize = struct.unpack_from('<Q', d, base+56)[0] or 24
    for j in range(sh_size // entsize):
        roff = sh_offset + j * entsize
        r_offset = struct.unpack_from('<Q', d, roff)[0]
        r_info   = struct.unpack_from('<Q', d, roff+8)[0]
        r_addend = struct.unpack_from('<q', d, roff+16)[0] if entsize >= 24 else 0
        if 0x125f0c8 <= r_offset <= 0x125f610:
            r_type = r_info & 0xffffffff
            r_sym  = r_info >> 32
            # Check which segment contains r_offset
            in_seg = None
            for at, off, sz in segments:
                if at <= r_offset < at + sz:
                    in_seg = 'seg_vaddr=0x%x' % at
            print('  reloc[%d] offset=0x%x type=%d sym=%d addend=0x%x seg=%s' % (
                j, r_offset, r_type, r_sym, r_addend & 0xffffffffffffffff, in_seg))
            count += 1
            if count >= 20:
                print('  ... (showing first 20)')
                break

print('Total in range: %d' % count)

# Also check: does apply_relocations place() work for these addresses?
print()
print('place() test for 0x125f0c8:')
addr = 0x125f0c8
for at, off, sz in segments:
    if at <= addr < at + sz:
        print('  FOUND: blob_off=0x%x' % (off + addr - at))
        break
else:
    print('  NOT FOUND in any segment!')

print('place() test for 0x125f100:')
addr2 = 0x125f100
for at, off, sz in segments:
    if at <= addr2 < at + sz:
        print('  FOUND: blob_off=0x%x' % (off + addr2 - at))
        break
else:
    print('  NOT FOUND in any segment!')
