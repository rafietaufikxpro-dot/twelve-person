# onetwoswitch-recomp

Proyek eksperimen static recompilation 1-2-Switch (ARM64) ke PC, untuk belajar.

## Aturan penting
- Hanya pakai dump dari game dan konsol milikmu sendiri.
- Jangan commit atau bagikan `prod.keys`, file game, aset, atau kode hasil lifting.
- Repo ini hanya berisi tool, runtime, config, dan build script.

## Struktur
Lihat `AGENT.md` untuk penjelasan lengkap tiap folder.

## Alur kerja
1. Dump game dan keys dari konsolmu ke `game_data/` (Lockpick_RCM, nxdumptool).
2. `python tools/extract.py` untuk ekstrak NSP/XCI (hactool).
3. Analisis di Ghidra, ekspor daftar fungsi ke `config/`.
4. Jalankan lifter, hasilnya ke `generated/`.
5. Build dengan CMake dan uji.
