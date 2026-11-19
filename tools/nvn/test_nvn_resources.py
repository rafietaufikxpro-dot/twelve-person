"""Build and run the NVN object & resource lifecycle test (Milestone M2).

Verifies Device, Queue, Window, MemoryPool, Buffer, Texture, Sampler, Pools,
and Sync objects.

Run: python tools/nvn/test_nvn_resources.py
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

    # copy SDL3.dll
    for name in os.listdir(SDL / 'lib' / 'x64'):
        if name.lower().endswith('.dll'):
            shutil.copy(str(SDL / 'lib' / 'x64' / name), str(BUILD / name))

    exe = BUILD / 'test_nvn_resources.exe'

    sources = [
        str(NVN / 'test_nvn_resources.c'),
        str(NVN / 'nvn_objects.c'),
        str(NVN / 'nvn_cmd.c'),
        str(NVN / 'nvn_replay.c'),
        str(NVN / 'nvn_vk_shader.c'),
        str(NVN / 'nvn.c'),
        str(NVN / 'nvn_builder.c'),
        str(NVN / 'nvn_vk.c'),
        str(RT  / 'window.c'),
        str(NN  / 'nn_stubs.c'),
        str(NN  / 'nn_stubs_impl.c'),
        str(NN  / 'nnfs.c'),
        str(NN  / 'nnhid.c'),
        str(NN  / 'nnaudio.c'),
        str(RT  / 'audio' / 'audio.c'),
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

    print('building test_nvn_resources...')
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode != 0:
        print('build failed:')
        print(p.stderr)
        return 1
    print('build OK')

    p = subprocess.run([str(exe)], capture_output=True, text=True)
    print(p.stdout.strip())
    if p.returncode != 0:
        if p.stderr.strip():
            print('stderr:', p.stderr.strip())
        print('test FAILED')
        return p.returncode

    print('all good')
    return 0


if __name__ == '__main__':
    sys.exit(main())
