# twelve-person

> **⚠️ Status: Under Active Development (Work in Progress)**
> This project is still in active development and is not yet feature-complete or ready for general use. Expect frequent breaking changes, incomplete subsystems, and experimental code.

An experimental static recompilation project for learning and research, targeting AArch64 Nintendo Switch binaries and translating them into native Windows x64 C/C++ code alongside a custom PC runtime (Horizon OS / `nn::` SDK HLE, NVN-to-Vulkan graphics backend, audio, and HID input).

## Important Rules & Disclaimer
- **Use only legal dumps** from your own console and game copy.
- **Never commit or distribute** `prod.keys`, `title.keys`, game binaries (`*.nsp`, `*.xci`, `*.nca`, `*.nso`, `*.nro`, `*.elf`), `romfs` assets, or generated/lifted game code.
- This repository contains **only** the lifter toolchain, runtime reimplementations, configuration metadata, and build scripts — **no game files or copyrighted assets are included**.

## Repository Structure
- `tools/` — Extraction helpers, Ghidra export scripts, and binary inspection tools
- `tools/lifter/` — AArch64-to-C static lifter, jump-table recovery, and test suite
- `runtime/nn/` — Horizon OS & `nn::` SDK HLE implementations (`fs`, `hid`, `audio`, `movie`, `os`)
- `runtime/nvn/` — NVN graphics API reimplementation, Maxwell SASS-to-GLSL/SPIR-V shader translator, and Vulkan replay backend
- `runtime/audio/` — Host audio output backend
- `config/` — Function/symbol metadata (without raw game dumps)
- `game_data/` — Local directory for user-supplied dumps *(gitignored)*
- `generated/` — Local directory for lifted C/C++ output *(gitignored)*

See [AGENT.md](AGENT.md) and [AGENTS.md](AGENTS.md) for detailed technical notes and development milestones.

## General Workflow
1. Dump your own game and keys from your console into `game_data/` (e.g., via Lockpick_RCM and nxdumptool).
2. Convert/extract modules using the scripts in `tools/`.
3. Run static analysis / export metadata into `config/`.
4. Lift modules with `tools/lifter/` into `generated/` / `build/`.
5. Build and test natively on Windows x64.
