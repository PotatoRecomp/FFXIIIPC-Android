# Playbook Memulai Porting Game PC ke C++ / ARM64 Android

Sebelum menulis kode atau meng-clone base apa pun, lakukan **Binary Census** terlebih dahulu terhadap `.exe` dan DLL target game. Keputusan memilih base yang salah di hari pertama bisa membuang berminggu-minggu kerja.

---

## Tahap 1: Binary Census (Wajib Sebelum Memilih Base)

Periksa binary PC target (misalnya memakai `dumpbin`, `pefile`, `Detect It Easy`, atau `tools/pe/pe_analyze.py` dari `sp00nznet/pcrecomp`):

1. **Arsitektur PE:**
   - `PE32` (`x86` 32-bit, magic `0x010B`) → **tidak punya `.pdata`**, fungsi harus ditemukan lewat recursive disassembly + jump tables + RTTI/vtable/Ghidra.
   - `PE32+` (`x86-64` 64-bit, magic `0x020B`) → **punya tabel `.pdata`**, sehingga batas mayoritas fungsi bisa langsung dipanen otomatis.
2. **DRM / Packer / Anti-Tamper:**
   - Cek apakah ada **Denuvo**, **VMProtect**, **Themida**, **SafeDisc**, **SecuROM**, atau **SteamStub**.
   - Binary yang masih ter-pack/terenkripsi tidak bisa di-lift statis sebelum unpacked (atau ditangani khusus seperti OEP SteamStub).
3. **Ekstensi Instruksi CPU:**
   - Cek pemakaian **x87 FPU**, **SSE/SSE2/SSE4.2**, **AVX/AVX2**, **FMA**, **AES-NI**, **BMI**.
   - Game x86-32 lama banyak memakai x87 80-bit; game x86-64 modern memakai SSE2–SSE4.2 dan kadang AVX (pastikan lifter yang dipilih mendukung instruksi yang dipakai game!).
4. **Graphics API & Shader Model:**
   - **D3D7 / D3D8 / OpenGL 1.x** → `SwARc`/`x86recomp` (SDL_GPU) atau wrapper custom GLES3/Vulkan.
   - **D3D9** → `DXVK-Native` (`1.9.2b` untuk kompatibilitas Mali/Adreno luas; `2.x` untuk GPU modern) **atau** translator langsung D3D9 → OpenGL ES 3 (seperti `eendor/battle-realms-recomp`) untuk perangkat low/mid-range.
   - **D3D11** → `DXVK-Native` (dengan patch mobile TBDR seperti `zwaetschge/resident-evil-2-android` / `XHYN-PH/project-biohazard`).
   - **D3D12** → Jauh lebih berat di mobile (butuh `vkd3d-proton` + fitur Vulkan 1.3 lengkap); jika game punya mode DX11 (seperti *RE2* dan *ROTTR*), **selalu paksa DX11**.
5. **Jumlah Fungsi & Daftar Import DLL:**
   - Catat jumlah fungsi, total DLL import, dan middleware (Bink, Miles, FMOD, Wwise, PhysX, Steamworks, XAudio2, DirectInput/XInput).
   - Makin banyak middleware yang sudah punya HLE di base pilihanmu, makin cepat mencapai *first frame*.

---

## Tahap 2: Pohon Keputusan Memilih Base

```text
Game target adalah...
│
├── 32-bit x86 (PE32)
│   ├── Ingin cepat jalan di Android ARM64 (D3D9 + Win32 HLE + C + Clang NDK)?
│   │   └── Mulai dari: sp00nznet/pcrecomp
│   │       Referensi Android NDK/DXVK: codepdbh/nfsmwpc-recompiled, ttom795/Skyrim_Android, VinTeRuS/mafia2-re
│   │       Referensi Android GLES3 ringan: eendor/battle-realms-recomp
│   │
│   └── Ingin scaffold C++ modern & bersih untuk pelan-pelan dekompilasi ke C++ (Linux/macOS/Android)?
│       └── Mulai dari: JTM-rootstorm/SwARc (atau Awis13/x86recomp)
│           *Catatan: siapkan fast-path FP/NEON untuk mengganti SoftFloat di jalur panas jika target HP.
│
└── 64-bit x86-64 (PE32+)
    ├── Target utama: APK Android ARM64 (DX11, clean-room, cepat boot)?
    │   └── Mulai dari: zwaetschge/resident-evil-2-android (MIT)
    │       Ambil referensi ADPF & dual-DXVK dari: XHYN-PH/project-biohazard (MIT)
    │       *Hindari memulai dari Rinto02 (masih pre-boot-test & tanpa Lazy-JIT fallback).
    │
    ├── Target utama: Eksperimen compiler AOT tercepat (LLVM IR → ARM64) / custom lifter?
    │   └── Lifter: aengelke/rellume (LLVM IR, LGPL-2.1) atau microlift/microlift (Cranelift fork, GPL-3.0)
    │       Runtime Win64/DXVK: ambil pola HLE + TBDR dari zwaetschge/resident-evil-2-android (MIT)
    │
    └── Tidak butuh source C++ atau APK standalone, cuma ingin benchmark/playable tercepat?
        └── Gunakan: FEX-Emu/FEX (FEX_DISKCACHE=1) atau ptitSeb/box64 (DynaCache) + Wine/Hangover
```

---

## Tahap 3: Milestone Porting yang Terukur

Jangan langsung mencoba membuat APK full-featured di hari pertama. Ikuti urutan milestone yang terbukti berhasil di proyek-proyek nyata (`nfsmwpc-recompiled`, `zwaetschge`, `Skyrim_Android`):

1. **M0 — Census & Unpack:** Catat SHA-256 binary target, arsitektur, semua import DLL, jumlah fungsi, dan cek ekstensi SIMD/AVX.
2. **M1 — Differential Test Lifter:** Pastikan instruksi x86/x64 yang dipakai game lolos uji banding terhadap **Unicorn** atau host CPU (seperti `difftest` di `pcrecomp` atau `unicorn-oracle` di `microlift`). Jangan lanjut sebelum bug flag/SIMD dasar beres.
3. **M2 — Host Validation Build (PC Linux/Windows dulu):** Jalankan binary hasil lift/recomp di PC host terlebih dahulu (`host/` di `zwaetschge` atau host build di `pcrecomp`) sampai melewati entry point, CRT init, dan inisialisasi file/config. Debug di PC 10x lebih cepat daripada `adb logcat`.
4. **M3 — Win32/Win64 HLE Minimal + First `Present()`:** Implementasikan stub/HLE hanya untuk import yang benar-benar dipanggil sampai frame pertama muncul (logo/menu).
5. **M4 — Bring-up Android ARM64 & Driver Vulkan:** Port ke Android NDK + `libadrenotools` (Turnip + System Vulkan), aktifkan pipeline cache & TBDR flush.
6. **M5 — Profiling & Optimasi Kecepatan Nyata:**
   - Ukur dengan `simpleperf` / `Perfetto` / GPU counter di perangkat nyata.
   - Bereskan dulu: (1) busy-spin `Sleep(0)`, (2) syscall sync/EH, (3) TBDR render-pass split, (4) baru optimasi hot function CPU (ganti 10–30 fungsi terpanas dengan C++ NEON atau LLVM AOT).
