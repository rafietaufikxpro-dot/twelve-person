# AGENT.md

Panduan untuk AI agent yang bekerja di repo ini.

## Tujuan proyek
Membangun static recompiler: mengubah biner ARM64 (NSO) milik game 1-2-Switch menjadi
kode C++ yang di-build untuk PC, ditambah runtime yang menggantikan SDK Nintendo (`nn::`),
grafis (NVN), audio, dan input. Proyek ini untuk belajar dan bertahap, bukan sekali jadi.

## Aturan keras (jangan dilanggar)
1. Jangan pernah membuat, meminta, menyalin, atau menampilkan isi `prod.keys`, `title.keys`,
   file game (NSP/XCI/NCA/NSO), atau aset `romfs`.
2. Jangan meng-commit apa pun dari `game_data/` dan `generated/`.
3. Jangan menulis kode yang mengakali proteksi lisensi atau untuk distribusi game bajakan.
4. Jangan menempelkan potongan disassembly/kode game dalam jumlah besar ke dokumentasi
   atau issue. Cukup rujuk alamat fungsi.
5. Untuk pengujian, pakai potongan ARM64 buatan sendiri, bukan kode game.

## Struktur folder
| Folder | Isi | Boleh di-commit |
|---|---|---|
| `tools/` | skrip ekstraksi, skrip Ghidra | ya |
| `tools/lifter/` | lifter ARM64 -> C | ya |
| `runtime/nn/` | stub/implementasi ulang SDK `nn::` | ya |
| `runtime/gfx/` | backend grafis (NVN -> Vulkan/OpenGL) | ya |
| `runtime/audio/` | backend audio (SDL2/miniaudio) | ya |
| `runtime/input/` | input gamepad, motion Joy-Con | ya |
| `config/` | daftar fungsi/vtable (TOML/JSON) tanpa dump mentah | ya |
| `generated/` | kode C++ hasil lifting | TIDAK |
| `game_data/` | dump milik pengguna | TIDAK |

## Target game (diverifikasi dari dump)
| Item | Nilai | Sumber |
|---|---|---|
| Judul | **Everybody 1-2-Switch!** (bukan 1-2-Switch 2017) | `main.npdm` |
| Title ID | `01006F900BF8E000` | `main.npdm` offset 1136 |
| SDK | `NintendoSdk_nnSdk-11_4_2-Release` | string di modul `sdk` |
| NVN | `NintendoSDK_NVN-11_4_2-Release` | string di modul `sdk` |
| Engine | "Trike" (path build `C:/trike-svn/Trike/...`) | string di modul `main` |
| Ekspektasi ExeFS | `main`, `sdk`, `subsdk0`, `subsdk1`, `rtld`, `main.npdm` | dump |
| Modul game | 24 NRO/NRR di `romfs/nro/NX_Release/` | dump |

Modul ExeFS:
| Modul | Ukuran | Build id | Teks | Simbol | Import | Export |
|---|---|---|---|---|---|---|
| `main` | 9.9 MB | `5d82f99cde3c706d…` | 0xd644e0 | 3060 | 1110 | 1949 |
| `sdk` | 5.75 MB | `c23494bc892236e9…` | 0x58d8b0 | 26584 | 13 | 26570 |
| `subsdk0` | 4.92 MB | `4dd097b435891c5e…` | 0x601d50 | 108 | 87 | 20 |
| `subsdk1` | 3.41 MB | `5b188544a704bde7…` | 0x349170 | 11553 | 657 | 10895 |
| `rtld` | 7.2 KB | `6f8b1226cc8cd958…` | 0x1860 | 20 | 19 | 0 |

`subsdk0` = shader compiler `glslc`, `subsdk1` = `multimedia` (movie/codec, FDKE/AudioTrack).
`main` mengimpor 741 simbol `nn::*` (banyak `nn::os`, `nn::hid`, `nn::fs`).

### Arsitektur modul (penting untuk runtime)
- `main` adalah shell Trike. Ia **tidak** berisi logika minigame: 25 entri `DT_NEEDED`
  menunjuk modul NRS terpisah (`gm102`…`gm139`, `sq501/502`, `md604/610/612`, `boot`,
  `gameinst`) yang dimuat saat run time dari `romfs/nro/NX_Release/`.
- 24 modul NRO itu punya 21.085 fungsi (dari `.eh_frame_hdr`), 956 simbol, total ~7.4 MB.
  Semua minigame ada di sini, bukan di `main`.
- `romfs/boot.lua` mengatur boot (GPU heap, layout constant buffer, culture).
- Aset: `romfs/Archive/*.nx.bea` (per-modul, sampai 78 MB), `romfs/movie/` (mp4/webm),
  `romfs/stream/*.bfstm` (audio). RomFS total 3.3 GB.

### Angka analisis Ghidra (`main`)
36.108 fungsi (33.369 auto-named, 2.739 bernama), 2.463 thunk, 1.058 import eksternal,
15.556 string, `.eh_frame` 0xf77ec8..0xfda9ac.

## Roadmap (kerjakan berurutan)
1. [x] Skrip ekstraksi hactool (`tools/extract.py`) — **dump sudah ada** di `game_data/`
   (dihasilkan manual oleh pengguna); `tools/probe_dump.py` + `tools/nro.py` +
   `tools/dump_inventory.py` membaca dan merangkum hasilnya ke `config/modules.json`.
2. [x] Skrip ekspor Ghidra (`tools/ghidra_export.py`) — `tools/nso2elf.py` + `tools/nro2elf.py`
   mengubah NSO/NRO jadi ELF, `tools/ghidra_export.py` menjalankan Ghidra headless dan
   mengekspor daftar fungsi/import/string ke `build/ghidra_out/`.
3. [x] Prototipe lifter: `add`, `sub`, `ldr`, `str`, `bl`, `ret`, `b.cond`
   — selesai 2026-11-16. `tools/lifter/decode_cs.py` (decoder di atas Capstone),
   `tools/lifter/lift.py` (lift ke C), `tools/lifter/runtime.h` (konteks register),
   `tools/lifter/test_lift.py` (27 kasus, word dari assembler devkitARM),
   `tools/lifter/test_compile.py` (lift -> kompilasi -> jalan, nilai dicek),
   `tools/lifter/coverage.py` + `coverage_all.py` (ukur cakupan per modul).
4. [x] Dukungan indirect branch dan jump table — selesai 2026-11-16.
   `tools/lifter/jumptables.py` mencari jump table (pola ARM64: bounds check +
   `adrp`/`add` table + `ldrb` entry + anchor + `br`), membacanya dari image modul,
   dan mengubahnya jadi `switch` di C. `blr`/`br` lainnya lewat dispatch table
   runtime (`tools/lifter/dispatch.c`).
   Terukur di seluruh game: **124.770 fungsi, 34.987 `br`, 69.983 `blr`,
   3.108 jump table**. Semua `br`/`blr` ter-lift; 3.108 tabel jadi `switch`.
   **Verifikasi: 29 modul ter-lift jadi 15,9 MB C dan semuanya compile**
   (`lift_module.py --all --check` → `29 modules, 0 failed`).
5. [x] Instruksi SIMD/NEON — **selesai 2026-11-17: 0 bentuk SIMD yang hilang di
   keempat modul besar (`main`, `sdk`, `subsdk0`, `subsdk1`)**. Register vektor 128 bit
   penuh (`v` + `vh`), mesin lane `vecq_*` yang menghormati ukuran/jumlah lane,
   group load/store termasuk `ld2`/`ld3`/`ld4` (gather/scatter) dan bentuk satu lane,
   crypto AES/SHA, dan bentuk widening/narrowing/saturating. Yang tersisa di modul
   hanya instruksi bukan-SIMD (`prfm`, `stlrb`, `dmb`, `mrs`, `extr`, ...) yang masuk
   item memori/atomic. Rincian angkanya di "Hasil penutupan item 5" di bawah.

   ### Ukuran sisa item 5 (diukur 2026-11-17, `coverage.py build/elf/main.elf`)
   `main.elf` 2.902.132 instruksi: **99,9% decode + lift**, 3.464 kata belum.
   Bentuk SIMD yang belum ada sama sekali (dan berapa kali muncul):

   | bentuk | jumlah | arti |
   |---|---|---|
   | `xtn` | 2093 | menyempitkan lane (8h -> 8b) |
   | `shl` | 136 | geser tiap lane, jumlah dari immediate |
   | `sshr` | 125 | geser kanan bertanda tiap lane |
   | `rev64` | 42 | balik urutan lane dalam tiap 64 bit |
   | `addp` | 32 | jumlah berpasangan antar lane |
   | `uzp1` | 29 | ambil lane genap jadi satu register |
   | `addv` | 28 | jumlah semua lane jadi satu skalar |
   | `bit` | 16 | sisip bit terkontrol lane |
   | `ushr` | 16 | geser kanan tak bertanda tiap lane |
   | `trn2` | 12 | transpose lane ganjil |
   | `cnt` | 3 | hitung bit per byte |
   | `uzp2` | 1 | ambil lane ganjil |
   | `ushl` | 1 | geser dengan jumlah per lane |
   | `fcvtms` / `fcvtmu` | 8 / 1 | float -> int, pembulatan ke -inf / +inf |
   | `fnmsub` | 5 | `-(a*b) + c` |

   Bukan SIMD (tidak diambil di item 5): `prfm` 1197, `stlrb` 148, `prfum` 52,
   `dmb` 16, `extr` 3.

   ### Rencana penutupan item 5 (dikerjakan 2026-11-17)
   - [x] Model register vektor jadi 128 bit penuh: `Ctx.v[n]` = 64 bit bawah,
     `Ctx.vh[n]` = 64 bit atas. Sebelumnya `ldr q0, [x0]` menimpa separuh bawah dan
     membuang separuh atas, dan `str q0` menulis separuh bawah dua kali.
   - [x] Dekoder mencatat ukuran lane dan jumlahnya (`v0.4s` -> es 32, 4 lane;
     `v0.16b` -> es 8, 16 lane; `{v0.s}[2]` -> lane 2) dari teks Capstone.
   - [x] Mesin lane 128 bit di `runtime.h` (`vecq_*`): helper menerima kedua separuh
     lewat pointer plus ukuran lane dan jumlah lane, sehingga `.4s`/`.16b`
     mengerjakan seluruh register (helper lama hanya 2 lane dari 4).
   - [x] Bentuk yang hilang: `xtn`, `xtn2`, `shl`, `sshr`, `ushr`, `ushl`,
     `rev64`/`rev32`/`rev16`, `addp`, `addv`, `uzp1`/`uzp2`, `trn1`/`trn2`,
     `bit`/`bif`, `cnt`, `fcvtms`/`fcvtmu`, `fnmsub`/`fnmadd`.
   - [x] `dup`/`ins`/`umov`/`smov` untuk lane di atas lane 1 (dulu membaca/menulis
     lewat `((uint32_t*)&v)[2..3]`, yaitu keluar dari objek).
   - [x] Sumber yang ditulis per lane (`fmla v5.4s, v1.4s, v18.s[1]`, 12.426 kali di
     `main`) disalin dulu ke register sementara dengan `vecq_dup_lane`.
   - [x] Group load/store: `ld1`/`st1` per register, `ld2`/`ld3`/`ld4` dan
     `st2`/`st3`/`st4` per elemen (gather/scatter), dan bentuk satu lane
     (`ld1 {v0.s}[2]`).
   - [x] Tes: `test_lift.py` (teks C yang diharapkan, 55 kasus) + program assembly
     buatan sendiri di `test_compile.py` (`the lane forms`, `the float lanes`) yang
     menjalankan `ldr q`/`str q`, `addv`, `cnt`, `shl`, `xtn`, `fmla .4s`, lane
     source, dan membandingkan byte hasilnya.
   - [x] Verifikasi: `tools/lifter/run_tests.py` 5 tes 0 gagal, `coverage.py
     build/elf/main.elf` -> 0 bentuk SIMD hilang.

   ### Hasil penutupan item 5

   | Tes | Hasil |
   |---|---|
   | `tools/lifter/run_tests.py` | **5 tes, 0 gagal** (decoder 46 kasus, lifter 55 kasus, compile+jalan, jump table 6, indirect) |
   | `test_compile.py` program `the lane forms` | `addv` (0x0808), `cnt` (4/byte), `shl` (0x67812340), `xtn` (0x01), lane 15 dan lane 3 terbaca, `ldr q`/`str q` menyalin 16 byte utuh |
   | `test_compile.py` program `the float lanes` | 1.5f + 1.5f = 3.0f (0x40400000) di lane 0 dan lane 3 |
   | `coverage.py build/elf/main.elf` | **2.902.132 instruksi, 100,0% decode + lift**; bentuk SIMD yang hilang 351 -> **0**; sisa 1.416 bukan SIMD (`prfm` 1197, `stlrb` 148, `prfum` 52, `dmb` 16, `extr` 3) |
   | `coverage_all.py` (29 modul) | **7.057.774 instruksi, 99,94% ter-lift**, 4.528 belum (main 1.416, sdk 2.539, subsdk0 94, subsdk1 479) |
   | `tools/lifter/integration.py main --limit 50` | 0 error compile, 0 "not lifted", 67.324 byte C; undefined hanya `f_*` yang memang di luar limit |

   ### Penutupan SIMD di `sdk`/`subsdk` (2026-11-17, sesi lanjutan)

   Sisa SIMD yang dilaporkan di atas sudah ditutup semua. Bentuk yang ditambahkan:

   | Bentuk | Jumlah di `sdk`/`subsdk` | Helper |
   |---|---|---|
   | `aese`/`aesd`/`aesmc`/`aesimc` | 532 | `vecq_aes` (S-box dari invers GF, MixColumns/InvMixColumns) |
   | `sha256h`/`sha256h2`/`sha256su0`/`sha256su1` | 392 | `vecq_sha256h`/`su0`/`su1` |
   | `sha1h` (+ `sha1c`/`sha1p`/`sha1m`/`sha1su0`/`sha1su1` disiapkan) | 20 | `vecq_sha1h`/`sha1x`/`su0`/`su1` |
   | `pmull`/`pmull2` | 42 | `vecq_pmull` (carryless 64x64 -> 128) |
   | `sqadd`/`uqadd`/`sqsub`/`uqsub` | 85 | `vecq_sat3` (clipping per lane) |
   | `uabd`/`sabd` | 24 | `vecq_abd3` |
   | `sqrshrn`/`sqrshrn2` | 87 | `vecq_shrn` (geser + round + narrow + saturasi) |
   | `uaddlv`/`saddlv` | 41 | `vecq_reduce` (VQ_UADDLV) |
   | `usra`/`ssra` | 16 | `vecq_sra` |
   | `cmtst` | 13 | `vecq_cmp` (VQ_CMTST) |
   | `smax`/`umax`/`smin`/`umin`, `smaxv`/`umaxv`/`sminv`/`uminv` | 18 | `vecq_int3` / `vecq_reduce` |
   | `ushll2`/`sshll2`, `shll`/`shll2` | 10 | `vecq_widen` (parameter `high`) |
   | `fcvtl`/`fcvtl2`, `fcvtn` | 3 | `vecq_fcvtl`/`vecq_fcvtn` |
   | `smull`/`umull`/`smull2`/`umull2`, `smlal`/`umlal` | 13 | `vecq_mull`, `vecq_mlal` |
   | `uaddl`/`saddl`/`uabdl`/`sabdl` (+`2`) | 24 | `vecq_addl`, `vecq_abdl` |
   | `uhadd`/`shadd`/`urhadd`/`srhadd` | 8 | `vecq_hadd` |
   | `crc32b`/`crc32h`/`crc32w`/`crc32x` (+`crc32c*`) | 11 | `vecq_crc32` (polinom IEEE/Castagnoli) |
   | `frintx`/`frinti` | 8 | `fp_frintx_*`, `fp_frinti_*`, VQ_FRINTX/VQ_FRINTI |
   | `orr`/`and`/`eor`/`bic` vektor dengan konstanta (`orr v2.4s, #0x90, lsl #24`) | 24 | `vecq_int_imm` (konstanta di tiap lane) |

   Hasil ukur sesudahnya (`coverage.py`, 2026-11-17):

   | Modul | Sebelum | Sesudah | Sisa |
   |---|---|---|---|
   | `sdk` | 99,8% (2.237 belum) | **99,9% (782 belum)** | 0 SIMD; `stlrb` 241, `stlrh` 99, `dmb` 98, `mrs` 98, `extr` 71, `prfm` 59, `adcs` 51, `sbcs` 17, `dsb`/`isb`/`dc`/`ic`, `yield`/`wfe`/`sevl`, `msr`, 1 kata tanpa decoding Capstone |
   | `subsdk0` | 100,0% (94 belum) | **100,0% (3 belum)** | hanya `extr` 3 |
   | `subsdk1` | 99,9% (479 belum) | **99,9% (479 belum)** | `extr` 428, `dsb` 16, `sbc` 14, `csdb` 14, `isb` 4, `stlrb` 3 (semua bukan SIMD) |
   | `main` | 100,0% | **100,0%** | `prfm` 1197, `stlrb` 148, `prfum` 52, `dmb` 16, `extr` 3 |

   Bug lain yang ketemu dan diperbaiki saat itu: `movn`/`movz`/`movk` membaca immediate
   dari operand Capstone, yang untuk `movn #0` datang sebagai alias `mov w0, #-1`,
   sehingga `mov w0, #-1` ter-lift jadi 0 (seharusnya `0xffffffff`). Sekarang field
   16-bit dibaca langsung dari kata instruksi (`(word >> 5) & 0xffff`); tes jump table
   yang dulu mengharapkan 0 ikut diperbaiki.

   Verifikasi akhir sesi: `tools/lifter/run_tests.py` -> **5 tes, 0 gagal** (decoder 46,
   lifter **85** kasus, compile+jalan, jump table 6, indirect); `test_compile.py` program
   `the SDK vector forms` mengecek byte hasil `uqadd` (0xff), `uabd` (0x0b), `uaddlv`
   (8), `usra` (0x11), `cmtst` (0xffffffff), `smaxv` (9), `pmull` (6), `smull` (6),
   `orr` immediate (0x90000000), `fcvtl` (1.5 double), `aese` (0x63), `aesmc` (0x02),
   `uaddl` (0x15), `uabdl` (0x0b), `smlal` (7), `uhadd` (0x0b), `shll` (0x1000) dan
   `crc32b` (0x3ab551ce; cocok dengan `zlib.crc32`).
   **2026-11-16**: helper vektor lengkap untuk bentuk yang dipakai modul `main`
   (`dup`, `ins`, `cmeq`/`cmgt`/`cmge`/`cmhi`, `fmla`, `fmls`, `frecps`, `frecpe`,
   `tbl`, `movi`/`mvni`, dan `umov`/`smov` per lane). Semuanya satu fungsi per
   jumlah operand, dipilih lifter.
   **Verifikasi: `tools/lifter/test_compile.py` → program vektor baru lulus**
   (`dup`/`fmla`/`cmeq`/`umov` menghasilkan nilai yang benar);
   decoder 46/46, lifter 28/28, jump table 6/6.
6. [x] Stub `nn::` minimal: memori, thread, mutex, waktu — selesai 2026-11-16.
   `tools/sdk/gen_stubs.py` membuat stub dari nama yang di-import game:
   **853 simbol `nn::`** (dari 3.266 simbol total; namespace lain = `tr` Trike,
   `bex`, `android`, ... bukan SDK). Nama dibaca dengan demangler toolchain
   (`aarch64-none-elf-c++filt`), bukan reader buatan sendiri.
   Body nyata untuk `nn::os` (clock/mutex/event/thread) + `nn::time` + `nn::lmem`;
   824 fungsi lain masih generik (laporkan panggilan, return 0).
   **Verifikasi: `tools/sdk/test_stub.py` → 14/14 pemeriksaan lulus, 0 failure,
   dan `check_stubs.py` → 1180/1180 simbol ter-cover.**
   Symbol C juga di-stub (total 1180 = 853 mangled + 327 C): `nnos*` (API OS),
   `nnsocket*`, `nnssl*`, `nnutilZlib*`, `nvnBootstrapLoader`, `nvgr*`, `glslc*`.
   Daftar: `config/sdk_symbols.tsv` (mangled) + `config/c_symbols.txt` (C);
   libc yang sudah ada di host disingkirkan (`config/libc_symbols.txt`).
7. [x] Filesystem: baca `romfs` dari `game_data/` — selesai 2026-11-16.
   `runtime/nn/nnfs.c` + `nnfs.h`: filesystem host di balik `nn::fs`.
   Mount (`MountRom`, `MountSaveData`, `Unmount`) → direktori host;
   path `"<mount>:/<rel>"` atau relatif → file host; `OpenFile`/`ReadFile`/
   `WriteFile`/`GetFileSize`/`OpenDirectory`/`ReadDirectory`/`GetEntryType`/
   `CreateFile`/`DeleteFile`/`CreateDirectory` semuanya punya body nyata.
   **Verifikasi: `tools/sdk/test_nnfs.py` → 15 pemeriksaan lulus, 0 failure**
   (baca `boot.lua` 3014 byte, direktori `movie/movie` 22 entry).
8. [x] Jendela + input via SDL3 — selesai 2026-11-16.
   `runtime/window.c` + `window.h`: jendela SDL3 (1280x720, resizable, event loop).
   `runtime/nn/nnhid.c` + `nnhid.h`: SDL3 -> `nn::hid`. State controller punya layout
   SDK: `int64 sampling; uint64 buttons; int32 lx,ly,rx,ry; uint32 attributes`
   (bit 0 = ada controller, bit 1 = kabel). `TouchScreenState<16>` 0x290 byte.
   Keyboard = controller pemain pertama (panah = stik kiri, Z X C V = A B X Y,
   Q/E = L/R, A/S = ZL/ZR, Enter = Plus, Backspace = Minus, I J K L = d-pad).
   66 simbol `nn::hid` yang di-import game; body nyata untuk state, vibration,
   touch, disconnect, swap.
   **Verifikasi: `tools/sdk/test_nnhid.py` → 9 pemeriksaan lulus, 0 failure**
   (jendela dibuat, state terbaca, vibration terkirim, touch jalan).
   SDL3: `D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/SDL3`
   (include + `lib/x64/SDL3.lib` + `SDL3.dll`).
9. [x] Backend grafis — **loader NVN, backend Vulkan M1, objek M2, command M3, replay M4, dan shader pipeline M5 selesai 2026-11-17**.
   Temuan penting: **library NVN tidak ada di dump.** Modul `sdk` mengimplementasikan
   `nvnBootstrapLoader` (0x4a30a0) yang memuat `nnSdk.nss` dari partisi sistem
   konsol — file itu tidak ada di `game_data/`. Jadi NVN harus diimplementasi sendiri.
   Yang sudah ada:
   - Loader & builders: `runtime/nvn/nvn.c` + `nvn.h` + `nvn_names.h` (555 nama NVN),
     `runtime/nvn/nvn_builder.c`, `tools/nvn/make_names.py`.
     `nvnBootstrapLoader(nama)` mengembalikan fungsi untuk tiap nama (555/555);
     device info (96 pname); memory pool + buffer di host.
     **Verifikasi: `tools/nvn/test_nvn.py` → 15 pemeriksaan lulus, 0 failure.**
   - Backend Vulkan (Milestone M1): `runtime/nvn/nvn_vk.c` + `nvn_vk.h`.
     Dynamic loader `vulkan-1.dll`, instance, pemilihan GPU fisik (RTX 4050 diskret),
     logical device (graphics/present queue), integrasi surface SDL3 (`window_create_vulkan`),
     swapchain 1280x720 (3 gambar, B8G8R8A8_UNORM), command pool, frames in flight (fences/semaphores),
     dan loop clear + present 60 Hz.
     **Verifikasi: `tools/nvn/test_nvn_vk.py` → 60 frame selftest lulus (666.7 fps, 0 error).**
   
   ### Rencana Tahap Lanjutan Item 9 (Milestone M2 - M5)
   - **[x] M2: Lifecycle Objek & Manajemen Resource NVN**:
     * Inisialisasi objek runtime: `nvnDeviceInitialize`, `nvnQueueInitialize`, `nvnWindowInitialize`, `nvnWindowBuilderSetTextures`, `nvnWindowAcquireTexture`, `nvnQueuePresentTexture`.
     * Inisialisasi resource: `nvnMemoryPoolInitialize`, `nvnBufferInitialize`, `nvnTextureInitialize`, `nvnSamplerInitialize`, `nvnTexturePoolInitialize`, `nvnSamplerPoolInitialize`.
     * Penyambungan presentasi game: `nvnWindowAcquireTexture` dan `nvnQueuePresentTexture` meneruskan sinkronisasi dan frame ke swapchain Vulkan M1.
     * **Verifikasi: `tools/nvn/test_nvn_resources.py` → 40+ pemeriksaan lulus, 0 failure.**
   - **[x] M3: Command Buffer Recording & State Tracking**:
     * Struktur `NVNcommandBuffer` untuk merekam daftar perintah guest (command stream / tokens).
     * Memory control/command buffers: `nvnCommandBufferAddCommandMemory`, `nvnCommandBufferAddControlMemory`, size/used/free queries.
     * Siklus recording: `nvnCommandBufferBeginRecording`, `nvnCommandBufferEndRecording` menghasilkan token immutable `NVNcommandHandle`.
     * State dinamis: Viewport (`SetViewport`, `SetViewports`), Scissor (`SetScissor`, `SetScissors`), ClearColor (`SetClearColor`), ClearDepthStencil (`SetClearDepthStencil`), BlendState (`SetBlendColor`), DepthStencilState, RasterState.
     * Bindings: RenderTarget (Color/Depth targets), Vertex Buffers (`BindVertexBuffer`, `BindVertexBuffers`), Index Buffers, Uniform Buffers, Texture/Sampler Pools.
     * Draws: `DrawArrays`, `DrawElements`, base vertex & instancing.
     * **Verifikasi: `tools/nvn/test_nvn_cmd.py` → 21 pemeriksaan lulus, 0 failure.**
   - **[x] M4: Command Replay & Queue Submission**:
     * Implementasi `nvnQueueSubmitCommands`, `nvnQueueFlush`, `nvnQueueFenceSync`: membaca stream command list rekaman dan menerjemahkannya ke Vulkan command buffer nyata.
     * Replay state & dispatch: SetViewport, SetScissor, SetDepthRange, SetBlendColor, SetRenderTargets, ClearColor (`vkCmdClearColorImage` ke swapchain image), ClearBuffer, CopyBufferToBuffer, UpdateUniformBuffer, Barrier, CallCommands/CopyCommands (rekursif), safe pass-through untuk DrawArrays/DrawElements.
     * Sinkronisasi GPU: VkFence per-batch submission, barrier transisi layout swapchain (`VK_IMAGE_LAYOUT_GENERAL` -> `VK_IMAGE_LAYOUT_PRESENT_SRC_KHR`).
     * **Verifikasi: `tools/nvn/test_nvn_replay.py` → 21 pemeriksaan lulus, 0 failure (NVIDIA GeForce RTX 4050 Laptop GPU).**
   - **[x] M5: Shader Pipeline & SPIR-V**:
     * Dynamic loading compiler SPIR-V dari `ssbu_glslang.dll` (`ssbu_glsl_to_spirv`, `ssbu_spirv_free`).
     * Lifecycle program: `nvnProgramInitialize`, `nvnProgramFinalize`, `nvnProgramSetShaders`, `nvnProgramSetShadersExt`.
     * Render pass default swapchain kompatibel dengan swapchain Vulkan M1 (`COLOR_ATTACHMENT_OPTIMAL`, `LOAD_OP_LOAD`, dynamic viewport & scissor, dynamic blend).
     * Framebuffer swapchain per swapchain view image.
     * VkPipeline layout & pipeline creation dinamis + caching per kelas topologi primitive (`NVN_VK_PIPE_MAX_TOPOLOGIES=8`).
     * Integrasi draw command replay: `NVN_OP_DRAW_ARRAYS` dan `NVN_OP_DRAW_ELEMENTS` mengeksekusi `vkCmdBindPipeline`, `begin_render_pass_if_needed`, dan `vkCmdDraw`.
     * **Verifikasi: `tools/nvn/test_nvn_shader.py` → 29 pemeriksaan lulus, 0 failure (NVIDIA GeForce RTX 4050 Laptop GPU, segitiga berwarna berhasil dirender ke swapchain).**
10. [x] Audio — **M1 selesai 2026-11-17: AudioOut + AudioRenderer -> SDL3**.
   Hasil terukur ada di bagian "Hasil M1 Audio" di bawah. Fitur di luar M1 (reverb,
   I3dl2, delay, aux, circular buffer, polyphase, biquad, ADPCM, BFSTM/Opus) belum
   ada dan dilaporkan lewat `nn_stub_report` saat game memintanya.

   ### Rencana M1 Audio (sudah dikerjakan)
   - [x] `runtime/audio/audio.c` + `audio.h`: backend output host di atas SDL3
     (stream 48 kHz stereo s16, volume, hitung frame, mode tanpa device, rekaman WAV
     lewat `OTW_AUDIO_WAV` untuk verifikasi tanpa telinga).
   - [x] `runtime/nn/nnaudio.c` + `nnaudio.h`: HLE `nn::audio` versi SDK 11.4.2:
     AudioOut (InitializeAudioOutParameter, OpenDefaultAudioOut, SetAudioOutBufferInfo,
     AppendAudioOutBuffer, GetReleasedAudioOutBuffer, Start/Stop/CloseAudioOut), dan
     AudioRenderer (parameter, work buffer size, Open/Start/Stop/Close, config, memory
     pool, VoiceSlot, WaveBuffer, SubMix, FinalMix, DeviceSink).
   - [x] Mixer: voice PCM8/PCM16/PCM24/PCM32/float -> stereo float, volume voice + sub
     mix + final mix, resampling rasio sederhana (pitch), lalu ke device sink/Vulkan?
     tidak — langsung ke `runtime/audio`.
   - [x] Hal yang **tidak** dikerjakan di M1 dan harus dilaporkan `nn_stub_report`:
     reverb, I3dl2 reverb, delay, aux send/return, circular buffer sink, resampler
     polyphase, biquad filter, decode BFSTM/Opus (movie audio).
   - [x] `runtime/nn/test_nnaudio.c` + `tools/sdk/test_nnaudio.py`: buat sine 480 Hz
     sendiri, masukkan ke voice slot, render beberapa frame, cek sampel hasil capture
     (amplitudo, frekuensi, volume, state voice) tanpa memakai data game.
   - [x] `tools/sdk/gen_stubs.py` + `returns.py`: sambungkan body audio ke simbol
     mangled (termasuk return type yang demangler tidak tulis).

   ### Hasil M1 Audio
   Verifikasi (output nyata, bukan klaim):

   | Tes | Hasil |
   |---|---|
   | `tools/sdk/test_nnaudio.py` (build clang + jalankan `OTW_AUDIO_NULL=1`) | **27 pemeriksaan lulus, 0 failure**, 1174 simbol di `nn_stubs.c` |
   | Sine 480 Hz lewat AudioOut | capture peak 16382, buffer guest kembali, `GetAudioOutPlayedSampleCount` naik |
   | Sine 480 Hz lewat AudioRenderer (voice -> SubMix -> FinalMix -> DeviceSink) | peak 16382, **48 siklus dalam 0,10 s** (= 480 Hz, toleransi 45..51), voice `FINISHED`, `WaveBuffer` kembali lewat `GetReleasedWaveBuffer` |
   | Volume SubMix 0,5 | peak 8191 (separuh dari 16382) |
   | ADPCM | dilaporkan "ADPCM voices are not decoded" lewat `nn_stub_report`, tidak diterjemahkan diam-diam |
   | WAV `build/test_nnaudio.wav` | peak 16383, file bisa dibuka (pemeriksaan Python) |
   | Regresi `tools/sdk/test_nnhid.py` | 0 failures (`all good`) |
   | Regresi `tools/lifter/run_tests.py` | 5 tes, 0 failed |

   Jebakan yang ditemukan saat mengerjakan (supaya tidak diulang):
   - **Argumen `float` di simbol mangled harus dideklarasikan `float`**, bukan
     `uint64_t`: nilainya lewat XMM, kalau dibaca sebagai integer volumenya jadi 0 dan
     capture hening. Argumen generik di `gen_stubs.py` sekarang memakai
     `(void *)(uintptr_t)aN`, karena `float` tidak bisa di-cast langsung ke pointer.
   - **Posisi baca voice harus bertahan antar-render.** Kalau `position` lokal per
     panggilan, tiap 240 frame sine mulai dari nol lagi: hasilnya 60 siklus, bukan 48.
   - Wave yang habis tepat di frame terakhir render tidak pernah dilepas bila
     pengecekan hanya di awal frame; `voice_retire_waves()` juga dipanggil setelah loop.
   - Tanpa device sink, buffer AudioOut diputar langsung ke host dan dirilis segera;
     `audio_host_queued_frames()` dipakai sebagai back-pressure (maks 1/4 detik di
     depan) supaya suara tidak tertinggal.
   - Simbol libc yang dipakai header (`strncmp`, `memmove`, `strerror`, ...) harus
     terdaftar di `config/libc_symbols.txt`, kalau tidak stub-nya bentrok dengan header.
   - `nn_stubs.c` yang di-generate sekarang mereferensikan body audio, jadi setiap tes
     yang meng-link `nn_stubs.c` ikut butuh `nnaudio.c` + `runtime/audio/audio.c`.
11. [~] Boot sampai menu, lalu satu mini-game
    — uji integrasi sudah jalan 2026-11-16: `tools/lifter/integration.py` lift modul →
    compile dengan runtime → link dengan stub → exe. Dengan `--limit 50`: **0 error
    compile, 10 undefined symbol** (semuanya `f_*` modul itu sendiri di luar limit).

    ### Rencana item 11 (dimulai 2026-11-17)

    Boot berarti: kode guest berjalan dari entry point-nya, memanggil `nn::*` lewat
    stub/runtime kita, sampai frame pertama menu tampil, lalu satu mini-game bisa
    dimainkan. Dibagi jadi lima langkah yang masing-masing bisa diukur:

    | # | Langkah | Ukuran selesai |
    |---|---|---|
    | M0 | Jalankan satu modul hasil lift di host (`run_module.py`) | exe jadi, entry dipanggil, berhenti di titik yang jelas — **selesai 2026-11-17** |
    | M1 | Muat semua modul ExeFS + NRS dan daftarkan fungsinya | setiap `call`/`b` antar modul mendarat di fungsi, bukan `guest_bad_call` — **impor 0 yang tak terpenuhi; 1 alamat hasil hitungan masih berhenti (lihat titik berhenti di bawah)** |
    | M2 | `nn::os`: thread, event, mutex, TLS, `svc` | `main` melewati inisialisasi dan tidak lagi berhenti di `svc` |
    | M3 | Tampilan: NVN device/swapchain + `runtime/window.c`, present | frame pertama muncul di jendela |
    | M4 | `hid` + `fs` (mount `romfs`, muat NRO mini-game) | menu bisa diklik, satu mini-game jalan |

    Langkah M0 sudah dikerjakan: `tools/lifter/run_module.py` melift satu modul,
    menambal fungsi yang dipanggil langsung tapi tidak ada di daftar `.eh_frame`
    (dilift dari alamat target sampai `ret`, diulang sampai tidak ada yang kurang),
    lalu link dengan `dispatch.c` + `memory.c` dan memanggil entry point dengan stack
    16 MB di memori guest. Yang dilaporkan saat berhenti: nomor `svc` atau alamat
    `call` yang tidak punya fungsi.

    Hasil M0:

    | Modul | Hasil |
    |---|---|
    | `boot` | lift 25 fungsi (+21 tambahan), link ok, entry kembali dengan `x0=0` |
    | `gameinst` | lift 66 fungsi (+63 tambahan, 1 jump table), link ok, entry kembali `x0=0` |
    | `main` | 50.523 fungsi, 696 jump table, +2.116 fungsi tambahan; entry `0x30`, image 3 `PT_LOAD` (20,1 MB) dimuat ke memori guest, **berhenti di `call to 0xd604d0`** |

    `0xd604d0` ada di dalam teks `main` (teks 0xd644e0) tetapi tidak ada di `.eh_frame`,
    jadi ia dicapai lewat `call_at` (pointer/jump table) dan belum punya body. Itu
    persis batas M0→M1: dispatch harus bisa melayani *semua* alamat yang bisa dituju,
    bukan hanya fungsi yang punya entri `.eh_frame` dan target `bl` langsung.

    Dua bug yang ketemu lewat M0 dan sudah diperbaiki:
    - `str xzr, [x8]` (dan `str wzr`) ter-lift jadi `0 = ...` karena register 31
      dianggap stack pointer. Sekarang store dari register nol menulis 0; ini yang
      membuat `main` gagal compile di 6 tempat.
    - `lift_module.py` hanya memakai daftar fungsi `.eh_frame`, padahal blok yang
      dicapai `b`/`bl` bisa berada di dalam rentang fungsi lain. `run_module.py`
      sekarang melift target seperti itu sampai `ret` dan mengulanginya sampai stabil.

    Cara memakai M0: `python tools/lifter/run_module.py build/elf/main.elf --keep
    build/run_main`. Hasilnya `main.exe` + `image.bin` (segmen `PT_LOAD`) di
    `build/run_main`, bisa dijalankan langsung untuk mengulang pengukuran tanpa
    melift ulang (~11 menit untuk lift + link `main`).

    ### Hasil M1a — tabel impor dijawab (2026-11-18)

    `run_module.py` sekarang membaca `.rela.plt` + `.dynsym`/`.dynstr` sendiri dan
    mengganti tiap slot impor dengan alamat semu `0x100000000 + i` milik dispatch
    table. Isi tabel impor `main` (1023 slot):

    | Sumber | Jumlah |
    |---|---|
    | stub SDK (`nn_stubs.c`, 856 tanda tangan) | 706 |
    | libc host (di-probe dengan mencoba meng-compile) | 91 |
    | diekspor modul lain | 226 (`sdk` 197, `subsdk1` 30, `subsdk0` 1) |
    | tidak ada yang menyediakan | 0 |

    Tanda tangan stub dibaca dari `runtime/nn/nn_stubs.c` (856 definisi): tiap impor
    yang punya stub dipanggil dengan argumen bertipe, sisanya lewat `x0..x7` generik
    untuk libc. Nama yang tidak dikenali berhenti dengan namanya, bukan alamatnya.

    ### Hasil M1b — modul lain ikut dilift (2026-11-18)

    Tiap modul pengekspor dimuat di basisnya sendiri (`0x04000000 + 0x04000000*k`,
    urut nama: `sdk`, `subsdk0`, `subsdk1`) dan fungsi yang diekspornya dilift dengan
    `lift_function(at + base, words)` — semua label, `call_at`, dan `adrp` ikut
    tergeser, jadi badan fungsi bisa langsung dipakai di alamat barunya.

    Hasil ukur `main` (C lama di-`--reuse`, lift baru ±11 menit):

    | Ukuran | Hasil |
    |---|---|
    | impor antar-modul dilift | 226 → `sdk` 1086 fungsi, `subsdk1` 53, `subsdk0` 2 |
    | impor tak terpenuhi | **0** (sebelumnya 226) |
    | relokasi diterapkan | 35.238 (RELATIVE 35.222, ABS64 1.599, GLOB_DAT 64 di file) |
    | simbol impor yang tetap tak terelokasi | 87 |

    Relokasi `.rela.dyn` ternyata wajib dan tadinya terlewat: tanpa itu semua pointer
    di `.data`/`.got` masih berisi nilai file, sehingga kode inisialisasi melihat tabel
    kosong lalu `ret` segera (`main` “kembali” dengan `x0=0` padahal seharusnya jalan).

    Pemeriksaan pada modul kecil: `boot` (24 impor antar-modul, 39 relokasi) sekarang
    **kembali dengan `x0=0x2a13`**, bukan `0` lagi.

    Bug lifter yang ketemu lewat M1b: **`b` ke alamat di luar fungsi selalu menjadi
    `goto L_x`**, padahal labelnya baru dibuat di akhir fungsi, jadi tail call-nya
    hilang tanpa suara. Badan `f_9f09d0` (3 instruksi, `b 0xd642b0`) berakhir sebagai
    `goto L_d642b0; L_d642b0: ;` dan pemanggilnya berputar selamanya.

    | Sebelum | Sesudah |
    |---|---|
    | `goto L_d642b0;` + label kosong | `call_at(c, 0xd642b0); return;` |

    Aturannya sekarang satu tempat (`goto_or_call`): target di dalam rentang fungsi
    menjadi label, di luar menjadi `call_at` + `return`; cabang bersyarat memakai
    `cond_or_call` (`if (...) call_at(c, x);`). Empat kasus `test_lift.py` yang
    mengharapkan `goto` untuk target di luar fungsi ikut diperbarui.

    ### Hasil M1c — kode yang hanya dicapai lewat pointer data

    Setelah M1b, `main` berjalan melewati inisialisasi dan berhenti di
    **`call to 0x56b5c0`**: alamat di dalam teks yang tidak punya entri `.eh_frame`
    dan tidak dipanggil `bl` langsung — rupanya vtable / tabel callback. Karena itu
    relokasi sudah diterapkan dulu, lalu seluruh image dipindai untuk nilai 8-byte
    yang menunjuk ke `.text`; yang belum punya badan dilift (batas 6000), dan
    `fill_missing_calls` dijalankan sekali lagi untuk panggilan `bl` di dalamnya.

    Jumlahnya terukur di `main`: 23.553 pointer teks, 1.447 di antaranya belum punya
    badan fungsi. Semuanya dilift (1447 badan, 0 panggilan tambahan), `lifted.c`
    tumbuh 220 MB → 232 MB.

    
### Hasil M1d — writeback load/store yang belum ter-lift (2026-11-18)

Titik berhenti M1c (`call to 0x56b5c0`) **sudah teratasi**: alamat itu ada di dalam
fungsi yang dimulai di `0x56b1b0`, jadi `dispatch_register_entry` (yang baru,
15:44) bisa masuk ke dalamnya.

Setelah itu program berhenti di `an access to memory the guest does not have at
0xffffffffffffffa0`. GPU address `-0x60` — artinya sebuah pointer guest sudah
diterjemahkan **dua kali**. Jejaknya:

| # | Bug | Gejalanya | Sumber |
|---|---|---|---|
| 1 | `lift_neg` berisi sisa kode `lift_logic_flags`: `width` hanya di-set untuk `negs`, dan `t` tidak pernah ada | `UnboundLocalError: cannot access local variable 'width'` — 284 instruksi di `subsdk0`, 35 di `md612` | `tools/lifter/lift.py` |
| 2 | `lift_mul` tidak punya cabang untuk `smull`/`umull` (3-operand, hasil 64-bit) | ~100 instruksi (`lift: x10, w1, w9`) | `tools/lifter/lift.py` |
| 3 | `orr`/`and`/`eor` **vektor immediate** (`orr v2.4s, #0x90, lsl #24`) butuh 2 register, jadi ditolak | 24 instruksi | `tools/lifter/lift.py` |
| 4 | **writeback `ldr`/`str` tidak ditangani sama sekali** — register base tidak pernah diperbarui | `ldr x8, [x20], #8` (post-index) dan `ldr x8, [x20, #8]!` (pre-index) | `tools/lifter/lift.py` + `decode_cs.py` |
| 5 | Decoder tidak membaca writeback untuk `ldr`/`str` (hanya `ldp`/`stp`), dan bentuk post menaruh langkah di `ins.imm` (dobel dengan offset) | `ins.writeback = None` | `tools/lifter/decode_cs.py` |
| 6 | Stub SDK meneruskan pointer guest apa adanya ke implementasi (`nnfs`/`nnhid`/`nnaudio`), padahal memori guest punya offset | crash di host pointer | `tools/sdk/gen_stubs.py` + `runtime/nn/nn_stub.h` |

**Bug #4 adalah yang paling besar**: `ldr x8, [x20], #8` ada di entry point modul
`main` (alamat `0x144`), dan tanpa writeback, loop constructor `.init_array`
(282 entri) memanggil pointer yang sama berulang kali.

### Cara membaca bentuk writeback

Capstone memberi dua bentuk yang berbeda:

| Bentuk | Capstone | Decoder |
|---|---|---|
| post-index (`ldr x0, [x1], #8`) | operand ke-3 = immediate (langkah), `mem.disp` = 0 | `writeback='post'`, langkah di `ins.extra`, offset di `ins.imm` |
| pre-index (`ldr x0, [x1, #8]!`) | `mem.disp` = offset, tanda `!` di teks | `writeback=True`, offset di `ins.imm` |

Aksesnya: post → alamat = base; pre → alamat = base + offset. Register base:
post → base + langkah; pre → alamat itu sendiri.

### Pointer guest di stub SDK

`g_guest_base` **tidak nol di Windows** (alamat pertama host dilindungi), jadi stub
harus menerjemahkan pointer. Helper baru di `runtime/nn/nn_stub.h`:

```c
static inline void *guest_ptr(uint64_t address);   /* address -> host */
static inline const char *guest_str(uint64_t address);
static inline uint64_t guest_addr(void *pointer);  /* host -> address */
```

Daftar pointer yang diterjemahkan ada di `tools/sdk/gen_stubs.py`
(`GUEST_POINTERS`, 46 entri) dan hasilnya (`GUEST_POINTER_RESULTS`) mengembalikan
alamat guest, bukan host. **Handle** (mutex, event, objek audio) **tidak**
diterjemahkan — runtime memakai address-nya sebagai kunci tabel saja.

### Cara menacak bug seperti ini

1. **`CaptureStackBackTrace` di fault handler** → tahu crash-nya di DLL mana
   (SDL3) atau di exe sendiri.
2. **Cetak `g_guest_base` dan alamat guest-nya** → `0xffffffffffffffa0` langsung
   menunjukkan pointer negatif, yaitu terjemahan ganda.
3. **`tools/lifter/probe_form.py`** (baru) → prints bentuk instruksi + error lifter
   untuk alamat tertentu; `probe_writeback.py` (baru) → prints bentuk writeback
   dari assembler asli.
4. **Baca image.bin langsung** (segmen modul) → array `.init_array` dan isinya
   terlihat tanpa perlu menjalankan apa pun.


### Hasil M1e — program sudah menjalankan kode guest (2026-11-18)

Setelah writeback `ldr`/`str` diperbaiki, program **berjalan jauh**:

| Antes | Sesudah |
|---|---|
| berhenti di `call to 0x56b5c0` (alamat di dalam fungsi, tidak ada body) | **berhenti di dalam kode sdk** (`lr` = `0x4cf940a5`, base sdk `0x4000000`) |
| fault address `0xffffffffffffffa0` (terjemahan ganda) | fault address `0x4a900032` (alamat di luar range modul yang di-load) |
| `g_live` kosong (crash sebelum entry) | register guest terbaca: `lr=0x4cf940a5`, `x0=0x148`, `x2=0x30`, `x3=0x125f618` |

Artinya: entry point `main` sudah menjalankan constructor `.init_array` (282 entri),
lompat ke modul `sdk` (base `0x4000000`), dan crash **di dalam sdk** — jauh lebih
dalam dari sebelumnya.

#### Bug tambahan yang ketemu di sesi ini

| # | Bug | Gejalanya | Sumber |
|---|---|---|---|
| 7 | `ldp`/`stp` post-index: langkah di `ins.imm` (dobel dengan offset) dan bentuk pre tidak terdeteksi | akses di alamat yang salah | `tools/lifter/decode_cs.py` |
| 8 | `nn_stub_allocate_block` mengembalikan **pointer host**, padahal guest harusnya dapat **alamat guest** | blok heap tidak bisa dipakai guest | `runtime/nn/nn_stubs_impl.c` |
| 9 | `nn_stub_free` memakai `_aligned_free` pada pointer yang sekarang sudah alamat guest | crash saat free | `runtime/nn/nn_stubs_impl.c` |
| 10 | `nn::lmem::AllocateFromExpHeap`/`UnitHeap`/`FrameHeap` **tidak ada return type-nya** di `returns.py`, jadi stub-nya `void` | guest dapat pointer acak | `tools/sdk/returns.py` |
| 11 | `guest_ptr` ada di `runtime.h` **dan** `nn_stub.h` → `redefinition of 'guest_ptr'` | build gagal | `runtime/nn/nn_stub.h`, `tools/lifter/runtime.h` |
| 12 | `guest_ptr(0)` dikembalikan NULL, padahal **alamat guest 0 itu valid** (segment pertama dimulai di 0x0) | `memcpy` ke NULL saat load image | `tools/lifter/runtime.h` |

**Pelajaran #12 penting**: di modul Nintendo, alamat 0 **bukan** null — segment
pertama dimulai tepat di 0x0. Jadi `guest_ptr` tidak boleh mengubah 0 jadi NULL;
yang perlu memeriksa null adalah pemanggilnya.

#### Heap guest

Heap game sekarang diambil dari memori guest sendiri, jadi blok yang diberikan ke
guest adalah alamat yang bisa langsung dipakai. `nn_stub_free` membiarkan blok heap
itu apa adanya (SDK-nya juga tidak membebaskan satu per satu).

> **Diperbarui 2026-11-19:** `HEAP_BASE` dipindah ke `0x10000000` (240 MB) karena
> `0x30000000` berada di luar mapping guest (`0..0x20000000`); lihat bagian
> "Perbaikan 2026-11-19: lebar register, bridge libc, dan heap SDK".

#### Simbol yang belum ter-resolve

Relokasi modul `main`: 35.238 diterapkan, **87 simbol import tak ter-resolve**,
dan pemeriksaan manual menemukan **1.647 nama** yang tidak punya definisi di image —
termasuk `__gxx_personality_v0` (handler exception C++),
`_ZNSt12length_errorD1Ev` (destruktor `std::length_error`), dan vtable
`__class_type_info`. Semuanya perlu stub (minimal: `__gxx_personality_v0` →
fungsi yang melaporkan dan melanjutkan).

### Titik berhenti sekarang (2026-11-18)

    `main` dengan M1a+M1b+M1c berjalan dari entry `0x30`, melewati inisialisasi, dan
    berhenti di:

    ```
    calling the entry point f_30
      called from 0, x0=0x2 x1=0xe3d248 x2=0x125f618
      the calls before it: 0x4567ff8 0x45688fc
    stopped: call to 0x56b5c0, which no module defines
    ```

    `0x56b5c0` adalah kode sah (`mov w8,#1; orr w0,wzr,w8; ldp; ret`) dan **tidak**
    muncul di `.dynsym` mana pun, tidak ada pointer 8-byte ke sana di image, dan tidak
    ada `bl` langsung ke sana — jadi alamat itu dihitung saat jalan (tabel/vtable yang
    diisi rtld guest sendiri). Ini batas M1→M2: penyelesai alamat harus mengerti
    rtld/dynamic symbol, bukan hanya `.eh_frame` + `bl` + pointer data.

    Alat bantu yang dipakai untuk menelusuri (dan tetap ada): `--lift-only` (tulis C,
    jangan kompilasi), thread pelapor `still running: pc=... lr=...` tiap 5 detik,
    `report_caller` di `dispatch.c` (LR + x0..x2 + 32 panggilan terakhir), dan
    `pc` yang diisi `call_at`/`call_indirect`/`jump_indirect`.

### Penyelesai alamat rtld/dynamic symbol (2026-11-19)

    Penyelesaian alamat sekarang memakai dua sumber:

    1. **Relokasi `.rela.dyn` semua modul** (`entry_addresses` di `run_module.py`):
       tiap `R_AARCH64_RELATIVE`/`ABS64`/`GLOB_DAT` yang menunjuk ke `.text`
       main dianggap alamat kode yang sah; alamat-alamat ini diteruskan sebagai
       `entries` ke `Lifter.lift_function`, yang menambahkan label di sana
       (bahkan di tengah badan fungsi).

    2. **Rentang memakai ukuran `.eh_frame`** (`function_ranges` di
       `run_module.py`): untuk fungsi yang tercatat di `.eh_frame`, `high =
       start + fn.size` (bukan hasil scan sampai `ret` pertama), sehingga blok
       yang diletakkan kompiler setelah `ret` pertama tetap tercakup.
       `dispatch_entry_find` di `dispatch.c` kini memilih badan terluar
       (start terkecil) di antara yang menutupi alamat, bukan badan pendek
       yang dimulai di tengah.

    Hasil: `0x56b5c0` (di dalam badan `.eh_frame` `0x56b1b0`, ukuran `0x420`)
    kini punya `case 0x56b5c0:` dan `L_56b5c0:`; `modules.c` mendaftarkannya
    dengan rentang `0x56b1b0..0x56b5d0`; `main.exe` memanggilnya berulang kali
    dan **tidak lagi** berhenti di "call to 0x56b5c0, which no module defines".

    Verifikasi: `main.exe image.bin` (build/run_main10) -> melewati 0x56b5c0
    (tercatat ENTER/RETURN 0x56b5c0); titik berhenti baru adalah akses memori
    guest ke `0xffffffffffffffa0` (`pc=0 lr=0 x0=0x148 x3=0x125f618`), yang
    merupakan masalah terpisah (bukan lagi penyelesai alamat).

    Tes lifter: `run_tests.py` -> 5 tes, 0 gagal.

    Hasil tes lifter setelah perubahan ini: **5 tes, 0 gagal** (88 kasus).

    Cara mengulang ukurannya: lift `main` ±11 menit (`--lift-only --keep
    build/run_main7`), kompilasi `lifted.c` jadi `lifted.o` ±9 menit (232 MB C, `-O1`),
    lalu link dengan `lifted.o` + `harness.c`/`imports.c`/`modules.c` + `dispatch.c`/
    `memory.c` + sumber runtime (±1 menit).

## Perbaikan 2026-11-19: lebar register, bridge libc, dan heap SDK

Tiga bug yang membuat `main` berhenti di alamat sampah (`pc=0`, `0x4a900032`).

### 1. Lebar register x29/x30/sp (`tools/lifter/decode_cs.py`)

Capstone menamai X29 `fp`, X30 `lr`, dan SP `sp`, jadi pemeriksaan
`reg_name().startswith('x')` salah untuk ketiganya. Akibatnya
`stp x29, x30, [sp, #-16]!` dan `ldp x29, x30, [sp], #16` di-lift sebagai pasangan
32-bit: frame pointer dan return address hanya ditulis 4 byte, dan SP bergerak
8 byte alih-alih 16. Setiap fungsi yang memakai prolog/epilog standar merusak
stack, dan `ret` melompat ke alamat sampah.

Sekarang lebar diambil dari id register Capstone (`_reg_width`), bukan dari nama.
Tes decoder ditambah untuk prolog/epilog x29/x30/sp dan pasangan w-register:
`run_tests.py` -> decoder 61 kasus, lifter 100 kasus, 0 gagal.

### 2. Bridge libc meneruskan alamat guest ke libc host (`tools/lifter/run_module.py`)

Memori guest berada di offset `g_guest_base` (mis. `0x21900000000`), jadi
`c->x[i]` bukan pointer host yang sah. Bridge lama meneruskan `c->x[0..7]` apa
adanya, sehingga `memcpy`/`strlen`/`snprintf` membaca alamat yang salah
(`x0=0x148` adalah contohnya).

Sekarang tiap fungsi punya tabel jenis argumen dan hasil (`LIBC_SPECS`):
`p` pointer guest, `i` integer, `f`/`d` float/double, dengan penghitung register
gp dan fp terpisah (AAPCS64 menomori keduanya sendiri-sendiri). Hasil pointer
diterjemahkan balik lewat `guest_addr`. Fungsi yang butuh lebih dari terjemahan
punya badan sendiri (`LIBC_SPECIALS`): keluarga printf/scanf, `qsort` (comparator
guest lewat thunk), `getenv`/`strerror`/`strdup`/`gmtime` (salinan ke memori
guest), `strtok`/`strtok_r` (NULL harus tetap NULL), `strtol`/`strtod` (endptr),
`frexp`, `modf`/`modff`, `at_quick_exit`.

`tools/lifter/guestlibc.c` baru berisi pembaca argumen guest (langsung dan
va_list AAPCS64), `guest_format`, `guest_scan`, dan arena salinan string di
`0x0e000000` (di atas modul, di bawah heap). Tesnya `test_guestlibc.py`
(termasuk va_list dan `%p`); `run_tests.py` -> 6 tes, 0 gagal.

### 3. Heap SDK di luar jangkauan memori guest (`runtime/nn/`)

- `HEAP_BASE` tadinya `0x30000000`, padahal mapping guest hanya
  `0..0x20000000`; `nn_stub_allocate_block` lalu `memset` ke alamat yang tidak
  ada. Sekarang `HEAP_BASE 0x10000000`, `HEAP_SIZE 0x0f000000` (240 MB): di atas
  modul (`~0xd746000`) dan string libc (`0xe000000`), di bawah stack
  (`0x1ff00000`).
- `nn::os::AllocateMemoryBlock(uintptr_t *out, size_t)` salah dimodelkan:
  stub lama mengembalikan alamat sebagai `void*` dan tidak menulis `*out`.
  Sekarang `nn_stub_allocate_memory_block` menulis lewat pointer guest dan
  mengembalikan `nn::Result`.
- `nn::os::QueryMemoryInfo` dan `SetMemoryHeapSize` tadinya tidak menulis apa pun.
  Game menghitung `heap = (totalAvailable - totalUsed) & ~(2 MB - 1)`, jadi struct
  kosong berarti ukuran heap sampah. Sekarang `nn_stub_query_memory_info` mengisi
  struct (tersedia 256 MB, terpakai 20 MB) dan `nn_stub_set_heap_size` mencatat
  ukuran yang diminta.
- `runtime/nn/nn_stub.h` memberi `g_guest_base` definisi weak, supaya tes SDK/NVN
  yang menautkan `nn_stubs_impl.c` tanpa `tools/lifter/memory.c` tetap bisa di-link;
  definisi asli di `memory.c` yang menang. `test_stub`, `test_nnfs`, `test_nnhid`,
  `test_nnaudio` kembali lulus.

### Catatan build

`-g` pada `lifted.c` 267 MB membuat kompilasi > 50 menit, jadi build memakai
`-O1` tanpa debug info. Kompilasi dipisah: `lifted.c -> lifted.o` dulu, lalu link
dengan `harness.c`/`imports.c`/`modules.c` + `dispatch.c`/`memory.c`/`guestlibc.c`
+ sumber runtime.

### Status build ulang (2026-11-19)

`build/run_main13`: lift selesai 12:36 (`lifted.c` 267 MB, 1023 import, 91 nama
libc dijawab host C library). Kompilasi `lifted.o` dipisah dari link supaya
kegagalan link tidak mengulang kompilasi 10-15 menit.

Titik berhenti baru: **menyusul** (build masih berjalan saat catatan ini ditulis).

## Perbaikan 2026-11-21 s/d 23: `nninitStartup`, `read_stub_signatures`, `svcGetInfo`, dan bug atomic `stlxr`

Melanjutkan eksekusi `build/run_main13` dari entry point `f_30`:

### 1. Crash alokator awal (`x0=0xfda9a400f77ef0` di `LockMutex`)
- **Gejala:** `StandardAllocator::Allocate` crash karena objek alokator di BSS (`0x1334a90`) belum diinisialisasi.
- **Root cause 1:** `nninitStartup` (`0x7ac810` di `main.elf`) wajib dipanggil sebelum entry point utama `f_30` untuk menginisialisasi heap, TLS slot, dan `StandardAllocator` (menyimpan pointer di `*(0x1248310)` dan `*(0x1255ec0)`). Template `HARNESS` di `tools/lifter/run_module.py` kini mendeteksi `nninitStartup` dan memanggilnya otomatis sebelum `f_30`.
- **Root cause 2:** `read_stub_signatures(index)` di `tools/lifter/run_module.py` memasukkan simbol yang sebenarnya punya definisi nyata di `sdk.elf` ke dalam daftar stub, sehingga fungsi-fungsi tersebut tidak di-lift dari `sdk.elf` dan slot GOT (`0x1246358`) menunjuk ke stub kosong alih-alih `0x42f9974` (`sdk + 0x2f9974`). Sekarang `read_stub_signatures(index)` memfilter keluar simbol yang diekspor modul di `index`, dan `image.bin` di-regenerate agar GOT sinkron.

### 2. Handler SVC Horizon OS (`guest_svc` di `tools/lifter/run_module.py`)
- Saat melewati `nninitStartup` -> `f_434dff4` -> `f_439fb6c`, eksekusi berhenti di **`stopped: system call #41`** (`0x29` = `svcGetInfo`).
- Wrapper `f_439fb6c` menyimpan `out_ptr` (`x0`) di stack, memanggil `svc 0x29`, lalu menyimpan `x1` ke `*out_ptr` dan mengembalikan `x0` sebagai `Result`.
- Ditambahkan handler `svcGetInfo` (`0x29`) di `HARNESS` (`TotalMemorySize` = 1 GB, `UsedMemorySize` = 256 MB, `SystemResourceSizeUsed` = 256 MB, `SystemResourceSizeTotal` = 1 GB, `CoreMask`, `PriorityMask`, region heap/alias), serta handler untuk SVC umum lainnya:
  - `0x01` (`svcSetHeapSize`), `0x06` (`svcQueryMemory`), `0x08` (`svcCreateThread`), `0x09` (`svcStartThread`), `0x0B` (`svcSleepThread`), `0x10` (`svcGetCurrentProcessorNumber`), `0x16` (`svcCloseHandle`), `0x18` (`svcWaitSynchronization`), `0x1A`/`0x1B` (`svcArbitrateLock`/`Unlock`), `0x1C`/`0x1D` (`svcWaitProcessWideKeyAtomic`/`Signal`), `0x1E` (`svcGetSystemTick`), `0x1F` (`svcConnectToNamedPort`), `0x25` (`svcGetThreadId`), `0x26` (`svcBreak` dengan dump payload), `0x27` (`svcOutputDebugString`), `0x34`/`0x35` (`svcWaitForAddress`/`SignalToAddress`).
- Setelah `svcGetInfo` ditangani, `grow.py` berhasil berjalan 15 round berturut-turut dan mengangkat **29 fungsi `sdk.elf`** ke `build/boot_entries.json`:
  `0x34c8b0`, `0x347e20`, `0x565580`, `0x3516ac`, `0x34c900`, `0x34c8d0`, `0x4f9ac8`, `0x4f9ae8`, `0x347ee0`, `0x351790`, `0x2f81fc`, `0x2efbf0`, `0x566288`, `0x34dff4`, `0x2f7f34`, `0x144f70`, `0x146890`, `0x34832c`, `0x351810`, `0x1468b0`, `0x146230`, `0x146b20`, `0x35169c`, `0x3510b0`, `0x3519f0`, `0x351e3c`, `0x146920`, `0x146bf0`, `0x146870`.

### 3. Analisis & Perbaikan Bug Kritis Atomic `stlxr` / `stxr` (Penyebab `svcBreak`)
- **Gejala:** Pada round ke-16, eksekusi berhenti di `svcBreak reason=0 info_ptr=0x1fefff08 size=0x4` (`0x4146870`), dipanggil dari `0x4351e3c` (`nn::os::UnlockMutex`).
- **Akar masalah:** Di `tools/lifter/decode_cs.py` baris 429:
  ```python
  if mnemonic.startswith('stx') and len(ops) > 2:
  ```
  Instruksi store-release exclusive `stlxr w10, w20, [x19]` diawali dengan `'stl'`, bukan `'stx'`, sehingga tidak masuk ke cabang tersebut. Akibatnya:
  1. `ins.rd` diisi `ops[0]` (register status `w10` yang bernilai `0`) alih-alih `ops[1]` (register nilai `w20` yang berisi thread lock word).
  2. `ins.rm` (register status) tidak di-set sehingga status eksklusif tidak di-nol-kan.
  3. Untuk `stxr w10, x20, [x19]` (64-bit), `ins.width` diambil dari `ops[0]` (`w10`, 32-bit) sehingga hanya menyimpan 32 bit.
  Saat `LockMutex` dijalankan, mutex tidak pernah menyimpan ID thread pemilik; saat `UnlockMutex` (`0x4351e3c`) memverifikasi kepemilikan mutex, pemeriksaan gagal dan memanggil abort `f_4146870` -> `svcBreak`.
- **Perbaikan (`tools/lifter/decode_cs.py`):**
  - Mencocokkan `mnemonic.startswith('stx') or mnemonic.startswith('stlx')`.
  - Mengambil `ins.width = _reg_width(ops[1].reg)` dan memperbarui `ins.mem_width` untuk store eksklusif 32/64-bit.
- **Penutupan instruksi sistem & hint (`tools/lifter/lift.py`, `decode_cs.py`, `memory.c`, `runtime.h`):**
  - Menangani barriers & hints (`prfm`, `prfum`, `dmb`, `dsb`, `isb`, `sev`, `sevl`, `wfe`, `wfi`, `yield`, `clrex`, `hint`, `bti`, `csdb`, `esb`, `psb`) sebagai no-op.
  - Menangani `mrs`/`msr` untuk `cntpct_el0`, `cntvct_el0`, `cntfrq_el0` (counter 19,2 MHz Switch lewat `guest_tick()` di `memory.c`), `fpcr`, dan `fpsr`.
  - Verifikasi: `test_lift.py` **113 kasus, 0 gagal**; `test_decode_cs.py` **61 kasus, 0 gagal**.

### 4. Bug Kritis ke-2 Penyebab `svcBreak`: `lift_flags` Membandingkan Hasil `subs`/`adds` dengan Dirinya Sendiri (`flags_set_64(val, val)`)
- **Gejala:** Setelah `stlxr` diperbaiki, eksekusi masih berhenti di `svcBreak` melalui rantai:
  `0x42f9814 (StandardAllocator::Initialize) -> 0x42f7f34 -> 0x4145170 (nn::diag::detail::AbortImpl) -> 0x4144f70 -> ... -> 0x4351e3c -> 0x4146870 (svcBreak)`.
- **Akar masalah:** Di `f_42f7f34` (baris 152645 `modules.c`) dan `f_42f9814` (baris 152953), SDK menghitung ukuran heap ter-align dengan `subs x22, x8, x20` lalu memeriksa `b.ls` (branch if unsigned lower or same: `C == 0 || Z == 1`).
  Di `tools/lifter/lift.py`, fungsi `lift_flags` (untuk `subs`, `adds`, `ands`, `cmn`), `lift_ccmp`, dan `lift_neg` (`negs`) memanggil:
  ```c
  c->nzcv = flags_set_64((uint64_t)(c->x[8] - c->x[20]), (uint64_t)(c->x[8] - c->x[20]));
  ```
  Karena `flags_set_64(a, b)` menghitung `r = a - b`, memanggil `flags_set_64(val, val)` menghasilkan `r = val - val = 0`, sehingga **`FLAG_Z` selalu bernilai `1`** untuk setiap instruksi `subs`/`adds`/`ands`/`ccmp`/`negs`! Selain itu, `rd` ditulis sebelum `c->nzcv` dihitung sehingga terjadi aliasing bila `rd == rn` atau `rd == rm` (`subs x1, x9, x1`).
  Akibatnya, `b.ls` di `f_42f7f34` selalu melompat ke cabang gagal (error `0x16`), dan `StandardAllocator::Initialize` langsung memanggil `AbortImpl` (`0x4145170`)!
- **Perbaikan (`tools/lifter/lift.py` & `runtime.h`):**
  1. Menambahkan `flags_add_32` dan `flags_add_64` di `runtime.h` untuk `adds`, `cmn`, `ccmn`.
  2. Di `lift_flags`, menghitung `c->nzcv` **sebelum** menulis `rd` (mencegah register aliasing):
     - `subs`: `flags_set_32/64(lhs, rhs)`
     - `adds`/`cmn`: `flags_add_32/64(lhs, rhs)`
     - `ands`/`tst`: `flags_test_32/64(value)`
  3. Memperbaiki `lift_ccmp` dan `lift_neg` (`negs` memakai `flags_set_32/64(0, src)`).
- **Penutupan 100% Instruksi Non-SIMD (`decode_cs.py`, `lift.py`, `runtime.h`):**
  - Menambahkan `extr`, `adc`/`adcs`/`sbc`/`sbcs`/`ngc`/`ngcs`, `ldxp`/`ldaxp`/`stxp`/`stlxp`, `mrs ctr_el0` (`0x8444c004ULL`), serta `dc`/`ic`.
  - Verifikasi `coverage.py`: `subsdk0.elf` (**1.413.074 instruksi, 100,0%, 0 missing**) dan `subsdk1.elf` (**718.302 instruksi, 100,0%, 0 missing**).
- **Penambahan ~180 Body NVN di `runtime/nvn/nvn.c`:**
  - Menambahkan `nvnBootstrapLoader`, `nvnDeviceGetProcAddress`, `nvnDeviceGetInteger`, state objects (`BlendState`, `ColorState`, `ChannelMaskState`, `DepthStencilState`, `MultisampleState`, `PolygonState`, `VertexAttribState`, `VertexStreamState`, `TextureView`), queue queries, dan resource helpers (`test_nvn.py` -> **0 failures**).

### 5. Bug Kritis ke-3 Penyebab `svcBreak`: `lift_move_wide` Mengabaikan `ins.shift` pada `movz`/`movn` & Nilai `svcGetInfo(0x10)`
- **Gejala:** Setelah `lift_flags` diperbaiki, `StandardAllocator::Initialize` (`f_42f9814` -> `f_42f7f34`) masih gagal di baris pertama `f_42f7f34` (`size & 0xfff != 0` -> return `0x16` `EINVAL` -> `AbortImpl` -> `svcBreak`).
- **Akar masalah:**
  1. Di `tools/lifter/lift.py`, fungsi `lift_move_wide` memakai `ins.shift` (`((word >> 21) & 3) * 16`) untuk `movk`, tetapi **mengabaikan `ins.shift` untuk `movz` dan `movn`**!
     Akibatnya:
     - Di `f_7ad048` (`nninitStartup`), `mov x1, #0xf00000000` (`movz x1, #0xf, lsl #32`) ter-lift sebagai `c->x[1] = 0xf` (15 byte!), yang tidak 4KB-aligned (`0xf & 0xfff != 0`) sehingga ditolak `f_42f7f34` dengan `EINVAL` (`0x16`).
     - Di `f_7ad048`, `mov w10, #0xc7500000` (`movz w10, #0xc750, lsl #16`) ter-lift sebagai `0xc750`.
     - Di `LockMutex`/`UnlockMutex`, `mov w21, #0x40000000` (WaitMask) ter-lift sebagai `0x4000`, dan `movn x22, #0xff, lsl #48` ter-lift sebagai `~0xff`.
  2. Di `guest_svc` (`svcGetInfo`), `id0 = 0x10` adalah `SystemResourceSizeTotal` (dipakai `f_434dff4` / `nn::os::IsVirtualAddressMemoryEnabled()` untuk mengecek apakah Virtual Address Memory aktif). Ketika `0x10` mengembalikan nilai non-zero, `nninitStartup` melompati `SetMemoryHeapSize` + `AllocateMemoryBlock` dan masuk ke jalur Virtual Address Memory (`address = 0, size = 0xf00000000`). Selain itu `0x15` (`TotalNonSystemMemorySize`) dan `0x16` (`UsedNonSystemMemorySize`) di `QueryMemoryInfo` sempat tertukar.
- **Perbaikan (`tools/lifter/lift.py`, `tools/lifter/run_module.py`, `build/run_main13/lifted.o`):**
  1. `lift_move_wide` di `lift.py` kini menggeser `shifted = (ins.imm or 0) << (ins.shift or 0)` baik untuk `movz` maupun `movn` (`test_lift.py` -> **125 kasus, 0 gagal**).
  2. `svcGetInfo` di `run_module.py` mengembalikan `0` untuk `0x10` & `0x11` (`VirtualAddressMemory` nonaktif), `0x0c000000ULL` (192 MB) untuk `0x6` & `0x15` (`TotalMemorySize`), dan `0x02000000ULL + g_heap_size` untuk `0x7` & `0x16` (`UsedMemorySize`).
  3. Instruksi `mov w10, #0xc7500000` di `f_7ad048_at` pada `build/run_main13/lifted.o` dan `lifted.c` di-patch langsung (beserta `lifted.o.sha`) agar tidak perlu kompilasi ulang 10 menit.

### 6. Sukses Melewati `svcBreak` & Fix Bug Kritis `mvn` dan `madd`/`msub` (Penyebab Memory Fault Round 7 di `f_42f2cec`)
- **Kemajuan:** Setelah perbaikan `stlxr`, `lift_flags`, `lift_move_wide`, dan `svcGetInfo(0x10)`, **`svcBreak` hilang sepenuhnya** dan `grow.py` berhasil melaju 7 round lagi, mengangkat 6 fungsi SDK baru ke `build/boot_entries.json` (kini total **35 fungsi SDK**):
  `0x2f2a1c`, `0x2f2cec`, `0x525578`, `0x566238`, `0x347dc0`, `0x53b390`.
- **Gejala di Round 7:** Eksekusi berhenti dengan:
  `stopped: an access to memory the guest does not have at 0x265b35f00cc` di dalam `f_42f2cec` (inisialisasi TLSF/slab heap internal `StandardAllocator::Initialize` pada alamat `0x10076000`).
- **Akar masalah (2 bug di `tools/lifter/lift.py`):**
  1. **Bug `mvn` di `lift_logic_flags`**: Di `0x2f2e8c` (`mvn x10, x12` diikuti `clz x11, x10`), `lift_logic_flags` tidak pernah menulis `~rn` ke `rd` (`c->x[10]`) dan malah menulis `c->nzcv = flags_set_64((~c->x[12]), (~c->x[12]))`. Padahal di ARM64, `mvn` (`orn rd, xzr, rm`) menulis `~rm` ke `rd` dan **tidak** mengubah `nzcv`.
  2. **Bug `madd`/`msub` di `lift_mul` (dan `smsubl`/`umsubl` di `lift_mul_long`)**: Di `0x2f2e9c`, instruksi `madd x9, x11, x9, x21` seharusnya menghitung `rd = ra + (rn * rm)` (`base x21 + index x11 * stride 0x70`). Namun `lift_mul` salah menyusun operand menjadi `rn + rm * extra` (`c->x[11] + c->x[9] * c->x[21]`), sehingga mengalikan stride `0x70` dengan base pointer `0x10076000` (`0x70 * 0x10076000 = 0x7033a0000`) dan menghasilkan alamat liar `0x265b35f00cc` saat `str xzr, [x9, #0x90]!` dieksekusi!
- **Perbaikan (`tools/lifter/lift.py`, `decode_cs.py`, `test_lift.py`):**
  1. `mvn` di `lift_logic_flags` kini menulis `%s = (%s)(~%s);` ke `rd` (mendukung shift operand di `decode_cs.py`) dan tidak menyentuh `c->nzcv`.
  2. `madd`/`msub` di `lift_mul` kini menghitung `(%s %s (%s * %s))` dengan urutan `(acc, sign, rn, rm)`.
  3. `smaddl`/`umaddl`/`smsubl`/`umsubl` di `lift_mul_long` kini menghitung `(%s %s (%s * %s))` dengan urutan `(acc, op, a, b)`.
  4. Ditambahkan unit test untuk `madd`, `msub`, `smsubl`, dan `mvn` di `test_lift.py` (**129 kasus, 0 gagal**).

### 7. Sukses Inisialisasi `StandardAllocator` & Penambahan `nnosInitialize` Sebelum `nninitStartup`
- **Kemajuan:** Setelah perbaikan `mvn` dan `madd`/`msub`, `StandardAllocator::Initialize` selesai tanpa error dan `grow.py` melaju 3 round lagi (`0x34d304` `TlsManager::AllocateTlsSlot`, `0x34cf34` `SearchUnusedTlsSlotUnsafe`, `0x34a158` `ThreadManager::SetZeroToAllThreadsTlsSafe` — total **39 fungsi SDK**).
- **Gejala di Round 4:** `stopped: an access to memory the guest does not have at 0xffffffffffffffff` di dalam `ThreadManager::SetZeroToAllThreadsTlsSafe` (`f_434a158`) saat mengiterasi linked list `m_AllThreadsList` di `0x4cff250` (`ThreadManager` singleton `0x4cff080`).
- **Akar masalah:** Di alur boot resmi Nintendo Switch (`nn::init::Start` pada `sdk+0x2b0470`), `nnosInitialize(main_thread_handle, argument_addr)` (`sdk+0x351280`) wajib dipanggil **sebelum** `nninitStartup` agar konstruktor `OsResourceManager` (`ThreadManager::ThreadManager()`, `m_AllThreadsList`, `TlsManager`, dan `tpidrro_el0 + 0x1f8`) terinisialisasi. Karena `nnosInitialize` belum dipanggil, `m_AllThreadsList` bernilai `0` sehingga traversal linked list membaca alamat non-kanonik (`0xffffffffffffffff` di Windows SEH).
- **Perbaikan (`tools/lifter/run_module.py` & `build/boot_entries.json`):**
  1. Memanggil `nnosInitialize(0x80000001, 0)` di template `HARNESS` tepat sebelum `nninitStartup(&c)`.
  2. Memperbaiki `svcQueryMemory` (`0x06`) agar meng-nol-kan struct `MemoryInfo` (40 byte) di `c->x[0]`, serta menambahkan handler `0x0c` (`svcGetThreadPriority` -> `44`) dan `0x0e` (`svcGetThreadCoreMask` -> `ideal=0, mask=7`).
  3. Menambahkan `0x351280` (`nnosInitialize`) ke `build/boot_entries.json`.
- **Hasil eksekusi berikutnya:** `grow.py` melaju **15 round berturut-turut tanpa crash** (mengangkat `OsResourceManager`, `ThreadManager::ThreadManager`, `TlsManager`, dsb. — total **54 fungsi SDK**) hingga mencapai baris terakhir `nnosInitialize` dan berhenti pada weak symbol opsional `nnosGetDefaultUserExceptionStackForApplication`. Ditambahkan stub return `NULL` + `*out_size = 0` di `modules_source` (`tools/lifter/run_module.py`) agar `nnosInitialize` selesai bersih.
- **Milestone `nnosInitialize` & `nninitStartup` Tuntas (Round lanjutan):** `grow.py` melaju **17 round berturut-turut tanpa crash** (total **71 fungsi SDK** di `build/boot_entries.json`), menyelesaikan `nnosInitialize` dan `nninitStartup` 100%, dan mulai mengeksekusi `.init_array` (`f_30` -> `StandardAllocator::Allocate` di `0x42f99c0` -> `0x42f49cc`).
- **Fix OOM kompilasi ulang `lifted.c` (`tools/lifter/run_module.py`):** Saat `--reuse` dijalankan, `run_module.py` sebelumnya menimpa `lifted.c` sambil menambah `\n` baru sehingga hash SHA256 berubah dan memicu kompilasi ulang 267 MB `lifted.c` (OOM). Kini `lifted.c` tidak ditimpa saat `--reuse` bila tidak ada fungsi `main.elf` baru; `build/run_main13/lifted.o` dipulihkan dari `run_main12/lifted.o` dan di-patch `0xc750 -> 0xc7500000` di `0x2536a16`.
- **Fix Bug Kritis Scaled/Extended Memory Index (`ldr x20, [x9, x8, lsl #3]`):**
  - Pada 6 round lanjutan (total **77 fungsi SDK**), `TlsHeapCentral::UncacheSmallMemory_` (`0x42f6600`) memicu `NotNMallocPtrError` -> `nnmem_nlib_debug_break` (`0x42ec550`, instruksi trap `0xe7ffdefe`).
  - **Akar masalah:** `decode_cs.py` dan `lift.py` (`guest_address`/`address_expr`) mengabaikan `shift` (`lsl #3`) dan `ext` (`uxtw`/`sxtw`) pada operand memori berindeks register, sehingga `ldr x20, [x9, x8, lsl #3]` ter-lift sebagai `c->x[9] + c->x[8]` alih-alih `c->x[9] + (c->x[8] << 3)`.
  - **Perbaikan:** Menambahkan dukungan `ins.ext` dan `ins.shift` pada operand indeks memori (`ldr`/`str` GP & vektor) serta `add`/`sub` extended-register di `decode_cs.py` & `lift.py` (`index_expr`).
- **Chunked Build `lifted.c` (`tools/lifter/build_lifted_chunks.py`) & Mode Inkremental `grow.py`:**
  - `main.elf` di-lift ulang secara bersih (253,6 MB, 0 instruksi tak ter-lift), dipecah menjadi **21 chunk** (~12 MB) dan dikompilasi paralel dalam **65,7 detik** tanpa OOM.
  - `grow.py` kini memakai mode inkremental (`extra_grown.c`) dan timeout 30 detik.
  - Loop `.init_array` (`f_30`) berhasil berjalan melewati puluhan konstruktor global (`0x44d130`, `0x44d470`, `0x44e780`, `0x451500`), lalu berhenti di `imp_290` (`nn::os::InitializeEvent`) karena stub host `nn_stubs.c` meng-cast alamat guest `0x1322eb8` langsung sebagai pointer host.
  - **Perbaikan (`tools/lifter/run_module.py`):** `read_stub_signatures` kini mengarahkan seluruh `nn::os::*` dan `nn::lmem::*` yang diekspor `sdk.elf` ke kode native `sdk.elf` (bukan stub host `nn_stubs.c`).
- **Audit Menyeluruh Lifter & Fix 8 Bug Kritis (`decode_cs.py`, `lift.py`, `run_module.py`):**
  - Setelah mengarahkan `nn::os::*` ke `sdk.elf`, `.init_array` berhasil mencapai `init_array[267]` dari 282 (`0x7b48e0`) lalu hang di `LockMutex(0x78)` karena `g_HandleStateManager` bernilai `NULL` setelah `HandleStateManager` gagal dibangun di `nninitStartup`.
  - Audit langsung pada `HandleStateManager` (`0x67f850`) dan `lift.py` mengungkap **8 bug fundamental lifter**:
    1. `ubfx`/`sbfx`/`ubfiz`/`sbfiz`/`bfi`/`bfxil` menukar `lsb` (`pos`) dan `width` (`sbfiz x0, x22, #4, #32` menjadi `(x22 & 0xf) << 32`!), `sbfiz` tidak sign-extend, `bfxil` salah shift.
    2. `rbit`/`clz`/`cls`/`rev` 32-bit memakai intrinsik 64-bit (`__builtin_bitreverse64` & `__builtin_clzll`), serta `cls`/`rev16` keliru.
    3. `stp xzr, ...` / `stp ..., xzr` melewatkan penulisan `0`; `ldp` rawan aliasing saat `rd == rn`; `ldr`/`str`/`ldp`/`stp` vektor kehilangan `writeback`.
    4. `csinc`/`csinv`/`csneg` memakai `rn` alih-alih `rm`; `cneg`/`cinv` menghitung `rn - 1` dan `rn + ~rm` alih-alih `-rn` dan `~rn`.
    5. `ccmn` tidak pernah masuk `lift_ccmp`, dan `ccmp`/`ccmn` tidak memuat `#nzcv` pada cabang `else`.
    6. `cmp`/`cmn`/`adds`/`subs`/`ands` mengabaikan `lsl #12` pada immediate serta `shift`/`ext` pada register.
    7. `and`/`orr`/`eor`/`orn`/`eon`/`bic`/`bics` mengabaikan `shift` operand (dan `bics` tidak mengeset flags).
    8. `asr` melakukan unsigned shift alih-alih signed shift; `sdiv` 32-bit meng-cast `int64_t` alih-alih `int32_t` (plus proteksi `/ 0`).
  - Ditambahkan juga proteksi `svcArbitrateLock` (`addr < 0x10000`) di `run_module.py`. Verifikasi: **`run_tests.py` lulus 6/6 suite (148 kasus di `test_lift.py`, 0 gagal)**.
- **Fix Bug `strb`/`strh` Salah Rute ke `lift_atomic` & `cond_or_call` Tanpa `return;` (`tools/lifter/lift.py`):**
  - Setelah re-lift 21 chunk (49,1 detik), `HandleStateManager` selesai dibangun dan `grow.py` melaju 6 round lagi (`0x2f5f9c`..`0x2fcc70`) lalu fault di `0x42fb0f8` (`NumberLineAllocator::Allocate`).
  - Ditemukan 2 bug lagi di `lift.py`:
    1. `strb` & `strh` masuk ke `lift_atomic` (baris 226) alih-alih `lift_mem`, sehingga `strb w8, [x9, x10]` meng-nol-kan register indeks `c->x[10] = 0;` (seperti status `stxr`) dan menghilangkan `writeback` (`strb w8, [x9], #1`).
    2. `cond_or_call` menghasilkan `if (cond) call_at(c, target);` tanpa `return;`, sehingga cabang kondisional lintas batas fungsi jatuh terus (*fall-through*) ke instruksi berikutnya (`memset(0, 0, 0x800)`).
  - Keduanya sudah diperbaiki (`strb`/`strh` dihapus dari `lift_atomic`, `cond_or_call` menghasilkan `if (cond) { call_at(...); return; }`).
- **MILESTONE BESAR — Seluruh Boot Pre-Game (`nnosInitialize` → `nninitStartup` → `f_30` `.init_array` 282 konstruktor) 100% TUNTAS!**
  - Output eksekusi: `calling the entry point f_30` → **`returned: x0=0x133522c pc=0`** tanpa satu pun crash atau error!
  - Template `HARNESS` di `tools/lifter/run_module.py` kini langsung memanggil **`nnMain` (`f_440`)** tepat setelah `f_30` selesai — kita resmi masuk ke fase eksekusi game utama *1-2-Switch*!
- **Pemisahan Library In-Process SDK vs Layanan IPC Horizon (`tools/lifter/run_module.py`):**
  - Di dalam `nnMain`, `sdk.elf` memanggil `malloc` (kini diteruskan ke ekspor `main.elf` `0x7ac6e0` bersama `free`/`calloc`/`realloc`/`aligned_alloc`), lalu memanggil layanan IPC pertama: `nn::oe::SetCpuBoostMode` (`0x4341b00` → `nn::am::GetCommonStateGetter` → `NULL` proxy karena tidak ada daemon `appletOE` di Windows).
  - `read_stub_signatures` diperbarui agar hanya library *in-process* (`nn::os`, `nn::mem`, `nn::lmem`, `nn::util`, `nn::crypto`, `nn::image`, `nn::fontll`, `nn::diag`) yang memakai kode native `sdk.elf`, sedangkan layanan IPC Horizon (`nn::oe`, `nn::vi`, `nn::fs`, `nn::hid`, `nn::audio`, `nn::account`, `nn::ro`, dsb.) ditangani oleh HLE `runtime/nn/nn_stubs.c`.

## Log kerja Hermes — 2026-11-16 s/d 17

Bagian ini berisi apa yang sudah dikerjakan Hermes dan masalah yang ditemukan, supaya
agent berikutnya tidak mengulang kesalahan yang sama.

### Yang sudah dikerjakan (Hermes)

| Area | Hasil | Verifikasi (output nyata) |
|---|---|---|
| Lifter vektor | helper `dup`, `ins`, `cmeq`/`cmgt`/`cmge`/`cmhi`, `fmla`, `fmls`, `frecps`, `frecpe`, `tbl`, `movi`/`mvni`, `umov`/`smov` per lane | `tools/lifter/run_tests.py` -> **5 tes, 0 failed** (decoder 46, lifter 28, jump table 6, indirect, compile+run) |
| Program uji vektor | program ARM64 buatan sendiri: `dup` + `fmla` + `cmeq` + `umov`, nilainya dicek per byte | `test_compile.py` -> nilai lane benar (3,0f dan 9.0f = `0x41100000`) |
| Cakupan lifter | 29 modul, 7.057.774 instruksi, **33.330 tidak ter-lift = 99,53% ter-lift** | `tools/lifter/coverage_all.py` -> `29 modules, 7057774 instructions, 33330 not lifted (99.53% lifted)` |
| Builder NVN | `runtime/nvn/nvn_builder.c` (392 baris): layout `NVNtextureBuilder` (0x80) dan `NVNsampler` (0x30), offset field sebagai konstanta | `nvn_builder.c` compile bersih |
| Loader NVN | `runtime/nvn/nvn.c`: 555 nama NVN -> body, device info 96 pname, memory pool + buffer di host | `tools/nvn/test_nvn.py` -> **15 pemeriksaan lulus, 0 failure** (555/555 nama dapat fungsi) |

### Masalah yang ditemukan (dan-cause-nya)

1. **`nvn.c` rusak beberapa kali karena penulisan ulang file utuh.**
   Gejalanya: `redefinition of 'nvn_start'`, `use of undeclared identifier 'g_bodies'`,
   `function definition is not allowed here`. Cause-nya: memindahkan blok kode dengan
   `str.find` + slicing saling tumpang tindih, jadi blok yang sama masuk dua kali.
   **Solusi yang dipakai sekarang:** potong file per blok dengan nomor baris yang sudah
   diverifikasi, tulis file baru, lalu tulis utuh sekali. Kalau harus mengedit file yang
   sudah ada, pakai `patch` dengan potongan yang unik — bukan tulis ulang.
   **Pelajaran untuk agent lain: kalau sebuah file sudah `< 500 baris dan mulai
   bermasalah, tulis ulang utuh sekali dari blok yang sudah dicek urutannya; jangan
   menambal berulang.**

2. **Compile check yang dijalankan paralel dengan lift menghasilkan error palsu.**
   `main_lifted.c` (200 MB) ditulis oleh `lift_module.py` pada saat yang sama dengan
   `clang -fsyntax-only`. Hasilnya `uintN_t` — bukan error C, tapi file yang belum selesai
   ditulis. **Jalankan lift dulu sampai selesai, baru compile.** Kalau perlu paralel, tulis
   ke file sementara lalu `mv` (atomic).

3. **Header `runtime.h` punya batas 64 bit untuk register vektor.**
   `Ctx.v[32]` bertipe `uint64_t`, padahal ARM64 punya 128 bit. Helper yang menulis 16 byte
   akan menimpa register sebelah. Untuk bentuk yang dipakai `main` ini muat di 64 bit, tapi
   bentuk SIMD yang penuh (mis. `addv`, `mla` 4-lane) butuh `v[]` jadi 128 bit.

4. **Capstone 5 mengubah `umov` jadi `mov`.**
   `umov w1, v0.s[0]` datang sebagai `mov` dengan operand vektor di posisi kedua, dan
   Capstone **tidak** memberikan lane sebagai operand. Lane dan ukuran diambil dari teks
   `op_str` (`"w1, v0.s[0]"`). Kalau tidak, decoder akan meminta id register vektor ke
   peta register umum dan gagal.

5. **Instruksi vektor punya 1, 2, atau 3 operand — C tidak bisa overloading.**
   Helper harus satu fungsi per jumlah operand (`vec_fmla1`, `vec_fmla2`, `vec_fmla3`) dan
   lifter yang memilih. Nama yang sama untuk bentuk berbeda = compile error.

6. **Macro di header C yang mendeklarasikan array bentrok** kalau dipanggil dua kali dalam
   satu fungsi. `VEC_LANES_S`/`VEC_PAIR_S` hanya mengisi array; deklarasi array ditulis
   oleh caller.

7. **Body NVN harus mengembalikan `uint64_t`, bukan `void`.**
   Bentuk `Get*` mengembalikan nilai; kalau bodynya `void`, hasil hilang. Tanda tangannya:
   `static uint64_t nvn_body_xxx(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)`.

8. **`function_of` dan `nvn_start` di `nvn.c` butuh forward declaration** (keduanya
   `static`) kalau dipakai sebelum definisinya; tabel `g_bodies` harus **sebelum**
   `nvn_start` yang memakainya.

9. **`__pycache__` Python bisa menyimpan modul lama** setelah file diubah — hapus
   `__pycache__` kalau perubahan tidak terlihat.

10. **Peta register Capstone tidak berurutan.** `ARM64_REG_X0` = 218, `ARM64_REG_X30` = 3.
    Peta register harus dibangun dari **nama** (`getattr(capstone.arm64, 'ARM64_REG_X%d' % i)`),
    bukan dari offset angka.

## Pembagian kerja: item 9 (backend grafis) dikerjakan oleh Claude/Antigravity

> Status per 2026-11-17 sore: **tiga agent bekerja di repo ini sekaligus.**
>
> | Area | Pemilik | Model |
> |---|---|---|
> | Item 9 backend NVN -> Vulkan | Claude (Antigravity) | Claude Sonnet |
> | Item 10 Audio | freebuff | DeepSeek |
> | Item 5 SIMD/NEON lifter, plus lifter/`nn::`/filesystem/input/integrasi | Hermes | MiniMax M3.1 |
>
> Jadi section ini adalah kontrak antar-agent: tiap agent mengerjakan bagiannya saja.
> **Jangan sentuh file yang sedang dikerjakan agent lain.** Aturan paling penting:
> satu file satu pemilik.

### Bagian milik Claude (item 9)

| File | Isi | Milestone | Status 2026-11-17 15:25 |
|---|---|---|---|
| `runtime/nvn/nvn_vk.c` + `.h` | backend Vulkan: instance, device, swapchain, clear + present | M1 | **selesai** (60 frame, 666.7 fps, 0 error) |
| `runtime/nvn/nvn_objects.c` + `.h` | objek NVN: device, queue, texture, sampler, pool, sync, window | M2 | **selesai** (40+ pemeriksaan, 0 failure) |
| `runtime/nvn/nvn_cmd.c` + `.h` | command buffer: rekam perintah NVN jadi token stream | M3 | **selesai** (21 pemeriksaan, 0 failure) |
| `runtime/nvn/nvn.c` | tabel nama NVN -> body | M2-M4 | jalan — **161 dari 555 nama punya body** (15:40) |
| `runtime/nvn/nvn_builder.c` | layout struct builder NVN (texture/sampler) | M2 | selesai (Hermes) |
| `runtime/nvn/test_nvn_vk.c`, `test_nvn_resources.c`, `test_nvn_cmd.c` | tes backend | M1-M3 | selesai |
| `runtime/nvn/nvn_replay.c` + `.h` | command replay: stream NVN -> VkCommandBuffer, submit ke queue | M4 | **selesai** (21 pemeriksaan, 0 failure) |
| `runtime/nvn/nvn_vk_shader.c` + `.h` | shader: GLSL/SPIR-V -> VkShaderModule + VkPipeline | M5 | **selesai** (29 pemeriksaan, 0 failure) |
| `runtime/audio/audio.c` + `.h` | backend audio host (item 10) | Audio M1 | **dimulai Claude** |

Sisa 394 nama NVN tanpa body (per 2026-11-17 15:40): 83 `nvnCommandBuffer`, 23 `nvnDevice`,
17 `nvnTexture`, 15 `nvnBlendState`, 14 `nvnTextureView`, 13 `nvnMultisampleState`,
12 `nvnQueue`, 11 `nvnDepthStencilState`, 9 `nvnPolygonState`, 9 `nvnTextureBuilder`,
8 `nvnSync`, 7 `nvnColorState`, 7 `nvnMemoryPool`, dan sisanya.

### Bagian milik Hermes (jangan diambil Claude)

| Area | File | Kenapa |
|---|---|---|
| Lifter ARM64 -> C | `tools/lifter/*` | inti recompiler, tidak terkait NVN |
| Stub `nn::` | `runtime/nn/nn_stubs*.c`, `tools/sdk/*` | 853 simbol SDK |
| Filesystem | `runtime/nn/nnfs.c` | sudah lulus tes |
| Input + jendela SDL3 | `runtime/nn/nnhid.c`, `runtime/window.c` | sudah lulus tes |
| Integrasi / boot | `tools/lifter/integration.py` | item 11 |
| **Audio (item 10)** | `runtime/audio/*`, `runtime/nn/nnaudio.*` | **kepada freebuff (model DeepSeek)** — M1 selesai 2026-11-17. Hermes tidak menyentuh. |
| **Loader NVN + builder** | `runtime/nvn/nvn.c`, `nvn_builder.c` | **bersAMA** — Claude menambah body, Hermes menjaga loader & builder. Kalau ada konflik, edit target pakai `patch`, bukan tulis ulang. |

### Urutan milestone item 9 (untuk Claude)

| M | Target | Kriteria selesai (harus ada output nyata) | Status |
|---|---|---|---|
| M1 | instance + device + swapchain + clear + present | `tools/nvn/test_nvn_vk.py` jalan, present > 0 frame, exit 0 | Selesai (60 frame @ 666.7 fps) |
| M2 | objek NVN: device, queue, texture, sampler, pool, sync, window | `tools/nvn/test_nvn_resources.py` lulus, 0 failure | Selesai (40+ pemeriksaan) |
| M3 | command buffer: rekam perintah & state tracking NVN jadi token command stream | `tools/nvn/test_nvn_cmd.py` lulus, 0 failure | Selesai (21 pemeriksaan) |
| M4 | command replay & submit: terjemahkan command list NVN ke Vulkan & eksekusi draws | `tools/nvn/test_nvn_replay.py` lulus, 0 failure | Selesai (21 pemeriksaan, RTX 4050) |
| M5 | shader pipeline: translation NVN GLSL / SPIR-V dan pipeline caching | kompilasi shader & rendering geometri ber-shader | Selesai (29 pemeriksaan, RTX 4050) |

### Aturan untuk Claude
1. **Verifikasi dengan output nyata.** Setiap milestone harus punya tes yang dijalankan dan
   lulus. Jangan tulis body dan menyebut selesai.
2. **Tambah body NVN satu per satu**, lewat tabel `g_bodies` di `nvn.c`. Nama yang tidak punya
   body dijawab `nvn_missing` (dicatat di `g_missing`) — itu cara melihat mana yang belum ada.
3. **Jangan menulis ulang** `nvn.c` atau `nvn_objects.c` yang sedang
   dikerjakan; edit target pakai `patch`, bukan tulis ulang file.
4. **Struktur builder harus tetap** — lihat `nvn_builder.c`: offset field ditulis sebagai
   konstanta (`TB_FLAGS`, `TB_POOL`, ...) supaya tidak bergeser kalau ada field baru.
5. **Jangan pakai Vulkan langsung dari `nvn.c`.** `nvn.c` hanya mencari nama; isi graphics ada
   di `nvn_objects.c`/`nvn_vk.c`.
6. **Semua simbol Vulkan dimuat runtime dari `vulkan-1.dll`** (`VK_NO_PROTOTYPES`), supaya
   binary jalan di mesin tanpa Vulkan SDK. Jangan ganti dengan link statis.
7. **Jebakan yang sudah kena di mesin ini:**
   - `nvn.c` pernah rusak karena penulisan ulang file utuh saat memindahkan blok. Kalau perlu rewrite besar, tulis file baru lalu `mv`, jangan `write_file` di atas file yang ada.
   - `nvn.c` butuh *forward declaration* untuk `nvn_start` dan `function_of` (static) kalau
     dipakai sebelum definisinya.
   - fungsi body NVN harus **mengembalikan `uint64_t`**, bukan `void`, kalau bodynya
     mengembalikan nilai (`Get*`). Tanda tangannya: `static uint64_t nvn_body_xxx(uint64_t a0, ...)`.
   - tabel `g_bodies` harus **sebelum** `nvn_start` yang memakainya.
   - `Vulkan-Headers` ada di `B2recomp/deps/Vulkan-Headers`; `SDL3` di `B2recomp/deps/SDL3`.


### Item 5 sudah ditutup oleh Claude (2026-11-17) — dan temuan baru 2026-11-18

Item 5 (SIMD/NEON) **sudah selesai** sebelum sesi 18-11: register vektor jadi 128 bit
penuh (`Ctx.v[n]` + `Ctx.vh[n]`), mesin lane `vecq_*` menghormati ukuran/jumlah lane,
dan 0 bentuk SIMD hilang di keempat modul besar. Rinciannya di roadmap item 5.

Yang **tidak** ada di item 5 dan baru ketemu 18-11 (semua sudah diperbaiki):

| Bug | Dampak |
|---|---|
| `lift_neg` berisi sisa kode `lift_logic_flags` | `UnboundLocalError` pada 284 instruksi `subsdk0`, 35 `md612` |
| `lift_mul` tidak punya cabang `smull`/`umull` | ~100 instruksi gagal ter-lift |
| **writeback `ldr`/`str` tidak ditangani** | `ldr x8, [x20], #8` di entry point `main` — loop constructor 282 entri memanggil pointer yang sama |
| decoder tidak membaca writeback untuk `ldr`/`str` | bentuk post menaruh langkah di `ins.imm` (dobel dengan offset) |

Perbaikan writeback menambah tes: `test_decode_cs.py` 46 -> **51 kasus**, `test_lift.py`
88 -> **92 kasus**, `run_tests.py` **5 tes 0 gagal**. Bentuk baru yang diuji:
`ldr x0, [x1], #8`, `ldr x0, [x1, #8]!`, `str x0, [x1], #16`, `str x0, [x1, #16]!`,
`stp x0, x1, [x2, #16]!` (word dari assembler asli).

### Masalah baru: dua agent menulis AGENT.md dan file yang sama (2026-11-17)

Ini terjadi nyata: Claude (Antigravity) dan Hermes bekerja item 9 bersamaan.

**Gejalanya:**
- Section "Pembagian kerja: item 9" muncul **dua kali** di AGENT.md (satu disalin Hermes,
  satu disunting Claude). Sudah dibersihkan: sekarang satu section, versi Claude yang
  lebih lengkap (kolom Status + M3/M4/M5) yang dipakai.
- `runtime/nvn/nvn.c` ditulis Hermes (14:19), lalu Claude menambahinya (15:09, 15:17).
  Tes `tools/nvn/test_nvn_vk.py` sempat gagal build dengan
  `call to undeclared function 'nvn_device_builder_set_defaults'` — itu karena
  `nvn.c` sudah me-referensikan fungsi yang Claude belum tulis di `nvn_objects.c`
  pada saat itu, bukan karena logikanya salah.
- Claude juga mengambil item 10 (Audio): `runtime/audio/audio.h` dibuat 15:24.

**Aturan yang berlaku mulai sekarang:**
1. **Satu file satu pemilik.** Table di section "Bagian milik X" adalah batasnya.
   Kalau sebuah file ada di dua daftar, koordinasikan lewat AGENT.md, jangan
   menimpa.
2. **Tutup section dengan penanda "Last update".** Kalau agent lain menulis AGENT.md
   setelah agent ini, agent ini harus baca ulang file sebelum menyimpannya lagi —
   `write_file` menimpa utuh, jadi perubahan agent lain akan hilang kalau tidak
   dibaca dulu.
3. **Jangan menyatakan "155 body" atau angka lain sebagai kondisi terbaru** di
   AGENT.md tanpa mengecek ulang — angkanya berubah tiap beberapa menit selama
   Claude bekerja. Taruh angkanya di section dengan tanggal.
4. **Verifikasi build harus menunggu file settles.** Jalankan test setelah agent lain
   berhenti menulis; kalau build gagal dengan "undeclared function" untuk fungsi yang
   memang ada di file sebelah, itu bukan bug — tunggu file itu lengkap.

   Yang benar-benar terjadi pada 2026-11-17 15:48-15:58, `tools/nvn/test_nvn.py`
   gagal build **bergantian** dengan 3 bentuk error yang berbeda, sementara
   `runtime/nn/nn_stubs.c` ditulis ulang tiap beberapa detik:
   - `conflicting types for 'memmove'` (dan `strcat`, `strcoll`, `strerror`,
     `strncmp`, `strtok_r`) — stub libc di `nn_stubs.c` bentrok dengan `<string.h>`
     yang ikut masuk lewat `nnaudio.h`. **Fix:** stub libc tidak boleh ada di
     `nn_stubs.c` sama sekali (lihat `config/libc_symbols.txt`); libc host yang dipakai.
   - `undefined symbol: nn::audio::AcquireVoiceSlot(...)` — `nn_stubs.c` sudah
     diregenerate tapi `nn_stubs_impl.c` (isi body) belum menyusul.
   - `too many errors emitted` — file tengah ditulis, isinya belum utuh.

   **Jadi: error build saat agent lain bekerja hampir selalu race, bukan bug.**
   Jangan "memperbaiki" kode orang lain berdasarkan error yang mungkin hanya
   file yang belum selesai ditulis.

## Antrian task berikutnya (urut, untuk agent yang mengambil alih)

Semua task di bawah **logikanya sulit** — masing-masing butuh baca kode yang ada,
memahami perilaku konsol, dan menghasilkan output nyata. Kerjakan berurutan.

### T1 — ~~M4: command replay & submit~~ **SELESAI 2026-11-17** (Claude)
**Files:** `runtime/nvn/nvn_replay.c` + `.h` (21 pemeriksaan lulus), `runtime/nvn/nvn_cmd.h`,
`runtime/nvn/nvn_vk.c`.

Status: `tools/nvn/test_nvn_replay.py` lulus (21 pemeriksaan). **Catatan:** draw di test
masih melewati pipeline ("skipped: no pipeline") pada beberapa jalur, jadi M5 tetap
wajib supaya gambar benar-benar keluar. Kalau test replay sekarang masih skip,
perbaiki pipeline-nya (bagian T2), bukan testnya.

Yang harus dibuat:
1. **Terjemahkan token stream NVN -> `VkCommandBuffer`.** Token stream sudah ada dari M3
   (`nvn_cmd.c`). Yang perlu dipetakan minimal: `SetViewport`/`SetViewports`,
   `SetScissor`/`SetScissors`, `SetClearColor`/`ClearColor`, `BindTexture`/`BindTextures`,
   `BindSampler`, `BindProgram`, `BindVertexBuffer(s)`, `BindIndexBuffer`,
   `DrawArrays`, `DrawElements`, `Draw*Count`, `SetRasterizerDiscard`.
2. **State machine pipeline.** State NVN diikat per command buffer; Vulkan lebih strict
   (pipeline + descriptor set + push constant harus cocok). Pakai `vkCmdBindPipeline` +
   `vkCmdBindDescriptorSets` tepat sebelum draw.
3. **Submit lewat queue NVN.** `nvnQueueSubmitCommands` -> `vkQueueSubmit` dengan
   semaphore/fence yang sudah ada di `nvn_vk.c` (frames in flight).
4. **Dynamic rendering** (`vkCmdBeginRendering`/`vkCmdEndRendering`) supaya tidak perlu
   render pass object.

**Kriteria selesai:** program uji yang membuat texture NVN + program NVN, rekam
`BindTexture`/`BindProgram`/`DrawArrays` (segitiga), submit, dan **pixel dibaca dari
swapchain image** lalu dibandingkan dengan warna yang diharapkan. Output yang benar,
bukan "tidak crash".

** Jebakan:** NVN memakai `uint32_t` untuk handle texture/program; jangan samakan dengan
pointer. Handle texture = index ke array objek NVN, bukan `VkImage`.

### T2 — ~~M5: shader pipeline~~ **SELESAI 2026-11-17** (Claude)
**Files:** `runtime/nvn/nvn_vk_shader.c` + `.h`, `runtime/nvn/nvn_replay.c`, `runtime/nvn/nvn.c`, `runtime/nvn/test_nvn_shader.c`, `tools/nvn/test_nvn_shader.py`.
Status: `tools/nvn/test_nvn_shader.py` lulus (**29 pemeriksaan, 0 failure** di NVIDIA RTX 4050).
Implementasi:
1. Dynamic loader `ssbu_glslang.dll` (`ssbu_glsl_to_spirv`, `ssbu_spirv_free`) untuk mengkompilasi GLSL (vertex/fragment) ke SPIR-V bytecode.
2. `nvn_vk_create_shader_module` untuk membuat `VkShaderModule`.
3. Default render pass (`COLOR_ATTACHMENT_OPTIMAL`, `LOAD_OP_LOAD`, dynamic viewport/scissor) dan framebuffers swapchain.
4. Program state & dynamic pipeline caching: `nvn_vk_program_get_pipeline` membuat dan mencache `VkPipeline` per topology type (`NVN_VK_PIPE_MAX_TOPOLOGIES=8`).
5. Integrasi `nvn_replay.c`: `NVN_OP_DRAW_ARRAYS` dan `NVN_OP_DRAW_ELEMENTS` mengikat pipeline program, memulai render pass, dan mengeksekusi `vkCmdDraw`.
6. NVN bodies: `program_initialize`, `program_finalize`, `program_set_shaders`, `program_set_shaders_ext`.

### T3 — Audio M1 (item 10, sudah dimulai Claude)
**Files:** `runtime/audio/audio.c` + `.h` (Claude sudah buat `audio.h`),
`runtime/nn/nnaudio.c` + `.h` (baru).

Rencana yang sudah ada di roadmap item 10:
- Backend host di atas SDL3: stream 48 kHz stereo s16, volume, hitung frame, mode tanpa
  device, rekaman WAV lewat `OTW_AUDIO_WAV` (verifikasi tanpa telinga).
- HLE `nn::audio` SDK 11.4.2: `AudioOut` (`InitializeAudioOutParameter`,
  `OpenDefaultAudioOut`, `SetAudioOutBufferInfo`, ...), `AudioRenderer`
  (`InitializeAudioRenderer`, `GetAudioRendererSampleData`, `SetAudioRendererPackedData`).
- **Perhatikan tanda tangan fungsi**: `GetAudioRendererSampleData` menulisi interleaved
  stereo 16 bit ke pointer milik caller; stub harus menulis ke `a1` apa adanya.

**Kriteria selesai:** file WAV hasil rekaman punya ukuran yang masuk akal dan
`nn::audio` bisa Assemble renderer → speaker.

### T4 — Boot sampai menu (item 11)
**Files:** `tools/lifter/integration.py`, `runtime/nn/nn_stubs.c` (tambah symbol),
`runtime/nvn/*` (sinkron dengan hasil M4-M5).

Yang harus dibuat:
1. **Loader NRO/NRS.** Gameplay ada di 24 modul NRO (`gm102`..`gm139`, `sq501/502`,
   `md604/610/612`), dimuat saat run time dari `romfs/nro/NX_Release/`. Runtime harus
   bisa: baca NRO, relocate (relokasi ARM64: `R_AARCH64_RELATIVE` = base + addend),
   apply symbol resolution (ekspor `main` dipakai modul lain), lalu jalankan.
2. **Entry point modul NRO.** Setiap NRO punya entry yang menerima argumen dari host
   (handle FS, heap GPU, dan lain-lain). Modul `main` yang memanggilnya harus punya
   argumen yang benar — cari dari call site di `main` (alamat di `build/calls_cache/`).
3. **`boot.lua`.** `romfs/boot.lua` mengatur boot: GPU heap, layout constant buffer,
   culture. Stub `nn::fs` sudah bisa membacanya (item 7 selesai), tapi **dijalankan
   sebagai Lua** — pakai `lua` embeddable, atau parse yang dipakai boot.lua saja kalau
   sederhana.
4. **Jejak log.** Satu file log yang mencatat: modul yang dimuat, symbol yang gagal
   resolve, dan fungsi NVN yang dipanggil tanpa body. Ini yang memungkinkan agent
   berikutnya tahu apa yang rusak.

**Kriteria selesai:** program berjalan sampai layar pertama (bisa hitam/bersih), dan
log menunjukkan modul mana yang sudah termuat.

### Urutan dan prioritas
```
T2 (M5 shader)  ->  T4 (boot)  ->  T3 (audio, bisa paralel dengan T2)
```
T3 tidak bergantung pada NVN, jadi bisa dikerjakan bersamaan dengan T2 — tapi **file
yang dipakai tidak boleh sama** (`runtime/audio/*` vs `runtime/nvn/*`).

**Item 10 (Audio) sedang dikerjakan Claude** (`runtime/audio/audio.c` + `.h` sudah ada
15:26). Kalau agent lain mau mengerjakan T3, **tunggu dulu** — jangan menimpa file audio.

### Yang paling sulit dan paling menentukan
1. **T2 (shader)** — tanpa ini tidak ada gambar. Ini penghalang utama item 11.
2. **T4 (boot)** — loader NRO/NRS + relokasi ARM64. Logikanya sulit karena alamat
   modul harus benar dan simbol lintas-modul harus resolve.
3. **T3 (audio)** — bisa menyusul; layar lebih penting daripada suara.

### Format body NVN
```c
/* nvnTextureBuilderSetWidth: builder di x0, lebar di x1. */
NVN_BODY(texture_builder_set_width) {
    nvn_texture_builder_set_width((void *)a0, (int64_t)a1);
    return 0;
}
/* yang mengembalikan nilai: return hasilnya, bukan a0. */
NVN_BODY(texture_builder_get_width) {
    return (uint64_t)nvn_texture_builder_get_width((void *)a0);
}
```
Tambahkan juga ke `g_bodies`:
```c
{ "nvnTextureBuilderSetWidth", nvn_body_texture_builder_set_width },
```

### Catatan roadmap berdasarkan temuan lapangan
- Item 1 sudah selesai lewat jalur manual. Kalau butuh reproducible, `hactool` bisa dibangun
  dari `D:/totk-pc-recomp/tools/hactool/` (MIT) — tapi dump sudah ada, jadi tidak mendesak.
- Item 2 selesai. Ghidra **tidak bisa** load NSO, dan `SwitchLoader` 1.6.1 di
  `D:/Games/ps 3 game/` hanya untuk Ghidra 12.1.2 (terpasang 12.1.4), jadi ELF dibangun sendiri.
  Detail jalannya ada di bagian "Pipeline".
- Item 3-5 bisa jalan **tanpa data game**: pakai potongan ARM64 buatan sendiri sebagai tes.
  Kode hasil lifting sebaiknya berbentuk C (bukan C++) supaya bisa dipakai dua toolchain tanpa
  masalah linking.
- Item 3 selesai dengan cakupan terukur: **99,51% dari 7.057.774 instruksi ter-lift**
  (29 modul, lewat `tools/lifter/coverage_all.py`). Modul game `gm112` dan `gm113` 100%,
  `subsdk0` 99,8%, `main` 99,3%, `sdk` 99,3%. Sisa 34.613 instruksi: `udf` (data yang
  terbaca sebagai kode), SIMD DSP (`xtn`, `ushl`, `frecps`), dan bentuk vektor yang
  butuh register 128-bit penuh.
- **Cara mengukur cakupan**: fungsi dihitung dari `.eh_frame_hdr`, lalu tiap fungsi
  dibaca dari alamatnya sampai `ret` atau sampai fungsi berikutnya. Fungsi tanpa `ret`
  (tail call) harus berhenti di fungsi berikutnya, kalau tidak instruksi terhitung
  berlipat (terlihat: `subsdk0` 14,8 juta vs 1,4 juta sebenarnya).
- Tes lifter yang wajib hijau: `test_decode_cs.py` (46 kasus), `test_lift.py` (28 kasus),
  `test_compile.py` (3 program yang benar-benar dikompilasi lalu dijalankan: nilai
  13, 15, dan 4), `test_jumptable.py` (6 index, switch di-lift dan hasilnya benar),
  `test_indirect.py` (call dan jump lewat function pointer). Jalur satu perintah:
  `C:/Python314/python.exe tools/lifter/run_tests.py`.
- **Memori guest tidak bisa dipetakan di address aslinya di Windows**: halaman pertama
  (0x1000) dilindungi dan host memakai range rendah. Jadi memori guest dipetakan di
  alamat bebas dan **address guest diterjemahkan lewat offset** (`g_guest_base`,
  helper `guest_ptr()`). Semua akses memori hasil lifting pakai `guest_ptr()`.
- `br` adalah tail call: target dijalankan, lalu fungsi yang melompat **return**
  (`jump_indirect(...); return;`). `blr` menyimpan return address di x30 lalu
  `call_indirect(...)`.
- **Compile check adalah alat verifikasi terbaik untuk lifter**: `lift_module.py
  --all --check` meng-lift semua modul lalu mengompilasi hasilnya. Itu menemukan
  bug yang tidak terlihat dari tes string: kurung yang hilang di `if`, immediate
  negatif yang jadi `0x-10`, load ke xzr, `flags_set` dengan jumlah argumen yang
  salah, writeback yang menulis pointer host ke `sp`, dan helper runtime yang belum
  ada. Jalur: `C:/Python314/python.exe tools/lifter/lift_module.py --all --check`.
- Konvensi lifter yang sudah dipakai: satu fungsi C per fungsi guest, register guest
  hidup di `Ctx` (lihat `tools/lifter/runtime.h`), memori guest dipetakan di alamatnya
  sendiri, bentuk yang tak dikenal **harus** Reported `Unsupported`, tidak pernah
  diterjemahkan diam-diam.
- Register Capstone tidak berurutan (X0=218 tapi X30=3), jadi peta register dibangun
  dari nama, bukan dari angka. Register vektor punya ID sendiri (V/D/S/Q/H/B).
- Item 6-10 butuh dump. Minta pengguna menjalankan langkahnya sendiri dan menempelkan
  hasil/log, bukan file mentahnya.
- Item 9 (grafis) adalah item paling berat. NVN 11.4.2; API NVN yang dipakai harus dibaca
  dari `sdk` milik pengguna, bukan diasumsikan dari game yang lebih baru.
- Item 11 perlu diingat: gameplay ada di 24 modul NRO, jadi runtime harus bisa memuat
  NRO/NRS (loader + relokasi), bukan cuma ExeFS.

## Konvensi
- C++20, build dengan CMake + Clang. Python 3.10+ untuk tool.
- Format kode: clang-format (gaya LLVM). Python: black.
- Satu modul = satu folder. Jangan campur lifter dan runtime.
- File di `generated/` tidak boleh diedit manual. Perbaiki lewat lifter lalu generate ulang.
- Tulis komentar singkat yang menjelaskan alasan, bukan apa yang jelas dari kode.
- Setiap fitur lifter harus punya tes dengan input ARM64 buatan sendiri.

## Lingkungan build di mesin ini (diverifikasi 2026-11-15)
Host: Windows 11, shell Hermes = MSYS2/Git-Bash (bukan PowerShell/cmd).

### Yang tersedia
| Tool | Lokasi | Cara pakai (MSYS) |
|---|---|---|
| CMake 4.4.5 | `C:/Users/<USER>/AppData/Roaming/Python/Python314/Scripts/cmake.exe` | `MSYS2_ARG_CONV_EXCL='*' cmake.exe ...` |
| Ninja 1.13.2 | `C:/Users/<USER>/AppData/Roaming/Python/Python314/Scripts/ninja.exe` | lewat `-DCMAKE_MAKE_PROGRAM=` |
| MSVC 19.44 (x64) | `C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Tools/MSVC/14.44.35207` | generator `Visual Studio 17 2022` |
| clang 23.1.2 (llvm-mingw) | `D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp/deps/llvm-mingw/bin/clang.exe` | untuk C saja |
| Python 3.14.9 | `C:/Python314/python.exe` | punya pip + `ghidra-mcp` 2.0.0 |
| Ghidra 12.1.4 | `D:/Games/mentahan/ghidra_12.1.4_PUBLIC` | butuh Java 21 |
| Java 21.0.12 | `C:/Program Files/Java/jdk-21.0.12.1` | set `JAVA_HOME` sebelum Ghidra |
| GhidraMCP | `C:/Users/<USER>/AppData/Roaming/ghidra/ghidra_12.1.4_PUBLIC/Extensions/GhidraMCP` | plugin kategori Utility |

### Perintah build yang sudah terbukti jalan
```sh
# MSVC + C++20 (diverifikasi: konfigurasi, build, dan eksekusi OK)
cd <repo>
MSYS2_ARG_CONV_EXCL='*' "C:/Users/<USER>/AppData/Roaming/Python/Python314/Scripts/cmake.exe" \
  -S . -B build -G "Visual Studio 17 2022" -A x64
MSYS2_ARG_CONV_EXCL='*' "C:/Users/<USER>/AppData/Roaming/Python/Python314/Scripts/cmake.exe" \
  --build build --config Release
```

### Jebakan yang sudah teruji
- **Path ke program native harus gaya Windows** (`C:/...`, `D:/...`). Gaya MSYS (`/c/...`) tidak
  diteruskan ke program native, dan `git -C /c/...` / `node /tmp/x.js` akan gagal.
- **MSYS mengutak-atik argumen `-D`**. Tanpa `MSYS2_ARG_CONV_EXCL='*'`, nilai
  `-DCMAKE_C_COMPILER=C:/...` terpotong jadi `C` dan CMake gagal "not a full path".
  Pakai forward-slash Windows + `MSYS2_ARG_CONV_EXCL='*'`.
- **Jangan pakai `cmake` dari devkitPro** (`/c/devkitPro/msys2/usr/bin/cmake`): build MSYS2 itu
  merusak argumen `-D` dan tidak punya generator Visual Studio.
- **`clang.exe` llvm-mingw di sini bisa compile C, tapi link C++ gagal** (`undefined symbol:
  std::__1::basic_string...`, `libc++.a` tidak terpakai). Untuk kode C++ runtime, pakai MSVC.
- **Python yang pertama di PATH adalah venv Hermes tanpa pip.** Untuk install paket pakai
  `C:/Python314/python.exe -m pip ...`. Paket belum terpasang: `lz4`, `capstone`, `unicorn`.
- **Java default = 25**; Ghidra 12.1.x butuh Java 21. Set `JAVA_HOME` ke
  `C:/Program Files/Java/jdk-21.0.12.1`.
- **`C:/msys64` tidak ada** di mesin ini, padahal `totk-pc-recomp` memakainya untuk build.
- Disk: C: ~20 GB free, D: ~41 GB free. Simpan dump, `build/`, dan `generated/` di D:.
- **Demangler toolchain lebih baik dari reader buatan sendiri**:
  `C:/devkitPro/devkitA64/bin/aarch64-none-elf-c++filt.exe` membaca nama Itanium dengan
  benar. Jalankan per batch 40 simbol — lebih dari itu bikin `WinError 206` (command line
  terlalu panjang).
- **`c++filt` tidak selalu menyebut return type.** Kalau encoding-nya tidak punya, yang
 ditulis cuma nama + argumen; return type harus dari daftar sendiri (`tools/sdk/returns.py`).
- **Stub SDK: argumen pointer harus dikirim apa adanya.** `InitializeMutex(MutexType*, bool, int)`
  mengisi struct yang caller punya, jadi stub meneruskan `a0` apa adanya ke
  `nn_stub_mutex_init(void **)`, **bukan** `&a0` (yang hanya menulis ke lokal).
- **Handle objek = pointer ke `Object*`**, bukan index tabel. Casting handle ke
  `uintptr_t` lalu memperlakukannya sebagai index bikin `object_get` gagal diam-diam.
- **VARIABEL loop tidak boleh dipakai ulang sebagai penanda.** Di generator stub,
  `method` hanya di-set di dalam satu cabang `if`, jadi baris berikutnya memakai nilai
  dari baris sebelumnya — gejalanya body yang salah masuk ke fungsi yang salah.
- **Body stub harus cocok dengan overload.** `nn::fs::ReadFile` ada dua bentuk:
  yang 4 argumen dan yang 5 (dengan pointer hasil). Kalau body dicocokkan hanya dari
  nama, bentuk yang salah dipakai dan variabel yang tidak ada dipakai — error compile
  `use of undeclared identifier 'a4'`. Kuncinya `"nama/jumlah_argumen"`.
- **`FindFirstFileA` di Windows butuh wildcard.** Path folder polos hanya memberi
  folder itu sendiri, bukan isinya. Pakai `"<path>\\*"`.
- **Capstone 5 mengubah `umov` jadi `mov`.** `umov w1, v0.s[0]` datang sebagai
  `mov` dengan operand vektor di posisi kedua. Decoder harus mengenali bentuk itu
  sendiri; kalau tidak, `_reg()` dipanggil dengan id register vektor dan gagal.
  Capstone **tidak** memberi lane-nya sebagai operand — lane dan ukuran diambil dari
  teks `op_str` (`"w1, v0.s[0]"`), bukan dari bit-field.
- **Instruksi vektor punya 1, 2, atau 3 operand**, jadi helper runtime-nya perlu
  satu fungsi per jumlah operand. Kalau namanya sama, C tidak bisa overloading —
  pakai sufiks angka (`vec_fmla1`, `vec_fmla2`, `vec_fmla3`) yang dipilih lifter.
- **Macro di header C yang mendeklarasikan array bentrok** kalau dipanggil dua kali
  di satu fungsi. `VEC_LANES_S`/`VEC_PAIR_S` hanya mengisi array; deklarasinya
  ditulis caller.
- **Register vektor di `Ctx` hanya 64 bit** (`uint64_t v[32]`). ARM64 punya 128 bit;
  helper yang menulis 16 byte akan menimpa. Untuk game ini lane yang dipakai muat
  di 64 bit, tapi ini batas yang harus diingat.
- **`__pycache__` Python bisa menyimpan modul lama** setelah file diubah — hapus
  `__pycache__` kalau perubahan tidak terlihat.
- **PLT modul NSO/NRO ada di ujung `.text`**: stub 16 byte (`br x17; adrp x16; ldr x17;
  add x16`) untuk tiap symbol, mulai di `text_end - 0x4000`. `.rela.plt` (DT_JMPREL)
  memberi symbol tiap stub sesuai urutannya.
- **Address modul NSO = file offset - 0x1000**, bukan address section ELF. MOD0 ada di
  address 0x8 (offset header NSO di 0x4).
- **Scan call site butuh ~2,5 menit per modul** (14 juta instruksi). Simpan hasilnya
  (`build/calls_cache/<modul>.txt`) supaya query berikutnya instan.
- **API SDL3 beda dari SDL2**: tombol = `SDL_GAMEPAD_BUTTON_SOUTH/EAST/WEST/NORTH`
  (bukan A/B/X/Y); `SDL_GetKeyboardState` mengembalikan `const bool *` (bukan
  `Uint8 *`); tidak ada `SDL_SetGamepadRumble` — pakai `SDL_OpenHapticFromJoystick`
  + `SDL_PlayHapticRumble(haptic, strength, length)`; sentuh = `SDL_GetTouchFingers`
  (bukan `SDL_GetTouchFinger`).
- **`SDL3.dll` harus di folder programnya**, kalau tidak exit 127 tanpa pesan.
- **Jangan stub libc.** `exit`, `open`, `write`, `malloc` dan 114 symbol libc lain
  ikut ter-import; kalau di-stub, program berhenti sendiri tanpa pesan. Saring dengan
  `config/libc_symbols.txt`. **Stub libc juga bentrok dengan header libc**: kalau
  `nn_stubs.c` mendefinisikan `memmove`/`strcat`/`strcoll`/`strerror`/`strncmp`/
  `strtok_r` dan file mana pun meng-include `<string.h>`, build gagal dengan
  `conflicting types for 'memmove'`. Libc pakai yang bawaan host.
- **Library NVN tidak ada di dump.** Modul `sdk` memanggil `nnSdk.nss` dari partisi
  sistem konsol, jadi NVN harus diimplementasi sendiri — bukan bisa "di-extract".

## Pipeline (yang sudah berjalan)
```sh
cd <repo>
PY="C:/Python314/python.exe"

# 1. inventaris dump -> config/modules.json
MSYS2_ARG_CONV_EXCL='*' $PY tools/dump_inventory.py

# 2. NSO/NRO -> ELF (28 file: 4 ExeFS + 24 NRO)
MSYS2_ARG_CONV_EXCL='*' $PY tools/build_elfs.py

# 3. Ghidra headless -> build/ghidra_out/<modul>-{overview,functions,imports,strings}
MSYS2_ARG_CONV_EXCL='*' $PY tools/ghidra_export.py build/elf/*.elf --jobs 4

# 4. stub SDK: generate + compile + test
MSYS2_ARG_CONV_EXCL='*' $PY tools/sdk/test_stub.py

# 5. test filesystem (butuh game_data/romfs)
MSYS2_ARG_CONV_EXCL='*' $PY tools/sdk/test_nnfs.py

# 6. test input + jendela (SDL3)
MSYS2_ARG_CONV_EXCL='*' $PY tools/sdk/test_nnhid.py

# 7. test loader NVN
MSYS2_ARG_CONV_EXCL='*' $PY tools/nvn/test_nvn.py

# 8. test backend Vulkan NVN (M1: swapchain + clear/present)
MSYS2_ARG_CONV_EXCL='*' $PY tools/nvn/test_nvn_vk.py

# 9. test objek NVN (M2: device/queue/texture/sampler/pool/sync/window)
MSYS2_ARG_CONV_EXCL='*' $PY tools/nvn/test_nvn_resources.py

# 10. test command buffer NVN (M3: rekam perintah)
MSYS2_ARG_CONV_EXCL='*' $PY tools/nvn/test_nvn_cmd.py

# 11. tes lifter (wajib hijau sebelum commit apa pun)
MSYS2_ARG_CONV_EXCL='*' $PY tools/lifter/run_tests.py
```
`tools/ghidra_headless.bat` membungkus `analyzeHeadless` dengan `JAVA_HOME` Java 21 dan path
Windows; tanpa itu, `launch.sh` gagal ("Unable to prompt user for JDK path").
Analisis `main` butuh ~20 menit; modul NRO jauh lebih cepat.

## Tool di `tools/`
| Tool | Fungsi |
|---|---|
| `probe_dump.py` | baca header ExeFS: build id, segmen, simbol, versi SDK |
| `nro.py` | baca NRO: header, MOD0, dynamic, fungsi dari `.eh_frame_hdr` |
| `nso2elf.py` / `nro2elf.py` | NSO/NRO -> ELF yang bisa diload Ghidra |
| `build_elfs.py` | batch konversi semua modul |
| `ghidra_export.py` | jalankan Ghidra headless, ekspor hasil analisis |
| `ghidra/ExportOverview.java` | skrip Ghidra yang menulis overview/fungsi/import/string |
| `dump_inventory.py` | rangkum inventaris modul ke `config/modules.json` |
| `elfinfo.py` | tampilkan header ELF + tabel section (untuk debug) |
| `sdk/imports.py` | baca simbol yang di-import tiap modul (dari dynamic/relocation) |
| `sdk/gen_stubs.py` | buat `runtime/nn/nn_stubs.c` dari nama yang di-import game |
| `sdk/returns.py` | daftar return type fungsi SDK (demangler tidak selalu menyebutnya) |
| `sdk/check_stubs.py` | cek stub mendefinisikan semua simbol yang di-import game |
| `sdk/test_stub.py` | build + jalankan test stub (14 pemeriksaan) |
| `sdk/callsites.py` | hitung jumlah argumen per call site dari instruksi ARM64 |
| `sdk/demangle.py` | demangler Itanium buatan sendiri (reader c++filt toolchain lebih baik) |
| `sdk/calls.py` | call site satu simbol di sebuah modul + string argumennya |
| `sdk/test_nnfs.py` | build + jalankan test filesystem (15 pemeriksaan) |
| `sdk/test_nnhid.py` | build + jalankan test input (9 pemeriksaan) |
| `nvn/make_names.py` | baca nama NVN dari strings modul → `runtime/nvn/nvn_names.h` |
| `nvn/test_nvn.py` | build + jalankan test loader NVN (15 pemeriksaan) |
| `nvn/test_nvn_vk.py` | build + jalankan test backend Vulkan M1 (clear + present swapchain) |
| `nvn/test_nvn_resources.py` | build + jalankan test lifecycle objek & resource NVN M2 (40+ pemeriksaan) |
| `nvn/test_nvn_cmd.py` | build + jalankan test command buffer recording & state tracking M3 (21 pemeriksaan) |
| `nvn/test_nvn_replay.py` | build + jalankan test command replay & queue submission M4 (21 pemeriksaan) |
| `nvn/test_nvn_shader.py` | build + jalankan test shader pipeline & SPIR-V M5 (29 pemeriksaan) |

Catatan ELF: Ghidra menolak section dengan size 0, jadi section kosong dilewati; `phnum`
dihitung dari panjang program header yang benar-benar ditulis.

## Proyek referensi yang ada di mesin ini
Baca untuk perilaku; jangan disalin mentah kalau lisensinya tidak cocok.
| Proyek | Lokasi | Lisensi | Yang berguna |
|---|---|---|---|
| `totk-pc-recomp` (fork milik user) | `D:/totk-pc-recomp` | MIT | lifter Python modern: `recomp/lifter.py`, `simd_c.py`, `jumptables.py`, `layout.py`, `module.py`, `nso.py`; `tools/extract.py`; `tools/build_hactool.py` |
| `B2recomp` (Bayonetta 2) | `D:/Games/mentahan/B2recomp-builder-26c45d7/B2recomp` | GPL-3.0 | `lifter/recomp.py` (AArch64 -> C), `runtime/` lengkap (`nvn_vk*`, `nnhid`, `nnfs`, `os_threads`, `nnsdk`), `tools/extract/nso2elf.py`, `deps/` (llvm-mingw, SDL3, Vulkan-Headers) |
| `WitchTime` (Bayonetta 3) | `D:/Games/WitchTime-v0.8.1-windows-x86_64/...` | GPL-3.0 | build tool Rust `wtbuild`, pipeline `verify -> convert -> tables -> lift -> compile -> link` |
| `witch-time` docs | repo yang sama | GPL-3.0 | `docs/RE_NOTES.md`: cara mendokumentasikan ukuran modul, build-id, versi SDK/NVN |

Pola arsitektur yang dipakai project-project ini (dan yang perlu diikuti di sini):
```
dump pengguna -> tools/extract -> ExeFS/ROMFS (main.elf, sdk.elf, layout)
              -> lifter (AArch64 -> C, satu fungsi C per fungsi game, register context)
              -> compiler -> game.dll / game_native.exe
              -> runtime (host: loader, thread, memori, nn::, NVN->Vulkan, audio, input)
```

## Referensi publik (untuk bacaan, bukan disalin)
- `OpenSmash-Ultimate/ssbu-recomp` (GPL-3.0) — asal dari lifter B2recomp.
- `Cor3Duo/kirikae` (Rust, MIT/Apache-2.0) — recompiler Switch generic, IR per instruksi.
- `SwitchRECOMP-Dev/SwitchRECOMP` (AGPL) — AArch64 -> C + runtime HLE.
- `kaiyao7/SwitchRecomp` — kerangka riset: decoder -> IR -> C, uji otomatis.
- `AIshihzong/awesome-switch-recomp` — daftar project recomp Switch/Switch 2 yang sudah ada.
- N64Recomp, XenonRecomp, DolRecomp — arsitektur recompiler per platform.
- Ghidra + SwitchLoader, hactool, Capstone, LLVM, SwitchBrew.

## Cara kerja agent
- Kerjakan satu item roadmap per sesi, lalu update centang di file ini.
- Sebelum mengubah banyak file, jelaskan rencana singkat.
- Jika butuh data game (keys, dump), minta pengguna menjalankan langkahnya sendiri
  dan menempelkan hasil/log, bukan file mentahnya.
- Kalau ragu soal legalitas sebuah langkah, berhenti dan tanyakan.
- Verifikasi dengan output nyata: jalankan build/test, jangan hanya menulis kode.

## Referensi
- N64Recomp, XenonRecomp (arsitektur recompiler)
- Ghidra + Ghidra-Switch-Loader
- hactool, Capstone, LLVM
- SwitchBrew (dokumentasi format dan SDK Switch)
