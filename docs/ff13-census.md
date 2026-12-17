# Binary Census & Bedah Teknis: Final Fantasy XIII (PC)

> Tanggal inspeksi: **2026-12-17** (read-only pada instalasi lokal)  
> Target utama: `D:\[[ Game Instal ]]\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe`

---

## 1. Identitas Binary & Instalasi

| Properti | Nilai Terukur |
|---|---|
| **File Target** | `white_data\prog\win\bin\ffxiiiimg.exe` |
| **Ukuran Disk** | `36,687,360` bytes (**34.99 MB**) |
| **SizeOfImage** | `38,313,984` bytes (**36.54 MB**) |
| **SHA-256** | `0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75` |
| **Arsitektur** | `PE32` (`x86` 32-bit, `Machine = 0x014C`, `Magic = 0x010B`) |
| **Toolchain / Linker** | MSVC 9.0 (Visual Studio 2008, `Linker = 9.0`, CRT **statically linked**) |
| **PE TimeDateStamp** | `0x545C8A57` (**2014-11-07 09:01:11 UTC**) |
| **ImageBase & Reloc** | `0x00400000` tetap (`ASLR = False`, `DEP = False`, `BaseReloc = 0`) |
| **Engine & PDB** | **Crystal Tools** (`C:\project\tredi-white\white\build\win\ffxiii-WIN32-Release\ffxiii.pdb`) |
| **Ukuran Total Instalasi** | **29.11 GB** (`365` file): `20.36 GB` video Bink2 (`.wmp`, 54 file) + `8.61 GB` arsip game (`white_*.win32.bin`, 105 file) + `697.64 MB` `.sdat` |
| **File Pendamping di Folder** | `untouched.exe` (35.54 MB, masih ada `.bind` SteamStub), `d3d9.dll` (212 KB, proxy mod **FF13Fix** `D:\FF13Fix\Release\d3d9.pdb` + `FF13Fix.ini`), `bink2w32.dll` (333 KB), `sgw.dll` (80 KB, wrapper Steam 1 export `white_steam_init`), `steam_api.dll` (emulator) |

---

## 2. Struktur PE & Status Proteksi (Bersih / Unpacked)

### 2.1 Tabel Section PE (`ffxiiiimg.exe`)

| Section | Virtual Address | Virtual Size | Raw Size (MB) | Flags | Entropi (Full / 256 KB) | Catatan |
|---|---:|---:|---:|:---:|---:|---|
| `.text` | `0x00001000` | `13,185,024` | `12.57 MB` | `XR-` | `6.30 / 6.17` | Kode native x86 bersih (unpacked) |
| `.rdata` | `0x00C94000` | `23,109,632` | `22.04 MB` | `-R-` | `6.63 / 5.84` | Data baca-saja, string Crystal Tools, tabel & shader SM3.0 tertanam |
| `.data` | `0x0229E000` | `1,916,928` | `0.29 MB` | `-RW` | `6.30 / 6.67` | Data global baca-tulis + `.bss` ~1.6 MB |
| `.tls` | `0x02472000` | `4,096` | `0.00 MB` | `-RW` | `0.00 / 0.00` | Kosong (`TLS callbacks = []`) |
| `.rsrc` | `0x02473000` | `91,668` | `0.09 MB` | `-R-` | `5.87 / 5.87` | Resource Windows |

### 2.2 Entry Point & Perbandingan dengan `untouched.exe`

- **Entry Point (`EntryRVA = 0x00C13B3C`, VA `0x01013B3C` di `.text`):**
  ```text
  E8 AF 24 01 00   ; call __security_init_cookie
  E9 78 FE FF FF   ; jmp  __tmainCRTStartup
  ```
  Prologue CRT standar MSVC 9.0 tanpa lapisan packer/VM.
- **Tidak ada `.bind`, tidak ada Denuvo, tidak ada TLS callback (`[]`), tidak ada ASLR/relokasi.** (Sebagai pembanding, `untouched.exe` di folder yang sama punya section `.bind` 0.56 MB dengan `EntryRVA = 0x0248A2EE` dan `.text` entropi `8.00` terenkripsi SteamStub — gunakan **`ffxiiiimg.exe`**, bukan `untouched.exe`.)
- **Isi `.rdata` 22.04 MB:** Mengandung **124 vertex shader `vs_3_0`** dan **180 pixel shader `ps_3_0`** (plus 3 `ps_2_0`) tertanam di blok `+0 MB` dan `+20 MB`, serta blok data terkompresi/tabel internal di `+2 MB..+6 MB` (entropi `7.47–7.99`).

---

## 3. Skala Fungsi, ISA CPU & Profil Exception

Diukur dengan scan seluruh `.text` (12.57 MB) + sampling disassembler **Capstone x86-32** (`16 × 64 KB = 1 MB`, `253,035` instruksi):

| Metrik | Nilai Terukur | Implikasi Porting |
|---|---:|---|
| **Target `E8` call langsung (plausible)** | **`32,486` fungsi** (`36,953` raw `E8` targets) | Skala ideal untuk `pcrecomp` (sekelas *RE5* / *NFS MW* / *Skyrim* 32-bit). |
| **Batas prologue bertanda `CC CC`** | `47,257` | Termasuk thunk/helper/virtual method yang dipanggil lewat vtable. |
| **MSVC RTTI (`.?AV...@@`)** | **`0`** | Dikompilasi dengan `/GR-` (tanpa RTTI). |
| **SEH / `FS:[0]` di seluruh `.text`** | **`5` buah** (`64 A1 00000000` / `64 FF 35 00000000`) | Hampir tanpa C++ exception handling; jauh lebih bersih dari game MSVC umumnya! |
| **AVX / AVX2 / FMA (`VZEROUPPER`)** | **`0`** | 100% aman untuk lifter x86-32 statis. |
| **SSE1 (`movss`, `movaps`, `mulps`, `shufps`, ...)** | **`8.53%`** dari sampel | Dominan scalar & vector float 128-bit → bisa dipetakan sangat cepat ke ARM64 NEON/FP. |
| **x87 FPU (`fld`, `fstp`, `fmul`, `fadd`, ...)** | **`1.12%`** dari sampel | Sangat sedikit dibanding game era 2000-an awal. |
| **SSE2 (`movq`, `movdqa`, `cvtss2sd`, ...)** | **`0.41%`** dari sampel | Ringan dan standar. |
| **MMX** | **`0.02%`** (45 instruksi di sampel) | Sangat minim. |
| **`CPUID` / `RDTSC` (seluruh `.text`)** | `9` / `6` | Mudah di-emulasi/HLE. |

---

## 4. Peta Permukaan Win32 & Middleware HLE (Sangat Kecil!)

Total import statis `ffxiiiimg.exe`: **15 DLL — `271` fungsi total**, **`0` delay-load DLL**, **CRT linked statis** (tidak ada `MSVCR*.dll` / `MSVCP*.dll`).

| Kategori | DLL & Jumlah Fungsi | Detail & Strategi Porting |
|---|---|---|
| **Win32 Core OS (199 fn)** | `KERNEL32.dll` (135), `USER32.dll` (52), `GDI32.dll` (10), `SHELL32.dll` (2), `ADVAPI32.dll` (1: `GetUserNameA`), `IMM32.dll` (1: `ImmAssociateContext`), `VERSION.dll` (3) | HLE Win32 standar (mayoritas sudah ada di `pcrecomp` + `RE5-SteamVersion-RecompAndroid` / `Skyrim_Android` / `nfsmwpc-recompiled`). |
| **Timing & COM (17 fn)** | `WINMM.dll` (6: `timeGetTime`, `timeBeginPeriod`, `timeSetEvent`, ...), `ole32.dll` (6: `CoCreateInstance`, ...), `OLEAUT32.dll` (5 ordinal) | `ole32.dll` dipakai untuk membuat objek **XAudio2** (`XAudio2_0.dll` / `XAudio2Create`). |
| **Jaringan (11 fn)** | `WS2_32.dll` (11 ordinal) | Stub offline / POSIX socket tipis. |
| **Grafis D3D9 (16 fn)** | `d3d9.dll` (3: `Direct3DCreate9`, `D3DPERF_BeginEvent`, `D3DPERF_EndEvent`), `d3dx9_43.dll` (13: `D3DXLoadSurfaceFromMemory`, `D3DXSaveSurfaceToFileInMemory`, `D3DXGetVertexShaderProfile`, `D3DXGetPixelShaderProfile`, `D3DXGetShaderConstantTable`, `D3DXCreateTextureFromFileInMemoryEx`, `D3DXCreateTexture`, `D3DXCreateVolumeTexture`, `D3DXCreateCubeTexture`, `D3DXLoadSurfaceFromSurface`, `D3DXLoadVolumeFromMemory`, `D3DXCompileShaderFromFileA`, `D3DXCompileShader`) | **D3D9 SM3.0 murni!** Di Android ARM64: **DXVK-Native D3D9 → Vulkan** via `d3d9_bridge` (pola `Skyrim_Android` / `RE5-SteamVersion-RecompAndroid` / `nfsmwpc-recompiled`), plus HLE 13 fungsi `d3dx9_43` (sebagian besar utilitas texture/surface/shader constant table). |
| **Video Bink2 (22 fn)** | `bink2w32.dll` (22 `_Bink*`: `_BinkOpen`, `_BinkOpenXAudio2`, `_BinkDoFrameAsync`, `_BinkRegisterFrameBuffers`, `_BinkNextFrame`, `_BinkWait`, `_BinkClose`, `_BinkSetIO`, ...) | Untuk **M2/M3 (first boot → title → gameplay)** bisa memakai **stub Bink** (skip video bersih, pola `pcrecomp/runtime/win32hle/bink.c` & `mafia2-re/src/native/bink.cpp`). Di milestone berikutnya, sambungkan ke FFmpeg `libavcodec` untuk memutar `.wmp` (Bink2) asli. |
| **Input (1 fn)** | `DINPUT8.dll` (1: `DirectInput8Create`) + `USER32` (`GetAsyncKeyState`, `PeekMessageA`) | Tidak ada import `XInput` sama sekali! Cukup HLE `DirectInput8` + keyboard/mouse → SDL2/Android Gamepad. |
| **Dynamic Load (`LoadLibraryA`)** | `sgw.dll` (1 export: `white_steam_init`), `XAudio2_0.dll` (COM/audio) | `sgw.dll` langsung di-stub sukses offline; `XAudio2` memakai HLE XAudio2 → SDL2/AAudio (referensi `Skyrim_Android/runtime/xaudio2.c`). |

### Argumen CLI Terukur di `.rdata` (Sangat Berguna untuk Bring-Up & Debug)
Ditemukan langsung di `.rdata` (biasanya dilewatkan oleh `FFXiiiLauncher.exe` ke `ffxiiiimg.exe`):
- `-FullScreenMode=Disable` / `-FullScreenMode=Force`
- `-Width=<px>` / `-Height=<px>`
- `-Shadow=<px>` / `-MSAA=<val>`
- `-VoiceJPMode` / `-PadOnlyMode` / `-DecideButtonReverse`

### Catatan Quirk PC dari `FF13Fix.ini` (Untuk Diantisipasi di Port)
Folder instalasi sudah berisi proxy mod `d3d9.dll` (**FF13Fix**) yang mendokumentasikan quirk bawaan engine PC:
- Frame pacer bawaan game suka stutter/terkunci di `59.94 FPS` (cutscene facial animation sensitif jika FPS > 60).
- Dynamic UI vertex buffer locking di D3D9 (perlu diperhatikan saat bridge ke DXVK agar tidak stall GPU).

---

## 5. Rekomendasi Base & Kesiapan Lingkungan Lokal

### 5.1 Base Terbaik dari `repos/` Lokal
Karena `ffxiiiimg.exe` adalah **PE32 x86 32-bit, clean unpacked, fixed base `0x00400000`, D3D9 SM3.0, ~32.5k fungsi, 0 AVX, 5 SEH**:
- **Pipeline Transpiler Utama:** [`repos/02-static-x86-to-c-cpp/pcrecomp`](../repos/02-static-x86-to-c-cpp/pcrecomp) (static x86-32 → C, dikompilasi penuh Clang/LLVM `-O3` + LTO).
- **Referensi HLE & Renderer Android siap pakai dari `repos/` lokal:**
  - **D3D9 Bridge + DXVK Android + XAudio2 HLE:** [`Skyrim_Android`](../repos/02-static-x86-to-c-cpp/Skyrim_Android) (`runtime/d3d9_bridge.cpp`, `tools/gen_d3d9_bridge.py`, `runtime/xaudio2.c`, `runtime/dinput.c`).
  - **Bink HLE & DXVK 1.9 Android patch:** [`mafia2-re`](../repos/02-static-x86-to-c-cpp/mafia2-re) (`src/native/bink.cpp`, `android/patches/dxvk19-native-android.patch`) dan `pcrecomp/runtime/win32hle/bink.c`.
  - **Struktur proyek `pcrecomp` skala ~30k fungsi + `vk2`/DXVK Android:** [`RE5-SteamVersion-RecompAndroid`](../repos/02-static-x86-to-c-cpp/RE5-SteamVersion-RecompAndroid) dan [`nfsmwpc-recompiled`](../repos/02-static-x86-to-c-cpp/nfsmwpc-recompiled).

### 5.2 Toolchain Terverifikasi di PC Ini
- **Build & Script:** `CMake`, `Ninja`, `Python 3.14` (dengan `capstone`), `Git`.
- **Host Compiler (Windows):** Visual Studio **2022** & **18** terpasang di `C:\Program Files (x86)\Microsoft Visual Studio` (tinggal pakai Developer Shell / `vcvarsall` untuk `cl`/`clang-cl`).
- **Android Target:** Android SDK + **NDK** + `adb` sudah terpasang di `C:\Users\Administrator\AppData\Local\Android\Sdk`.

---

## 6. Roadmap Milestone Porting FF13 (`ffxiii-recomp`)

1. **M1 — Function Discovery & Lifter Validation:** Jalankan analyzer `pcrecomp` pada `ffxiiiimg.exe` (discovery fungsi, jump tables, vtables, indirect calls) lalu pastikan `pcrecomp` bisa me-lift seluruh fungsi ke C tanpa error dan lolos differential test dasar.
2. **M2 — Host Validation Build (Windows x64/x86 dulu):** Kompilasi hasil lift di PC host dengan Win32 HLE minimal (`KERNEL32`, `USER32`, `sgw.dll` stub, `bink2w32.dll` stub) sampai melewati CRT init, membaca `white_data\sys\white_imgu.win32.bin`, dan memanggil `Direct3DCreate9`.
3. **M3 — First `Present()` di Host:** Sambungkan `d3d9_bridge` (native D3D9 di Windows dulu untuk validasi 1:1) + 13 fungsi `d3dx9_43` + `XAudio2` + `DInput8` sampai title screen & gameplay jalan stabil di host.
4. **M4 — Android ARM64 APK + DXVK-Native:** Pindahkan ke Android NDK (`arm64-v8a`, Clang `-O3`) dengan DXVK-Native (D3D9 → Vulkan) + SDL2/AAudio + gamepad/touch input, lalu optimasi hot function & Bink2 playback.
