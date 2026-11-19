"""Find the call sites of a symbol in a game module, and what the guest passes to it.

The guest's code is ARM64. The symbol it calls is reached through the module's
procedure linkage table: each stub in the table is four instructions, and the table
of relocations says which symbol each stub stands for. This finds the calls of one
symbol and, for each one, the string that is put in the first argument, so the paths
the game opens can be read without writing the game's code out.

Only the names of the strings are shown; the game's code is not written out.

Run: python tools/sdk/calls.py <module.elf> <symbol> [--strings]
"""
import argparse
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE.parent / 'lifter'))

from decode_cs import Unsupported, get_decoder

from probe_dump import Nso

GAME = Path(r'D:/Games/onetwoswitch-recomp/game_data')


def module_for(elf_path):
    """The module the ELF was made from, so its image can be read."""
    name = Path(elf_path).stem
    exefs = GAME / 'exefs' / name
    if exefs.exists():
        return Nso(exefs)
    nro = GAME / 'romfs' / 'nro' / 'NX_Release' / (name + '.nro')
    if nro.exists():
        from nro import Nro
        return Nro(nro)
    raise SystemExit('the module for %s was not found' % elf_path)


def dynamic_tags(module):
    """The dynamic table of the module."""
    out = {}
    off = module.dynamic
    while True:
        tag, val = struct.unpack_from('<QQ', module.image, off)
        off += 16
        if tag == 0:
            break
        out.setdefault(tag, val)
    return out


def plt_stubs(module):
    """The address of the stub of every imported symbol."""
    tags = dynamic_tags(module)
    jmprel = tags.get(0x17)      # DT_JMPREL
    got = tags.get(3)            # DT_PLTGOT
    if not jmprel or not got:
        return {}

    # the stubs are at the end of the text, each four instructions
    stub = module.text[0] + module.text[1] - 0x4000
    relsz = tags.get(2)          # DT_PLTRELSZ
    count = relsz // 24

    symtab = tags.get(6)         # DT_SYMTAB
    out = {}
    for k in range(count):
        off = jmprel + k * 24
        r_offset, r_info, r_addend = struct.unpack_from('<QQq', module.image, off)
        sym = r_info >> 32
        st_name = struct.unpack_from('<I', module.image, symtab + sym * 24)[0]
        name = module.cstr(module.strtab + st_name)
        out[name] = stub + k * 16
    return out


SCAN_CACHE = Path(r'D:/Games/onetwoswitch-recomp/build/calls_cache')


def scan_calls(module):
    """Every call the module makes, with its target.

    The code is read a word at a time, so a piece of data in the middle of the text
    does not stop the scan. The result is kept, because the scan takes a while.
    """
    SCAN_CACHE.mkdir(parents=True, exist_ok=True)
    name = Path(module.path).name if hasattr(module, 'path') else 'module'
    cache = SCAN_CACHE / (name + '.txt')
    if cache.exists():
        out = []
        for line in cache.read_text(encoding='utf-8').splitlines():
            at, target = line.split()
            out.append((int(at), int(target)))
        return out

    decoder = get_decoder()
    text_addr, text_size = module.text
    out = []
    for at in range(text_addr, text_addr + text_size, 4):
        word = struct.unpack_from('<I', module.image, at)[0]
        try:
            ins = decoder.decode(word, at)
        except Unsupported:
            continue
        if ins.mnemonic == 'bl' and ins.target is not None:
            out.append((at, ins.target))
    cache.write_text(''.join('%d %d\n' % pair for pair in out), encoding='utf-8')
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('elf')
    ap.add_argument('symbol')
    ap.add_argument('--strings', action='store_true',
                    help='show the string that is put in the first argument')
    ap.add_argument('--before', action='store_true',
                    help='show the instructions before each call')
    ap.add_argument('--function', action='store_true',
                    help='show the whole function that holds the call')
    args = ap.parse_args()

    module = module_for(args.elf)
    stubs = plt_stubs(module)

    wanted = None
    for name, address in stubs.items():
        if args.symbol in name:
            wanted = address
            print('the symbol %s is at 0x%x' % (name, address))
            break
    if wanted is None:
        print('the symbol %s is not imported' % args.symbol)
        return 1

    text_addr, text_size = module.text
    body = bytes(module.image[text_addr:text_addr + text_size])

    calls = [at for at, target in scan_calls(module) if target == wanted]

    print('%d calls' % len(calls))
    for address in calls:
        print('0x%x' % address)

    if args.strings:
        show_strings(module, body, text_addr, calls)
    if args.before:
        show_before(module, body, text_addr, calls)
    if args.function:
        show_function(module, body, text_addr, calls)

    return 0


def show_function(module, body, text_addr, calls):
    """The whole function that holds the call."""
    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_LITTLE_ENDIAN
    from coverage import _function_starts
    cs = Cs(CS_ARCH_ARM64, CS_MODE_LITTLE_ENDIAN)
    cs.detail = True

    starts = sorted(set(_function_starts(module.path, bytes(module.image), text_addr)))
    for address in calls:
        start = text_addr
        for s in starts:
            if s <= address:
                start = s
            else:
                break
        print('--- the function at 0x%x (the call at 0x%x) ---' % (start, address))
        for insn in cs.disasm(bytes(body[start - text_addr:address - text_addr + 4]), start):
            extra = ''
            if insn.operands:
                for op in insn.operands:
                    if op.type == 2:
                        extra += '  ; 0x%x' % (op.imm & 0xffffffffffffffff)
            print('0x%x: %-8s %s%s' % (insn.address, insn.mnemonic, insn.op_str, extra))


def show_before(module, body, text_addr, calls):
    """The instructions before each call, so the arguments can be read."""
    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_LITTLE_ENDIAN
    cs = Cs(CS_ARCH_ARM64, CS_MODE_LITTLE_ENDIAN)
    cs.detail = True

    for address in calls:
        print('--- the call at 0x%x ---' % address)
        start = max(text_addr, address - 0x60)
        for insn in cs.disasm(bytes(body[start - text_addr:address - text_addr + 4]), start):
            extra = ''
            if insn.operands:
                for op in insn.operands:
                    if op.type == 2:      # ARM64_OP_IMM
                        extra += '  ; 0x%x' % (op.imm & 0xffffffffffffffff)
            print('0x%x: %-8s %s%s' % (insn.address, insn.mnemonic, insn.op_str, extra))


def show_strings(module, body, text_addr, calls):
    """The string of the first argument of each call.

    The address of the string is made with an adrp and an add, so the two are
    looked for in the instructions before the call.
    """
    decoder = get_decoder()

    for address in calls:
        page = None
        low = None
        start = max(text_addr, address - 0x100)
        for at in range(start, address, 4):
            word = struct.unpack_from('<I', module.image, at)[0]
            try:
                ins = decoder.decode(word, at)
            except Unsupported:
                continue
            if ins.mnemonic == 'adrp':
                page = ins.imm if ins.imm is not None else page
                low = None
            elif ins.mnemonic == 'add' and ins.imm is not None:
                low = ins.imm
        if page is None or low is None:
            print('0x%x: the path was not found' % address)
            continue
        print('0x%x: %r' % (address, module.cstr(page + low)))


if __name__ == '__main__':
    sys.exit(main())
