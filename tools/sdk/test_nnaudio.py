"""Build and run the test of the sound of the guest.

This is item 10 of the roadmap: nn::audio on the host. The test makes its own sine
(the game's code and data are never used), sends it through AudioOut and through an
AudioRenderer tree, and checks the samples the host backend captured.

The WAV file the backend writes is checked too, so the same run says whether the file
that a person can listen to really has sound in it.

Run: python tools/sdk/test_nnaudio.py
"""
import os
import shutil
import struct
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
BUILD = ROOT / 'build'


def wav_peak(path):
    """The biggest sample of a stereo 16-bit WAV file, or None."""
    data = path.read_bytes()
    if len(data) < 44 or data[:4] != b'RIFF' or data[8:12] != b'WAVE':
        return None
    channels, rate = struct.unpack('<HI', data[22:28])
    bits = struct.unpack('<H', data[34:36])[0]
    size = struct.unpack('<I', data[40:44])[0]
    body = data[44:44 + size]
    if channels != 2 or bits != 16 or rate != 48000 or not body:
        return None
    samples = struct.unpack('<%dh' % (len(body) // 2), body)
    return max(abs(s) for s in samples)


def main():
    BUILD.mkdir(parents=True, exist_ok=True)

    if not (SDL / 'include' / 'SDL3' / 'SDL.h').exists():
        print('SDL3 is not there: %s' % SDL)
        return 1

    # the stub is generated from the symbols the game imports
    print('generating the stub...')
    p = subprocess.run([sys.executable, str(HERE / 'gen_stubs.py')],
                       cwd=str(ROOT), capture_output=True, text=True)
    if p.returncode != 0:
        print(p.stderr)
        return 1
    print(p.stderr.strip())

    exe = BUILD / 'test_nnaudio.exe'
    p = subprocess.run([CLANG, '-std=c11', '-include', 'stdbool.h',
                        '-I', str(RT),
                        '-I', str(SDL / 'include'),
                        '-I', str(VULKAN),
                        str(NN / 'test_nnaudio.c'), str(NN / 'nn_stubs.c'),
                        str(NN / 'nn_stubs_impl.c'), str(NN / 'nnaudio.c'),
                        str(NN / 'nnhid.c'), str(NN / 'nnfs.c'),
                        str(RT / 'audio' / 'audio.c'),
                        str(RT / 'nvn' / 'nvn.c'),
                        str(RT / 'nvn' / 'nvn_builder.c'),
                        str(RT / 'nvn' / 'nvn_objects.c'),
                        str(RT / 'nvn' / 'nvn_cmd.c'),
                        str(RT / 'nvn' / 'nvn_replay.c'),
                        str(RT / 'nvn' / 'nvn_vk.c'),
                        str(RT / 'nvn' / 'nvn_vk_shader.c'),
                        str(RT / 'window.c'),
                        '-o', str(exe),
                        '-L', str(SDL / 'lib' / 'x64'), '-lSDL3'],
                       capture_output=True, text=True)
    if p.returncode != 0:
        print('the test did not build:')
        print(p.stderr)
        return 1

    for name in os.listdir(SDL / 'lib' / 'x64'):
        if name.lower().endswith('.dll'):
            shutil.copy(str(SDL / 'lib' / 'x64' / name), str(BUILD / name))

    wav = BUILD / 'test_nnaudio.wav'
    if wav.exists():
        wav.unlink()
    environment = dict(os.environ)
    environment['OTW_AUDIO_NULL'] = '1'
    environment['OTW_AUDIO_WAV'] = str(wav)

    p = subprocess.run([str(exe)], capture_output=True, text=True, env=environment)
    print(p.stdout)
    if p.returncode != 0:
        print('the test failed')
        return p.returncode

    peak = wav_peak(wav) if wav.exists() else None
    print('the WAV file: %s, peak %s' % (wav.name, peak))
    if not peak:
        print('the WAV file has no sound')
        return 1

    print('all good')
    return 0


if __name__ == '__main__':
    sys.exit(main())
