# Perbandingan Lengkap Base Porting Game PC ke C++ & ARM64 (Android)

> Data repositori diverifikasi langsung via GitHub per **2026-12-17**.  
> Pengelompokan dibagi berdasarkan **arsitektur translasi CPU**, karena ini menentukan batas atas FPS, ukuran proyek, bahasa target, dan kemudahan porting.

---

## Ringkasan Cepat Semua Kelas Base

| Kelas Arsitektur | Target Guest | Output | Compiler Backend | Runtime Win32/DX Bawaan? | Cocok Untuk |
|---|---|---|---|---|---|
| **1. Cranelift AOT + Lazy-JIT Runtime** | `x86-64` (Win64) | Machine code ARM64 (`.bin` cache / `.so`) | Cranelift (`iced-x86`) | **Ya** (Win64 HLE + DXVK-Native Android) | Game PC 64-bit DX11 ke APK Android clean-room |
| **2. Static Recompiler ke C/C++** | `x86-32` (utama), `x86-64` (berkembang) | Source code **C / C++** | Clang / LLVM NDK / MSVC (`-O3`, LTO) | **Ya** (bervariasi per proyek: Win32 HLE + SDL2/3 + DXVK/GLES3) | Porting ke C/C++ native, Android ARM64/ARMv7, Linux, macOS, modifikasi & optimasi fungsi |
| **3. Binary Lifter ke LLVM IR** | `x86-32`, `x86-64` | LLVM IR / Bitcode → ARM64 object | LLVM (`opt` + `llc`) | **Tidak** (lifter murni) | Membangun compiler AOT offline berkecepatan tertinggi di atas runtime sendiri |
| **4. Production Dynarec + Disk Cache / AOT** | `x86-32`, `x86-64` | Native ARM64 di memori + disk cache | Emitter ARM64 hand-tuned | Lewat Wine / Proton / Hangover | Menjalankan game cepat tanpa bikin HLE per game |

---

## Kelas 1: Runtime AOT + Lazy-JIT Berbasis Cranelift (Keluarga `zwaetschge` / `Rinto02`)

Kelas ini adalah keluarga yang sama dengan base awal yang ditemukan (`Rinto02/rise-of-the-tomb-raider-android-aot`). Umumnya memakai **Rust (`iced-x86` + `cranelift-codegen`)** untuk decoding & kompilasi `x86-64 → ARM64`, dipadukan dengan **Win64 HLE dalam C**, **DXVK-Native** (D3D11 → Vulkan), dan launcher Android.

### 1.1 `zwaetschge/resident-evil-2-android` (Upstream Utama — Direkomendasikan di Kelas Ini)
- **Repo:** <https://github.com/zwaetschge/resident-evil-2-android>
- **Lisensi:** MIT
- **Arsitektur terverifikasi (dari `README.md`):**
  - **CPU:** `re2jit-v4` berbasis `iced-x86` + Cranelift `0.138` ARM64. Mendukung **dua jalur**: Clean-room Lazy JIT APK (kompilasi on-device ke persistent disk cache) **dan** Self-Build ARM64 AOT APK (~314.000 fungsi `.pdata` dikompilasi streaming `< 2 GB` host RAM ke bundle relocatable ASLR-safe) **dengan automatic Lazy-JIT fallback**.
  - **Fitur codegen penting:** auto-split mega-function (`MAX_INSNS = 4096`), vectorisasi penuh `XMM0–XMM15` ke NEON, inline `LOCK`/atomic RMW/CAS, fused `CMP`/`TEST` branches, ARM64 x86-TSO acquire/release (`SE64_JIT_TSO=3`), per-thread L1 `CodeTable` cache, W^X 4 MiB slabs, Win64 SEH (`eh64.c`), zero-syscall `_setjmp`/`_longjmp`.
  - **Grafis:** DXVK-Native `1.9.2b` dengan optimasi mobile TBDR (`HP_DXVK_RP_SAFE_FLUSH=1`, `VK_ATTACHMENT_STORE_OP_NONE`, `LOAD_OP_DONT_CARE`, subpass dependency narrowing, `libadrenotools` Auto-Turnip 26 + System Vulkan + custom driver `.zip`/`.so`).
  - **Runtime:** Win64 HLE, lock-free atomic+futex SRW/`CRITICAL_SECTION`/`H_EVENT`, adaptive `Sleep(0)` idle backoff, WASAPI → SDL3 AAudio, XInput/Raw Input.
- **Data hardware nyata (tercatat di README v0.3.2–v0.3.5):**
  - AYN Odin3 (Snapdragon 8 Elite, Adreno 830, System Vulkan): **58.9–59.8 fps** di 720p Balanced, **55.6–56.4 fps** di 900p Balanced, **50.3–50.5 fps** di 720p High.
  - Galaxy Tab S8 Ultra (Snapdragon 8 Gen 1, Adreno 730, Turnip 26): **29.7–30.0 fps** stabil di 1080p Balanced.
- **Kelebihan vs `Rinto02`:** Jauh lebih matang, sudah terverifikasi di hardware nyata, punya Lazy-JIT fallback (tidak langsung mati saat menemui fungsi unharvested), dan punya banyak optimasi thermal/TBDR/sync.

### 1.2 `XHYN-PH/project-biohazard`
- **Repo:** <https://github.com/XHYN-PH/project-biohazard>
- **Status GitHub:** 41 stars | C + Rust | MIT | Updated 2026-12-09
- **Target:** *Resident Evil 7: Biohazard* (x86-64, DX11)
- **Nilai tambah:** Satu keluarga struktur dengan `zwaetschge` (`android/`, `gfx/`, `host/`, `jit/`, `port/`, `runtime/`, `tools/`), menambahkan **switchable DXVK `1.9.2` / `2.6.9-gplall`**, **Android ADPF** (Dynamic Performance Framework untuk kontrol thermal), dan mode **AOT-first**. Sangat bagus sebagai referensi tambahan jika game target butuh fitur DXVK 2.x (mis. Graphics Pipeline Library) sambil tetap menjaga fallback DXVK 1.9.2 untuk GPU Mali/Adreno lama.

### 1.3 `zwaetschge/watch-dogs-android`
- **Repo:** <https://github.com/zwaetschge/watch-dogs-android>
- **Status GitHub:** 25 stars | C + Rust | MIT | Updated 2026-12-12
- **Target:** *Watch_Dogs* (x86-64, DX11)
- **Nilai tambah:** Menunjukkan pola bagaimana runtime `zwaetschge` diadaptasi dari RE Engine ke engine lain (Disrupt Engine / Ubisoft).

### 1.4 `Rinto02/rise-of-the-tomb-raider-android-aot` (Base Awal User)
- **Repo:** <https://github.com/Rinto02/rise-of-the-tomb-raider-android-aot>
- **Status GitHub:** 22 stars | C + Rust (`rottr-jit`) | MIT | Updated 2026-12-17
- **Stack terverifikasi (`jit/Cargo.toml`, `jit/src/bin/aot_compile.rs`, `README.md`):**
  - `iced-x86 = 1.22`, `cranelift-codegen = 0.138`, `cranelift-frontend = 0.138`, DXVK-Native `1.9.2b`.
  - Diadaptasi dari `zwaetschge/resident-evil-2-android` (lewat port Shadow of the Tomb Raider).
  - Meng-harvest 72.050 fungsi `.pdata` dari `ROTTR.exe` (zero AVX, SSE2/XMM only) dan mem-precompile AOT lalu mengunci cache (`locked=1`, tanpa Lazy-JIT fallback di runtime).
- **Status jujur (dari `port/RECOMP_STATUS.md`):** *Boot/menu/gameplay NOT yet device-verified.*

### 1.5 `microlift/microlift` (Lifter Modular Rust → Cranelift IR)
- **Repo:** <https://github.com/microlift/microlift>
- **Status GitHub:** 44 stars | Rust | GPL-3.0 | Updated 2026-12-16
- **Arsitektur terverifikasi (`README.md`):**
  - Crate Rust khusus untuk mengangkat `x86-64` (matang: SSE sampai SSE4.2, AES-NI, atomics, 80-bit x87 sebagai IR murni) dan `AArch64` (tahap awal) ke **Cranelift IR**, mendukung JIT (`CraneliftBackend`) maupun **AOT object code** (`ArtifactBackend`).
  - Memakai **fork Wasmtime/Cranelift khusus** dengan **wider register ABI untuk register pinning pada block linking** dan opcode `spin_hint` (`PAUSE` → `YIELD` di AArch64) — inovasi penting untuk mempercepat kode hasil Cranelift.
  - Menyertakan `testkit` dengan cross-check otomatis ke **Unicorn** (`--features unicorn-oracle`).
- **Keterbatasan:** Lisensi **GPL-3.0** dan hanya berupa CPU lifter (tanpa Win64 HLE / DXVK).

---

## Kelas 2: Static Recompiler ke Source Code C / C++ (Portable Native + Android NDK)

Jika tujuanmu bukan hanya ARM64 Android tetapi juga **porting ke C/C++** (agar bisa dikompilasi dengan Clang/LLVM `-O3` + LTO, di-debug seperti program normal, atau diganti sebagian fungsinya dengan kode C++ tulisan tangan), kelas ini adalah pilihan utama.

### 2.1 `sp00nznet/pcrecomp` (Toolbox Utama Ekosistem PC x86 → C)
- **Repo:** <https://github.com/sp00nznet/pcrecomp>
- **Bahasa:** Python (tools/lifter) + C (runtime)
- **Cakupan terverifikasi (`README.md`):**
  - Mendukung pipeline lengkap **16-bit DOS (MZ), 16-bit Windows (NE), 32-bit DOS extender (LE), 32-bit PE (`lift32` / `lift32_cpu`), hingga 64-bit PE (`lift64_cpu`)**.
  - Tools lengkap: analisis PE/delay-imports/DRM (SafeDisc/SecuROM), `disasm32`/`disasm64`, recovery RTTI & vtable C++, headless Ghidra/IDA script, differential tester (`difftest` via Unicorn untuk 32-bit, `difftest64` untuk 64-bit).
  - Runtime: `recomp32` (global registers — sangat cepat tapi single-context), `recomp32_cpu` (reentrant CPU struct, multi-thread friendly), `recomp64_cpu` (dengan guest C++ EH), `win32hle` (implementasi Win32 pada POSIX/SDL2), dan mode `hybrid` (boundary antara kode lifted dan library native).
- **Bukti lapangan di Android ARM64:** Dipakai (dengan patch per-game) sebagai basis untuk port Android yang sudah playable seperti **`codepdbh/nfsmwpc-recompiled`** (189★, *NFS Most Wanted 2005* — 41.262 fungsi x86 → C, Android ARM64 & ARMv7, playable di S25 Ultra dan Redmi Note 8), `nfsu2-recompiled`, `nfsu1-recompiled`, dan **`mininxd/NFSU2-Revived-Android`** (107★).
- **Catatan performa:** Di `cmake/pcrecomp_gen.cmake`, default build dev sering menonaktifkan optimasi agar compile cepat; saat release Android NDK, mengaktifkan optimasi Clang (`-O2`/`-O3` + selective LTO) dan tuning guest thread yield (seperti di `nfsmwpc-recompiled` v0.1.6 yang menaikkan FPS ~30% di Redmi Note 8) berdampak besar.

### 2.2 `JTM-rootstorm/SwARc` & `Awis13/x86recomp` (Scaffold C++ Multi-Arsitektur Berbasis Zydis)
- **Repo:**
  - <https://github.com/JTM-rootstorm/SwARc> (36 stars | C++ | MIT | Updated 2026-11-18)
  - <https://github.com/Awis13/x86recomp> (4 stars | C++ | MIT | Updated 2026-12-17)
- **Hubungan:** Keduanya berasal dari desain/arsitektur yang sama (`ARCHITECTURE.md` identik di fondasi x86-nya; `SwARc` adalah versi multi-arch yang memperluas `x86recomp` dengan core PowerPC/Xbox 360, AArch64/Switch, dan platform PS4/Orbis).
- **Arsitektur terverifikasi (`README.md` & `ARCHITECTURE.md`):**
  - Lifter C++ memakai **Zydis** (input CFG dari Ghidra `functions.tsv` + jump tables) → emit **C++ per basic block** untuk `x86-32` dan `x86-64` (SSE3–SSE4.2, POPCNT, LZCNT, AES, AVX lifting).
  - Guest 32-bit berjalan di dalam **4 GiB guest arena** pada host 64-bit (`base + guest_addr` — satu instruksi add+load di ARM64 maupun x86-64).
  - **HLE kaya & bersih:** Win32 pada POSIX + **SDL3**, **SDL_GPU** (Vulkan/Metal) & **DXVK-Native** (D3D9), shader translator HLSL/D3D9 SM1–3 → GLSL, Miles Sound System (EAX 1–3), Bink, DDraw/D3D7/D3D9, DirectInput/XInput, serta binding **native MSVC CRT** (`recomp_msvc_crt`).
  - Dirancang sebagai *scaffold*: setiap fungsi hasil lift bisa diganti satu per satu dengan C++ tulisan tangan berdasarkan alamat VA.
- **Peringatan performa:** `x87.cpp` dan `sse.cpp` memakai **Berkeley SoftFloat** untuk akurasi bit-exact 80-bit x87 dan aturan NaN x86. Sangat presisi untuk akurasi/diffing, **tetapi lambat untuk game 3D berat di Android kecuali diganti fast-path IEEE-754/NEON**. Selain itu target utamanya saat ini Linux x86-64 & macOS Apple Silicon (ARM64), jadi masih perlu glue Android NDK/APK jika menarget Android.

### 2.3 `M-HT/SR` (Static Recompiler Klasik Teruji Lama)
- **Repo:** <https://github.com/M-HT/SR>
- **Status GitHub:** 450 stars | C / Assembly | Updated 2026-08-27
- **Arsitektur:** Proyek jangka panjang yang terbukti berhasil men-static-recompile game DOS & Windows awal (*Albion*, *X-COM 1 & 2*, *Warcraft*, *Septerra Core*, *Battle Isle 3*) ke Linux/Windows **x86 dan ARM** melalui intermediate representation `llasm` → C/ARM.
- **Cocok untuk:** Game 32-bit x86 era 1994–2002 (DOS/Win9x). Kurang cocok untuk game modern DX9/DX11 x86-64.

### 2.4 Referensi Port x86-to-C Android Nyata (Sangat Berharga untuk Dipelajari Runtime-nya)
Proyek-proyek berikut spesifik per game, tetapi `tools/` (lifter) dan `runtime/` (Win32/D3D9/DXVK/GLES3 Android) mereka adalah tambang emas untuk ditiru:

| Repo | Stars | Target Game & API | Lifter / Pendekatan | Runtime Android |
|---|---|---|---|---|
| [`ttom795/Skyrim_Android`](https://github.com/ttom795/Skyrim_Android) | 589 | *Skyrim (2011)*, x86-32, DX9 (`TESV.exe` + 3 DLL) | Python lifter (`tools/lift.py`, Capstone + `pefile` + Unicorn difftest) → C, ARM acquire/release | Patched `dxvk-native` 1.9.2b (D3D9→Vulkan 1.1) + SDL2 + XAudio2→SDL2 |
| [`codepdbh/nfsmwpc-recompiled`](https://github.com/codepdbh/nfsmwpc-recompiled) | 189 | *NFS Most Wanted (2005)*, x86-32, DX9 | `sp00nznet/pcrecomp` (patched) → C (41k fungsi) | Win32 HLE + DXVK + Turnip/System Vulkan (ARM64 & ARMv7) |
| [`PedroCavalcanti-coder/RE5-SteamVersion-RecompAndroid`](https://github.com/PedroCavalcanti-coder/RE5-SteamVersion-RecompAndroid) | — | *Resident Evil 5: Gold Edition*, x86-32, DX9 (`re5dx9.clean.exe`) | `sp00nznet/pcrecomp` + arsitektur `nfsu2-recompiled` → C; **RE5Builder** di PC / on-device (~35 MB zip hasil lift) | Win32 HLE + **renderer Vulkan 1.1 native (`vk2`, klaim sampai ~2x FPS vs DXVK di v0.1, Galaxy A54 Mali-G68 45/32 fps + FSR 1.0)** + fallback DXVK |
| [`mininxd/NFSU2-Revived-Android`](https://github.com/mininxd/NFSU2-Revived-Android) | 107 | *NFS Underground 2*, x86-32, DX9 | Pipeline `.recomp.json` x86 → C99 | DXVK-Native + Android launcher |
| [`VinTeRuS/mafia2-re`](https://github.com/VinTeRuS/mafia2-re) | 93 | *Mafia II (2010)*, x86-32, DX9 + PhysX 2.8.3/APEX | Static x86 → C (22 MB exe + PhysX) | Custom Win32/D3D9 + SDL2 + dual DXVK (1.9.2 & 2.x) + Turnip/PanVK (~35 fps avg benchmark di Pixel 6 Mali-G78) |
| [`phys-winner/pc_decomp_bs1`](https://github.com/phys-winner/pc_decomp_bs1) / [`pc_decomp_frstp`](https://github.com/phys-winner/pc_decomp_frstp) | 79 / 14 | *BioShock Classic* (DX10) / *Frostpunk* | Static recompilation | Custom Android host + Turnip/PanVK/DXVK |
| [`eendor/battle-realms-recomp`](https://github.com/eendor/battle-realms-recomp) | 31 | *Battle Realms: Zen Edition*, x86-32, DX9 | Static x86 → C | Custom Win32/COM + **D3D9 langsung ke OpenGL ES 3** (bukan DXVK!) + OpenSL ES — ringan bahkan di Helio G95 / Mali-G76 |
| [`Plastiquewind/BatmanArkhamOriginsRecomp`](https://github.com/Plastiquewind/BatmanArkhamOriginsRecomp) | 19 | *Batman: Arkham Origins*, x86-32, DX9 | Static x86 → C | Win32/D3D9 host + DXVK on Turnip |
| [`resterle/ddg-recomp`](https://github.com/resterle/ddg-recomp) | 8 | *Densha de GO! FINAL (2004)*, x86-32, DX8 | Static x86 → C | SDL3 + Vulkan/OpenGL (Linux/macOS/ARM handheld) |

---

## Kelas 3: Binary Lifter ke LLVM IR (Potensi Codegen ARM64 Tertinggi)

Alat di kelas ini menerjemahkan instruksi `x86`/`x86-64` langsung ke **LLVM IR**, sehingga kamu bisa menjalankan seluruh pipeline optimasi LLVM (`opt -O3`, dead-flag elimination, auto-vectorization, inlining, register allocation) lalu meng-compile menjadi object file **ARM64** (`.o`/`.so`).

### 3.1 `aengelke/rellume`
- **Repo:** <https://github.com/aengelke/rellume>
- **Status GitHub:** 526 stars | C++ | LGPL-2.1 | Updated 2026-09-10
- **Kekuatan:** Dirancang khusus untuk menghasilkan **LLVM IR yang bersih dan berkinerja tinggi** dari machine code `x86-64` (menggunakan `fadec` decoder ultra-cepat, SSA register mapping yang agresif agar LLVM mudah mengoptimasi flag & register). Cocok dipakai baik untuk AOT maupun JIT (seperti di proyek kembarnya, `aengelke/instrew`, 294★).
- **Keterbatasan:** Fokus pada Linux/ELF dan hanya berupa library lifter; kamu harus membangun sendiri PE loader, Win64 SEH/HLE, dan DXVK runtime.

### 3.2 `lifting-bits/remill` (+ `lifting-bits/mcsema`)
- **Repo:** <https://github.com/lifting-bits/remill> / <https://github.com/lifting-bits/mcsema> (Trail of Bits, Apache-2.0)
- **Kekuatan:** Semantik instruksi `x86` / `amd64` (termasuk SIMD/SSE/AVX) sangat lengkap dan teruji secara formal. Beberapa proyek eksperimental porting game x86 ke Apple Silicon ARM64 memakai Remill sebagai lifter ke LLVM bitcode lalu di-compile Clang ke ARM64.
- **Keterbatasan:** IR hasil Remill cukup berat (menuntut pass optimasi LLVM tambahan untuk menghilangkan overhead state struct dan flag). `mcsema` untuk whole-binary lifting sering kesulitan pada binary C++ game komersial yang punya jump table padat dan exception handling kompleks tanpa patching manual.

### 3.3 `revng/revng`
- **Repo:** <https://github.com/revng/revng>
- **Kekuatan:** Framework static binary translation (SBT) lengkap (berbasis QEMU TCG → LLVM IR) yang mendukung translasi lintas-arsitektur termasuk `x86-64 → AArch64`, plus dekompilasi ke C.
- **Keterbatasan:** Lebih difokuskan ke ELF Linux dan analisis binary; mengadaptasinya untuk game Windows PE + DirectX butuh banyak glue runtime, dan overhead TCG-to-LLVM + indirect branch dispatch perlu banyak tuning untuk beban real-time 60 fps.

### 3.4 `microsoft/llvm-mctoll`
- **Repo:** <https://github.com/microsoft/llvm-mctoll>
- **Status untuk game:** **Tidak direkomendasikan** untuk game PC komersial — dokumentasinya sendiri mencatat bahwa binary C++ kompleks, exception handling, dan Windows PE sebagian besar tidak didukung penuh.

---

## Kelas 4: Production Userland Dynarec + Disk Cache / AOT (Pembanding Kecepatan)

Meskipun secara teknis ini adalah *dynamic binary translator* (bukan porting ke C++), perkembangan **2025–2026** menambahkan **persistent disk code cache & AOT prebuild**, menjadikannya tolok ukur kecepatan nyata di ARM64.

### 4.1 `FEX-Emu/FEX` (`FEXCore` + `FEX_DISKCACHE` / `nikitaclicks/FEX-AOT`)
- **Repo:** <https://github.com/FEX-Emu/FEX> (8.542 stars | C++ | MIT | Updated 2026-12-17)
- **Kenapa kencang:** Emitter ARM64 hand-tuned khusus x86/x86-64 (tanpa perantara C atau LLVM yang lambat saat kompilasi), optimasi vector/SIMD berat, SMC tracking cepat, dan **JIT Disk Cache (`FEX_DISKCACHE=1`, mulai FEX 2609+)** yang sudah diintegrasikan ke Proton Experimental ARM untuk memangkas stutter 1% low. Fork eksperimental seperti `nikitaclicks/FEX-AOT` juga mengeksplorasi prebuild cache statis.
- **Trade-off:** Membutuhkan environment Wine/Proton/Linux userland (tidak menghasilkan source C++ atau APK standalone ringan tanpa container, meski dipakai di proyek seperti `GameNative` dan `AndreRH/hangover`).

### 4.2 `ptitSeb/box64` (`DynaCache`)
- **Repo:** <https://github.com/ptitSeb/box64> (5.753 stars | C | MIT | Updated 2026-12-16)
- **Kenapa kencang:** Selain dynarec ARM64 yang matang, keunggulannya adalah **native library wrapping** (panggilan ke library sistem seperti OpenGL/Vulkan/SDL/libc bisa langsung lompat ke library ARM64 native tanpa menerjemahkan isi library-nya), ditambah **`DynaCache`** (disk cache mulai 0.3.8+) untuk menghilangkan kompilasi ulang antar sesi.

### 4.3 `AndreRH/hangover` (Wine + ARM64EC / FEX / Box64)
- **Repo:** <https://github.com/AndreRH/hangover> (2.087 stars | LGPL-2.1 | Updated 2026-12-16)
- **Catatan arsitektur:** Dengan **Wine WoW64 / ARM64EC**, seluruh DLL Windows & lapisan DirectX/Vulkan berjalan sebagai **ARM64 native**, sementara hanya kode `.exe`/DLL milik game yang diterjemahkan oleh FEXCore atau Box64. Ini memberi gambaran seberapa cepat jalur hybrid jika tidak membutuhkan source C++.

---

## Kelas 5: Proyek yang Sering Tertukar (Bukan Base x86 PC)

Agar tidak salah ambil base saat browsing GitHub:
- **`kvse/dsr-native`** (294★): Static recompilation *Dark Souls Remastered*, tetapi **guest-nya versi Nintendo Switch (ARM64 → ARM64)**, bukan versi PC x86!
- **`ZailoxTT/ZettaBridge` & `dima-xd/armbat`**: Translator **ARM32 → ARM64** khusus menjalankan APK Android 32-bit lama di HP Android 64-bit-only, bukan untuk game PC x86.
- **`N64Recomp` / `XenonRecomp` / `PS2Recomp`**: Sangat bagus sebagai referensi *desain arsitektur* static recompilation (MIPS/PowerPC → C++), tetapi tidak bisa dipakai langsung untuk binary x86/x86-64.
- **`muzarski/x86-to-arm64-binary-converter` & `UnmappedStack/vodka`**: Eksperimen edukasi/assembly-level (`.o` / `ET_REL`), belum siap untuk binary game PE penuh.
