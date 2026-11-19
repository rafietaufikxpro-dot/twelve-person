"""Work out how many arguments each SDK function is called with.

The ARM64 calling convention puts the arguments in x0 to x7, so the instructions
before a call say how many there are. This reads the game modules, finds the calls to
the SDK functions the game imports, and counts the registers that are set before
each one.

The count is a lower bound: the compiler may leave some arguments in place from
before, so the number that shows up is the largest one that was ever seen.

Run: python tools/sdk/callsites.py
"""
import collections
import re
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE.parent / 'lifter'))

from decode_cs import Unsupported, get_decoder
from coverage import _function_starts, _text_section

GAME = Path(r'D:/Games/onetwoswitch-recomp/game_data')
ELF_DIR = Path(r'D:/Games/onetwoswitch-recomp/build/elf')

# the register that holds the target of a call to the PLT
CALL_REG = re.compile(r'^_ZN2nn')


def calls_in_module(elf_path):
    """The calls the module makes to the PLT, with the argument registers."""
    d = elf_path.read_bytes()
    text_off, text_size = _text_section(d)
    starts = sorted(set(_function_starts(str(elf_path), d, text_off)))

    decoder = get_decoder()
    out = []
    for n, start in enumerate(starts):
        limit = starts[n + 1] if n + 1 < len(starts) else text_size
        words = []
        i = start
        while i < limit:
            words.append((i, struct.unpack_from('<I', d, text_off + i)[0]))
            i += 4

        # the registers that were set, and when
        for k, (at, w) in enumerate(words):
            try:
                ins = decoder.decode(w, at)
            except Unsupported:
                continue
            if ins.mnemonic == 'bl' and ins.target is not None:
                # the arguments are the registers that were written to before the call
                args = 0
                for j in range(max(0, k - 12), k):
                    try:
                        prev = decoder.decode(words[j][1], words[j][0])
                    except Unsupported:
                        continue
                    if prev.rd is not None and prev.rd >= 0 and prev.rd < 8:
                        # the register is set, but only the ones that were set right
                        # before the call count
                        args = max(args, prev.rd + 1)
                out.append((at, ins.target, args))
    return out


def main():
    decoder = get_decoder()
    counts = collections.Counter()      # the target, and the largest argument count
    seen = collections.Counter()

    for elf in sorted(ELF_DIR.glob('*.elf')):
        try:
            for at, target, args in calls_in_module(elf):
                counts[target] = max(counts[target], args)
                seen[target] += 1
        except Exception as e:
            print('%-14s could not be read: %s' % (elf.stem, e))

    # the counts are kept, so the next run does not have to read the modules again
    cache = Path(r'D:/Games/onetwoswitch-recomp/build/argcounts.txt')
    cache.write_text(''.join('%d %d\n' % kv for kv in sorted(counts.items())),
                     encoding='utf-8')

    print('%d call targets' % len(counts))
    by_args = collections.Counter()
    for target, args in counts.items():
        by_args[args] += 1
    print('the argument counts, by how many functions have them:')
    for args, n in sorted(by_args.items()):
        print('  %2d arguments: %d functions' % (args, n))


if __name__ == '__main__':
    main()
