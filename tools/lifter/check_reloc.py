"""Check apply_relocations for the init_array pointers."""
import struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).parent))
from run_module import load_segments, apply_relocations, read_imports, IMPORT_BASE

elf_path = 'build/elf/main.elf'
elf = Path(elf_path)
d = elf.read_bytes()

image, segments = load_segments(elf_path)
imports = read_imports(elf_path)
import_map = {name: IMPORT_BASE + i for i, (_, name) in enumerate(imports)}
relocation_missing = set()

# blob offset for 0x12481e0
# segment: vaddr=0x116d000 blob_offset=0x116cab0 size=0xf2618
blob_off = 0x116cab0 + (0x12481e0 - 0x116d000)  # = 0x1247c90
fmt = '<Q'
before = struct.unpack_from(fmt, image, blob_off)[0]
print('blob_off for 0x12481e0 =', hex(blob_off))
print('Before reloc:', hex(before))

image2, applied = apply_relocations(elf_path, 0, image, segments, imports,
                                    relocation_missing, import_map)
after = struct.unpack_from(fmt, image2, blob_off)[0]
print('After reloc: ', hex(after))
print('Expected:     0x125ed40')
print('Applied:', applied, '  missing:', len(relocation_missing))

# Check end-pointer slot too
blob_off2 = 0x116cab0 + (0x1248130 - 0x116d000)
before2 = struct.unpack_from(fmt, image, blob_off2)[0]
after2  = struct.unpack_from(fmt, image2, blob_off2)[0]
print()
print('blob_off for 0x1248130 =', hex(blob_off2))
print('Before:', hex(before2), '  After:', hex(after2), '  Expected: 0x125f610')

# Check actual image.bin on disk
img_file = Path('build/run_main13/image.bin').read_bytes()
disk_val  = struct.unpack_from(fmt, img_file, blob_off)[0]
disk_val2 = struct.unpack_from(fmt, img_file, blob_off2)[0]
print()
print('image.bin on disk (init_array ptr):    ', hex(disk_val))
print('image.bin on disk (init_array end ptr):', hex(disk_val2))

# Print harness segments
print()
print('Harness segments (harness.c):')
import re
content = Path('build/run_main13/harness.c').read_text()
segs = re.findall(r'\{ (0x[0-9a-f]+), (0x[0-9a-f]+), (0x[0-9a-f]+) \}', content)
for s in segs:
    print('  at=%s off=%s size=%s' % s)
