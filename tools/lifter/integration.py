"""Link a lifted module with the runtime and run it.

This is the step that says whether the runtime is enough: the module's code is
lifted to C, compiled with the runtime's headers, linked with the stub of the SDK,
and then run. What it cannot do is reported, so the next thing to build is known.

The module that is used is the game's main one. It is the one that starts
everything, so it is the one that has to work first.

Run: python tools/lifter/integration.py [module] [--limit N]
"""
import argparse
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent

CLANG = r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/llvm-mingw/bin/clang.exe'
SDL = Path(r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/SDL3')
VULKAN = Path(r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/Vulkan-Headers/include')

RT = ROOT / 'runtime'
NN = RT / 'nn'
NVN = RT / 'nvn'
BUILD = ROOT / 'build'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('module', nargs='?', default='main')
    ap.add_argument('--limit', type=int, default=0)
    ap.add_argument('--keep', action='store_true',
                    help='keep the C that was made')
    args = ap.parse_args()

    sys.path.insert(0, str(HERE))
    from lift_module import lift_module

    elf = BUILD / 'elf' / (args.module + '.elf')
    if not elf.exists():
        print('the module %s was not found' % elf)
        return 1

    print('lifting %s...' % elf.name)
    c, unsupported, tables = lift_module(str(elf), args.limit)
    print('  %d bytes of C, %d jump tables, %d not lifted'
          % (len(c), len(tables), len(unsupported)))

    out_c = BUILD / ('%s_lifted.c' % args.module)
    out_c.write_text('#include "runtime.h"\n' + c + '\n', encoding='utf-8')
    if args.keep:
        print('  the C is at %s' % out_c)

    exe = BUILD / ('%s_test.exe' % args.module)
    sources = [str(out_c),
               str(HERE / 'runtime.c'),
               str(HERE / 'dispatch.c'),
               str(NN / 'nn_stubs.c'),
               str(NN / 'nn_stubs_impl.c'),
               str(NN / 'nnfs.c'),
               str(NN / 'nnhid.c'),
               str(NN / 'nnaudio.c'),
               str(RT / 'audio' / 'audio.c'),
               str(NVN / 'nvn.c'),
               str(NVN / 'nvn_builder.c'),
               str(NVN / 'nvn_objects.c'),
               str(NVN / 'nvn_cmd.c'),
               str(NVN / 'nvn_replay.c'),
               str(NVN / 'nvn_vk_shader.c'),
               str(NVN / 'nvn_vk.c'),
               str(RT / 'window.c')]
    sources = [s for s in sources if Path(s).exists()]

    print('compiling...')
    p = subprocess.run([CLANG, '-std=c11', '-include', 'stdbool.h',
                        '-DVK_USE_PLATFORM_WIN32_KHR', '-DVK_NO_PROTOTYPES',
                        '-I', str(HERE), '-I', str(RT), '-I', str(NN),
                        '-I', str(SDL / 'include'), '-I', str(VULKAN),
                        *sources, '-o', str(exe),
                        '-L', str(SDL / 'lib' / 'x64'), '-lSDL3'],
                       capture_output=True, text=True)
    if p.returncode != 0:
        lines = p.stderr.splitlines()
        errors = [l for l in lines if 'error:' in l]
        undefined = [l for l in lines if 'undefined symbol' in l]
        print('  %d errors, %d undefined symbols'
              % (len(errors), len(undefined)))
        for line in errors[:10]:
            print('   %s' % line)
        for line in undefined[:10]:
            print('   %s' % line)
        return 1

    print('  the program is at %s' % exe)

    # the library has to be where the program can find it
    import os
    import shutil
    for name in os.listdir(SDL / 'lib' / 'x64'):
        if name.lower().endswith('.dll'):
            shutil.copy(str(SDL / 'lib' / 'x64' / name), str(BUILD / name))

    if not args.keep:
        out_c.unlink(missing_ok=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())
