"""Build and run the test of the filesystem of the guest.

The filesystem is the part of item 7 of the roadmap: the game asks for a file with
a path like "romfs:/movie/movie/MC_MVP00.mp4" and the runtime gives it the file
from the game's own directory on the host.

The test calls the functions through their mangled names, the way the game does, and
checks that they find and read the real files.

Run: python tools/sdk/test_nnfs.py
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
VULKAN = Path(r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/Vulkan-Headers/include')

NN = ROOT / 'runtime' / 'nn'
BUILD = ROOT / 'build'
ROMFS = ROOT / 'game_data' / 'romfs'


def main():
    BUILD.mkdir(parents=True, exist_ok=True)

    if not ROMFS.is_dir():
        print('the rom filesystem is not there: %s' % ROMFS)
        return 1

    # the stub is generated from the symbols the game imports
    print('generating the stub...')
    p = subprocess.run([sys.executable, str(HERE / 'gen_stubs.py')],
                       cwd=str(ROOT), capture_output=True, text=True)
    if p.returncode != 0:
        print(p.stderr)
        return 1
    print(p.stderr.strip())

    exe = BUILD / 'test_nnfs.exe'
    p = subprocess.run([CLANG, '-std=c11', '-include', 'stdbool.h',
                        '-DVK_USE_PLATFORM_WIN32_KHR', '-DVK_NO_PROTOTYPES',
                        '-I', str(ROOT / 'runtime'), '-I', str(SDL / 'include'),
                        '-I', str(VULKAN),
                        str(NN / 'test_nnfs.c'), str(NN / 'nn_stubs.c'),
                        str(NN / 'nn_stubs_impl.c'), str(NN / 'nnfs.c'),
                        str(NN / 'nnhid.c'),
                        str(NN / 'nnaudio.c'),
                        str(ROOT / 'runtime' / 'audio' / 'audio.c'),
                        str(ROOT / 'runtime' / 'nvn' / 'nvn.c'),
                        str(ROOT / 'runtime' / 'nvn' / 'nvn_builder.c'),
                        str(ROOT / 'runtime' / 'nvn' / 'nvn_objects.c'),
                        str(ROOT / 'runtime' / 'nvn' / 'nvn_cmd.c'),
                        str(ROOT / 'runtime' / 'nvn' / 'nvn_replay.c'),
                        str(ROOT / 'runtime' / 'nvn' / 'nvn_vk_shader.c'),
                        str(ROOT / 'runtime' / 'nvn' / 'nvn_vk.c'),
                        str(ROOT / 'runtime' / 'window.c'),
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

    p = subprocess.run([str(exe), str(ROMFS)], capture_output=True, text=True)
    print(p.stdout)
    if p.returncode != 0:
        print('the test failed')
        return p.returncode

    print('all good')
    return 0


if __name__ == '__main__':
    sys.exit(main())
