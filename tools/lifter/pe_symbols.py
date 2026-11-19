#!/usr/bin/env python3
"""Name host addresses of a built exe: read its PE/COFF symbol table.

The crash report of the harness prints host addresses (the module base plus an
offset).  The exe is built by lld from the lifted C, which keeps the COFF
symbol table; this reads it so an address can be turned into f_XXXX or into
the name of a runtime function.

    python tools/lifter/pe_symbols.py build/run_main10/main.exe 0x4f09f2f0x4dfe709
"""
import struct
import sys


def sections(data):
    pe = struct.unpack_from('<I', data, 0x3c)[0]
    count = struct.unpack_from('<H', data, pe + 6)[0]
    opt = struct.unpack_from('<H', data, pe + 20)[0]
    table = pe + 24 + opt
    out = []
    for i in range(count):
        at = table + 40 * i
        name = data[at:at + 8].rstrip(b'\0')
        vaddr, raw_size, raw_off = struct.unpack_from('<III', data, at + 12)
        out.append((name, vaddr, raw_size, raw_off))
    return out


def symbols(data):
    pe = struct.unpack_from('<I', data, 0x3c)[0]
    sym_off, sym_count = struct.unpack_from('<II', data, pe + 12)
    if not sym_off or not sym_count:
        return []
    secs = sections(data)
    str_off = sym_off + 18 * sym_count
    str_size = struct.unpack_from('<I', data, str_off)[0]
    strings = data[str_off:str_off + str_size]
    out = []
    i = 0
    while i < sym_count:
        at = sym_off + 18 * i
        raw = data[at:at + 8]
        value, section, kind, storage, aux = struct.unpack_from('<IhHBB', data, at + 8)
        i += 1 + aux
        if len(raw) < 8:
            break
        if raw[:4] == b'\0\0\0\0':
            off = struct.unpack_from('<I', raw, 4)[0]
            if off >= len(strings):
                continue
            end = strings.find(b'\0', off)
            name = strings[off:end if end >= 0 else len(strings)].decode('latin-1')
        else:
            name = raw.rstrip(b'\0').decode('latin-1')
        if section <= 0 or section > len(secs):
            continue
        if kind != 0x20:            # functions only
            continue
        if storage not in (2, 3):   # external, static
            continue
        out.append((secs[section - 1][1] + value, name))
    out.sort()
    return out


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    path = sys.argv[1]
    data = open(path, 'rb').read()
    table = symbols(data)
    for text in sys.argv[2:]:
        for word in text.replace(',', ' ').split():
            at = int(word, 0)
            best, best_name = None, '?'
            lo, hi = 0, len(table)
            while lo < hi:
                mid = (lo + hi) // 2
                if table[mid][0] <= at:
                    lo = mid + 1
                else:
                    hi = mid
            if lo:
                best, best_name = table[lo - 1]
            print('%#x  %s + %#x' % (at, best_name,
                                     at - best if best is not None else 0))
    return 0


if __name__ == '__main__':
    sys.exit(main())
