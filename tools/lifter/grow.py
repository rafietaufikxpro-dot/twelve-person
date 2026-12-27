"""Grow the lifted program one stop at a time, until the run stops for another reason.

A function that only an address in a table of a module's data names has no export and
no direct call, so the lift never reaches it and the run stops at "call to <address>,
which no module defines". This script takes that address from the run, records it in a
JSON file, lifts it incrementally into a small extra_grown.c unit (avoiding re-lifting
and recompiling the 16 MB modules.c every round), rebuilds and runs again.

Run:
    python tools/lifter/grow.py --build build/run_main13 [--elf build/elf/main.elf]
                                [--entries build/boot_entries.json] [--rounds 40]
"""
import argparse
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(HERE))

from coverage import _text_section
from run_module import CLANG, lift_from_module

STOP = re.compile(r'call to (0x[0-9a-f]+), which no module defines')
DEF_RE = re.compile(r'^void f_([0-9a-f]+)\(Ctx \*c\) \{', re.M)
CALL_RE = re.compile(r'\b(f_[0-9a-f]+)\(c\)')


def bases(elf, build):
    """The base each module is placed at, the way run_module places them."""
    names = sorted(p.stem[len('image_'):] for p in build.glob('image_*.bin'))
    return {name: 0x04000000 * (k + 1) for k, name in enumerate(names)}


def text_end(path):
    return _text_section(Path(path).read_bytes())[1]


def which(elf, address, at):
    """The module and the offset an address belongs to, or None."""
    if address < 0x04000000:
        return (elf.stem, address) if address < text_end(elf) else None
    for name, base in at.items():
        if base <= address < base + text_end(elf.parent / (name + '.elf')):
            return name, address - base
    return None


def sh(*command, **kw):
    p = subprocess.run([str(c) for c in command], capture_output=True, text=True, **kw)
    if p.returncode != 0:
        sys.stdout.write(p.stdout[-4000:] + p.stderr[-4000:])
        raise SystemExit('failed: %s' % ' '.join(str(c) for c in command))
    return p.stdout


def write_grown_c(path, grown_bodies):
    """Write the small incremental C file containing newly discovered functions."""
    lines = ['#include "runtime.h"', '']
    defined_names = {'f_%x' % addr for addr in grown_bodies}
    called = set()
    for addr in sorted(grown_bodies):
        lines.append('void f_%x(Ctx *c);' % addr)
        called |= set(CALL_RE.findall(grown_bodies[addr]))
    for decl in sorted(called - defined_names):
        lines.append('void %s(Ctx *c);' % decl)
    lines.append('')
    for addr in sorted(grown_bodies):
        lines.append(grown_bodies[addr])
        lines.append('')
    lines.append('void register_grown(void) {')
    for addr in sorted(grown_bodies):
        lines.append('    dispatch_register(%#x, f_%x);' % (addr, addr))
    lines.append('}')
    lines.append('')
    path.write_text('\n'.join(lines), encoding='utf-8')


def compile_if_newer(clang, flags, includes, src, obj):
    if not obj.exists() or src.stat().st_mtime > obj.stat().st_mtime:
        sh(clang, *flags, *includes, '-c', src, '-o', obj)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--build', default='build/run_main13')
    ap.add_argument('--elf', default='build/elf/main.elf')
    ap.add_argument('--entries', default='build/boot_entries.json')
    ap.add_argument('--rounds', type=int, default=40)
    ap.add_argument('--compile', default='-O0', help='the optimization the lifted C gets')
    ap.add_argument('--fast', action='store_true',
                    help='skip the initial full run_module.py relift if modules.o already exists')
    args = ap.parse_args()

    elf = Path(args.elf)
    build = Path(args.build)
    entries_path = Path(args.entries)
    entries = json.loads(entries_path.read_text()) if entries_path.exists() else {}
    at = bases(elf, build)
    deps = ROOT / 'deps'
    includes = ['-I', build, '-I', HERE, '-I', ROOT / 'runtime', '-I', ROOT / 'runtime/nn',
                '-I', ROOT / 'runtime/nvn', '-I', deps / 'SDL3/include',
                '-I', deps / 'Vulkan-Headers/include']
    flags = ['-std=c11', args.compile, '-w', '-include', 'stdbool.h', '-DHAS_GROWN',
             '-DVK_USE_PLATFORM_WIN32_KHR', '-DVK_NO_PROTOTYPES']
    runtime_sources = {
        'audio': ROOT / 'runtime/audio/audio.c',
        'nn_stubs': ROOT / 'runtime/nn/nn_stubs.c',
        'nn_stubs_impl': ROOT / 'runtime/nn/nn_stubs_impl.c',
        'nnfs': ROOT / 'runtime/nn/nnfs.c',
        'nnhid': ROOT / 'runtime/nn/nnhid.c',
        'nnaudio': ROOT / 'runtime/nn/nnaudio.c',
        'nn_movie': ROOT / 'runtime/nn/nn_movie.c',
        'nvn': ROOT / 'runtime/nvn/nvn.c',
        'nvn_builder': ROOT / 'runtime/nvn/nvn_builder.c',
        'nvn_objects': ROOT / 'runtime/nvn/nvn_objects.c',
        'nvn_cmd': ROOT / 'runtime/nvn/nvn_cmd.c',
        'nvn_replay': ROOT / 'runtime/nvn/nvn_replay.c',
        'nvn_vk_shader': ROOT / 'runtime/nvn/nvn_vk_shader.c',
        'maxwell_to_glsl': ROOT / 'runtime/nvn/maxwell_to_glsl.c',
        'nvn_vk': ROOT / 'runtime/nvn/nvn_vk.c',
        'astc_decode': ROOT / 'runtime/nvn/astc_decode.c',
        'window': ROOT / 'runtime/window.c',
    }
    objects = ['harness', 'imports', 'modules', 'extra_grown', 'dispatch',
               'memory', 'guestlibc', 'audio', 'nn_stubs', 'nn_stubs_impl', 'nnfs',
               'nnhid', 'nnaudio', 'nn_movie', 'nvn', 'nvn_builder', 'nvn_objects', 'nvn_cmd',
               'nvn_replay', 'nvn_vk_shader', 'maxwell_to_glsl', 'nvn_vk', 'astc_decode', 'window']

    def lifted_objects():
        chunks = sorted((build / 'lifted_chunks').glob('chunk_*.o'))
        return chunks if chunks else [build / 'lifted.o']

    # Round 1: full lift once (unless --fast and modules.o already exists) so any lifter
    # or harness changes are reflected cleanly in modules.c and harness.c.
    if not (args.fast and (build / 'modules.o').exists() and (build / 'harness.o').exists()):
        sh(sys.executable, HERE / 'run_module.py', elf, '--reuse', build, '--keep', build,
           '--lift-only', '--runtime', '--entries', entries_path, '--reuse-images')
        lifted = build / 'lifted.c'
        marker = build / 'lifted.o.sha'
        if not list((build / 'lifted_chunks').glob('chunk_*.o')) and (
                not (build / 'lifted.o').exists() or not marker.exists()):
            digest = hashlib.sha256(lifted.read_bytes()).hexdigest()
            sh(CLANG, *flags, *includes, '-c', lifted, '-o', build / 'lifted.o')
            marker.write_text(digest)
        for name in ('dispatch', 'memory', 'guestlibc'):
            compile_if_newer(CLANG, flags, includes, HERE / (name + '.c'), build / (name + '.o'))
        for name, src in runtime_sources.items():
            compile_if_newer(CLANG, flags, includes, src, build / (name + '.o'))
        sh(CLANG, *flags, *includes, '-c', build / 'modules.c', '-o', build / 'modules.o')
        sh(CLANG, *flags, *includes, '-c', build / 'imports.c', '-o', build / 'imports.o')
        sh(CLANG, *flags, *includes, '-c', build / 'harness.c', '-o', build / 'harness.o')

    # Track all functions already defined in modules.c so subsequent rounds lift ONLY
    # newly discovered functions into the tiny extra_grown.c file (~2-3s per round!).
    defined = {int(m, 16) for m in DEF_RE.findall((build / 'modules.c').read_text(errors='replace'))}
    grown_bodies = {}
    if args.fast:
        for mod, offs in entries.items():
            if mod not in at:
                continue
            base = at[mod]
            missing = [int(o, 16) for o in offs if (base + int(o, 16)) not in defined]
            if missing:
                skip = {a - base for a in defined if base <= a < base + 0x04000000}
                new_bodies = lift_from_module(str(elf.parent / (mod + '.elf')), base,
                                              missing, cap=15000, skip=skip)
                for off_k, body_text in new_bodies.items():
                    full = base + off_k
                    if full not in defined:
                        grown_bodies[full] = body_text
                        defined.add(full)
    grown_c = build / 'extra_grown.c'
    grown_o = build / 'extra_grown.o'
    write_grown_c(grown_c, grown_bodies)
    sh(CLANG, *flags, *includes, '-c', grown_c, '-o', grown_o)

    for round_number in range(1, args.rounds + 1):
        sh(CLANG, *flags, *includes, *lifted_objects(), *[build / (name + '.o') for name in objects],
           *sorted(build.glob('nro_*.o')),
           '-L', deps / 'SDL3/lib/x64', '-lSDL3', '-lwinmm', '-o', build / (elf.stem + '.exe'))
        try:
            run = subprocess.run([(build / (elf.stem + '.exe')).resolve(), 'image.bin'],
                                 capture_output=True, text=True, cwd=build, timeout=35)
            log = (run.stdout or '') + (run.stderr or '')
        except subprocess.TimeoutExpired as e:
            out = e.stdout.decode('utf-8', 'replace') if isinstance(e.stdout, bytes) else (e.stdout or '')
            err = e.stderr.decode('utf-8', 'replace') if isinstance(e.stderr, bytes) else (e.stderr or '')
            log = out + err + '\n[timeout after 15s]\n'
            (build / 'run.log').write_text(log, encoding='utf-8', errors='replace')
            print('round %d timed out (15s); last lines:' % round_number)
            print('\n'.join(log.strip().splitlines()[-15:]))
            print('the log is %s' % (build / 'run.log'))
            return 0
        (build / 'run.log').write_text(log, encoding='utf-8', errors='replace')
        print('round %d: %s' % (round_number, log.strip().splitlines()[-2:]))
        found = STOP.search(log)
        if not found:
            print('the run stopped for another reason:')
            print('\n'.join(log.strip().splitlines()[-6:]))
            print('the log is %s' % (build / 'run.log'))
            return 0
        address = int(found.group(1), 16)
        where = which(elf, address, at)
        if where is None:
            print('%#x belongs to no module; nothing to lift' % address)
            return 1
        module, offset = where
        if module == elf.stem:
            print('%#x is in %s itself: the lifted C has to be written again '
                  '(no --reuse) after the entries are in' % (address, elf.stem))
            return 1
        entries.setdefault(module, [])
        if '%#x' % offset in entries[module]:
            print('%#x is already an entry and still stops: %s has a hole there'
                  % (address, module))
            return 1
        entries[module].append('%#x' % offset)
        entries_path.write_text(json.dumps(entries, indent=2), encoding='utf-8')
        print('%#x is %s+%#x, lifted next round' % (address, module, offset))

        # Incremental lift: lift ONLY the new function + its unlifted direct callees
        base = at[module]
        skip = {a - base for a in defined if base <= a < base + 0x04000000}
        new_bodies = lift_from_module(str(elf.parent / (module + '.elf')), base,
                                      [offset], cap=1000, skip=skip)
        for off_k, body_text in new_bodies.items():
            full = base + off_k
            if full not in defined:
                grown_bodies[full] = body_text
                defined.add(full)
        write_grown_c(grown_c, grown_bodies)
        sh(CLANG, *flags, *includes, '-c', grown_c, '-o', grown_o)
    print('no stop in %d rounds' % args.rounds)
    return 0


if __name__ == '__main__':
    sys.exit(main())
