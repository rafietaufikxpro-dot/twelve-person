"""Run Ghidra headless over several ELF files at once and export the analysis.

Usage:
    python tools/ghidra_export.py <elf> [<elf> ...] [--out DIR] [--jobs N]

Ghidra needs a project directory and a project name without a colon; both are derived here.
The export itself is done by tools/ghidra/ExportOverview.java, which writes an overview
file, a function list, an import list and a string list per program.
"""
import argparse
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BATCH = HERE / 'ghidra_headless.bat'
SCRIPT_PATH = HERE / 'ghidra'


def run(elf, out_dir, project_dir):
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    project_dir = Path(project_dir)
    project_dir.mkdir(parents=True, exist_ok=True)
    name = Path(elf).stem
    project = 'recomp_' + name

    cmd = [
        str(BATCH),
        str(project_dir), project,
        '-import', str(Path(elf).resolve()),
        '-processor', 'AARCH64:LE:64:v8A',
        '-scriptPath', str(SCRIPT_PATH),
        '-postScript', 'ExportOverview.java', str(out_dir),
        '-overwrite',
        '-deleteProject',
    ]

    p = subprocess.run(cmd, capture_output=True, text=True, errors='replace')
    tail = (p.stdout or '') + (p.stderr or '')
    ok = 'Analysis succeeded' in tail
    errors = [ln for ln in tail.splitlines() if 'ERROR' in ln and 'ClearFlowAndRepair' not in ln]
    print('%-14s %s' % (name, 'ok' if ok else 'FAILED'), flush=True)
    for ln in errors[:5]:
        print('   ' + ln.strip()[:160])
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('elf', nargs='+')
    ap.add_argument('--out', default=str(ROOT / 'build' / 'ghidra_out'))
    ap.add_argument('--project-dir', default=str(ROOT / 'build' / 'ghidra_proj'))
    ap.add_argument('--jobs', type=int, default=4)
    args = ap.parse_args()

    if not BATCH.exists():
        sys.exit('missing %s' % BATCH)

    failed = 0
    with ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(lambda e: run(e, args.out, args.project_dir), args.elf))
    failed = results.count(False)
    print('exported %d file(s), %d failed' % (len(args.elf) - failed, failed))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
