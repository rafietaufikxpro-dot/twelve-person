"""Build and run the test of NVN shader pipeline & SPIR-V execution (Milestone M5).

Verifies that:
- Vulkan and replay subsystems initialize.
- ssbu_glslang.dll compiles GLSL to valid SPIR-V.
- Program objects compile and cache Vulkan graphics pipelines.
- Command buffers record BindProgram and DrawArrays.
- nvnQueueSubmitCommands executes the graphics pipeline and renders the triangle.
- Output presents cleanly and frees all resources without leaks.

Run: python tools/nvn/test_nvn_shader.py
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
DEPS = Path(r'D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps')

NVN = ROOT / 'runtime' / 'nvn'
BUILD = ROOT / 'build'


def main():
    BUILD.mkdir(parents=True, exist_ok=True)

    # ensure nvn_names.h is present
    p = subprocess.run([sys.executable, str(HERE / 'make_names.py')],
                       cwd=str(ROOT), capture_output=True, text=True)
    if p.returncode != 0:
        print(p.stderr)
        return 1

    # copy ssbu_glslang.dll and runtime dependencies to build directory if present
    for dll_name in ['ssbu_glslang.dll', 'vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll']:
        src = DEPS / dll_name
        if src.exists():
            shutil.copy(str(src), str(BUILD / dll_name))

    for name in os.listdir(SDL / 'lib' / 'x64'):
        if name.lower().endswith('.dll'):
            shutil.copy(str(SDL / 'lib' / 'x64' / name), str(BUILD / name))

    exe = BUILD / 'test_nvn_shader.exe'
    p = subprocess.run([CLANG, '-std=c11',
                        '-DVK_USE_PLATFORM_WIN32_KHR',
                        '-DVK_NO_PROTOTYPES',
                        '-I', str(ROOT / 'runtime'),
                        '-I', str(SDL / 'include'),
                        '-I', str(VULKAN),
                        str(NVN / 'test_nvn_shader.c'),
                        str(NVN / 'nvn.c'),
                        str(NVN / 'nvn_builder.c'),
                        str(NVN / 'nvn_objects.c'),
                        str(NVN / 'nvn_cmd.c'),
                        str(NVN / 'nvn_replay.c'),
                        str(NVN / 'nvn_vk_shader.c'),
                        str(NVN / 'nvn_vk.c'),
                        str(ROOT / 'runtime' / 'window.c'),
                        '-o', str(exe),
                        '-L', str(SDL / 'lib' / 'x64'), '-lSDL3'],
                       capture_output=True, text=True)
    if p.returncode != 0:
        print('the test did not build:')
        print(p.stderr)
        return 1

    p = subprocess.run([str(exe)], cwd=str(BUILD), capture_output=True, text=True)
    print(p.stdout)
    if p.stderr:
        print(p.stderr)
    return p.returncode


if __name__ == '__main__':
    sys.exit(main())
