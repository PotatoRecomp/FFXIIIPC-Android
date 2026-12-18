# ROADMAP & MAPPING — Final Fantasy XIII Static Recompilation (`ff13-recomp`)

> **Dokumen Tracking Bersama (User & Agent)**  
> **Target Binary:** `D:\[[ Game Instal ]]\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe`  
> **SHA-256:** `0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75`  
> **Arsitektur:** `PE32` (`x86` 32-bit), MSVC 9.0 (CRT static), Fixed `ImageBase = 0x00400000`, `EntryRVA = 0x00C13B3C` (`VA 0x01013B3C`), `BaseReloc = 0`, `TLS = []`  
> **Terakhir Diperbarui:** `2026-12-19`

---

## Cara Pakai & Konvensi Status

Gunakan legenda yang sama di seluruh dokumen ini agar progres selalu jujur antara analisis, build, tes terisolasi, dan verifikasi di game nyata:

- `[x]` **Selesai & Terverifikasi** (sertakan bukti: file, exit code, atau hasil observasi)
- `[~]` **Sedang Dikerjakan**
- `[ ]` **Belum Dikerjakan**
- `[!]` **Blocked / Butuh Keputusan atau Data Runtime**
- `UNKNOWN` **Belum Diukur** (dilarang menebak; wajib diukur pada binary/runtime nyata)

---

## 1. Dashboard Milestone Global

| ID | Milestone | Status | Fokus Utama | Exit Gate (Syarat Lulus) | Verifikasi Saat Ini |
|---|---|:-:|---|---|---|
| **M0** | Binary Census & Workspace Setup | `[x]` | Audit PE, ISA, import, shader, toolchain, migrasi workspace | `ff13-census.md`, `HANDOFF.md`, dan `refs/` siap dipakai | Verified statis (read-only, exit code `0`) |
| **M1** | Function Discovery, Lifter & Difftest | `[x]` | Pilih lifter `CPU *c`, panen semua fungsi/jump table/vtable, lift ke C, difftest | 0 unsupported opcode di jalur utama; difftest GPR/flags/SSE1/x87 lulus | **Lulus (`61,928` fn lifted, `0` real SSE2/user trap, `46/46` difftest x86-32 hardware, `clang-cl` exit `0`)** |
| **M2** | Host Validation Build (Windows) | `[x]` | Kompilasi C hasil lift + runtime Win32 minimal + diagnostics | Lolos CRT init, inisialisasi window/thread, mencapai `Direct3DCreate9` tanpa unresolved `ICALL` | **Lulus (`ff13_host.exe` `exit 0`, lolos CRT/`sgw.dll`/`IDxDiagProvider`/`D3DCAPS9`/MainWindow/8 worker thread → `Direct3DCreate9 #2` @ `0x00EB8D74`, `HOST_EXIT=0`)** |
| **M3** | Host Full Bring-Up (`Present()` → Gameplay) | `[x]` | Bridge D3D9 native Windows + `d3dx9_43` + XAudio2 + DInput8 | First `Present()`, Title Screen interaktif, masuk gameplay 3D + audio stabil di PC | **Lulus (`ff13_host.exe` `exit 0`, First `Present()` Square Enix logo → Title Screen interaktif + Settings + New Game → Chapter 1 3D Hanging Edge cutscene & live Manasvin Warmech battle 1280×720 @ ~57–60 FPS, 978 PS / 594 VS / 412 tex / 350.646 `DrawIndexedPrimitive`, XAudio2 2.7 `max_peak=32767`, `difftest 46/46`)** |
| **M4** | Android ARM64 Bring-Up (NDK + DXVK) | `[x]` | Cross-compile `arm64-v8a` + DXVK-Native Vulkan + SDL2/AAudio/Gamepad | APK terpasang via `adb`, First `Present()` & gameplay berjalan di perangkat Android | **Lulus (`ff13-recomp-debug.apk`, live 3D Chapter 1 Hanging Edge di `2209116AG` / Adreno 618 Vulkan, 4.290+ frame, 0 crash, `dut_arm64` 45/46)** |
| **M5** | Profiling, Optimasi & Bink2 Video | `[x]` | `simpleperf`, optimasi runtime/DXVK, hot-function NEON, Touch HUD, static recomp `bink2w32.dll` (`KB2i`) | Bottleneck utama terukur & turun di `simpleperf`, FPS Android naik signifikan, video Bink2 `KB2i` + audio jalan nyata | **Lulus (Title `9.7 → 58.1–59.8 FPS`, 3D Hanging Edge `21.6–24.8 FPS`, close-up berat `7.4 → 10.6–14.5 FPS`, `VkFramebuffer` cache + VB direct-map + `TIMESTAMP` query + `-Bsymbolic` + 7 NEON/`qsort` overrides, Bink2 `KB2i` `1280×736` 60 FPS + XAudio2 5.1, `difftest 46/46`)** |
| **M6** | Full Controls, Settings UI, Custom GPU Driver & Lossless Frame Generation (LSFG) | `[x]` | Full touch gamepad + layout editor, settings penuh (render/resolusi/DXVK/audio), `libadrenotools`/Turnip driver loader, `f_C77820`, dan Vulkan LSFG | UI settings & full touch controls berjalan mulus, custom Turnip driver + resolusi 540p aktif, LSFG berjalan stabil di Android | **Lulus (`0.6-m6`, Turnip T30 `HW_BC=1`, Bink2 `KB2i` 60 FPS di Android, 3D 540p `18.0–27.9 FPS`, LSFG 2x `3.1P` HUD terpisah, `TOTAL PSS 1.01 GB`, 0 crash)** |
| **M7** | Performance Deep-Dive, DXVK TBDR, AMD FSR 1.0, LSFG Pipeline, Raw Performance FX Toggles, Engine Pacer Unlock, 24 Hot Overrides, `dxvk-async`, Full PGO + ThinLTO & Beta Readiness | `[~]` | **Tracks 1–3:** DXVK TBDR, AMD FSR 1.0, LSFG 4-slot + `directNativePass` + FMV auto-bypass, 4 NEON overrides, Save `.dat`, lifecycle, thermal/ADPF; **Track 5 (Raw Performance):** 9 live engine FX toggles + sampler filter/LOD, `240p`, native `-MSAA=0`/`-Shadow=256..1024`, Audio Low-CPU/Silent, `f_FFFFB0`, 1-click presets; **Track 6 (PC Census + PGO + ThinLTO):** 65k-fn PC PGO census, engine `16.683 ms` frame-pacer unlock (`rt_wrap_E8D220`/`E8D460`/`822690`), 20 new bit-exact C/NEON/SSE2 `host_overrides` + `rt_wrap_BED460`, `D3d9StateCache` (`13k–20k` dedup/frame), flicker-free `dxvk-async`, full `-O2 + PGO + ThinLTO`; **Track 7 (Beta Readiness):** aturan CLEAN modular, migrasi `com.shiinobu.ff13` + `BetaGate` (`shiinobu/ff13-beta-android`), workspace Title-Case `/sdcard/FF13-Recomp[-Beta]/`, unified newest-first `Logs/ff13.log` + `LogShareProvider`, DOAX3S Portrait Launcher & 2-column Landscape Quick Menu, auto-pause native (`rt_d3d9_set_game_paused`), serta Top-Center 1 Hz integer Performance Overlay. *(Track 4 ditunda sesuai arahan user)* | Tracks 1–3 & 5–7 build bersih, `difftest 46/46`, live verifikasi performa & UX Beta di Redmi `2209116AG` | **Tracks 1–3 & 5–7 LULUS LIVE** (PC 3,400f `91.6s → 57.7s` `1.59×`; Android `240p Ultra Raw` PGO+ThinLTO cutscene **`32.0–44.4 FPS`**, full ATB battle **`27.4–32.0 FPS`**, field A/B pacer **`+54–60%`**; Track 7 `com.shiinobu.ff13`, DOAX3S UI, auto-pause `0` present, Performance Overlay & `shiinobu/ff13-beta-android` HTTP 200 terverifikasi live); **Track 4 ditunda** |

---

## 2. Peta Arsitektur & Pipeline Porting

```mermaid
flowchart LR
    A["ffxiiiimg.exe (PE32 x86-32, 34.99 MB)"] --> B["M1: Function Discovery (E8/E9, Jump Tables, VTables)"]
    B --> C["M1: Static Lifter -> C (CPU *c, Reentrant)"]
    C --> D["Lifted C Chunks + Dispatch Table + IAT Shims"]
    D --> E["Runtime HLE (Win32 / COM / DInput8 / XAudio2 / Bink2)"]
    E --> F["D3D9 + D3DX9_43 Bridge"]
    F --> G["M2/M3 Host: Windows Native D3D9 (Validasi 1:1)"]
    F --> H["M4/M5 Target: Android ARM64 + DXVK-Native (Vulkan)"]
```

### 2.1 Rencana Struktur Folder Proyek (`D:\Data\Vscode\ff13-recomp\`)

Folder yang sudah ada ditandai `(ada)`; sisanya dibuat bertahap mulai **M1**:

```text
D:\Data\Vscode\ff13-recomp\
├── RULES.md                   (ada) Aturan wajib proyek, standar folder, verifikasi, legal & Git
├── ARCHITECTURE.md            (ada) Standar arsitektur teknis, keputusan D1–D5 & kontrak portabilitas
├── CHANGELOG.md               (ada) Riwayat setiap perubahan proyek
├── HANDOFF.md                 (ada) Ringkasan status antar sesi
├── ROADMAP.md                 (ada) Dokumen planning & tracking milestone (M0–M7)
├── LICENSES/                  (ada) Notice pihak ketiga & lisensi upstream (Skyrim_Android, pcrecomp, SDL2, libadrenotools, lsfg-vk)
├── docs/                      (ada, git-ignored sementara) Catatan riset & census lokal
├── refs/                      (ada, git-ignored) pcrecomp/, Skyrim_Android/, mafia2-re/, nfsmwpc-recompiled/ (read-only)
├── config/                    (ada) ff13/{ff13_config.json, overrides.json}, reports/{discovery_summary,opcode_audit,lift_summary}.json
├── tools/                     (ada) paths.py, recomp/{pe_analyze,discover,audit_opcodes,lift,lift_bink2}.py, verify/difftest.py, build/
├── generated/                 (git-ignored) analysis/, lifted/, cache/, data/, logs/, packages/, runs/, tasks/
├── runtime/                   (ada) Host/Android runtime C11/C++20:
│   ├── cpu/                         CPU state struct, flags, x87, SSE1/SSE2, simulated TIB (FS:[0])
│   ├── loader/                      PE image mapper, stack, thread/TIB manager, VEH/signal crash, overrides & ICALL trace
│   ├── win32/                       KERNEL32, USER32, GDI32, WINMM, ADVAPI32, VERSION, SHELL32, IMM32, WS2_32
│   ├── com/                         ole32, OLEAUT32, XAudio2 HLE
│   ├── graphics/                    d3d9_bridge (Host D3D9 / Android DXVK-Native) + d3dx9_43 HLE
│   ├── input/                       DirectInput8 + keyboard/mouse -> SDL2 / Android Gamepad / Touch
│   ├── middleware/                  bink2w32 (static recompilation KB2i + 1-frame fallback) + sgw.dll offline stub
│   └── platform/                    SDL2 Vulkan/AAudio/Gamepad/Touch & JNI glue (com.shiinobu.ff13)
├── android/                   (ada) com.shiinobu.ff13 (Release/Beta/Test), DOAX3S Launcher/Quick Menu, BetaGate, FF13Log, DXVK patches, libadrenotools, FSR 1.0, LSFG
├── CMakeLists.txt             (ada) Build Host Windows (Ninja + Clang-CL + PGO/ThinLTO)
└── build/                     (git-ignored) win/, android/, android-native/, tests/{difftest,m1_check}/
```

---

## 3. Decision Log (Keputusan Arsitektur Kunci)

| ID | Topik | Status | Pilihan / Opsi | Alasan & Catatan Fakta |
|---|---|---|---|---|
| **D1** | Model Lifter x86-32 → C | `[DECIDED]` | **Dipilih:** basis `refs/Skyrim_Android/tools/lift.py` + `runtime/x86.h` (`CPU *c` + register/flags lokal + memori 4 GiB `MEM + addr`), ditambah handler `loop`/`jecxz` + referensi `pcrecomp` untuk `bink.c`/`recomp_trace.c` | Terverifikasi di **M1.1 & M1.4**: `pcrecomp/lift32_cpu.py` mengasumsikan host 32-bit (`*(uint32_t*)(uintptr_t)a`) dan tanpa `CPUID`/`RDTSC`. `Skyrim_Android/tools/lift.py` mendukung 64-bit Host & Android ARM64, multi-thread `__atomic_*` (`LOCK`/`cmpxchg`), `c->fs_base` TEB, dan lulus dry-run **`99.9876%`** (`3,389,957 / 3,390,376` instruksi, `0` exception) atas `ffxiiiimg.exe`. |
| **D2** | Model Memori Guest (32-bit VA di Host 64-bit) | `[DECIDED]` | Base-offset `g_mem_base` (alokasi window 4 GB / reservasi VA contiguous) dengan terjemahan `MEM32(va)` | Menjamin kode yang sama jalan di Windows x64 (Host M2/M3) dan Android ARM64 (M4/M5) tanpa bergantung pada peta alamat rendah OS. |
| **D3** | Strategi Grafis M2/M3 vs M4 | `[DECIDED]` | **M2/M3:** bridge ke native Windows `d3d9.dll` dulu → **M4:** ganti backend ke **DXVK-Native (D3D9 → Vulkan)** | Memisahkan bug lifter/HLE dari bug driver Vulkan/DXVK. Debug di PC Windows jauh lebih cepat. |
| **D4** | Penanganan Video Bink2 (`.wmp`, 20.36 GB) | `[DECIDED]` | **M2/M3/M4:** Stub `bink2w32.dll` (skip bersih) → **M5:** **Static recompilation `bink2w32.dll` (`0x04000000`, `659` fungsi, `0` trap)** + fallback 1-frame otomatis jika `white_data/movie/` tidak disalin ke Android | Format `.win32.wmp` FF13 adalah proprietary RAD Bink 2 (`KB2i`) yang tidak didukung FFmpeg; rekompilasi statis `bink2w32.dll` memecahkan dekode video + audio XAudio2 5.1 secara portabel di Windows x64 & Android ARM64! |
| **D5** | Binary & Proxy yang Dipakai | `[DECIDED]` | Target **hanya** `ffxiiiimg.exe` (SHA-256 terverifikasi). Abaikan `untouched.exe` (SteamStub `.bind`) dan `d3d9.dll` (FF13Fix) | Quirk dari `FF13Fix.ini` (frame pacer 59.94 FPS & dynamic UI VB discard) dijadikan referensi desain di M3/M5, bukan di-recompile. |

---

## 4. Peta Lengkap Permukaan HLE (15 Static DLL / 271 Fungsi + 2 Dynamic DLL)

Semua jumlah dan nama fungsi di bawah **diukur langsung** dari Import Directory `ffxiiiimg.exe` (0 delay-load DLL, CRT linked statis).

### 4.1 Ringkasan Modul HLE

| DLL | Jml Fn | Target Fase | Referensi Lokal Utama | Strategi Implementasi | Status |
|---|---:|:-:|---|---|:-:|
| `KERNEL32.dll` | 135 | **M2** | `refs/pcrecomp/runtime/win32hle/kernel32*.c`, `refs/Skyrim_Android/runtime/` | HLE penuh: memory (O(1) committed-page bitmap), file I/O, threading (128 slots), sync, TLS, locale, dynamic load, SEH | `[x]` |
| `USER32.dll` | 52 | **M2 / M3** | `refs/pcrecomp/runtime/win32hle/user32.c`, `refs/Skyrim_Android/runtime/user32.c` | Real Win32 `HWND`, non-blocking cross-thread window ops, guest message ring & `WndProc` dispatch, display/input | `[x]` |
| `bink2w32.dll` | 22 | **M2 (stub) → M5** | `tools/recomp/lift_bink2.py`, `runtime/middleware/bink2.c` | Static recompilation penuh `bink2w32.dll` (`659` fn, `0` trap, `KB2i` + XAudio2 5.1) + fallback 1-frame bersih jika `movie/` absen | `[x]` |
| `d3dx9_43.dll` | 13 | **M3** | `refs/Skyrim_Android/runtime/d3d9_bridge.cpp`, `refs/nfsmwpc-recompiled/` | HLE 13 utilitas texture/surface/volume/SM3.0 `CTAB` (`ID3DXConstantTable`) dengan routing proxy `0xB00BEED0` | `[x]` |
| `WS2_32.dll` | 11 | **M2 (stub)** | `refs/pcrecomp/runtime/win32hle/wsock32.c` | Ter-resolve dari `SysWOW64`: `WSAStartup`, `socket`, `bind`, `connect`, `send`, `recv`, `closesocket`, `setsockopt`, `htons`, `htonl`, `inet_addr` — stub offline bersih | `[x]` |
| `GDI32.dll` | 10 | **M2 / M3** | `refs/pcrecomp/runtime/win32hle/gdi32.c` | Font/pen/text/stock object stub atau minimal (umumnya hanya debug/error UI) | `[x]` |
| `WINMM.dll` | 6 | **M2 / M3** | `refs/pcrecomp/runtime/win32hle/winmm.c` | `timeGetTime`, `timeBeginPeriod`/`EndPeriod`, `timeGetDevCaps`, `timeSetEvent`/`KillEvent` (high-res waitable timer thread) | `[x]` |
| `ole32.dll` | 6 | **M3** | `refs/pcrecomp/runtime/win32hle/ole32.c`, `refs/Skyrim_Android/runtime/xaudio2.c` | `CoInitialize*`/`CoUninitialize`/`CoCreateInstance`/`CoGetClassObject` → dispatch COM ke XAudio2 2.7 & `IDxDiagProvider` | `[x]` |
| `OLEAUT32.dll` | 5 | **M2 (stub)** | `refs/pcrecomp/runtime/win32hle/ole32.c` | Ter-resolve dari `SysWOW64`: `SysAllocString` (`#2`), `SysFreeString` (`#6`), `VariantInit` (`#8`), `VariantClear` (`#9`), `VariantChangeType` (`#12`) | `[x]` |
| `d3d9.dll` | 3 | **M2 (hook) → M3** | `refs/Skyrim_Android/tools/gen_d3d9_bridge.py`, `refs/Skyrim_Android/runtime/d3d9_bridge.cpp`, `refs/mafia2-re/src/native/d3d9.cpp` | `Direct3DCreate9` + 297-method / 15-interface COM vtable bridge + 5 struct marshallers + Crystal Tools `0xB00BEED0` unwrap | `[x]` |
| `VERSION.dll` | 3 | **M2 (stub)** | `refs/pcrecomp/runtime/win32hle/` | `GetFileVersionInfoSizeA`, `GetFileVersionInfoA`, `VerQueryValueA` | `[x]` |
| `SHELL32.dll` | 2 | **M2** | `refs/pcrecomp/runtime/win32hle/` | `SHGetFolderPathA` (arah ke `generated/data/saves`), `DragAcceptFiles` (no-op) | `[x]` |
| `ADVAPI32.dll` | 1 | **M2** | `refs/pcrecomp/runtime/win32hle/advapi32.c` | `GetUserNameA` (kembalikan nama user konstan) | `[x]` |
| `IMM32.dll` | 1 | **M2 (stub)** | — | `ImmAssociateContext` (return `0` / no-op) | `[x]` |
| `DINPUT8.dll` | 1 | **M3** | `refs/Skyrim_Android/runtime/dinput.c`, `refs/pcrecomp/runtime/win32hle/dinput.c` | `DirectInput8Create` + COM `IDirectInput8A` (11) / `IDirectInputDevice8A` (32) keyboard/mouse → SDL2/Android di M4 | `[x]` |
| `sgw.dll` *(dyn)* | 1 | **M2 (stub)** | — | Diload lewat `LoadLibraryA`; 1 export `white_steam_init` → objek `0x118` byte (12 vtable slots, `"english"`) | `[x]` |
| `XAudio2_7` *(dyn)* | COM | **M3** | `refs/Skyrim_Android/runtime/xaudio2.c`, `refs/nfsmwpc-recompiled/` | Dibuat via `CoGetClassObject`/`CoCreateInstance` (XAudio2 2.7 + AudioReverb + AudioVolumeMeter) → software mixer + WinMM `waveOut` (AAudio di M4) | `[x]` |

---

### 4.2 Checklist Detail Fungsi Kritis per Subsistem

#### A. Grafis (`d3d9.dll` — 3 fn & `d3dx9_43.dll` — 13 fn)
- [x] `d3d9.dll`: `Direct3DCreate9` (COM bridge `IDirect3D9` + `IDirect3DDevice9` + textures/surfaces/buffers/shaders/stateblocks)
- [x] `d3d9.dll`: `D3DPERF_BeginEvent`, `D3DPERF_EndEvent` (no-op return `0`)
- [x] `d3dx9_43.dll` — Texture & Surface Creation/Copy:
  - [x] `D3DXCreateTexture`
  - [x] `D3DXCreateVolumeTexture`
  - [x] `D3DXCreateCubeTexture`
  - [x] `D3DXCreateTextureFromFileInMemoryEx`
  - [x] `D3DXLoadSurfaceFromMemory`
  - [x] `D3DXLoadSurfaceFromSurface`
  - [x] `D3DXLoadVolumeFromMemory`
  - [x] `D3DXSaveSurfaceToFileInMemory`
- [x] `d3dx9_43.dll` — Shader & Constant Table:
  - [x] `D3DXGetVertexShaderProfile` (return `"vs_3_0"`)
  - [x] `D3DXGetPixelShaderProfile` (return `"ps_3_0"`)
  - [x] `D3DXGetShaderConstantTable` (parser bytecode SM3.0 CTAB — krusial untuk 124 `vs_3_0` + 180 `ps_3_0`!)
  - [x] `D3DXCompileShader`
  - [x] `D3DXCompileShaderFromFileA`

#### B. Video Bink2 (`bink2w32.dll` — 22 fn)
- [x] **Fase Stub (M2/M3/M4):** Semua 22 fungsi terhubung ke shim aman (video langsung selesai / tidak hang):
  - Core lifecycle: `_BinkOpen@8`, `_BinkClose@4`, `_BinkNextFrame@4`, `_BinkWait@4`, `_BinkShouldSkip@4`, `_BinkPause@8`, `_BinkGetRealtime@12`
  - Async & Frame Buffers: `_BinkStartAsyncThread@8`, `_BinkRequestStopAsyncThread@4`, `_BinkWaitStopAsyncThread@4`, `_BinkDoFrameAsync@12`, `_BinkDoFrameAsyncWait@8`, `_BinkGetFrameBuffersInfo@8`, `_BinkRegisterFrameBuffers@8`
  - Audio & I/O & Memory: `_BinkOpenXAudio2@4`, `_BinkSetSoundSystem@8`, `_BinkSetSoundTrack@8`, `_BinkSetSpeakerVolumes@20`, `_BinkSetIO@4`, `_BinkSetIOSize@4`, `_BinkSetMemory@8`, `_RADTimerRead@0`
- [x] **Fase Playback Nyata (M5+):** Rekompilasi statis `bink2w32.dll` (`659` fungsi, `0` trap, `KB2i` + XAudio2 5.1) pada Windows x64 & Android ARM64, dengan fallback 1-frame otomatis bila `White_Data/movie/` tidak ada.

#### C. Audio & COM (`ole32.dll` — 6 fn, `OLEAUT32.dll` — 5 ordinal, `XAudio2_7`)
- [x] `ole32.dll`: `CoInitialize`, `CoInitializeEx`, `CoUninitialize`, `CoCreateInstance`, `CoGetClassObject`, `CoSetProxyBlanket`
- [x] `OLEAUT32.dll`: Resolve & verifikasi arti ordinal `#2`, `#6`, `#8`, `#9`, `#12` (`SysAllocString`, `SysFreeString`, `VariantInit`, `VariantClear`, `VariantChangeType`)
- [x] `XAudio2`: Identifikasi CLSID/IID nyata (`XAudio2_7`) → implementasi `IXAudio2`, `IXAudio2MasteringVoice`, `IXAudio2SourceVoice` (MS-ADPCM/PCM/F32) + NEON 6ch mixer

#### D. Input (`DINPUT8.dll` — 1 fn + `USER32` input)
- [x] `DINPUT8.dll`: `DirectInput8Create` → COM `IDirectInput8A` (`EnumDevices`, `CreateDevice`) + `IDirectInputDevice8A` (`SetDataFormat`, `SetCooperativeLevel`, `Acquire`, `Poll`, `GetDeviceState`, `GetDeviceData`)
- [x] `USER32.dll` input: `GetAsyncKeyState`, `GetCursorPos`, `SetCursorPos`, `ScreenToClient`, `ShowCursor`, `ClipCursor`, `SetCapture`, `PeekMessageA`/`TranslateMessage`/`DispatchMessageA`

#### E. Win32 Core (`KERNEL32` — 135 fn, `USER32` — 52 fn, `WINMM` — 6 fn, `GDI32` — 10 fn, `WS2_32` — 11 ordinal, dll.)
- [x] **CRT & Process/Module (M2):** `GetCommandLineA`, `GetStartupInfoA`, `GetEnvironmentStrings*`/`FreeEnvironmentStrings*`, `SetEnvironmentVariableA`, `GetModuleHandleA/W`, `GetModuleFileNameA/W`, `LoadLibraryA/W`, `GetProcAddress`, `FreeLibrary`, `ExitProcess`, `TerminateProcess`, `GetCurrentProcess`, `GetCurrentProcessId`, `GetProcessAffinityMask`, `SetHandleCount`, `GetStdHandle`, `SetStdHandle`, `GetFileType`, `GetConsole*`, `WriteConsoleA/W`, `OutputDebugStringA`, `IsDebuggerPresent`, `GetSystemDirectoryA`
- [x] **Memory & Heap (M2):** `VirtualAlloc`, `VirtualFree`, `HeapCreate`, `GetProcessHeap`, `HeapAlloc`, `HeapReAlloc`, `HeapFree`, `HeapSize`, `LocalAlloc`, `LocalFree`, `GlobalLock`, `GlobalUnlock`, `GlobalMemoryStatus`, `GlobalMemoryStatusEx`, `IsBadReadPtr`
- [x] **File I/O & Memory-Mapped Files (M2):** `CreateFileA`, `ReadFile`, `WriteFile`, `SetFilePointer`, `SetFilePointerEx`, `SetEndOfFile`, `FlushFileBuffers`, `CloseHandle`, `DeleteFileA`, `CreateDirectoryA`, `GetFileAttributesA`, `GetFullPathNameA`, `GetCurrentDirectoryA`, `SetCurrentDirectoryA`, `FindFirstFileA`, `FindNextFileA`, `FindClose`, `GetFileTime`, `FileTimeToLocalFileTime`, `FileTimeToSystemTime`, `GetDiskFreeSpaceExA`, `GetDriveTypeA`, `CreateFileMappingA`, `MapViewOfFile`, `UnmapViewOfFile`
- [x] **Threading, Sync & TLS (M2):** `CreateThread`, `ExitThread`, `OpenThread`, `GetCurrentThread`, `GetCurrentThreadId`, `SetThreadPriority`, `GetThreadPriority`, `SetThreadIdealProcessor`, `Sleep`, `SleepEx`, `InitializeCriticalSection`, `InitializeCriticalSectionAndSpinCount`, `EnterCriticalSection`, `TryEnterCriticalSection`, `LeaveCriticalSection`, `DeleteCriticalSection`, `CreateMutexA`, `ReleaseMutex`, `CreateSemaphoreA`, `ReleaseSemaphore`, `CreateEventA`, `SetEvent`, `ResetEvent`, `WaitForSingleObject`, `InterlockedIncrement`, `InterlockedDecrement`, `InterlockedExchange`, `InterlockedExchangeAdd`, `InterlockedCompareExchange`, `TlsAlloc`, `TlsGetValue`, `TlsSetValue`, `TlsFree`
- [x] **Time & Multimedia Timer (M2/M3):** `QueryPerformanceCounter`, `QueryPerformanceFrequency`, `GetTickCount`, `GetSystemTimeAsFileTime`, `GetTimeZoneInformation`, `WINMM`: `timeGetTime`, `timeBeginPeriod`, `timeEndPeriod`, `timeGetDevCaps`, `timeSetEvent`, `timeKillEvent`
- [x] **SEH & Exception (M2):** `RaiseException`, `RtlUnwind`, `SetUnhandledExceptionFilter`, `UnhandledExceptionFilter`, `GetLastError`, `SetLastError`
- [x] **Locale & Strings (M2):** `MultiByteToWideChar`, `WideCharToMultiByte`, `LCMapStringA/W`, `CompareStringA/W`, `GetStringTypeA/W`, `GetLocaleInfoA/W`, `EnumSystemLocalesA`, `GetUserDefaultLCID`, `IsValidLocale`, `IsValidCodePage`, `GetACP`, `GetOEMCP`, `GetCPInfo`, `lstrcpyA`, `lstrcatA`
- [x] **Windowing & Display (`USER32`, M2/M3):** `RegisterClassExA`, `CreateWindowExA`, `DestroyWindow`, `DefWindowProcA`, `ShowWindow`, `UpdateWindow`, `IsWindow`, `IsWindowVisible`, `IsIconic`, `GetClientRect`, `GetWindowRect`, `AdjustWindowRectEx`, `SetRect`, `SetWindowPos`, `GetWindowPlacement`, `SetWindowPlacement`, `GetWindowLongA`, `SetWindowLongA`, `SetClassLongA`, `SetWindowTextA`, `GetParent`, `EnumWindows`, `EnumDisplaySettingsA`, `EnumDisplayDevicesA`, `ChangeDisplaySettingsExA`, `MonitorFromWindow`, `GetMonitorInfoA`, `InvalidateRect`, `LoadIconA`, `LoadCursorA`, `PostMessageA`, `SendMessageA`, `PostQuitMessage`, `WaitMessage`, `GetGUIThreadInfo`, `MessageBoxA`, `MessageBoxW`, `wsprintfA`, clipboard (`IsClipboardFormatAvailable`, `OpenClipboard`, `GetClipboardData`, `CloseClipboard`)
- [x] **Lainnya (`GDI32`, `WS2_32`, `VERSION`, `SHELL32`, `ADVAPI32`, `IMM32`, `sgw.dll`):**
  - [x] `GDI32` (10 fn): `CreatePen`, `CreateFontIndirectA`, `SelectObject`, `DeleteObject`, `GetStockObject`, `MoveToEx`, `LineTo`, `Ellipse`, `TextOutA`, `GetTextExtentPoint32A`
  - [x] `WS2_32` (11 ordinal `#2,3,4,8,9,11,16,19,21,23,115`): ter-resolve dari `SysWOW64` + offline stub
  - [x] `VERSION` (3 fn), `SHELL32` (2 fn), `ADVAPI32` (1 fn), `IMM32` (1 fn), `sgw.dll` (`white_steam_init`)

---

## 5. Checklist Eksekusi Detail per Milestone

### M0 — Binary Census & Workspace Setup `[x] SELESAI`
- [x] **M0.1** Audit PE penuh terhadap 14 binary di folder instalasi FF13 (`ffxiiiimg.exe` terkonfirmasi bersih unpacked, SHA-256 tercatat).
- [x] **M0.2** Scan `.text` (12.57 MB), `.rdata` (22.04 MB, 124 `vs_3_0` + 180 `ps_3_0` + 3 `ps_2_0`), sampling Capstone 253,035 instruksi (0 AVX, 0 RTTI, 5 SEH, SSE1 8.53%, x87 1.12%, SSE2 0.41%, MMX 0.02%).
- [x] **M0.3** Dump lengkap 15 static DLL (271 fungsi), 0 delay-load DLL, CLI flags di `.rdata`, dan catatan quirk `FF13Fix.ini`.
- [x] **M0.4** Migrasi bersih ke `D:\Data\Vscode\ff13-recomp`, salin 4 repo referensi (`pcrecomp`, `Skyrim_Android`, `mafia2-re`, `nfsmwpc-recompiled`), dan verifikasi toolchain lokal (VS 2022/18, CMake, Ninja, Python 3.14 + Capstone, Android SDK/NDK/ADB).

---

### M1 — Function Discovery, Lifter Evaluation & Differential Testing `[x] SELESAI (6/6)`
- [x] **M1.1 Evaluasi & Pilih Lifter (`D1`):**
  - Dibandingkan `refs/pcrecomp/tools/lift/lift32_cpu.py` vs `refs/Skyrim_Android/tools/lift.py` dan `cpu.h` vs `x86.h`.
  - Keputusan final **`D1` dikunci** ke basis `refs/Skyrim_Android/tools/lift.py` + `runtime/x86.h` (model 4 GiB `MEM + addr` siap x64 & ARM64, multi-thread `__atomic_*`, local-variable flags). Juga terverifikasi `clang-cl 19.1.5` (x64 & x86) + `vcvars32/64` tersedia di host.
- [x] **M1.2 PE Metadata & Config (`config/ff13/ff13_config.json`):**
  - Dibangun `tools/recomp/pe_analyze.py` (stdlib-only) dan dijalankan (`exit code 0`) → menghasilkan `config/ff13/ff13_config.json` dengan SHA-256 terverifikasi, 5 section, `EntryVA = 0x01013B3C`, 271 static imports + IAT VA map, serta resolve 11 ordinal `WS2_32.dll` & 5 ordinal `OLEAUT32.dll` dari `C:\Windows\SysWOW64`.
- [x] **M1.3 Full Function Discovery (Bukan `E8` Saja):**
  - Dibangun `tools/recomp/discover.py` (recursive descent + `31,612` tail-call starts + `28,071` `.rdata`/`.data` pointer seeds + immediate code pointers + gap-filling + call closure, `exit code 0`, `127.79s`).
  - Hasil terukur (`config/reports/discovery_summary.json` & `generated/analysis/functions.json`): **`62,366` fungsi**, **`1,133` jump tables**, `335` unresolved indirect jumps, **`3,390,376` instruksi unik**, **`312` mnemonic unik**, cakupan `.text` non-padding **`99.747%`** (`32,318` gap bytes).
- [x] **M1.4 Audit Cakupan Opcode pada Seluruh `.text`:**
  - Dibangun `tools/recomp/audit_opcodes.py` (`exit code 0`, `29s`) → dry-run `Skyrim_Android/tools/lift.py` terhadap seluruh 312 mnemonic (`config/reports/opcode_audit.json`).
  - Terdeteksi `loop`/`jecxz` sudah didukung di `lift_terminator()`, lalu saat audit `rt_unimpl()` di M1.5 ditemukan 7 instruksi SSE2 nyata (`cvtss2sd`, `cvtps2pd`, `cvtpd2ps`, `cvtsd2ss`, `psubusw`, `minsd`, `movmskpd` = `12,012` trap) yang langsung ditambal di `FF13Lifter`.
- [x] **M1.5 Generate Lifted C + Dispatch Table + IAT Stubs:**
  - Dibangun `tools/recomp/lift.py` (`FF13Lifter` + 7 instruksi SSE2 tambahan + `ff13_iat.c`) dan runtime CPU portable `runtime/cpu/` (`x86.h`, `rt_table.h`, `lift_prelude.h`, `fpu.c`).
  - Hasil terukur (`config/reports/lift_summary.json`, `exit code 0`, `182.35s`): **`61,945 / 62,366` fungsi ter-lift** (421 rejected *junk/data-in-text*), `EntryVA 0x01013B3C` ter-lift, **64 chunk C** (`5,968,506` baris / `287.15 MB`), `271` entri IAT, **`0` real user-mode `rt_unimpl()` trap** (sisa hanya 30 privileged/data-in-text: `int`, `sgdt`, `str`, `sysret`, `lldt`). Compile-test `clang-cl` x64 lulus (`exit code 0`).
- [x] **M1.6 Differential Testing (Hardware x86-32 Silicon vs Lifted 64-bit C):**
  - Dibangun `tools/verify/difftest.py` memakai oracle **x86-32 hardware nyata** (`vcvars32` + `clang-cl -m32`) dibanding langsung dengan C hasil lift 64-bit (`vcvars64` + `clang-cl` + `runtime/cpu/`).
  - **Exit Gate M1 LULUS:** **`45 / 45 PASSED, 0 FAILED`** (`exit code 0`, `11s`) mencakup 39 paket ISA (GPR, flags, shift/rotate, `loop`/`jecxz`, SSE1, seluruh 7 SSE2 baru, SSE2 packed int/double, x87 FPU) + 6 fungsi leaf asli dari `ffxiiiimg.exe`.

---

### M2 — Host Validation Build (Windows PC: Boot → CRT → Window/Threads → `Direct3DCreate9`) `[x] SELESAI (7/7)`
- [x] **M2.1 Scaffold Build System (`CMakeLists.txt` + `tools/build/build_win.ps1`):**
  - CMake + Ninja + `clang-cl 19.1.5` + `lld-link` (`x64` Host, C11/C++20, `JOB_POOLS` `lifted_pool=3` + `/clang:-g0` untuk 64 chunk C agar hemat RAM, `/Z7` + `/DEBUG` untuk `ff13_runtime`, `/STACK:8388608`).
  - Menambahkan `_USE_MATH_DEFINES` + fallback konstanta `M_PI`/`M_LN2` di `runtime/cpu/x86.h` untuk x87 CRT.
- [x] **M2.2 Guest Memory, Image Loader & Thread/TIB Runtime (`runtime/loader/`):**
  - Reservasi 4 GiB contiguous (`VirtualAlloc(MEM_RESERVE, PAGE_NOACCESS)`) + commit on-demand (`mem.c`), verifier SHA-256 mandiri (`sha256.c`), PE32 mapper (`.text`, `.rdata`, `.data`, `.tls`, `.rsrc`), parsing static `.tls` (`raw=[0x02872000..0x02872088)`, `_tls_index` @ `0x0286E0E4`), dan binding penuh 271 IAT entries (`loader.c`).
  - Stack guest 4 MiB per thread + guard page 64 KiB + simulated TIB/TEB (`FS:[0]`, `FS:[0x18]`, `FS:[0x24]`, `FS:[0x2C]` static `.tls`, `FS:[0x30]` PEB, `FS:[0x34]` LastError).
- [x] **M2.3 Bring-Up Diagnostics (`runtime/loader/dispatch.c`, `diag_win.c`):**
  - Windows VEH crash handler (`AddVectoredExceptionHandler` + `DbgHelp` symbol backtrace), 64-entry per-thread ICALL ring buffer dengan fail-fast dump, unconditional logging untuk `CreateFileA` / `FindFirstFileA` gagal, serta CLI flags `--log`, `--firsthit`, `--calltrace`, `--trace-imports`, `--stop-at-d3d9`.
- [x] **M2.4 Win32 Core HLE (Fase Boot — `runtime/win32/`):**
  - Implementasi seluruh `KERNEL32` (135 import + `EncodePointer`/`DecodePointer`/`IsProcessorFeaturePresent`), `USER32` (52), `GDI32` (10), `WINMM` (6), `ADVAPI32` (1), `VERSION` (3), `SHELL32` (2, `SHGetFolderPathA` → `generated/data/saves`), `IMM32` (1), `WS2_32` (11 ordinal offline).
- [x] **M2.5 Stub Middleware & COM Awal (`runtime/com/`, `runtime/middleware/`, `runtime/graphics/`, `runtime/input/`):**
  - `sgw.dll` (`white_steam_init` → objek C++ `0x118` byte dengan 12 slot vtable terverifikasi dari `sgw.dll` & bahasa `"english"`), `ole32` (`IDxDiagProvider` + `IDxDiagContainer` portabel untuk cek RAM/VRAM/DX9) + `OLEAUT32` (5 ordinal + `VariantChangeType`), `bink2w32.dll` (22 fungsi skip stub), `d3d9.dll` (probe caps #1 + stop gate #2), `d3dx9_43.dll` (13 loud stub), `DINPUT8.dll` (1 stub).
- [x] **M2.6 Boot Test & Perbaikan Discovery MSVC 9.0 Switch:**
  - Boot pertama menemukan `0x00405120` ditolak di M1 karena 2-level MSVC switch (`cmp [ebp-0x48], 0xa` + byte table `0x01010101` masuk rentang `.text`). Diperbaiki di `tools/recomp/discover.py` → cakupan `.text` naik ke **`99.817%`** (`62,329` fn, `61,928` ter-lift, `0x00405120` terselamatkan).
- [x] **M2.7 Exit Gate M2 LULUS:**
  - Build bersih `build/win/ff13_host.exe` (`82.05 MB`, `exit code 0`), `difftest.py` tetap **`45/45 PASSED`** (`exit code 0`).
  - Boot nyata dengan `-FullScreenMode=Disable -Width=1280 -Height=720 --stop-at-d3d9`: lolos `__security_init_cookie` & `__tmainCRTStartup`, `sgw.dll`, `IDxDiagProvider`, `SHGetFolderPathA(csidl=0x001C)`, probe `Direct3DCreate9 #1` (`0x00EB93ED`), registrasi & pembuatan window `SQEX.CDev.Engine.Framework.MainWindow` (`1280x720`, `wndproc=0x00E91BB0`), spawn 8 worker thread (`T2`..`T9`), dan berhenti bersih tepat di **`Direct3DCreate9 #2` (`0x00EB8D74`, `HOST_EXIT=0`)**. *(Catatan observasi: Crystal Tools baru membuka arsip `white_*.win32.bin` setelah renderer D3D9 diinisialisasi di M3.1.)*

---

### M3 — Host Full Bring-Up (First `Present()` → Title Screen → Gameplay di Windows) `[x] SELESAI (7/7)`
- [x] **M3.1 `d3d9_bridge` (Backend Native Windows D3D9):**
  - Dibangun `tools/build/gen_d3d9_bridge.py` + `runtime/graphics/{d3d9_bridge.h,d3d9_bridge.cpp,d3d9_bridge_gen.cpp,d3d9_ifaces.h}` mencakup **297 method COM di 15 interface D3D9** (termasuk forwarding penuh `StateBlock` & `Query`, 0 no-op stub), marshalling 5 struct divergen x86 vs x64 terverifikasi `clang-cl -m32`/`x64`, serta auto-unwrap objek proxy C++ Crystal Tools (`0xB00BEED0` → `[proxy + 8]`).
- [x] **M3.2 Implementasi 13 Fungsi `d3dx9_43.dll`:**
  - Dibangun `runtime/graphics/d3dx9.cpp` dengan jumlah argumen stdcall terverifikasi `SysWOW64\d3dx9_43.dll`, parser bytecode SM3.0 `CTAB` (`ID3DXConstantTable` + `GetBufferPointer`/`GetBufferSize`), dan routing pembuatan tekstur lewat guest `pDevice->CreateTexture` vtable agar wrapper `0xB00BEED0` Crystal Tools tetap utuh.
- [x] **M3.3 Message Pump, Anti-Deadlock Threading, Optimasi & Lifter Fixes:**
  - `user32.c` di-upgrade ke real Win32 `HWND` + guest message ring + non-blocking cross-thread ops; `GUEST_MAX_THREADS` dinaikkan ke `128`; `winmm.c` memakai high-res waitable timer thread; `mem.c` mengganti syscall `VirtualQuery` di `rt_mem_is_valid_ptr` dengan bitmap halaman 128 KiB O(1) (**60× speedup**: ~950 ms/frame → **~16 ms/frame / 60 FPS**).
  - Ditambahkan host-native CRT overrides (`memset`, `memcpy`, `memmove`) untuk jump table indeks negatif MSVC 9.0 (`config/ff13/overrides.json`, `runtime/loader/crt_overrides.c`) dan perbaikan bug upstream lifter SSE2 `movsd [mem], xmm` (`tools/recomp/lift.py`, `difftest.py` naik ke **`46/46 PASSED`**).
  - `bink2.c` di-upgrade ke dummy handle double-buffered 1-frame (neutral black YUV `Y=0x10, Cb/Cr=0x80`) terverifikasi pada `0x010081FE`/`0x01009180`/`0x0100A4B4` agar attract movie (`LMV`) dan story FMV (`OPN`) selesai bersih tanpa deadlock.
- [x] **M3.4 Audio XAudio2 2.7 COM HLE:**
  - Dibangun `runtime/com/xaudio2.c` + hook `ole.c` (`CoGetClassObject` + `CoCreateInstance`) untuk CLSID terukur (`CLSID_XAudio2_27`, `CLSID_AudioReverb`, `CLSID_AudioVolumeMeter`), software mixer portabel (MS-ADPCM + PCM8/16/24/32 + F32 + 8 submix voice + callbacks) → WinMM `waveOut` (48 kHz stereo 16-bit PCM). Terverifikasi live: **`submits=1824`, `nonzero_passes=5284/7724`, `max_peak=32767/32767`**.
- [x] **M3.5 Input HLE (`DirectInput8Create` + Keyboard/Mouse):**
  - Dibangun `runtime/input/dinput8.c` (`IDirectInput8A` 11 slot + `IDirectInputDevice8A` 32 slot keyboard/mouse + opsi `--script-keys` untuk uji otomatis) dan `user32.c` input/cursor. Terverifikasi navigasi penuh Title Screen → Settings (`Keyboard Settings`) → New Game → Normal Mode → Pause (`0`) / Skip (`1`) → Battle Tutorial.
- [x] **M3.6 Uji Stabilitas Visual, Save Isolation & Gameplay di Host:**
  - Terverifikasi semua 4 arsip utama + `white_z016u_img*.win32.bin` (Chapter 1) terbaca, **978 pixel shader + 594 vertex shader + 412 tekstur + 7 cube texture** ter-compile/bind tanpa error, dan `SHGetFolderPathA(0x001C)` terisolasi ke `generated/data/saves` (save asli user tidak tersentuh; uji tulis/baca di Save Station Chapter 1 dilakukan saat playtest lanjutan).
- [x] **M3.7 Exit Gate M3 LULUS:**
  - **First `Present()`** (Square Enix logo, `frame_8.png`) → **Title Screen interaktif** (`frame_480.png`, `frame_580.png`, `frame_700.png`) + **Settings/Keyboard Settings** (`frame_820.png`, `frame_1090.png`) → **New Game / Normal Mode** (`frame_2450.png`, `frame_2750.png`) → **Chapter 1 3D Hanging Edge cutscene** (`frame_2350..2980.png`: Lightning, Sazh, Purge Train, Manasvin Warmech) → **Live 3D Battle interaktif** (`frame_2750/3050/3350.png`: ATB gauge, COMMANDS `Auto-battle`/`Abilities`/`Items`, Lightning HP 200, Sazh HP 220), **3.400 frame stabil `exit code 0`**, audio XAudio2 aktif, `difftest.py` **`46/46 PASSED`**, dan regresi M2 `--stop-at-d3d9` **`exit code 0`**.

---

### M4 — Android ARM64 Bring-Up (NDK + DXVK-Native Vulkan + APK) `[x] SELESAI (5/5)`
- [x] **M4.1 Portabilitas 64-bit ARM64 & Cross-Compile (`arm64-v8a`):**
  - Dibangun `android/jni/CMakeLists.txt` dan `tools/build/build_android.ps1` (NDK `28.2.13676358`, Clang 19.0.1, `aarch64-linux-android28`). Seluruh 64 chunk C ter-lift (`61.928` fungsi) dan runtime HLE di-cross-compile bersih ke `libmain.so` (`84.95 MB`, `exit code 0`).
  - Uji difftest ARM64 nyata pada CPU Snapdragon 732G (`2209116AG` / `sm6150`, `dut_arm64` via `adb shell`) melawan oracle hardware x86-32: **`45/46` identik bit-per-bit**; satu-satunya selisih 1 bit pada `sse1_minmax_sqrt` adalah sign bit default quiet NaN IEEE-754 untuk `sqrtf(-4.125f)` (`0xFFC00000` pada x86-32 vs `0x7FC00000` pada AArch64).
- [x] **M4.2 Integrasi DXVK-Native (D3D9 → Vulkan) + Universal Software BC1–BC5 Fallback:**
  - `libdxvk_d3d9.so` (`24.63 MB`) dibangun out-of-tree dari `refs/Skyrim_Android/android/app/jni/dxvk` (DXVK-Native 1.9.2b dengan tipe LP64 fixed-width `LONG=int32_t`, `HRESULT=int32_t`) dan disambungkan langsung ke `d3d9_bridge.cpp` + `d3d9_bridge_gen.cpp` (`-DDXVK_NATIVE`, `DXVK_WSI_SDL2`).
  - Ditambahkan fallback dekompresi software transparan **BC1/BC2/BC3/BC4/BC5 (`DXT1`–`DXT5`, `ATI1`/`ATI2`) → `A8R8G8B8`** pada `d3d9_bridge.cpp` dan `d3dx9.cpp` (`D3DXLoadSurfaceFromMemory`, `LockRect`/`UnlockRect`, `CreateTexture`, `CreateCubeTexture`, `CheckDeviceFormat`) sehingga GPU mobile yang driver Vulkan bawaannya tidak memiliki `textureCompressionBC` (terukur pada Adreno 618 stock `/vendor/lib64/hw/vulkan.adreno.so`) merender seluruh tekstur dan cubemap 3D secara sempurna tanpa artefak.
- [x] **M4.3 Platform Layer Android:**
  - Window, Input & Lifecycle: `runtime/platform/platform_sdl.c` (SDL2 Vulkan window, `SDL_GameController` hotplug + pemetaan DIK penuh, zona sentuh multi-touch terverifikasi live), `runtime/loader/entry_android.c`, `android/app/src/main/java/com/ff13recomp/app/{FF13Activity.java,LauncherActivity.java}`.
  - Audio: `runtime/com/xaudio2.c` jalur `#ifdef FF13_USE_SDL2` (`SDL_OpenAudioDevice` 48 kHz stereo S16, backend AAudio pada Android API 28+, terverifikasi menghasilkan PCM non-zero live).
  - POSIX Core & Graphics: `runtime/loader/diag_posix.c` (signal crash handler + logcat), `runtime/win32/kernel32.c` (resolusi path case-insensitive, POSIX file I/O, `pthread_create`, `FindFirstFileA`/`fnmatch`, `MapViewOfFile`, `WaitForSingleObject`), `runtime/win32/winmm.c` & `bink2.c` POSIX timers, `runtime/graphics/d3dx9.cpp` decoder PNG portabel berbasis `zlib` (`-lz`) + fix sub-rect `D3DXLoadSurfaceFromSurface`, serta perbaikan `runtime/middleware/sgw.c` (`IsCloudEnabled() -> 0`) agar save game lokal bekerja di Windows & Android.
- [x] **M4.4 Packaging APK & Deploy via `adb`:**
  - `build/android/ff13-recomp-debug.apk` (`118.96 MB`, memuat `classes.dex`, `libmain.so`, `libdxvk_d3d9.so`, `libSDL2.so`, `libc++_shared.so`) dibangun offline dengan Android SDK Build-Tools (`aapt2`, `javac`, `d8`, `zipalign`, `apksigner`), lulus `apksigner verify --verbose` (`v3 scheme: true`, `exit code 0`), dan ter-install bersih via `adb install -r` (`Success`).
- [x] **M4.5 Exit Gate M4 LULUS (Verifikasi Live di Perangkat Android Nyata `2209116AG`):**
  - Diverifikasi live pada **`2209116AG`** (`sweet_id2` / Redmi Note 12 Pro 4G, Snapdragon 732G `sm6150`, Adreno 618 Vulkan, Android 13 API 33, RAM 6 GB) selama **4.290+ frame nonstop (7+ menit, 0 crash, `TOTAL PSS 1.00 GB` / `Graphics 592 MB`)**:
  - `LauncherActivity` (deteksi izin & file game) → **First `Present()`** → animasi kristal *FINAL FANTASY XIII* (`android_screen2.png`) → **Title Screen sempurna** (`android_title.png`) → navigasi **multi-touch** `NEW GAME` → `NORMAL MODE` → konfirmasi dialog `Yes` (`android_t1.png`, `android_ch1_live.png`) → muat arsip `white_z016u_img.win32.bin`, **1.300+ shader SM3.0** + **200+ tekstur & cubemap BC** ter-decode, audio AAudio aktif (`First non-zero PCM audio output`) → **Render 3D real-time Chapter 1 Hanging Edge** (Lightning & Manasvin Warmech dengan lampu sorot volumetrik, rambut alpha-blended, dan pencahayaan spekular penuh di `android_3d_hanging_edge3.png` & `android_3d_hanging_edge4.png`).

---

### M5 — Profiling, Optimasi Performa, Touch HUD & Bink2 `KB2i` Video Playback `[x] SELESAI (5/5)`
- [x] **M5.1 Profiling Nyata di Perangkat Target & Touch Gamepad HUD:**
  - Ditambahkan `TouchOverlayView.java` native Android + live FPS badge (`FF13Activity.java`, `platform_sdl.c`, `touch_layout.h`) dengan 0 overhead D3D9/Vulkan, serta `<profileable android:shell="true" />` untuk `simpleperf`.
  - Diambil trace `simpleperf` real-time di `2209116AG` (Title & 3D Chapter 1 Battle) untuk mengidentifikasi seluruh bottleneck utama (futex thundering herd, `f_EB1670` `vkGetEventStatus` stall 42.36%, LSE atomics 2.41%, XAudio2 mixer 4.77%, `f_4559B0`/`f_455F00`/`f_4586C0`/`f_1011D90` ~14.9%).
- [x] **M5.2 Perbaikan Bottleneck Sistemik, Compiler & DXVK Mobile Tuning:**
  - Per-`Waitable` mutex + condvar + fair `handoff` anti-starvation (`kernel32.c`, `rt.h`), `Sleep(0)` spin-backoff 150 µs, dan big-core CPU affinity (`cpu6..7` @ 2.30 GHz untuk `T1`, semua 8 core untuk worker/DXVK).
  - Lock-free `std::atomic<void *> g_obj_slots[65536]` untuk `com_host()`, `FastEventQuery` untuk `D3DQUERYTYPE_EVENT` (`vkGetEventStatus` `5.36% → 0.00%`, kernel spin `29.65% → 2.72%`), cache ukuran VB/IB, dan dekoder BC1–BC5 multiply-shift bit-exact (`d3d9_bridge.cpp`).
  - XAudio2 sparse + ARM64 NEON 6-channel mixer (`xaudio2.c`, `4.77% → <1.0%`), bungkam spam `EnumDevices` (`dinput8.c`), persistent DXVK state cache + `dxvk.conf` mobile (`entry_android.c`), dan `-O2 -march=armv8.2-a` dengan LSE atomics (`__aarch64_swp4_acq_rel` `2.41% → 0.00%`).
- [x] **M5.3 Optimasi Hot Function CPU (ARM64 NEON & Native `qsort`):**
  - Diimplementasikan override bit-exact di `runtime/loader/crt_overrides.c` + provenance di `config/ff13/overrides.json` untuk 4 hotspot terukur: `f_4559B0` (7.97%), `f_455F00` (1.29%), `f_4586C0` (0.79%), dan `f_1011D90` + `f_EC4440` (4.84%). Semua terverifikasi hilang dari top lifted hotspots `simpleperf`.
- [x] **M5.4 Static Recompilation `bink2w32.dll` (Playback Nyata `KB2i` `.win32.wmp` + Audio 5.1):**
  - Dibangun `tools/recomp/lift_bink2.py`: relokasi `bink2w32.dll` ke `0x04000000` (`3.675` relocs), discover `665` fungsi + `21` jump table (termasuk function-pointer dispatch table decoder SIMD), lift **`659` fungsi dengan `traps={}` (0 trap)**.
  - Loader `rt_load_bink2_pe()` (`loader.c`), dispatch `g_fn_table_bink2` (`dispatch.c`), 7 shim `KERNEL32` tambahan (`kernel32.c`), dan dispatcher `bink2.c` dengan fallback 1-frame otomatis bila folder `movie/` tidak ada di Android.
- [x] **M5.5 Exit Gate M5 LULUS:**
  - **Windows x64:** Real `KB2i` `LMV` (`1280×736`, `5.160` frame) ter-decode bening di **60.0 FPS** (`m5_win_bink2_kb2i_fmv.bmp`) + 654 buffer audio XAudio2 5.1 (`nonzero_passes=807`), `build_win.ps1` (`0` warning, `exit 0`), `difftest 46/46`, M2 gate `exit 0`.
  - **Android ARM64 (`2209116AG`, `0.5-m5`, `119.15 MB`):** Ditambah M5.2 (`dxvk_device_cached.cpp` 64-entry LRU `VkFramebuffer` cache, promosi `D3DPOOL_MANAGED` VB/IB ke `DIRECT`, `FastEventQuery` mencakup `TIMESTAMP`/`TIMESTAMPDISJOINT`/`TIMESTAMPFREQ`, `-Wl,-Bsymbolic` hapus 62.000 PLT stub, `-march=armv8.2-a` di `libdxvk_d3d9.so`, 3 NEON override tambahan `f_711F40`/`f_710860`/`f_4584C0`, dan `TIMER_ABSTIME`). Terukur live di 720p Adreno 618 stock: Title **58.1–59.8 FPS**, Menu/Load **46.2–59.6 FPS**, 3D Hanging Edge awal **21.6–24.8 FPS**, close-up rambut/bloom terberat **10.6–14.5 FPS** (`simpleperf` bersih, 0 simbol > 2.5%), `bink2w32.dll` ARM64 aktif (`DllMain=1`), 0 crash.

---

### M6 — Full Touch Controls, Full Settings UI, Custom GPU Driver & Lossless Frame Generation (LSFG) `[x] SELESAI (6/6 — TERVERIFIKASI LIVE DI REDMI 2209116AG)`

> **Referensi Proyek Lokal User (read-only):**
> - Settings, Layout Editor, & Custom GPU Driver: `D:\Data\Vscode\re4wii-android` (`AppSettings.java`, `GpuDrivers.java`, `LauncherActivity.java`, `LayoutEditor.java`, `DeviceProfile.java`, `GamepadButtons.java`)
> - Lossless Frame Generation (Vulkan LSFG 3.1/3.1p) & Touch UI: `D:\Data\Vscode\BullyWii-Android` (`aurora/lib/lsfg/` — `lsfg_present_vk.cpp`, `lsfg_chain.cpp`, `lsfg_pacer.c`, `lsfgvk/framegen/`, `GpuDrivers.java`, `SettingsMenu.java`, `TouchControlsView.java`, `docs/riset-lsfg.md`)

- [x] **M6.1 Full On-Screen Touch Gamepad + Layout Editor:**
  - `TouchOverlayView.java` + `touch_layout.h` + `platform_sdl.c` lengkap 16 tombol + dual stick (Left Stick Fixed/Dynamic, Right Camera Stick + free-screen swipe, D-Pad 4 arah, `A/B/X/Y`, `LB/RB/LT/RT`, `L3/R3`, `SKIP/PAUSE`), auto-hide saat gamepad fisik aktif (filter pseudo-gamepad `uinput-fpc`), remap DIK per tombol, dan HUD terpisah **FPS asli (`FPS xx.x (yy.yms)`)** + badge cyan **`| LSFG xx`** saat LSFG aktif.
  - `LayoutEditor.java` interaktif in-game (drag posisi, pinch/slider ukuran `55%–175%`, opacity `15%–100%`, hide/show per tombol, preset `Full/Compact/Minimal`, flip toolbar atas/bawah, simpan JSON persisten). Terverifikasi live di `2209116AG` (`m6_layout_editor.png`).
- [x] **M6.2 Full Settings UI (Launcher & In-Game Quick Menu):**
  - `AppSettings.java`, `SettingsDialog.java` (scroll landscape dinamis agar tombol bawah tidak terpotong), `LauncherActivity.java`, `FF13Activity.java` (`android:process=":game"`, `0.6-m6`): resolusi internal (`360p/480p/540p/720p/1080p`, fix `user32.c` agar tidak ditimpa ukuran layar fisik), aspect ratio (`16:9 Fit` vs `Fill/Stretch`), FPS cap (`Unlimited/30/40/60`), DXVK tweaks (`maxFrameLatency`, VSync, compiler threads, `lenientClear`, `floatEmulation`, clear cache), audio volume/mute, dan input/remap.
- [x] **M6.3 Custom Vulkan GPU Driver Loader (`libadrenotools` / Turnip):**
  - Vendor `libadrenotools` (`android/jni/third_party/libadrenotools/`, BSD-2-Clause di `LICENSES/`), `GpuDrivers.java` (scan `/sdcard/Download`, browse `.zip`, `caps.txt`, crash-guard 20 detik auto-revert ke System Vulkan), `ff13_gpu_driver.cpp`, serta out-of-tree DXVK patches `vulkan_loader_custom.cpp` & `wsi_presenter_sdl2_custom.cpp` + 4 hook `.so` di APK.
  - Terverifikasi live dengan `turnip_mrpurple_T30.zip` (`PurpleVK 26.3.0-devel`, `Vulkan 1.3.359`, **`HW_BC=1`, `Rob2(nullDesc)=1`, `AHB=1`**, `0` software BC fallback, crash-guard 20s bersih).
- [x] **M6.4 Optimasi Lanjutan (GPU & CPU):**
  - Override C native bit-exact `f_C77820` (`2.47%` `simpleperf` — MSVC `/Od` zlib 1.1.4 `inflate_fast`) di `crt_overrides.c` & `overrides.json` + true `960x540` internal render + Turnip HW BC menaikkan 3D Hanging Edge dari `10.6–14.5 FPS` (M5.2 stock 720p) ke **`18.0–27.9 FPS`** (`d3d_present=0–1 ms`, `m6_3d_live.png`).
- [x] **M6.5 Integrasi Lossless Frame Generation (Vulkan LSFG):**
  - Vendor `lsfgvk` (`android/jni/third_party/lsfgvk/`, MIT + zlib/libpng di `LICENSES/`), terisolasi dalam `libff13_gpu_lsfg.so` (`-Wl,-Bsymbolic`, `--exclude-libs,ALL`, `0` bentrok simbol `dxvk::SpirvModule`), `ff13_lsfg.cpp` (AHB ping-pong di resolusi render game max 720p — `960x536` — dengan blit linear 3× lebih cepat di Adreno 618 + cache SPIR-V `26/26 hit` dari `Lossless.dll` milik user), out-of-tree DXVK patches `dxvk_adapter_ahb.cpp` & `vulkan_presenter_lsfg.cpp`, serta tab LSFG di `SettingsDialog.java`.
- [x] **M6.6 Exit Gate M6 LULUS (Live On-Device Verification di `2209116AG`):**
  - Offline & Windows host checks lulus (`difftest 46/46`, `build_win.ps1` 0 warning, M2 gate, Windows `960x540` smoke test, `build_android.ps1` APK `135.11 MB` v3 valid, ELF/JNI audit `13/13` & `12/12`).
  - Live di `2209116AG`: Bink2 `KB2i` nyata (`z000_us.win32.wmp` `LMV` **59.6–60.5 FPS** + audio 5.1; `z016_us.win32.wmp` `OPN` `1280x736` live), 3D Hanging Edge Turnip T30 540p **18.0–27.9 FPS** (LSFG Off), dan Vulkan LSFG `2x (3.1P)` live dengan HUD terpisah (**Title `FPS 20.6` | `| LSFG 41`**, **`z016` FMV `FPS 19.8` | `| LSFG 40`**, **3D Manasvin Warmech Battle `FPS 12.8–14.8` | `| LSFG 25–28`**, `TOTAL PSS 1.01 GB`, 0 crash).

---

### M7 — 3D Performance, DXVK TBDR, AMD FSR 1.0, LSFG Pipeline, Raw Performance, Engine Pacer Unlock, `dxvk-async`, Full PGO + ThinLTO & Beta Readiness `[~] TRACKS 1–3 & 5–7 SELESAI (TRACK 4 DITUNDA)`

> **Scope Aktif:** Milestone M7 bersifat panjang dan bertahap sesuai arahan user. **Tracks 1–3, Track 5 (Raw Performance), Track 6 (PC Dissection, Engine Pacer Unlock, 24 Hot Overrides, D3D9 State Cache, `dxvk-async` & Full PGO + ThinLTO), & Track 7 (Paket CLEAN Modular, `com.shiinobu.ff13`, BetaGate, Workspace Title-Case, DOAX3S UI, Auto-Pause & Performance Overlay)** telah selesai dan terverifikasi penuh; **Track 4** (hapus file legacy M2 `d3d9_boot.c`/`dinput8_stub.c`, Launcher Save Manager, release-signed APK & repo cleanup) **ditunda** sampai diinstruksikan user.

- [x] **M7.1 (Track 1) — 3D Performance, DXVK TBDR, AMD FSR 1.0 & LSFG Pipeline Optimization:**
  - **Out-of-Tree DXVK TBDR (`refs/` untouched):** `dxvk_adapter_ahb.cpp` (probe & aktifkan `VK_KHR_load_store_op_none` / `VK_EXT_load_store_op_none`), `dxvk_renderpass_tbdr.cpp` (`VK_ATTACHMENT_STORE_OP_NONE` untuk read-only depth pass, `DONT_CARE` stencil pada format depth-only, fix bug `loadAspects |= STENCIL_BIT` di DXVK 1.9.2b, toggle `FF13_DXVK_TBDR=0/1`), dan `dxvk_device_cached.cpp` (bump `VkFramebuffer` LRU cache `64 → 128`).
  - **AMD FidelityFX FSR 1.0 (EASU + RCAS) Vulkan Presenter:** shader GLSL `android/jni/shaders/{fsr_fullscreen.vert,fsr_easu.frag,fsr_rcas.frag}` dikompilasi via `tools/build/gen_fsr_spv.py` (NDK 28 `glslc`) → `android/jni/ff13_fsr_spv.h`, dijalankan oleh `android/jni/ff13_fsr.{h,cpp}` langsung ke swapchain `VkImageView` (mode `Off / RCAS / EASU+RCAS`, sharpness `0–100%`, terintegrasi dengan LSFG AHB maupun standalone).
  - **LSFG 4-Slot Pipelined Ring & Zero-Blit Pass-Through:** `ff13_lsfg.{h,cpp}` memakai ring 4-slot command/fence tanpa stall `waitFences` pasca-present, integrasi `VkImageView` AHB langsung ke FSR 1.0, serta jalur zero-blit `directNativePass` saat `FSR=Off && swapImageCount >= 3`.
  - **4 NEON/C CPU Overrides Terukur (`simpleperf` 540p + Turnip T30):** `f_457E50` (`AABB_TransformMat4`, 8-corner NEON, `500/500` uji bit-exact), `f_455D80` (`Mat4_Copy`), `f_455840` (`Vec4_Assign`), `f_458460` (`Vec4_Add`) di `runtime/loader/crt_overrides.c` & `config/ff13/overrides.json`. Post-M7 `simpleperf` 6 detik di 3D Hanging Edge: total samples turun **`9,941 → 8,945` (-10.0%)**, `f_457E50` turun **`1.60% → 0.48%` (-73%)**, `f_455D80`/`f_455840`/`f_458460` hilang dari top hotspots (`<0.1%`).
- [x] **M7.2 (Track 2) — Gameplay Stability, Save/Load `.dat` & Android Lifecycle Hardening:**
  - Verifikasi enumerasi `SHGetFolderPathA(0x001C)` + `FindFirstFileA("*.dat")` pada Windows (`generated/data/saves/SquareEnix/FinalFantasyXIII/save/ff13-00.dat`) & Android (`/sdcard/Android/data/com.ff13recomp.app/files/saves/.../ff13-00.dat`) — sukses 0 error.
  - Title Screen frame-0 guard di `dinput8.c` (supresi tombol confirm/skip selama 8 frame pasca-`BinkClose`) + temuan ground-truth: latar hitam Title hanya terjadi pada resolusi rendah `854×480`/`640×360` di Crystal Tools, sementara `960×540` dan `1280×720` selalu merender latar putih + logo Crystal normal.
  - Lifecycle Android di `FF13Activity.java`, `TouchOverlayView.java`, `platform_sdl.c`, `xaudio2.c`: `AudioManager` `AudioFocusRequest`, pause/clear AAudio + reset state multi-touch saat `onPause()`, resume bersih saat `onResume()`.
- [x] **M7.3 (Track 3) — LSFG FMV Auto-Bypass, Frame Pacing & Thermal Control (ADPF):**
  - Auto-bypass LSFG saat Bink2 FMV aktif (`rt_bink2_is_playing()` → `ff13_lsfg_set_fmv_active(1/0)`): rantai LSFG dijaga tetap warm untuk resume instan (`0 ms`) setelah `BinkClose`, badge HUD menampilkan `| LSFG FMV` (`FMV bypassed`).
  - Frame pacer `ff13_lsfg.cpp` sadar compute-time dengan clamp outlier `[8 ms, 120 ms]`.
  - Telemetri suhu baterai + `PowerManager.getCurrentThermalStatus()` + `PerformanceHintManager` (ADPF API 31+, fallback graceful bila vendor HAL menolak di Android 13 `sm6150`) + progressive `Sleep(0)` thermal backoff di `kernel32.c` (`100 → 250 → 500 → 1000 µs` untuk worker non-`T1`) + pengaturan live di `SettingsDialog.java` & indikator suhu di `TouchOverlayView.java`.
- [ ] **M7.4 (Track 4 — DITUNDA SESUAI ARAHAN USER):** Hapus file legacy M2 (`runtime/graphics/d3d9_boot.c`, `runtime/input/dinput8_stub.c`), Launcher Save Manager, release-signed APK & repo cleanup.
- [x] **M7.5 (Track 5) — Raw Performance (Engine Effect Toggles, 240p, Native `-MSAA`/`-Shadow`, Audio Low-CPU & `f_FFFFB0`):**
  - **Mekanisme `wrap_overrides` Reversibel (`tools/recomp/lift.py`, `config/ff13/overrides.json`):** 9 hook grafis engine-level live-reversible (`PostEffectManager::Draw` `0x00E51460` untuk Volumetric/Bloom/DOF/Blur/PostFX, `RadialBlur::IsActive` `0x00CC37A0`, `DrawShadow`/`DrawProjectionShadow` `0x00ECC280`/`0x00ECD120`, `LightEnv::DrawLights`/`VertexLight`/`PixelLight` `0x00ED73A0`/`0x00F82DB0`/`0x00F85B20`, `VfxParticleSubmit` `0x00C5CEC0`, `FogShaderDriver` `0x00F82610`) + live `SetSamplerState` (Texture Filter & Mip LOD Bias) dan auto-clamping `SetViewport` di `d3d9_bridge.cpp`.
  - **240p (`424×240`), `-MSAA=` / `-Shadow=`, Audio Low-CPU & `f_FFFFB0`:** resolusi `424×240` di `user32.c`, kontrol CLI native `-MSAA=0/2/4` (default `0`, mematikan 4x MSAA bawaan FF13 `g_msaa=2 @ 0x026E4F38`) & `-Shadow=256/512/1024` di `entry_android.c`, Audio CPU Mode (`Normal` / `Low-CPU 2x` / `Silent Drain`) di `xaudio2.c`, override spinlock backoff `f_FFFFB0` (`crt_overrides.c`), tab 6 **`Effects`** dengan 1-click preset (`Default` / `Performance` / `Ultra Raw FPS`) di `SettingsDialog.java` + 20 JNI exports.
  - **Verifikasi Live Redmi `2209116AG` & Diagnosis A/B:** `540p Ultra Raw` (Turnip T30) naik ke **`18.5–29.2 FPS`** (steady battle **`19.3–19.9 FPS`** vs live toggle `Default` **`15.6–15.9 FPS`**, `+26%`, `TOTAL PSS 985 MB`, `simpleperf` `8,945 → 8,588`); `240p Ultra Raw` mencapai **`22.0–28.9 FPS`** cutscene & **`17.0–20.0 FPS`** battle (identik dengan Stock Vulkan `16.9–20.4 FPS` yang memakan `+190 MB` RAM lebih besar dan sama-sama stutter `0.4 FPS / 2482 ms` saat kompilasi shader baru DXVK 1.9.2b — membuktikan fluktuasi disebabkan kompilasi shader sinkron DXVK + CPU-bound `T1`, bukan Turnip).
- [x] **M7.6 (Track 6) — Bedah Penuh PC (65k-Fn PGO Census), Unlock Frame-Pacer Engine, 24 Override C/NEON/SSE2 Bit-Exact, `D3d9StateCache`, Flicker-Free `dxvk-async` & Full PGO + ThinLTO:**
  - **Sensus PGO PC 65.614 Fungsi & Telemetri `[perf]`:** instrumen `-O1 -fprofile-instr-generate` atas 3.400 frame gameplay PC (`20,469` fungsi aktif) + telemetri `[perf]` (`wall/busy/wait/pres/draws/consts/states/dedup`) memetakan seluruh bottleneck CPU & D3D9 sebelum menyentuh Android.
  - **Unlock Frame-Pacer `16.683 ms` (`59.94 Hz`) & Matikan Rescan DInput 1 Detik (`crt_overrides.c`):** `rt_wrap_E8D220` + `rt_wrap_E8D460` (`[pacer+0x00]=250000.0f` mematahkan jebakan kuantisasi `30 → 20 → 15 FPS`, menghilangkan deadlock `Present() frame #10` ARM64, dan memompa worker queue Crystal Tools `[pacer+0x38]` `0x0040E880` hingga `4 ms`/frame saat burst streaming aktif / `<2 µs` saat kosong) + `rt_wrap_822690` (matikan rescan periodik `EnumDevices`) + toggle UI live `Unlock Engine Frame Pacer`.
  - **20 `host_overrides` Baru + `rt_wrap_BED460` + `D3d9StateCache`:** `0x0100DD36` (`__security_check_cookie`, `45.9M` calls), `0x00EC1FF0` (`RenderResourceTable_Remove`, `1.025B` blocks — SIMD 4-wide scan), `0x00BED460` (`ScriptSymbol_LookupXorTable`, `856.5M` blocks), `0x00536990` (`Mat4_Inverse`), `0x004633A0`, `0x00743C70` (`Quat_Mul`), `0x0041E450`, `0x00EA58D0` (`RbTreeU32_EqualRange`), `0x00515C00` (`Mat3x4_ToQuat`), `0x00517130`, `0x00744160`, `0x005148B0`, `0x00536830`, `0x00455880` (`Vec4_LoadCopy`), `0x00534B70` (`Mat4_Assign`), `0x00456970` (`Mat4_Mul`), `0x00637D40`, `0x00515BB0`, `0x00456F30`, `0x00517C80`, `0x00727710` (`>170,000` vektor uji bit-exact `0` mismatch, C hasil lift menyusut `~115k` baris ke `5,973,668` baris); ditambah `D3d9StateCache` (`13.200–20.302` panggilan D3D9 redundan tereliminasi per frame, invalidasi Stream 0 pada `DrawPrimitiveUP` slot `83`/`84`).
  - **Flicker-Free `dxvk-async` (`android/jni/dxvk_patches/dxvk_graphics_async.cpp`) & Full `-O2 + PGO + ThinLTO`:** kompilasi `VkPipeline` di luar `m_mutex` + offload khusus VFX/partikel transparan non-depth-write (`blendEnable && !writesDepth`) ke 3 worker `nice +2` (menjaga mesh opaque/depth-write karakter, musuh, world & UI tetap 100% utuh bebas kedip); PGO + ThinLTO penuh atas 64 chunk di Windows (`ff13_host.exe`) dan Android (`libmain.so` `87.33 MB`, APK `141.72 MB` dari `4.12B` hit gabungan `Run 1 + Run 2`).
  - **Hasil Terukur PC & Redmi `2209116AG`:** PC 3.400 frame turun **`91,578 ms → 57,718 ms`** (`58.9 FPS`, **`1.59×` lebih cepat**, `busy/draw` `0.060–0.075 → 0.029–0.031 ms`, **`>2.0×`**); Android `240p Ultra Raw` Turnip T30: cutscene 3D naik **`22.0–28.9 → 32.0–44.4 FPS`**, full ATB battle (Sazh + Lightning vs Manasvin Warmech, `224–264 draws/f`) naik **`17.0–20.0 → 27.4–32.0 FPS`** (`30.4 FPS` avg window, `PSS 1,084 MB`), A/B pacer live di jembatan eksplorasi (`218 draws/f` identik): `OFF` **`19.3–19.7 FPS`** (`51.84 ms`) → `ON` **`29.7–31.4 FPS`** (`33.71 ms`, **`+54–60%`**), `simpleperf` `__memcpy` turun **`4.54% → 1.52%` (-67%)** dan seluruh 20 override hilang dari top 30 (`<0.35%`).
- [x] **M7.7 (Track 7) — Aturan CLEAN Modular, Migrasi `com.shiinobu.ff13`, Beta Channel (`BetaGate`), Workspace Title-Case, DOAX3S UI, Auto-Pause & Performance Overlay:**
  - **Paket Game CLEAN Modular (`generated/packages/clean/`, git-ignored):** `FF13_CLEAN_Base_Lite.7z` (`107` file, `7,276.30 MB`, `LZMA2:25 BCJ`, `7z t rc=0`, bebas `white_scru.win32.sdat` PS3 & `default.profraw`) + 6-part `FF13_CLEAN_Movie_Pack_US.7z.001..006` (`54` `.win32.wmp`, `20,363.78 MB`, `-mx=0`, `7z t rc=0`) + `SHA256SUMS.txt`.
  - **Migrasi `com.shiinobu.ff13` & Beta Channel (`BetaGate`):** seluruh Java & `23` ekspor JNI (`platform_sdl.c`) dimigrasikan ke `com.shiinobu.ff13` (Release), `com.shiinobu.ff13.beta` (Beta side-by-side), dan `com.shiinobu.ff13.beta.<track>` (Closed Test Track); `BetaGate.java` tersambung ke repo publik `https://github.com/shiinobu/ff13-beta-android` (`beta-channel.json` HTTP 200); `build_android.ps1` mendukung `-Beta`, `-BetaNumber`, `-BetaLabel`, `-BetaTrack`, `-VersionName`, `-VersionCode` + substitusi versi manifest & `BuildConfig.java`.
  - **Workspace Title-Case & Unified Log:** `/sdcard/FF13-Recomp[-Beta]/` (`White_Data/` + fallback `white_data/`, `Saves/` + migrasi non-destruktif, `Cache/{Dxvk,Lsfg_Spv}/`, `Config/`, `Logs/ff13.log`, `Mods/` & `Texture/` dengan `.nomedia`, `README.txt` EN+ID); `FF13Log.java` + `LogShareProvider.java` + `dispatch.c` + `diag_posix.c` menggabungkan log Launcher, `rt_log` bertimestamp, Java/POSIX crash, `ApplicationExitInfo` terfilter paket, dan tombstone Android 12+ dalam `Logs/ff13.log` newest-first + `Share Log (.zip)`.
  - **DOAX3S Portrait Launcher, 2-Column Landscape Quick Menu, Auto-Pause & Performance Overlay:** banner `ff13_banner.png` (`1266×350`) & ikon `ic_launcher.png` (`512×512`), CLEAN SHA-256 verifier + folder picker + sticky `Play`, Quick Menu 2-kolom (`● GAME PAUSED`, `Restart`, true `Exit Game` ke Home Screen, `LSFG` auto-disable jika DLL hilang/Off), `PAD` tersembunyi + `SKIP / ⚙ / PAUSE` rata tengah, native auto-pause `rt_d3d9_set_game_paused()` / `nativeSetGamePaused`, dan Top-Center MangoHud 1 Hz bilangan bulat (`Off / Minimal / Compact / Full + Graph` dengan grafik frametime 48-sampel).
  - **Verifikasi Live Redmi `2209116AG`:** Standard `-O2` APK `ff13-recomp-android-arm64.apk` (`133.26 MB`, `23/23` JNI, `exit code 0`), seluruh UI Launcher/Quick Menu/Performance Overlay, auto-pause (`0` present selama 3s, CPU `21% → 4%`, resume `59.8 FPS`), `Restart` (`:game` PID `28513 → 28681`), `Exit Game`, dan `Logs/ff13.log` terverifikasi live.
- [~] **M7.8 (Track 8 / Beta 2) — Unified Vulkan `1.1–1.3`, Hardware `BC1–BC5 -> ETC2/EAC` Transcoder, Mali Stock & `LSFG+FSR` Fixes, Save/Camera Fixes & ARM64 Crash Diagnostics:**
  - **`.pgorec` Side-by-Side & `sgw.dll` Lite Bypass (`fe3a23f`, `1498fa5`):** paket `.pgorec` terpisah agar PGO Recorder bisa dipasang berdampingan dengan Beta/Release; override `f_C1BC10` (`SgwWrapper_Init`) di `sgw.c` & `overrides.json` membypass pemeriksaan MD5 file `sgw.dll` on-disk.
  - **Unified Vulkan `1.1–1.3` & Hardware `BC -> ETC2/EAC` (`ff13_gpu_driver.cpp`, `dxvk_patches/*`, `d3d9_bridge.cpp`, `d3dx9.cpp`):** satu pintu `ff13_vk_get_instance_proc_addr()` & negosiasi `1.3 -> 1.2 -> 1.1` untuk DXVK + LSFG tanpa duplikasi `libvulkan.so` SDL2; logging DXVK Android (`dxvk_log_android.cpp`); transcoder hardware `BC1..BC5 -> ETC2/EAC` (VRAM 1:1 vs DXT, hemat 4×–8× vs `A8R8G8B8`, lulus uji reference decoder Khronos DFS v1.3 `0/16` mismatch punchthrough alpha); quirk proprietary ARM Mali (`VK_EXT_extended_dynamic_state` & `VK_EXT_robustness2` OFF) + hapus injeksi `D3DLOCK_NOOVERWRITE` pada lock `flags == 0`.
  - **Fix `LSFG + FSR`, Save Game & Kamera (`ff13_lsfg.cpp`, `ff13_fsr.cpp`, `kernel32.c`, `entry_android.c`, `user32.c`):** penyamaan `VK_IMAGE_USAGE_STORAGE_BIT` pada shared AHB, init layout `GENERAL` + external queue handoff, hapus `directNativePass`, dukungan LSFG pada System Stock Vulkan Adreno, ring descriptor FSR `8 -> 32`; pembuatan folder save rekursif + `ERROR_PATH_NOT_FOUND (3)` + peringatan `dxvk_override.conf`; pengiriman `WM_ACTIVATEAPP`/`WM_ACTIVATE (WA_ACTIVE)`/`WM_SETFOCUS` untuk membuka `SysMouse` (kamera touch & analog kanan).
  - **Upgrade ARM64 Crash Backtrace, Tombstone & DXVK Log Zip (`diag_posix.c`, `FF13Log.java`, `CMakeLists.txt`):** menindaklanjuti crash Beta 1 pada `Infinix X6885` (`mt6789` Android 16 API 36, `SIGSEGV host 0x50` pada thread native non-guest 13–21 ms pasca-`FIRST Present()`), `diag_posix.c` sekarang mencetak nama thread, `si_code`, ARM64 `PC`/`LR`/`SP`/`FP`/`PSTATE`/`X0..X30`, `dladdr`, `_Unwind_Backtrace` 24 frame, lalu re-raise sinyal untuk tombstone Android; `Share Log (.zip)` ikut mengemas `Logs/*_d3d9.log` & `Config/dxvk_override.conf`.
  - **Status Verifikasi:** PGO gabungan 3 sesi (`67,434` fungsi termasuk `ff13.profraw` tester Rara), Windows host & kedua APK Beta 2 (`142.74 MB` `PGO+ThinLTO`, `197.47 MB` `PGO-Recorder+ThinLTO`) lulus build & `llvm-nm` audit (`exit code 0`), sudah terpasang + data CLEAN Lite siap di Redmi (`CLEAN Verified`), menunggu uji live 3D in-game & feedback tester Mali/Android 16.

---

## 6. Unknowns & Data yang Masih Harus Diukur (Ground Truth Tracker)

Setiap item di bawah **dilarang ditebak** — wajib diisi setelah diukur di milestone terkait:

| Item | Status | Rencana Pengukuran | Nilai Terukur |
|---|---|---|---|
| Jumlah final fungsi (termasuk `E9` tail-call, jump tables, vtable slots, adjustor thunks) | `[x] MEASURED` | **M1.3** — `tools/recomp/discover.py` | **`62,366` fungsi**, **`1,133` jump tables**, `335` unresolved indirect jumps, **`99.747%`** non-pad `.text` (`config/reports/discovery_summary.json`) |
| Daftar lengkap mnemonic unik di seluruh `.text` `ffxiiiimg.exe` | `[x] MEASURED` | **M1.4** — `tools/recomp/audit_opcodes.py` | **`312` mnemonic unik** (`3,390,376` insn); **`295` didukung (`99.9876%`)**, hanya `loop` (42) & `jecxz` (4) + 15 junk (`config/reports/opcode_audit.json`) |
| Nama eksak 11 ordinal `WS2_32.dll` (`#2,3,4,8,9,11,16,19,21,23,115`) & 5 ordinal `OLEAUT32.dll` (`#2,6,8,9,12`) | `[x] MEASURED` | **M1.2** — `tools/recomp/pe_analyze.py` (`SysWOW64`) | `WS2_32`: `bind, closesocket, connect, htonl, htons, inet_addr, recv, send, setsockopt, socket, WSAStartup`; `OLEAUT32`: `SysAllocString, SysFreeString, VariantInit, VariantClear, VariantChangeType` |
| Daftar fungsi `d3dx9_43.dll` (dari 13 import) yang benar-benar dipanggil di boot & gameplay | `[x] MEASURED` | **M3.2 / M3.6** — Runtime IAT call logger (`m3_battle.log`) | Terpanggil live: `D3DXGetShaderConstantTable` (1.350+ panggilan, SM3.0 `CTAB`), `D3DXCreateTexture`, `D3DXCreateCubeTexture`, `D3DXCreateTextureFromFileInMemoryEx` (PNG `0x474E5089`, `SrcDataSize=0xFFFFFFFF`), `D3DXLoadSurfaceFromMemory`, `D3DXLoadSurfaceFromSurface` |
| CLSID & IID COM persis yang diminta untuk `XAudio2` + format codec suara di `.sdat` | `[x] MEASURED` | **M3.4** — Log `CoGetClassObject`/`CoCreateInstance` & `CreateSourceVoice` (`m3_battle.log`) | XAudio2 2.7 (`XAudio2_7.dll`): `CLSID_XAudio2_27 = {5A508685-A254-4FBA-9B82-9A24B00306AF}`, `CLSID_AudioReverb = {6A93130E-1D53-41D1-A9CF-E758800BB179}`, `CLSID_AudioVolumeMeter = {CAC1105F-619B-4D04-831A-44E1CBF12D57}`; format voice terukur: **MS-ADPCM** (`fmt=5`, 1–2ch ~44.1 kHz) & **PCM16** (`fmt=0`, 2ch 44.1 kHz); mastering 6ch 48 kHz + 8 submix voice |
| Daftar method COM `IDirect3DDevice9` yang dipakai Crystal Tools + apakah memakai `StateBlock` / `OcclusionQuery` / `StretchRect` | `[x] MEASURED` | **M3.1 / M3.7** — Instrumentasi vtable `d3d9_bridge` (`m3_battle.log` & `m3_3d_ok.log`, 3.400 frame) | **41 / 119 method unik** terpanggil (termasuk **`StretchRect`** 8.130×, **`CreateQuery`** 6.801×, **`UpdateSurface`**, `SetScissorRect`, `DrawIndexedPrimitive` 350.646×, `DrawPrimitiveUP` 24.140×, `SetStreamSourceFreq`, `SetVertexShaderConstantB`, `SetPixelShaderConstantB`); `BeginStateBlock`/`EndStateBlock` belum teramati hingga Battle Chapter 1 namun diteruskan penuh |
| Lokasi & format save file PC (`SHGetFolderPathA` CSIDL + path subfolder) | `[x] MEASURED` | **M2.6 / M3.6 / M7.2 / M7.7** — Log argumen `SHGetFolderPathA` & `FindFirstFileA("*.dat")` | CSIDL terukur **`0x001C` (`CSIDL_LOCAL_APPDATA`)** → `SquareEnix/FinalFantasyXIII/save/ff13-XX.dat`; enumerasi `FindFirstFileA("*.dat")` terverifikasi live di Windows (`generated/data/saves/...`) & Android (`/sdcard/FF13-Recomp/Saves/...`, dengan migrasi non-destruktif dari path legacy `com.ff13recomp.app`) |
| Target perangkat Android (SoC, GPU Adreno/Mali, Android API, RAM) | `[x] MEASURED` | **M4.1** — `adb shell getprop` & `/proc/meminfo` | **`2209116AG` (`sweet_id2`)**, SoC **`sm6150`** (Snapdragon 732G), GPU **`adreno`** Vulkan, **Android 13 (API 33)**, ABI `arm64-v8a`, RAM **`5,701,476 kB`** (~6 GB) |

---

## 7. Risiko Teknis Utama & Mitigasi

| Risiko | Dampak | Mitigasi |
|---|---|---|
| **Multi-threading Crystal Tools** (`CreateThread`, `TlsAlloc`, `Interlocked*`) | Race condition / corrupt state jika pakai global register | Wajib pakai lifter model `CPU *c` per thread + TIB terisolasi (`D1`). |
| **Vtable adjustor thunks terlewat** (`sub ecx, [ecx-4]; jmp real`) | `ICALL unresolved` → return `0` → crash telat ratusan instruksi kemudian | Panen seluruh pointer `.rdata`/`.data` ke `.text` di **M1.3** dengan bound ketat + crash-fast pada unresolved `ICALL` saat bring-up. |
| **Perbedaan `wchar_t` & `long` di Android ARM64 (LP64)** | Struct Win32 rusak saat cross-compile dari Windows LLP64 | Pakai tipe ukuran eksplisit (`uint32_t`, `uint16_t` untuk UTF-16 guest) di seluruh runtime HLE sejak **M2**. |
| **Deadlock cross-thread `SendMessage`/`UpdateWindow`/`ShowWindow`** | Hang diam saat boot atau first `Flip`/`Present` | Jalankan message pump di thread pemilik window; hindari blocking send antar thread (catatan `PIPELINE.md`). |
| **No-op stub pada Recording API (D3D9 StateBlock)** | Visual korup (render 3D memakai state 2D) | Jangan no-op `BeginStateBlock`/`EndStateBlock`/`ApplyStateBlock`; teruskan ke D3D9/DXVK atau rekam penuh. |
| **Quirk PC FF13 (59.94 FPS & dynamic UI VB)** | Cutscene facial anim rusak / stutter berat di DXVK | Terapkan temuan `FF13Fix.ini` pada frame pacer & buffer discard strategy di **M3/M5**. |

---

## 8. Log Progres & Sesi

| Tanggal | Sesi | Milestone | Ringkasan Progres | Status Build / Uji |
|---|---|---|---|---|
| `2026-12-17` | Sesi 1 | **M0** | Binary census penuh `ffxiiiimg.exe` (`docs/ff13-census.md`), deteksi toolchain lokal, migrasi bersih ke `D:\Data\Vscode\ff13-recomp`, pembuatan `HANDOFF.md`. | Read-only census script (`exit code 0`), belum ada build. |
| `2026-12-17` | Sesi 2 | **Planning + Git + M1 SELESAI** | Inisialisasi Git (`main`), `ROADMAP.md`, M1.1–M1.4 (`62,366` fn, `99.747%` `.text`, kunci **D1**), M1.5 (`tools/recomp/lift.py` + 7 SSE2 fixes → `61,945` fn / 64 chunk C / `0` real user-mode trap + `runtime/cpu/`), M1.6 (`tools/verify/difftest.py` hardware x86-32 vs C 64-bit → `45/45` passed). | `clang-cl` x64 compile test (`exit code 0`), difftest x86-32 hardware (`45/45`, `exit code 0`). Siap masuk **M2**! |
| `2026-12-17` | Sesi 3 | **Standarisasi Proyek & Rules** | Penataan standar `build/`, `config/`, `generated/`, `tools/` (`tools/paths.py`), migrasi standar arsitektur ke root `ARCHITECTURE.md` & aturan wajib ke `RULES.md`, tambah `CHANGELOG.md` & `LICENSES/`, `.gitignore` untuk `AGENTS.md` & `docs/`, serta aturan trailer `Co-Authored-By:` pada setiap commit. | Verifikasi ulang `pe_analyze.py`, `audit_opcodes.py`, dan `difftest.py` (`45/45`). |
| `2026-12-17` | Sesi 4 | **M2 SELESAI (Host Validation Build)** | Bangun `CMakeLists.txt`, `tools/build/build_win.ps1`, dan seluruh runtime M2 (`loader/`, `win32/`, `com/`, `middleware/`, `graphics/`, `input/` — semua 271 static imports + `sgw.dll` + `IDxDiagProvider`). Perbaiki bug switch 2-level MSVC 9.0 di `discover.py` (`99.817%` `.text`, `0x00405120` terselamatkan). | `ff13_host.exe` (`82 MB`, `exit code 0`), `difftest.py` (`45/45`, `exit code 0`), boot nyata FF13 lolos CRT + `sgw.dll` + `IDxDiagProvider` + `SQEX.CDev.Engine.Framework.MainWindow` + 8 worker thread hingga **`Direct3DCreate9 #2` (`0x00EB8D74`, `HOST_EXIT=0`)**. Siap masuk **M3**! |
| `2026-12-18` | Sesi 5 | **M3 SELESAI (Host Full Bring-Up: First `Present()` → Title Screen → 3D Battle)** | Bangun native D3D9 32-to-64 COM bridge (`297` method / `15` interface + Crystal Tools `0xB00BEED0` unwrap), `d3dx9_43` HLE (13 fungsi + SM3.0 `CTAB`), XAudio2 2.7 COM HLE + software mixer (`waveOut`), `DINPUT8` + real Win32 `HWND`, O(1) page-commit bitmap (`60×` speedup ke 60 FPS), CRT native overrides (`memset`/`memcpy`/`memmove`), fix lifter SSE2 `movsd [mem], xmm`, dan dummy 1-frame double-buffered Bink2 skip. | `ff13_host.exe` (`exit code 0`), `difftest.py` (**`46/46 PASSED`**, `exit code 0`), regresi M2 `--stop-at-d3d9` (`exit code 0`). Live verified: Square Enix logo → Title Screen interaktif → Settings (`Keyboard Settings`) → New Game → Chapter 1 3D Hanging Edge cutscene & **live 3D Manasvin Warmech battle** (3.400 frame, 978 PS / 594 VS / 412 tex / 350.646 `DrawIndexedPrimitive`, audio `max_peak=32767`, `exit code 0`). Siap masuk **M4**! |
| `2026-12-18` | Sesi 6 | **M4 SELESAI 100% (Android ARM64 Bring-Up: Live 3D Hanging Edge di Snapdragon 732G / Adreno 618 Vulkan)** | Porting penuh runtime POSIX/Android (`diag_posix.c`, `kernel32.c`, `winmm.c`, `bink2.c`, `d3dx9.cpp` zlib PNG), platform layer SDL2/Vulkan/AAudio/Gamepad/Touch (`platform_sdl.c`, `entry_android.c`, `FF13Activity`, `LauncherActivity`), build out-of-tree `libSDL2.so` + `libdxvk_d3d9.so` + 64 chunk ARM64 `libmain.so` (`android/jni/CMakeLists.txt`, `tools/build/build_android.ps1`), fix local save `sgw.c` (`IsCloudEnabled() -> 0`), dan tambah fallback dekompresi software universal BC1–BC5 (`DXT1`–`DXT5`, `ATI1`/`ATI2`) → `A8R8G8B8` di `d3d9_bridge.cpp` & `d3dx9.cpp`. | `ff13-recomp-debug.apk` (`118.96 MB`, `apksigner verify` `exit code 0`), `build_win.ps1` (`exit code 0`), x86-32 difftest (`46/46`), real ARM64 silicon difftest di `2209116AG` (`45/46` + 1 IEEE-754 qNaN sign bit). **Live verified di HP `2209116AG` (Android 13, Adreno 618):** First `Present()` → Logo → Title Screen → sentuh multi-touch `NEW GAME` / `NORMAL MODE` → **Chapter 1 3D Hanging Edge (Lightning & Manasvin Warmech, 4.290+ frame, 1.300+ shader, 200+ tekstur BC, AAudio aktif, `TOTAL PSS 1.00 GB`, 0 crash)**. Siap masuk **M5**! |
| `2026-12-18` | Sesi 7 | **M5 + M5.2 SELESAI 100% (Optimasi Penuh ARM64, Touch HUD, Static Bink2 `KB2i` & Eliminasi Stall 3D)** | Native Android `TouchOverlayView` + live FPS badge; per-`Waitable` fair `handoff`; lock-free COM table; `FastEventQuery` (`EVENT` + `TIMESTAMP`/`TIMESTAMPDISJOINT`/`TIMESTAMPFREQ`, hapus 37% GPU-drain stall `f_EAFD50`); `dxvk_device_cached.cpp` 64-entry LRU `VkFramebuffer` cache (hapus ~90% CS thread `vkCreateFramebuffer`); promosi `D3DPOOL_MANAGED` VB/IB ke `DIRECT` (hapus 41.87% `FlushBuffer` `__memcpy`); `-Wl,-Bsymbolic` (hapus 62.000 PLT stub) + `-march=armv8.2-a` di `libdxvk_d3d9.so`; 7 NEON/`qsort` overrides (`f_4559B0`, `f_455F00`, `f_4586C0`, `f_1011D90`, `f_711F40`, `f_710860`, `f_4584C0`); dan static recompilation `bink2w32.dll` (`659` fn, `0` trap, `KB2i` + XAudio2 5.1). Rencana **M6** dicatat untuk sesi berikutnya. | `ff13-recomp-debug.apk` `0.5-m5` (`119.15 MB`, `libmain.so` `85.11 MB`, `exit code 0`), `build_win.ps1` (`0` warning, `exit code 0`), `difftest 46/46`, M2 gate `exit code 0`. **Live Windows:** FMV `KB2i` `LMV` `1280×736` 60.0 FPS + audio 5.1. **Live Android `2209116AG` (720p Adreno 618 stock):** Title **58.1–59.8 FPS**, Menu/Load **46.2–59.6 FPS**, 3D Hanging Edge awal **21.6–24.8 FPS**, close-up berat **10.6–14.5 FPS**, `simpleperf` bersih (0 simbol > 2.5%), `bink2w32.dll` ARM64 aktif, 0 crash. |
| `2026-12-18` | Sesi 8 | **M6 SELESAI 100% (Full Touch Controls, Settings UI, Turnip Custom Driver, `f_C77820`, Vulkan LSFG & On-Device Bink2 FMV)** | Full 16-tombol touch gamepad + `LayoutEditor`, tabbed `SettingsDialog` (`AppSettings`), `libadrenotools` custom Turnip loader (`GpuDrivers`, `ff13_gpu_driver.cpp`, crash-guard 20s), `f_C77820` (`zlib_inflate_fast`), Vulkan LSFG `3.1/3.1P` (`libff13_gpu_lsfg.so`, AHB ping-pong max 720p, SPIR-V cache `26/26 hit`, HUD terpisah `FPS` asli + `\| LSFG xx`). | `ff13-recomp-debug.apk` `0.6-m6` (`135.11 MB`, `exit code 0`), `build_win.ps1` (`exit code 0`), `difftest 46/46`. **Live Android `2209116AG`:** Turnip T30 (`HW_BC=1`, `AHB=1`), Bink2 `KB2i` `LMV` **59.6–60.5 FPS** + `OPN` live, 3D 540p **18.0–27.9 FPS** (LSFG Off), LSFG `2x 3.1P` (**Title `20.6 \| LSFG 41`**, **3D Battle `12.8–14.8 \| LSFG 25–28`**, `TOTAL PSS 1.01 GB`, 0 crash). |
| `2026-12-18` | Sesi 9 | **M7 Tracks 1–3 SELESAI (DXVK TBDR, AMD FSR 1.0, LSFG 4-Slot & FMV Auto-Bypass, 4 NEON Overrides, Save `.dat`, Lifecycle & Thermal Control; Track 4 Ditunda)** | Out-of-tree DXVK TBDR (`VK_KHR_load_store_op_none` + `dxvk_renderpass_tbdr.cpp` + 128-entry `VkFramebuffer` cache); AMD FidelityFX FSR 1.0 (EASU+RCAS) Vulkan fragment upscaler (`ff13_fsr.{h,cpp}`, `gen_fsr_spv.py`); LSFG 4-slot pipelined ring + zero-blit `directNativePass` + FMV auto-bypass (`0 ms` resume) + compute-aware frame pacer; 4 NEON overrides (`f_457E50`, `f_455D80`, `f_455840`, `f_458460`); verifikasi enumerasi save `.dat` Windows & Android; Title frame-0 guard; `AudioFocusRequest` + `onPause`/`onResume` AAudio pause; serta thermal/ADPF control + progressive worker `Sleep(0)` backoff. | `build_win.ps1` (`exit code 0`, 0 warning), `build_android.ps1 -LiftedOpt -O2 -LiftedJobs 4` (`135.35 MB`, `18` JNI / `15` GPU+LSFG+FSR exports, `exit code 0`), `difftest 46/46`, `check_m7_overrides.py` (`500/500` bit-exact), Windows 700-frame Title (`510,127/518,400` non-black). **Live Android `2209116AG`:** `VK_KHR_load_store_op_none` aktif, `simpleperf` 6s 3D samples **`9,941 → 8,945` (-10.0%)**, FSR 1.0 + LSFG 2x live di 3D Battle (**`FPS 10.3 \| LSFG 20`**), `directNativePass` FSR Off (**`FPS 12.4 \| LSFG 25`**, hemat ~16.6 ms/frame), FMV auto-bypass + `0 ms` resume, `onPause`/`onResume` `AudioFocus` & `AAudioStream_requestPause`, thermal HUD `36–40°C`, `TOTAL PSS 1.06 GB`, 0 crash. |
| `2026-12-18` | Sesi 10 | **M7 Track 5 SELESAI (Raw Performance: 9 Live Engine FX Toggles, `240p`, `-MSAA`/`-Shadow`, Audio Low-CPU, `f_FFFFB0` & A/B Turnip vs Stock Vulkan)** | Tambah mekanisme `wrap_overrides` di `lift.py` + 9 hook grafis live-reversible (Shadows, Bloom, DOF, Blur, Volumetric Light, PostFX Master, Dynamic Lighting, Particles, Fog), live `SetSamplerState` (Filter + Mip LOD) & auto-clamp `SetViewport`, mode `424×240` (`240p`), CLI `-MSAA=0/2/4` (default `0`, matikan 4x MSAA bawaan FF13) & `-Shadow=256..1024`, Audio Low-CPU/Silent Drain (`xaudio2.c`), override `f_FFFFB0` spinlock backoff, serta tab **`Effects`** dengan 1-click preset (`Default / Performance / Ultra Raw FPS`). | `lift.py` (`61,928` fn, `0` trap), `difftest 46/46`, `check_m7_raw.py` (`exit 0`), `build_win.ps1` (`0` warning, `exit 0`), Windows `424×240` Ultra Raw 500 frame (`60.0 FPS`, `100,912/101,760` non-black), `build_android.ps1` (`135.39 MB`, `20/20` JNI, `exit 0`). **Live Android `2209116AG`:** `540p Ultra Raw` **`18.5–29.2 FPS`** (steady battle **`19.3–19.9 FPS`** vs live toggle `Default` `15.6–15.9 FPS`, `+26%`, `PSS 985 MB`, `simpleperf` `8,945 → 8,588`); `240p Ultra Raw` Turnip **`22.0–28.9`** cutscene / **`17.0–20.0`** battle (`PSS 1,034 MB`) vs Stock Vulkan **`24.9–27.7`** / **`16.9–20.4`** (`PSS 1,224 MB`, stutter `0.4 FPS / 2482 ms` identik saat kompilasi shader baru DXVK 1.9.2b). |
| `2026-12-18` | Sesi 11 | **M7 Track 6 SELESAI (PC 65k-Fn PGO Census, Engine Pacer Unlock, 24 Bit-Exact Overrides, `D3d9StateCache`, Flicker-Free `dxvk-async` & Full `-O2 + PGO + ThinLTO` Windows + Android)** | Sensus PGO PC 65.614 fungsi + telemetri `[perf]`; unlock frame-pacer `16.683 ms` (`rt_wrap_E8D220`/`E8D460` + worker pump `0x0040E880` `4 ms` burst + `rt_wrap_822690`); 20 `host_overrides` baru + `rt_wrap_BED460` (`>170k` vektor bit-exact `0` mismatch); `D3d9StateCache` (`13k–20k` dedup/frame + invalidasi Stream 0 `DrawPrimitiveUP`); out-of-tree flicker-free `dxvk_graphics_async.cpp`; serta pipeline penuh `-O2 + PGO + ThinLTO` atas seluruh 64 chunk C + runtime di Windows x64 & Android ARM64 (`4.12B` hit gabungan 2 run live). | `lift.py` (`61,928` fn, `-115k` baris), `difftest 46/46`, M2 gate `exit 0`, PC `-O2 + PGO + ThinLTO` (`91.6s → 57.7s` `1.59×`, `busy/draw >2.0×`), Android Stage 2 `-O2 + PGO + ThinLTO` (`141.72 MB`, `libmain.so` `87.33 MB`, `exit 0`). **Live Android `2209116AG`:** cutscene 3D **`32.0–44.4 FPS`**, full ATB battle **`27.4–32.0 FPS`** (`30.4` avg vs lama `17.0–20.0`), field A/B pacer `19.3 → 29.7–31.4 FPS` (**`+54–60%`**), `simpleperf` `__memcpy` `4.54% → 1.52%` (-67%), 0 kedip karakter, 0 freeze pasca-attack. |
| `2026-12-19` | Sesi 12 | **M7 Track 7 SELESAI (CLEAN Modular Archives, `com.shiinobu.ff13`, `BetaGate`, Workspace Title-Case, DOAX3S UI, Auto-Pause & Top-Center Performance Overlay)** | Kemas arsip CLEAN modular (`FF13_CLEAN_Base_Lite.7z` + 6-part `FF13_CLEAN_Movie_Pack_US.7z` + `SHA256SUMS.txt` di `generated/packages/clean/`); commit Track 6 (`3d4792b..fa1f535`); migrasi package & 23 JNI ke `com.shiinobu.ff13` + channel Release/Beta/Test-Track + `BetaGate` & repo publik `shiinobu/ff13-beta-android`; workspace `/sdcard/FF13-Recomp[-Beta]/` Title-Case + `.nomedia` + `README.txt` + unified newest-first `Logs/ff13.log` (`LogShareProvider`, crash & tombstone); DOAX3S Portrait Launcher (`ff13_banner.png`, `ic_launcher.png`, CLEAN SHA-256) & 2-column Landscape Quick Menu (`Restart`, true `Exit Game`, `LSFG` auto-disable); hidden `PAD`, centered `SKIP/⚙/PAUSE`, native auto-pause `rt_d3d9_set_game_paused`, serta Top-Center 1 Hz integer Performance Overlay (`Off/Minimal/Compact/Full+Graph`). | `7z t` (`rc=0` semua 7 arsip CLEAN); `build_android.ps1 -LiftedOpt -O2 -LiftedJobs 4` (`133.26 MB`, v3-signed, `23/23` JNI, `exit code 0`); `shiinobu/ff13-beta-android` (`093c6d5`, raw `beta-channel.json` HTTP 200). **Live Android `2209116AG`:** Portrait Launcher CLEAN Verified, workspace Title-Case & `Logs/ff13.log` terfilter paket, auto-pause `0` present / CPU `21% → 4%` / resume `59.8 FPS`, Quick Menu 2-kolom + `LSFG` auto-disable, `Restart` (`:game` PID `28513 → 28681`), `Exit Game` bersih ke Home Screen, dan Performance Overlay `Compact`/`Full+Graph` tanpa overlap. |
| `2026-12-19` | Sesi 13 | **M7 Track 8 / Beta 2 (Unified Vulkan `1.1–1.3`, Hardware `BC -> ETC2/EAC`, Mali & `LSFG+FSR` Fixes, Save/Camera Fixes & ARM64 Crash Backtrace)** | Commit `.pgorec` side-by-side (`fe3a23f`) & bypass MD5 `sgw.dll` (`1498fa5`); audit log/video/screenshot & merge `ff13.profraw` tester Discord (`67,434` fungsi); satukan loader Vulkan `1.1–1.3` (`ff13_vk_*`, `dxvk_instance_custom.cpp`, `dxvk_sdl2_exts_custom.cpp`, `dxvk_log_android.cpp`); bangun transcoder hardware `BC1..BC5 -> ETC2/EAC` (VRAM 4×–8× lebih hemat di System Stock Vulkan); matikan `VK_EXT_extended_dynamic_state` & `VK_EXT_robustness2` di Mali Stock + hapus `D3DLOCK_NOOVERWRITE` tak aman; perbaiki UBWC/AFBC `STORAGE_BIT`, layout init, swapchain hold & ring FSR `8->32` pada `LSFG+FSR`; perbaiki Save rekursif + `ERROR_PATH_NOT_FOUND` & `WM_ACTIVATE` kamera; audit crash Android 16 (`Infinix X6885` `SIGSEGV host 0x50` thread native non-guest) lalu upgrade `diag_posix.c` (ARM64 `PC`/`LR`/`X0..X30`, `dladdr`, `_Unwind_Backtrace` 24 frame, re-raise tombstone) & `FF13Log.shareLogZip()` (`*_d3d9.log`, `dxvk_override.conf`). | Khronos DFS v1.3 ETC2/EAC decoder test (`0/16` alpha mismatch, `39.89 dB` PSNR, `exit 0`); `llvm-profdata merge` (`67,434` fn, `exit 0`); `ff13_host` Windows (`exit 0`); kedua APK Beta 2 (`142.74 MB` `PGO+ThinLTO`, `197.47 MB` `PGO-Recorder+ThinLTO`, v3-signed, `llvm-nm` clean, `exit 0`); terpasang di Redmi `2209116AG` + data CLEAN Lite (`99/99` zone) & cold-boot Launcher (`1042 ms`, `CLEAN Verified`). Uji live 3D in-game & Mali Android 16 menyusul. |
