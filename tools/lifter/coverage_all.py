"""Run the coverage over every module and print one line each.

The numbers say how much of the game's code the lifter understands today. Nothing
about the game's code is written out; only the counts and the forms still missing.

Run: python tools/lifter/coverage_all.py
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ELF_DIR = HERE.parents[1] / 'build' / 'elf'

total_instr = 0
total_lifted = 0
rows = []

for elf in sorted(ELF_DIR.glob('*.elf')):
    p = subprocess.run([sys.executable, str(HERE / 'coverage.py'), str(elf)],
                       capture_output=True, text=True)
    out = p.stdout
    if 'instructions' not in out:
        rows.append((elf.stem, 'FAILED', '', 0))
        continue
    head = out.splitlines()[0]
    stat = out.splitlines()[1]
    n = int(head.split(':')[1].split()[0])
    pct = stat.split('(')[2].split(')')[0]
    forms = [l.strip() for l in out.splitlines()[4:] if l.strip()]
    total_instr += n
    # the number of instructions that were left alone
    left = 0
    for line in out.splitlines()[4:]:
        parts = line.split()
        if len(parts) >= 2:
            try:
                left += int(parts[1])
            except ValueError:
                pass
    rows.append((elf.stem, '%d instructions' % n, pct, left))

total_left = 0
for name, n, pct, left in rows:
    total_left += left if isinstance(left, int) else 0
    print('%-14s %-16s %8s   %s left' % (name, n, pct, left))
print()
pct = 100.0 * (total_instr - total_left) / total_instr if total_instr else 0
print('%d modules, %d instructions, %d not lifted (%.2f%% lifted)'
      % (len(rows), total_instr, total_left, pct))
