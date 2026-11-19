"""Build and run the test of the loader of NVN.

The graphics is the part of item 9 of the roadmap. The game does not link against
NVN: it asks for the functions by name, through nvnBootstrapLoader. The runtime
answers with its own.

The test asks for the 555 names the game uses and checks that every one of them
gives a function, and that the device's answers and the memory have the shape the
SDK has.

Run: python tools/nvn/test_nvn.py
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent

CLANG = r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/llvm-mingw/bin/clang.exe'
SDL = Path(r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/SDL3')
VK_H = Path(r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/Vulkan-Headers/include')

RT = ROOT / 'runtime'
NN = RT / 'nn'
NVN = RT / 'nvn'
BUILD = ROOT / 'build'


def main():
    BUILD.mkdir(parents=True, exist_ok=True)

    if not (SDL / 'include' / 'SDL3' / 'SDL.h').exists():
        print('SDL3 is not there: %s' % SDL)
        return 1

    # the names are made from the game's own strings
    print('making the names...')
    p = subprocess.run([sys.executable, str(HERE / 'make_names.py')],
                       capture_output=True, text=True)
    print(p.stdout.strip() or p.stderr.strip())
    if p.returncode != 0:
        return 1

    # the stub is generated from the symbols the game imports
    p = subprocess.run([sys.executable, str(ROOT / 'tools' / 'sdk' / 'gen_stubs.py')],
                       cwd=str(ROOT), capture_output=True, text=True)
    if p.returncode != 0:
        print(p.stderr)
        return 1
    print(p.stderr.strip())

    exe = BUILD / 'test_nvn.exe'
    p = subprocess.run([CLANG, '-std=c11', '-include', 'stdbool.h',
                        '-DVK_USE_PLATFORM_WIN32_KHR', '-DVK_NO_PROTOTYPES',
                        '-I', str(RT), '-I', str(NN), '-I', str(NVN),
                        '-I', str(SDL / 'include'), '-I', str(VK_H),
                        str(NVN / 'test_nvn.c'), str(NVN / 'nvn.c'),
                        str(NVN / 'nvn_builder.c'), str(NVN / 'nvn_objects.c'),
                        str(NVN / 'nvn_cmd.c'),
                        str(NVN / 'nvn_replay.c'),
                        str(NVN / 'nvn_vk_shader.c'),
                        str(NVN / 'nvn_vk.c'), str(RT / 'window.c'),
                        str(NN / 'nn_stubs.c'), str(NN / 'nn_stubs_impl.c'),
                        str(NN / 'nnfs.c'), str(NN / 'nnhid.c'),
                        str(NN / 'nnaudio.c'), str(ROOT / 'runtime' / 'audio' / 'audio.c'),
                        '-o', str(exe),
                        '-L', str(SDL / 'lib' / 'x64'), '-lSDL3'],
                       capture_output=True, text=True)
    if p.returncode != 0:
        print('the test did not build:')
        print(p.stderr)
        return 1

    # the library has to be where the program can find it
    for name in os.listdir(SDL / 'lib' / 'x64'):
        if name.lower().endswith('.dll'):
            shutil.copy(str(SDL / 'lib' / 'x64' / name), str(BUILD / name))

    p = subprocess.run([str(exe)], capture_output=True, text=True)
    print(p.stdout)
    if p.returncode != 0:
        print('the test failed')
        return p.returncode

    print('all good')
    return 0


if __name__ == '__main__':
    sys.exit(main())
