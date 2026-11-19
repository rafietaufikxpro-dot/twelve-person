import collections
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))
from decode_cs import Unsupported, get_decoder
from coverage import _text_section, _function_starts

decoder = get_decoder()
counts = collections.Counter()
examples = {}

elf = Path("build/elf/main.elf")
d = elf.read_bytes()
text_off, text_size = _text_section(d)
starts = _function_starts(str(elf), d, text_off)

limit = 200000
words = 0
for start in sorted(set(starts)):
    i = start
    while i < text_size:
        w = struct.unpack_from('<I', d, text_off + i)[0]
        words += 1
        try:
            decoder.decode(w, i)
        except Unsupported as e:
            k = str(e).split("'")[1] if "'" in str(e) else str(e)
            counts[k] += 1
            examples.setdefault(k, (i, w))
        except Exception as e:
            k = f"err: {e}"
            counts[k] += 1
            examples.setdefault(k, (i, w))
        if w == 0xd65f03c0:
            break
        i += 4
        if words >= limit:
            break
    if words >= limit:
        break

print(f"Scanned {words} instructions in main.elf. Missing forms:")
for k, v in counts.most_common(30):
    addr, w = examples[k]
    print(f"  {k:35s}: {v:5d}  (eg: 0x{addr:x} word 0x{w:08x})")
