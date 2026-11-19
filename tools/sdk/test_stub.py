"""Build and run the test of the SDK stub.

The stub is the part of item 6 of the roadmap: the parts of the Nintendo SDK the game
calls, with the bodies that do the real work for memory, threads, mutexes and time.

The test calls the functions through their mangled names, the way the game does, and
checks that they do what the SDK says.

Run: python tools/sdk/test_stub.py
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent

CLANG = r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/llvm-mingw/bin/clang.exe'
NM = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-nm.exe'
SDL = Path(r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/SDL3')
VULKAN = Path(r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/Vulkan-Headers/include')

NN = ROOT / 'runtime' / 'nn'
BUILD = ROOT / 'build'


def main():
    BUILD.mkdir(parents=True, exist_ok=True)

    # the stub is generated from the symbols the game imports
    print('generating the stub...')
    p = subprocess.run([sys.executable, str(HERE / 'gen_stubs.py')],
                       cwd=str(ROOT), capture_output=True, text=True)
    if p.returncode != 0:
        print(p.stderr)
        return 1
    print(p.stderr.strip())

    # the stub is compiled for the target, so the toolchain's own nm can read it
    obj = BUILD / 'nn_stubs_a64.o'
    p = subprocess.run([CLANG, '-target', 'aarch64-none-elf', '-std=c11', '-c',
                        str(NN / 'nn_stubs.c'), '-o', str(obj)],
                       capture_output=True, text=True)
    if p.returncode != 0:
        print('the stub did not compile:')
        print(p.stderr)
        return 1

    # the test is built for the host, so it can be run
    exe = BUILD / 'test_stub.exe'
    p = subprocess.run([CLANG, '-std=c11', '-include', 'stdbool.h',
                        '-DVK_USE_PLATFORM_WIN32_KHR', '-DVK_NO_PROTOTYPES',
                        '-I', str(ROOT / 'runtime'), '-I', str(SDL / 'include'),
                        '-I', str(VULKAN),
                        str(NN / 'test_stub.c'), str(NN / 'nn_stubs.c'),
                        str(NN / 'nn_stubs_impl.c'), str(NN / 'nnfs.c'),
                        str(NN / 'nnhid.c'), str(NN / 'nnaudio.c'),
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

    # the test runs
    p = subprocess.run([str(exe)], capture_output=True, text=True)
    print(p.stdout)
    if p.returncode != 0:
        print('the test failed')
        return p.returncode

    # every symbol the game imports has to be there
    print('checking the symbols...')
    p = subprocess.run([sys.executable, str(HERE / 'check_stubs.py')],
                       capture_output=True, text=True)
    print(p.stdout.strip())
    if p.returncode != 0:
        print(p.stderr)
        return p.returncode

    print('\nall good')
    return 0


if __name__ == '__main__':
    sys.exit(main())
