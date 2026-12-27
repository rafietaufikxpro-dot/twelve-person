"""Lift a Switch NRO ELF (e.g. build/elf/boot.elf) into a standalone C file
that can be loaded on demand by nn::ro::LoadModule().

Usage:
    python tools/lifter/lift_nro.py --elf build/elf/boot.elf --name boot --base 0x20000000 --out build/run_main13/nro_boot.c
"""
import argparse
import re
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import lift
import lift_module
import run_module


def load_elf_image_and_dynamic(elf_bytes):
    e_phoff = struct.unpack_from('<Q', elf_bytes, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from('<HH', elf_bytes, 54)
    segs = []
    dyn_off = dyn_sz = 0
    for i in range(e_phnum):
        p = e_phoff + i * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, _, p_filesz, p_memsz, _ = struct.unpack_from('<IIQQQQQQ', elf_bytes, p)
        if p_type == 1:  # PT_LOAD
            segs.append((p_vaddr, p_offset, p_filesz, p_memsz))
        elif p_type == 2:  # PT_DYNAMIC
            dyn_off, dyn_sz = p_offset, p_filesz
    max_end = max(v + m for v, _, _, m in segs)
    max_end = (max_end + 0xfff) & ~0xfff
    img = bytearray(max_end)
    for v, off, fsz, _ in segs:
        img[v:v + fsz] = elf_bytes[off:off + fsz]

    dyn = {}
    if dyn_off and dyn_sz:
        for i in range(0, dyn_sz, 16):
            tag, val = struct.unpack_from('<qQ', elf_bytes, dyn_off + i)
            if tag == 0:
                break
            dyn[tag] = val
    return img, dyn


def build_global_symbols(elf_dir, imports_c_path):
    """Map symbol name -> guest address across main, sdk, subsdk0, subsdk1, and imports.c."""
    bases = {
        'main': 0x0,
        'sdk': 0x4000000,
        'subsdk0': 0x8000000,
        'subsdk1': 0xc000000,
    }
    sym_map = {}
    for mod, base in bases.items():
        p = Path(elf_dir) / f'{mod}.elf'
        if not p.exists():
            continue
        d = p.read_bytes()
        secs = run_module._sections(d)
        if '.dynsym' not in secs:
            continue
        off, sz, link = secs['.dynsym']
        str_off = run_module._section_list(d)[link][1]
        for k in range(sz // 24):
            pos = off + k * 24
            name_at = struct.unpack_from('<I', d, pos)[0]
            info = d[pos + 4]
            shndx = struct.unpack_from('<H', d, pos + 6)[0]
            if shndx == 0:
                continue
            addr = struct.unpack_from('<Q', d, pos + 8)[0]
            end = d.index(b'\0', str_off + name_at)
            name = d[str_off + name_at:end].decode('utf-8', errors='replace')
            if name and name not in sym_map:
                sym_map[name] = base + addr

    # Also parse imports.c for HLE stubs (IMPORT_BASE)
    if imports_c_path and Path(imports_c_path).exists():
        txt = Path(imports_c_path).read_text(encoding='utf-8', errors='replace')
        # Pattern: dispatch_register(0x100000xxx, imp_NAME); or similar
        for m in re.finditer(r'dispatch_register\((0x[0-9a-fA-F]+),\s*imp_(\w+)\)', txt):
            addr = int(m.group(1), 16)
            name = m.group(2)
            sym_map.setdefault(name, addr)
    return sym_map


def apply_relocations(elf_bytes, img, base, sym_map, nro_bytes=None, dyn=None):
    secs = run_module._sections(elf_bytes)
    if '.dynsym' not in secs:
        return [], 0
    sym_off, sym_sz, str_link = secs['.dynsym']
    str_off = run_module._section_list(elf_bytes)[str_link][1]
    use_nro = (nro_bytes is not None and dyn is not None and 6 in dyn and 5 in dyn)
    nro_sym = dyn[6] if use_nro else 0
    nro_str = dyn[5] if use_nro else 0

    def get_sym(idx):
        if idx == 0:
            return '', 0, 0
        if use_nro:
            pos = nro_sym + idx * 24
            if pos + 24 <= len(nro_bytes):
                name_at = struct.unpack_from('<I', nro_bytes, pos)[0]
                shndx = struct.unpack_from('<H', nro_bytes, pos + 6)[0]
                val = struct.unpack_from('<Q', nro_bytes, pos + 8)[0]
                if nro_str + name_at < len(nro_bytes):
                    end = nro_bytes.index(b'\0', nro_str + name_at)
                    name = nro_bytes[nro_str + name_at:end].decode('utf-8', errors='replace')
                    return name, shndx, val
        pos = sym_off + idx * 24
        if pos + 24 > sym_off + sym_sz:
            return '', 0, 0
        name_at = struct.unpack_from('<I', elf_bytes, pos)[0]
        shndx = struct.unpack_from('<H', elf_bytes, pos + 6)[0]
        val = struct.unpack_from('<Q', elf_bytes, pos + 8)[0]
        if str_off + name_at >= len(elf_bytes):
            return '', shndx, val
        end = elf_bytes.index(b'\0', str_off + name_at)
        name = elf_bytes[str_off + name_at:end].decode('utf-8', errors='replace')
        return name, shndx, val

    code_ptrs = set()
    unresolved = []
    for rsec in ('.rela.dyn', '.rela.plt'):
        if rsec not in secs:
            continue
        roff, rsz, _ = secs[rsec]
        for i in range(0, rsz, 24):
            r_offset, r_info, r_addend = struct.unpack_from('<QQq', elf_bytes, roff + i)
            r_type = r_info & 0xffffffff
            r_sym = r_info >> 32
            if r_type == 1027:  # R_AARCH64_RELATIVE
                val = (base + r_addend) & 0xffffffffffffffff
                struct.pack_into('<Q', img, r_offset, val)
                if 0 <= r_addend < len(img):
                    code_ptrs.add(r_addend)
            elif r_type in (257, 1025, 1026):  # ABS64, GLOB_DAT, JUMP_SLOT
                name, shndx, sval = get_sym(r_sym)
                if name and name in sym_map:
                    target = (sym_map[name] + r_addend) & 0xffffffffffffffff
                elif shndx != 0:
                    target = (base + sval + r_addend) & 0xffffffffffffffff
                else:
                    unresolved.append(name)
                    target = 0
                struct.pack_into('<Q', img, r_offset, target)
    return sorted(set(unresolved)), sorted(code_ptrs)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--elf', required=True)
    ap.add_argument('--name', required=True)
    ap.add_argument('--base', required=True, type=lambda s: int(s, 0))
    ap.add_argument('--out', required=True)
    ap.add_argument('--elf-dir', default='build/elf')
    ap.add_argument('--imports-c', default='build/run_main13/imports.c')
    ap.add_argument('--nro', default=None)
    args = ap.parse_args()

    elf_path = Path(args.elf)
    elf_bytes = elf_path.read_bytes()
    nro_bytes = Path(args.nro).read_bytes() if args.nro else None
    img, dyn = load_elf_image_and_dynamic(elf_bytes)
    sym_map = build_global_symbols(args.elf_dir, args.imports_c)
    unresolved, code_ptrs = apply_relocations(elf_bytes, img, args.base, sym_map, nro_bytes=nro_bytes, dyn=dyn)

    # Collect DT_INIT_ARRAY
    init_array = []
    if 25 in dyn and 27 in dyn:  # DT_INIT_ARRAY, DT_INIT_ARRAYSZ
        ia_off = dyn[25]
        ia_sz = dyn[27]
        for i in range(0, ia_sz, 8):
            fn_addr = struct.unpack_from('<Q', img, ia_off + i)[0]
            if fn_addr:
                init_array.append(fn_addr)
                if args.base <= fn_addr < args.base + len(img):
                    code_ptrs.append(fn_addr - args.base)

    # Lift all functions in the NRO ELF
    mf = lift_module.module_functions(str(elf_path))
    funcs = mf[0] if isinstance(mf, tuple) else mf
    # Also add any code_ptrs in .text that aren't in funcs
    secs = run_module._sections(elf_bytes)
    text_off, text_sz, _ = secs['.text']
    # Find .text vaddr from PT_LOAD (usually 0)
    func_starts = {a for a, _ in funcs}
    extra_entries = [p for p in code_ptrs if 0 < p < text_sz and (p & 3) == 0 and p not in func_starts]

    out = [
        f'/* Auto-generated by lift_nro.py from {elf_path} at base {args.base:#x} */',
        '#include "runtime.h"',
        '#include <stdio.h>',
        '#include <string.h>',
        '',
    ]

    # Emit image bytes
    out.append(f'static const uint8_t nro_{args.name}_img[{len(img)}] = {{')
    for i in range(0, len(img), 16):
        chunk = img[i:i + 16]
        out.append('    ' + ', '.join(f'0x{b:02x}' for b in chunk) + ',')
    out.append('};')
    out.append('')

    # Lift every function with base = args.base
    # Find all functions from module_functions + extra_entries
    defined = set()
    func_defs = []
    # Build sorted list of (start, end)
    starts = sorted({a for a, _ in funcs} | set(extra_entries))
    # Also include .plt entries if any
    if '.plt' in secs:
        plt_off, plt_sz, _ = secs['.plt']
        # .plt is in .text or right after
    func_map = {a: (b if isinstance(b, int) else a + len(b) * 4) for a, b in funcs}
    lifter = lift.Lifter()
    # Discover and rebase all switch jump tables in this NRO
    raw_tables, _ = lift_module.module_tables(str(elf_path))
    tables = {}
    for br, tbl in raw_tables.items():
        tbl.address += args.base
        tbl.branch += args.base
        if tbl.base is not None:
            tbl.base += args.base
        if tbl.anchor is not None:
            tbl.anchor += args.base
        if tbl.default is not None:
            tbl.default += args.base
        if tbl.reads:
            tbl.reads = [r + args.base for r in tbl.reads]
        if tbl.entries:
            tbl.entries = [t + args.base for t in tbl.entries]
        tables[tbl.branch] = tbl
    plt_targets = set()
    for idx, s in enumerate(starts):
        e = func_map.get(s)
        if not e:
            e = starts[idx + 1] if idx + 1 < len(starts) else text_sz
        if e <= s:
            continue
        code = bytes(img[s:e])
        words = list(struct.unpack_from(f'<{len(code) // 4}I', code, 0))
        fn = lifter.lift_function(args.base + s, words, tables=tables)
        body = lifter.render(fn)
        defined.add(args.base + s)
        func_defs.append((args.base + s, body))
        for t in fn.calls:
            if t is not None and args.base <= t < args.base + text_sz:
                plt_targets.add(t - args.base)

    # Lift any internal PLT stubs or helper targets called from within the NRO
    for ps in sorted(plt_targets):
        if args.base + ps in defined:
            continue
        pe = min(ps + 16, text_sz)
        code = bytes(img[ps:pe])
        words = list(struct.unpack_from(f'<{len(code) // 4}I', code, 0))
        fn = lifter.lift_function(args.base + ps, words)
        body = lifter.render(fn)
        defined.add(args.base + ps)
        func_defs.append((args.base + ps, body))

    # Rewrite direct calls f_xxxx(c) to call_at(c, 0xxxxx) if not defined in this NRO
    def fix_call(m):
        addr = int(m.group(1), 16)
        return m.group(0) if addr in defined else f'call_at(c, 0x{addr:x}ULL)'

    for addr in sorted(defined):
        out.append(f'static void f_{addr:x}(Ctx *c);')
    out.append('')

    for addr, body in func_defs:
        body = re.sub(r'\bf_([0-9a-f]+)\(c\)', fix_call, body)
        body = body.replace(f'void f_{addr:x}_at(', f'static void f_{addr:x}_at(')
        body = body.replace(f'void f_{addr:x}(', f'static void f_{addr:x}(')
        out.append(body)
        out.append('')

    out.append(f'static int g_nro_{args.name}_loaded = 0;')
    out.append(f'void nro_{args.name}_load(void)')
    out.append('{')
    out.append(f'    if (g_nro_{args.name}_loaded) return;')
    out.append(f'    g_nro_{args.name}_loaded = 1;')
    out.append(f'    guest_commit({args.base:#x}ULL, {len(img):#x}ULL);')
    out.append(f'    guest_commit({args.base + 0x00f00000:#x}ULL, 0x100000ULL);')
    out.append(f'    memcpy(guest_ptr({args.base:#x}ULL), nro_{args.name}_img, sizeof(nro_{args.name}_img));')
    for addr in sorted(defined):
        out.append(f'    dispatch_register({addr:#x}ULL, f_{addr:x});')
    out.append(f'    fprintf(stderr, "nn::ro: loaded NRO {args.name} at {args.base:#x} ({len(defined)} funcs, {len(init_array)} init_array)\\n");')
    for ia in init_array:
        out.append('    {')
        out.append('        Ctx c; memset(&c, 0, sizeof(c));')
        out.append(f'        c.sp = {args.base + 0x00ff8000:#x}ULL;')
        out.append(f'        call_at(&c, {ia:#x}ULL);')
        out.append('    }')
    out.append(f'    fprintf(stderr, "nn::ro: NRO {args.name} init_array DONE\\n");')
    out.append('}')

    Path(args.out).write_text('\n'.join(out) + '\n', encoding='utf-8')
    print(f'Wrote {args.out}: {len(defined)} funcs, {len(init_array)} init_array, {len(unresolved)} unresolved')
    if unresolved:
        print('  unresolved:', unresolved[:10])


if __name__ == '__main__':
    main()
