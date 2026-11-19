"""Build and run the Vulkan backend self-test (NVN item 9, M1).

The test opens a 1280x720 SDL3 window, creates a Vulkan instance and swapchain,
presents NVN_VK_SELFTEST frames (default: 60) each cleared to a pulsing blue,
prints the frame rate, and exits 0.

Run: python tools/nvn/test_nvn_vk.py
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent

CLANG = r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/llvm-mingw/bin/clang.exe'
SDL   = Path(r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/SDL3')
VK_H  = Path(r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/Vulkan-Headers/include')

RT  = ROOT / 'runtime'
NN  = RT / 'nn'
NVN = RT / 'nvn'
BUILD = ROOT / 'build'


def main():
    BUILD.mkdir(parents=True, exist_ok=True)

    for dep, label in [
        (SDL / 'include' / 'SDL3' / 'SDL.h', 'SDL3'),
        (VK_H / 'vulkan' / 'vulkan.h', 'Vulkan-Headers'),
    ]:
        if not dep.exists():
            print(f'missing dependency: {label} ({dep})')
            return 1

    # copy SDL3.dll to build/
    for name in os.listdir(SDL / 'lib' / 'x64'):
        if name.lower().endswith('.dll'):
            shutil.copy(str(SDL / 'lib' / 'x64' / name), str(BUILD / name))

    exe = BUILD / 'test_nvn_vk.exe'

    sources = [
        str(NVN / 'test_nvn_vk.c'),
        str(NVN / 'nvn_vk.c'),
        str(NVN / 'nvn.c'),
        str(NVN / 'nvn_builder.c'),
        str(RT  / 'window.c'),
        str(NN  / 'nn_stubs.c'),
        str(NN  / 'nn_stubs_impl.c'),
        str(NN  / 'nnfs.c'),
        str(NN  / 'nnhid.c'),
    ]

    cmd = [
        CLANG,
        '-std=c11',
        '-include', 'stdbool.h',
        '-DVK_USE_PLATFORM_WIN32_KHR',
        '-DVK_NO_PROTOTYPES',
        '-I', str(RT),
        '-I', str(NN),
        '-I', str(NVN),
        '-I', str(SDL / 'include'),
        '-I', str(VK_H),
        *sources,
        '-o', str(exe),
        '-L', str(SDL / 'lib' / 'x64'),
        '-lSDL3',
    ]

    print('building test_nvn_vk...')
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode != 0:
        print('build failed:')
        print(p.stderr)
        return 1
    print('build OK')

    # run: 60 frames in selftest mode so it finishes quickly
    env = dict(os.environ)
    env['NVN_VK_SELFTEST'] = '60'

    p = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
    # stderr from the C runtime (device info etc.)
    if p.stderr.strip():
        print(p.stderr.strip())
    print(p.stdout.strip())

    if p.returncode != 0:
        print('selftest FAILED')
        return p.returncode

    print('all good')
    return 0


if __name__ == '__main__':
    sys.exit(main())
