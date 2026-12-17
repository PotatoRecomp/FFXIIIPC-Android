# HANDOFF — Final Fantasy XIII Static Recompilation Port (`ff13-recomp`)

> Tanggal handoff: **2026-12-17**  
> Dimigrasikan dari workspace riset lama (`D:\Data\Vscode\notyet`) agar proyek FF13 berdiri bersih di `D:\Data\Vscode\ff13-recomp`.

---

## 1. Permintaan & Target Proyek
- **Tujuan:** Mem-porting **Final Fantasy XIII (PC)** (`ffxiiiimg.exe`) ke **C/C++ native** dan target akhir **Android ARM64 (APK)** lewat static x86-32 → C recompilation + Win32/D3D9/XAudio2/DInput8/Bink HLE.
- **Strategi:** Fokus 1 game saja (bukan framework generik). Ikuti urutan milestone terukur: **M1** (function discovery + lift + difftest) → **M2** (Host validation build di Windows sampai lolos CRT init & masuk `Direct3DCreate9`) → **M3** (First `Present()` + title screen/gameplay di Host) → **M4** (Android ARM64 NDK + DXVK-Native Vulkan + optimasi).

---

## 2. Fakta Terukur (M0 Binary Census — Read-Only)
Laporan lengkap ada di [`docs/ff13-census.md`](docs/ff13-census.md).

- **Target Binary:** `D:\[[ Game Instal ]]\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe`
  - **JANGAN pakai** `untouched.exe` di folder yang sama (masih terbungkus `.bind` SteamStub, entropi `.text` `8.00`).
  - **SHA-256:** `0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75`
  - **Ukuran Disk / Image:** `34.99 MB` (`36,687,360` B) / `36.54 MB` (`38,313,984` B)
  - **Arsitektur & Linker:** `PE32` (`x86` 32-bit, `0x014C`/`0x010B`), MSVC 9.0 (VS 2008), **CRT linked statis**.
  - **ImageBase & Entry:** Fixed `0x00400000` (`ASLR=False`, `BaseReloc=0`, `TLS callbacks=[]`), `EntryRVA = 0x00C13B3C` (VA `0x01013B3C` di `.text`, prologue standar `__security_init_cookie` + `__tmainCRTStartup`).
  - **Sections:** `.text` `12.57 MB` (entropi `6.30`, bersih/unpacked), `.rdata` `22.04 MB` (mengandung `124` shader `vs_3_0`, `180` shader `ps_3_0`, `3` `ps_2_0`), `.data` `0.29 MB` (+ ~1.6 MB `.bss`), `.tls` kosong, `.rsrc` `0.09 MB`.
  - **Engine & Aset:** Crystal Tools (`ffxiii.pdb`), total instalasi `29.11 GB` (`20.36 GB` `.wmp` Bink2 video + `8.61 GB` `white_*.win32.bin` + `697.64 MB` `.sdat`).
- **Skala Fungsi & ISA (Capstone x86-32 sampling 1 MB / `253,035` instruksi + full `.text` scan):**
  - `32,486` plausible direct-called functions (`36,953` raw `E8` targets; `47,257` `CC CC` prologue boundaries).
  - **`0` AVX / FMA** (`VZEROUPPER = 0`), **`0` MSVC RTTI**, hanya **`5` SEH / `FS:[0]`** di seluruh `.text`.
  - Float/SIMD: **SSE1 `8.53%`**, **x87 `1.12%`**, **SSE2 `0.41%`**, **MMX `0.02%`**. `CPUID = 9`, `RDTSC = 6`.
- **Import Surface (Sangat Tipis — 15 Static DLL / 271 Fungsi / 0 Delay-Load DLL):**
  - Win32 core: `KERNEL32` (135), `USER32` (52), `GDI32` (10), `WINMM` (6), `ole32` (6), `OLEAUT32` (5), `WS2_32` (11), `VERSION` (3), `SHELL32` (2), `ADVAPI32` (1), `IMM32` (1).
  - Grafis: `d3d9.dll` (3: `Direct3DCreate9`, `D3DPERF_BeginEvent`, `D3DPERF_EndEvent`) + `d3dx9_43.dll` (13 fungsi texture/surface/shader constant table/compile).
  - Video: `bink2w32.dll` (22 `_Bink*` — stub dulu di M2/M3).
  - Input: `DINPUT8.dll` (1: `DirectInput8Create`) + `USER32` keyboard/mouse (**0 XInput**).
  - Dynamic Load: `sgw.dll` (1 export `white_steam_init` → stub offline) dan `XAudio2_0.dll` (COM `CoCreateInstance` → XAudio2 HLE).
- **CLI flags terukur di `.rdata`:** `-FullScreenMode=Disable`, `-FullScreenMode=Force`, `-Width=`, `-Height=`, `-Shadow=`, `-MSAA=`, `-VoiceJPMode`, `-PadOnlyMode`, `-DecideButtonReverse`.
- **Catatan Quirk PC:** Di folder game ada proxy `d3d9.dll` (**FF13Fix**) dengan `FF13Fix.ini` (jangan di-recompile; pakai sebagai referensi quirk frame pacer 59.94 FPS & dynamic UI vertex buffer discard).

---

## 3. Asumsi & Yang Belum Terverifikasi
- Jumlah fungsi total termasuk indirect/vtable target belum dipanen penuh (baru estimasi `E8` dan `CC CC`).
- Daftar pasti fungsi `d3dx9_43.dll` dan CLSID COM `XAudio2` yang benar-benar dipanggil di boot path belum diukur runtime.
- Belum ada kode yang dikompilasi atau dijalankan terhadap build game nyata.

---

## 4. Struktur Folder & Referensi Lokal (`D:\Data\Vscode\ff13-recomp`)
- `AGENTS.md` — aturan kerja & format respons.
- `HANDOFF.md` — dokumen ini.
- `docs/ff13-census.md` — laporan M0 Binary Census lengkap.
- `docs/starting-playbook.md`, `docs/base-comparison.md`, `docs/performance-analysis.md` — referensi arsitektur & performa.
- `refs/pcrecomp/` — transpiler utama x86-32 → C + runtime Win32/Bink/DInput HLE (`sp00nznet/pcrecomp`).
- `refs/Skyrim_Android/` — referensi `d3d9_bridge.cpp`, `tools/gen_d3d9_bridge.py`, `runtime/xaudio2.c`, `runtime/dinput.c`, DXVK Android.
- `refs/mafia2-re/` — referensi `src/native/bink.cpp`, `src/native/d3d9.cpp`, `android/patches/dxvk19-native-android.patch`.
- `refs/nfsmwpc-recompiled/` — referensi `d3d9_bridge.cpp`, `audio_mixer.h`, `gamepad_input.h`.

### Toolchain Terverifikasi di PC Ini
- Visual Studio **2022** & **18** (`C:\Program Files (x86)\Microsoft Visual Studio`)
- `CMake`, `Ninja`, `Python 3.14` (dengan `capstone`), `Git`
- Android SDK + **NDK** + `adb` (`C:\Users\Administrator\AppData\Local\Android\Sdk`)

---

## 5. Status Build & Uji Saat Ini
- **Build:** Belum ada build proyek (`M0` selesai, siap masuk `M1`).
- **Uji terisolasi:** Hanya skrip census PE & disassembler Capstone read-only pada `ffxiiiimg.exe` (`exit code 0`).
- **Verifikasi in-game:** Belum diverifikasi in-game.

---

## 6. Langkah Terverifikasi Berikutnya (M1)
1. Baca struktur CLI & alat PE/recomp di `refs/pcrecomp/` (terutama `tools/pe/` dan pipeline generator C).
2. Jalankan analyzer / function discovery `pcrecomp` terhadap `D:\[[ Game Instal ]]\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe` untuk menghasilkan peta fungsi, jump table, dan indirect call target.
3. Uji lift awal ke C serta jalankan differential test dasar `pcrecomp` pada instruksi yang dipakai `ffxiiiimg.exe`, lalu lanjut ke **M2** (Host validation build di Windows memakai MSVC/Clang-CL + CMake/Ninja).
