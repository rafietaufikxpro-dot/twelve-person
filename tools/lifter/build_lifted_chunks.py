"""Split the large lifted.c (~267 MB) into ~12 MB chunks and compile each with Clang.

Compiling a single 267 MB C file in one Clang process can exhaust RAM on Windows
(LLVM ERROR: out of memory). Splitting into ~22 chunks keeps each Clang invocation
under ~600 MB RAM and finishes in ~30-45 seconds total.

Run:
    python -u tools/lifter/build_lifted_chunks.py --build build/run_main13
    python -u tools/lifter/build_lifted_chunks.py --build build/run_main13 --relift
"""
import argparse
import concurrent.futures
import hashlib
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(HERE))

from run_module import CLANG


def split_lifted(lifted_c: Path, out_dir: Path, chunk_bytes: int = 12 * 1024 * 1024):
    out_dir.mkdir(parents=True, exist_ok=True)
    for old in out_dir.glob('chunk_*.c'):
        old.unlink()
    for old in out_dir.glob('chunk_*.o'):
        old.unlink()

    decls = ['#include "runtime.h"\n']
    chunks = []
    cur_lines = []
    cur_size = 0
    in_bodies = False
    brace_depth = 0

    def flush():
        nonlocal cur_lines, cur_size
        if not cur_lines:
            return
        idx = len(chunks)
        p = out_dir / ('chunk_%02d.c' % idx)
        with p.open('w', encoding='utf-8') as out:
            out.write('#include "decls.h"\n\n')
            out.writelines(cur_lines)
        chunks.append(p)
        cur_lines = []
        cur_size = 0

    with lifted_c.open('r', encoding='utf-8', errors='replace') as f:
        for line in f:
            stripped = line.strip()
            if not in_bodies:
                if not stripped or stripped == '#include "runtime.h"':
                    continue
                if stripped.startswith('void ') and stripped.endswith(';'):
                    decls.append(line)
                    continue
                in_bodies = True
            cur_lines.append(line)
            cur_size += len(line)
            if brace_depth == 0 and stripped.startswith('void ') and stripped.endswith('{'):
                decls.append(stripped[:-1].rstrip() + ';\n')
            brace_depth += line.count('{') - line.count('}')
            if brace_depth == 0 and cur_size >= chunk_bytes and stripped.endswith('}'):
                flush()
    flush()

    (out_dir / 'decls.h').write_text(''.join(decls), encoding='utf-8')
    return chunks


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--build', default='build/run_main13')
    ap.add_argument('--elf', default='build/elf/main.elf')
    ap.add_argument('--entries', default='build/boot_entries.json')
    ap.add_argument('--jobs', type=int, default=2, help='parallel clang workers')
    ap.add_argument('--chunk-mb', type=int, default=12)
    ap.add_argument('--compile', default='-O0')
    ap.add_argument('--relift', action='store_true',
                    help='re-lift main.elf with current lifter before splitting')
    args = ap.parse_args()

    build = Path(args.build)
    if args.relift:
        print('Re-lifting %s with current lifter...' % args.elf)
        p = subprocess.run([
            sys.executable, str(HERE / 'run_module.py'), args.elf,
            '--keep', str(build), '--lift-only', '--runtime',
            '--entries', args.entries, '--reuse-images'
        ])
        if p.returncode != 0:
            return p.returncode

    lifted_c = build / 'lifted.c'
    out_dir = build / 'lifted_chunks'
    t0 = time.time()
    print('Splitting %s (%.1f MB) into ~%d MB chunks...'
          % (lifted_c, lifted_c.stat().st_size / (1024 * 1024), args.chunk_mb))
    chunks = split_lifted(lifted_c, out_dir, args.chunk_mb * 1024 * 1024)
    print('Created %d chunks in %.1fs; compiling with %d workers...'
          % (len(chunks), time.time() - t0, args.jobs))

    deps = Path(r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps')
    includes = ['-I', str(out_dir), '-I', str(build), '-I', str(HERE),
                '-I', str(ROOT / 'runtime'), '-I', str(ROOT / 'runtime/nn'),
                '-I', str(ROOT / 'runtime/nvn'), '-I', str(deps / 'SDL3/include'),
                '-I', str(deps / 'Vulkan-Headers/include')]
    flags = ['-std=c11', args.compile, '-w', '-include', 'stdbool.h',
             '-DVK_USE_PLATFORM_WIN32_KHR', '-DVK_NO_PROTOTYPES']

    def compile_one(src: Path):
        obj = src.with_suffix('.o')
        t1 = time.time()
        p = subprocess.run([CLANG, *flags, *includes, '-c', str(src), '-o', str(obj)],
                           capture_output=True, text=True)
        if p.returncode != 0:
            raise RuntimeError('Failed %s:\n%s' % (src.name, (p.stdout + p.stderr)[-2000:]))
        return src.name, time.time() - t1

    done = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futs = [pool.submit(compile_one, c) for c in chunks]
        for fut in concurrent.futures.as_completed(futs):
            name, dt = fut.result()
            done += 1
            print('  [%2d/%2d] %s (%.1fs)' % (done, len(chunks), name, dt))

    digest = hashlib.sha256(lifted_c.read_bytes()).hexdigest()
    (out_dir / 'chunks.sha').write_text(digest, encoding='utf-8')
    print('All %d chunks compiled cleanly in %.1fs!' % (len(chunks), time.time() - t0))
    return 0


if __name__ == '__main__':
    sys.exit(main())
