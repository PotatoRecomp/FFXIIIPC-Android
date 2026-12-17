# ROADMAP & MAPPING — Final Fantasy XIII Static Recompilation (`ff13-recomp`)

> **Dokumen Tracking Bersama (User & Agent)**  
> **Target Binary:** `D:\[[ Game Instal ]]\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe`  
> **SHA-256:** `0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75`  
> **Arsitektur:** `PE32` (`x86` 32-bit), MSVC 9.0 (CRT static), Fixed `ImageBase = 0x00400000`, `EntryRVA = 0x00C13B3C` (`VA 0x01013B3C`), `BaseReloc = 0`, `TLS = []`  
> **Terakhir Diperbarui:** `2026-12-17`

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
| **M1** | Function Discovery, Lifter & Difftest | `[x]` | Pilih lifter `CPU *c`, panen semua fungsi/jump table/vtable, lift ke C, difftest | 0 unsupported opcode di jalur utama; difftest GPR/flags/SSE1/x87 lulus | **Lulus (`61,945` fn lifted, `0` real SSE2/user trap, `45/45` difftest x86-32 hardware, `clang-cl` exit `0`)** |
| **M2** | Host Validation Build (Windows) | `[x]` | Kompilasi C hasil lift + runtime Win32 minimal + diagnostics | Lolos CRT init, inisialisasi window/thread, mencapai `Direct3DCreate9` tanpa unresolved `ICALL` | **Lulus (`ff13_host.exe` 82 MB `exit 0`, lolos CRT/`sgw.dll`/`IDxDiagProvider`/`D3DCAPS9`/MainWindow/8 worker thread → `Direct3DCreate9 #2` @ `0x00EB8D74`, `HOST_EXIT=0`)** |
| **M3** | Host Full Bring-Up (`Present()` → Gameplay) | `[ ]` | Bridge D3D9 native Windows + `d3dx9_43` + XAudio2 + DInput8 | First `Present()`, Title Screen interaktif, masuk gameplay 3D + audio stabil di PC | Belum dimulai |
| **M4** | Android ARM64 Bring-Up (NDK + DXVK) | `[ ]` | Cross-compile `arm64-v8a` + DXVK-Native Vulkan + SDL2/AAudio/Gamepad | APK terpasang via `adb`, First `Present()` & gameplay berjalan di perangkat Android | Belum dimulai |
| **M5** | Profiling, Optimasi & Bink2 Video | `[ ]` | `simpleperf`/`Perfetto`, hot-function NEON, quirk FF13Fix, decoder `.wmp` | Frame pacing stabil (≤ 59.94 FPS cutscene-safe), bottleneck utama terukur & beres, video Bink2 jalan | Belum dimulai |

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
├── ROADMAP.md                 (ada) Dokumen planning & tracking milestone (M0–M5)
├── LICENSES/                  (ada) Notice pihak ketiga & lisensi upstream (Skyrim_Android, pcrecomp)
├── docs/                      (ada, git-ignored sementara) Catatan riset & census lokal
├── refs/                      (ada, git-ignored) pcrecomp/, Skyrim_Android/, mafia2-re/, nfsmwpc-recompiled/ (read-only)
├── config/                    (ada) ff13/{ff13_config.json, overrides.json}, reports/{discovery_summary,opcode_audit,lift_summary}.json
├── tools/                     (ada) paths.py, recomp/{pe_analyze,discover,audit_opcodes,lift}.py, verify/difftest.py, build/
├── generated/                 (git-ignored) analysis/, lifted/, cache/, data/, logs/, runs/, tasks/
├── runtime/                   (ada) Host/Android runtime C11/C++20:
│   ├── cpu/                         CPU state struct, flags, x87, SSE1/SSE2, simulated TIB (FS:[0])
│   ├── loader/                      PE image mapper, stack, thread/TIB manager, VEH/signal crash & ICALL trace
│   ├── win32/                       KERNEL32, USER32, GDI32, WINMM, ADVAPI32, VERSION, SHELL32, IMM32, WS2_32
│   ├── com/                         ole32, OLEAUT32, XAudio2 HLE
│   ├── graphics/                    d3d9_bridge (Host D3D9 / Android DXVK-Native) + d3dx9_43 HLE
│   ├── input/                       DirectInput8 + keyboard/mouse -> SDL2 / Android Gamepad / Touch
│   └── middleware/                  bink2w32 (stub M2/M3 -> FFmpeg M5) + sgw.dll offline stub
├── android/                   (M4)  Gradle/NDK CMake project, JNI/SDL2 glue, DXVK-Native build, libadrenotools
├── CMakeLists.txt             (M2)  Build Host Windows (Ninja + MSVC/Clang-CL) & cross-compile switch
└── build/                     (git-ignored) win/, android/, android-native/, tests/{difftest,m1_check}/
```

---

## 3. Decision Log (Keputusan Arsitektur Kunci)

| ID | Topik | Status | Pilihan / Opsi | Alasan & Catatan Fakta |
|---|---|---|---|---|
| **D1** | Model Lifter x86-32 → C | `[DECIDED]` | **Dipilih:** basis `refs/Skyrim_Android/tools/lift.py` + `runtime/x86.h` (`CPU *c` + register/flags lokal + memori 4 GiB `MEM + addr`), ditambah handler `loop`/`jecxz` + referensi `pcrecomp` untuk `bink.c`/`recomp_trace.c` | Terverifikasi di **M1.1 & M1.4**: `pcrecomp/lift32_cpu.py` mengasumsikan host 32-bit (`*(uint32_t*)(uintptr_t)a`) dan tanpa `CPUID`/`RDTSC`. `Skyrim_Android/tools/lift.py` mendukung 64-bit Host & Android ARM64, multi-thread `__atomic_*` (`LOCK`/`cmpxchg`), `c->fs_base` TEB, dan lulus dry-run **`99.9876%`** (`3,389,957 / 3,390,376` instruksi, `0` exception) atas `ffxiiiimg.exe`. |
| **D2** | Model Memori Guest (32-bit VA di Host 64-bit) | `[DECIDED]` | Base-offset `g_mem_base` (alokasi window 4 GB / reservasi VA contiguous) dengan terjemahan `MEM32(va)` | Menjamin kode yang sama jalan di Windows x64 (Host M2/M3) dan Android ARM64 (M4/M5) tanpa bergantung pada peta alamat rendah OS. |
| **D3** | Strategi Grafis M2/M3 vs M4 | `[DECIDED]` | **M2/M3:** bridge ke native Windows `d3d9.dll` dulu → **M4:** ganti backend ke **DXVK-Native (D3D9 → Vulkan)** | Memisahkan bug lifter/HLE dari bug driver Vulkan/DXVK. Debug di PC Windows jauh lebih cepat. |
| **D4** | Penanganan Video Bink2 (`.wmp`, 20.36 GB) | `[DECIDED]` | **M2/M3/M4 awal:** Stub `bink2w32.dll` (22 fungsi, skip bersih) → **M5:** FFmpeg `libavcodec` Bink2 | Memotong waktu ke *first playable* dan menghemat ~20 GB saat iterasi awal deploy ke Android. |
| **D5** | Binary & Proxy yang Dipakai | `[DECIDED]` | Target **hanya** `ffxiiiimg.exe` (SHA-256 terverifikasi). Abaikan `untouched.exe` (SteamStub `.bind`) dan `d3d9.dll` (FF13Fix) | Quirk dari `FF13Fix.ini` (frame pacer 59.94 FPS & dynamic UI VB discard) dijadikan referensi desain di M3/M5, bukan di-recompile. |

---

## 4. Peta Lengkap Permukaan HLE (15 Static DLL / 271 Fungsi + 2 Dynamic DLL)

Semua jumlah dan nama fungsi di bawah **diukur langsung** dari Import Directory `ffxiiiimg.exe` (0 delay-load DLL, CRT linked statis).

### 4.1 Ringkasan Modul HLE

| DLL | Jml Fn | Target Fase | Referensi Lokal Utama | Strategi Implementasi | Status |
|---|---:|:-:|---|---|:-:|
| `KERNEL32.dll` | 135 | **M2** | `refs/pcrecomp/runtime/win32hle/kernel32*.c`, `refs/Skyrim_Android/runtime/` | HLE penuh: memory, file I/O, threading, sync, TLS, locale, dynamic load, SEH | `[ ]` |
| `USER32.dll` | 52 | **M2 / M3** | `refs/pcrecomp/runtime/win32hle/user32.c`, `refs/Skyrim_Android/runtime/user32.c` | Window/message loop minimal di M2; display settings, input, clipboard, cursor di M3 | `[ ]` |
| `bink2w32.dll` | 22 | **M2 (stub) → M5** | `refs/pcrecomp/runtime/win32hle/bink.c`, `refs/mafia2-re/src/native/bink.cpp` | Stub skip video bersih di M2–M4; decoder FFmpeg Bink2 + audio sync di M5 | `[ ]` |
| `d3dx9_43.dll` | 13 | **M3** | `refs/Skyrim_Android/runtime/d3d9_bridge.cpp`, `refs/nfsmwpc-recompiled/` | HLE 13 utilitas texture/surface/volume/shader constant table (cek mana yang terpanggil dulu) | `[ ]` |
| `WS2_32.dll` | 11 | **M2 (stub)** | `refs/pcrecomp/runtime/win32hle/wsock32.c` | Ter-resolve dari `SysWOW64`: `WSAStartup`, `socket`, `bind`, `connect`, `send`, `recv`, `closesocket`, `setsockopt`, `htons`, `htonl`, `inet_addr` — stub offline bersih | `[ ]` |
| `GDI32.dll` | 10 | **M2 / M3** | `refs/pcrecomp/runtime/win32hle/gdi32.c` | Font/pen/text/stock object stub atau minimal (umumnya hanya debug/error UI) | `[ ]` |
| `WINMM.dll` | 6 | **M2 / M3** | `refs/pcrecomp/runtime/win32hle/winmm.c` | `timeGetTime`, `timeBeginPeriod`/`EndPeriod`, `timeGetDevCaps`, `timeSetEvent`/`KillEvent` (callback thread!) | `[ ]` |
| `ole32.dll` | 6 | **M3** | `refs/pcrecomp/runtime/win32hle/ole32.c`, `refs/Skyrim_Android/runtime/xaudio2.c` | `CoInitialize*`/`CoUninitialize`/`CoCreateInstance` → dispatch COM ke XAudio2 HLE | `[ ]` |
| `OLEAUT32.dll` | 5 | **M2 (stub)** | `refs/pcrecomp/runtime/win32hle/ole32.c` | Ter-resolve dari `SysWOW64`: `SysAllocString` (`#2`), `SysFreeString` (`#6`), `VariantInit` (`#8`), `VariantClear` (`#9`), `VariantChangeType` (`#12`) | `[ ]` |
| `d3d9.dll` | 3 | **M2 (hook) → M3** | `refs/Skyrim_Android/tools/gen_d3d9_bridge.py`, `refs/Skyrim_Android/runtime/d3d9_bridge.cpp`, `refs/mafia2-re/src/native/d3d9.cpp` | `Direct3DCreate9` + COM vtable bridge (IDirect3D9, Device9, Resources, Shaders); `D3DPERF_*` no-op | `[ ]` |
| `VERSION.dll` | 3 | **M2 (stub)** | `refs/pcrecomp/runtime/win32hle/` | `GetFileVersionInfoSizeA`, `GetFileVersionInfoA`, `VerQueryValueA` | `[ ]` |
| `SHELL32.dll` | 2 | **M2** | `refs/pcrecomp/runtime/win32hle/` | `SHGetFolderPathA` (arah ke folder save lokal/Android), `DragAcceptFiles` (no-op) | `[ ]` |
| `ADVAPI32.dll` | 1 | **M2** | `refs/pcrecomp/runtime/win32hle/advapi32.c` | `GetUserNameA` (kembalikan nama user konstan) | `[ ]` |
| `IMM32.dll` | 1 | **M2 (stub)** | — | `ImmAssociateContext` (return `0` / no-op) | `[ ]` |
| `DINPUT8.dll` | 1 | **M3** | `refs/Skyrim_Android/runtime/dinput.c`, `refs/pcrecomp/runtime/win32hle/dinput.c` | `DirectInput8Create` + COM `IDirectInput8A` / `IDirectInputDevice8A` → SDL2/Android Gamepad | `[ ]` |
| `sgw.dll` *(dyn)* | 1 | **M2 (stub)** | — | Diload lewat `LoadLibraryA`; 1 export `white_steam_init` → stub sukses offline | `[ ]` |
| `XAudio2_0.dll` *(dyn)* | COM | **M3** | `refs/Skyrim_Android/runtime/xaudio2.c`, `refs/nfsmwpc-recompiled/` | Dibuat via `CoCreateInstance` / `LoadLibraryA` → XAudio2 HLE (Host audio → Android AAudio/SDL2) | `[ ]` |

---

### 4.2 Checklist Detail Fungsi Kritis per Subsistem

#### A. Grafis (`d3d9.dll` — 3 fn & `d3dx9_43.dll` — 13 fn)
- [ ] `d3d9.dll`: `Direct3DCreate9` (COM bridge `IDirect3D9` + `IDirect3DDevice9` + textures/surfaces/buffers/shaders/stateblocks)
- [ ] `d3d9.dll`: `D3DPERF_BeginEvent`, `D3DPERF_EndEvent` (no-op return `0`)
- [ ] `d3dx9_43.dll` — Texture & Surface Creation/Copy:
  - [ ] `D3DXCreateTexture`
  - [ ] `D3DXCreateVolumeTexture`
  - [ ] `D3DXCreateCubeTexture`
  - [ ] `D3DXCreateTextureFromFileInMemoryEx`
  - [ ] `D3DXLoadSurfaceFromMemory`
  - [ ] `D3DXLoadSurfaceFromSurface`
  - [ ] `D3DXLoadVolumeFromMemory`
  - [ ] `D3DXSaveSurfaceToFileInMemory`
- [ ] `d3dx9_43.dll` — Shader & Constant Table:
  - [ ] `D3DXGetVertexShaderProfile` (return `"vs_3_0"`)
  - [ ] `D3DXGetPixelShaderProfile` (return `"ps_3_0"`)
  - [ ] `D3DXGetShaderConstantTable` (parser bytecode SM3.0 CTAB — krusial untuk 124 `vs_3_0` + 180 `ps_3_0`!)
  - [ ] `D3DXCompileShader`
  - [ ] `D3DXCompileShaderFromFileA`

#### B. Video Bink2 (`bink2w32.dll` — 22 fn)
- [ ] **Fase Stub (M2/M3):** Semua 22 fungsi terhubung ke shim aman (video langsung selesai / tidak hang):
  - Core lifecycle: `_BinkOpen@8`, `_BinkClose@4`, `_BinkNextFrame@4`, `_BinkWait@4`, `_BinkShouldSkip@4`, `_BinkPause@8`, `_BinkGetRealtime@12`
  - Async & Frame Buffers: `_BinkStartAsyncThread@8`, `_BinkRequestStopAsyncThread@4`, `_BinkWaitStopAsyncThread@4`, `_BinkDoFrameAsync@12`, `_BinkDoFrameAsyncWait@8`, `_BinkGetFrameBuffersInfo@8`, `_BinkRegisterFrameBuffers@8`
  - Audio & I/O & Memory: `_BinkOpenXAudio2@4`, `_BinkSetSoundSystem@8`, `_BinkSetSoundTrack@8`, `_BinkSetSpeakerVolumes@20`, `_BinkSetIO@4`, `_BinkSetIOSize@4`, `_BinkSetMemory@8`, `_RADTimerRead@0`
- [ ] **Fase Playback Nyata (M5):** Sambungkan ke FFmpeg `libavcodec` (Bink2 `.wmp`) + upload YUV/YUVA ke D3D9/DXVK + kirim PCM ke XAudio2 HLE.

#### C. Audio & COM (`ole32.dll` — 6 fn, `OLEAUT32.dll` — 5 ordinal, `XAudio2_0.dll`)
- [ ] `ole32.dll`: `CoInitialize`, `CoInitializeEx`, `CoUninitialize`, `CoCreateInstance`, `CoGetClassObject`, `CoSetProxyBlanket`
- [ ] `OLEAUT32.dll`: Resolve & verifikasi arti ordinal `#2`, `#6`, `#8`, `#9`, `#12` pada Windows SDK / import table (M2)
- [ ] `XAudio2`: Identifikasi CLSID/IID nyata saat `CoCreateInstance` dipanggil → implementasi `IXAudio2`, `IXAudio2MasteringVoice`, `IXAudio2SourceVoice` (XMA/PCM/ADPCM cek format `.sdat`!)

#### D. Input (`DINPUT8.dll` — 1 fn + `USER32` input)
- [ ] `DINPUT8.dll`: `DirectInput8Create` → COM `IDirectInput8A` (`EnumDevices`, `CreateDevice`) + `IDirectInputDevice8A` (`SetDataFormat`, `SetCooperativeLevel`, `Acquire`, `Poll`, `GetDeviceState`, `GetDeviceData`)
- [ ] `USER32.dll` input: `GetAsyncKeyState`, `GetCursorPos`, `SetCursorPos`, `ScreenToClient`, `ShowCursor`, `ClipCursor`, `SetCapture`, `PeekMessageA`/`TranslateMessage`/`DispatchMessageA`

#### E. Win32 Core (`KERNEL32` — 135 fn, `USER32` — 52 fn, `WINMM` — 6 fn, `GDI32` — 10 fn, `WS2_32` — 11 ordinal, dll.)
- [ ] **CRT & Process/Module (M2):** `GetCommandLineA`, `GetStartupInfoA`, `GetEnvironmentStrings*`/`FreeEnvironmentStrings*`, `SetEnvironmentVariableA`, `GetModuleHandleA/W`, `GetModuleFileNameA/W`, `LoadLibraryA/W`, `GetProcAddress`, `FreeLibrary`, `ExitProcess`, `TerminateProcess`, `GetCurrentProcess`, `GetCurrentProcessId`, `GetProcessAffinityMask`, `SetHandleCount`, `GetStdHandle`, `SetStdHandle`, `GetFileType`, `GetConsole*`, `WriteConsoleA/W`, `OutputDebugStringA`, `IsDebuggerPresent`, `GetSystemDirectoryA`
- [ ] **Memory & Heap (M2):** `VirtualAlloc`, `VirtualFree`, `HeapCreate`, `GetProcessHeap`, `HeapAlloc`, `HeapReAlloc`, `HeapFree`, `HeapSize`, `LocalAlloc`, `LocalFree`, `GlobalLock`, `GlobalUnlock`, `GlobalMemoryStatus`, `GlobalMemoryStatusEx`, `IsBadReadPtr`
- [ ] **File I/O & Memory-Mapped Files (M2):** `CreateFileA`, `ReadFile`, `WriteFile`, `SetFilePointer`, `SetFilePointerEx`, `SetEndOfFile`, `FlushFileBuffers`, `CloseHandle`, `DeleteFileA`, `CreateDirectoryA`, `GetFileAttributesA`, `GetFullPathNameA`, `GetCurrentDirectoryA`, `SetCurrentDirectoryA`, `FindFirstFileA`, `FindNextFileA`, `FindClose`, `GetFileTime`, `FileTimeToLocalFileTime`, `FileTimeToSystemTime`, `GetDiskFreeSpaceExA`, `GetDriveTypeA`, `CreateFileMappingA`, `MapViewOfFile`, `UnmapViewOfFile`
- [ ] **Threading, Sync & TLS (M2):** `CreateThread`, `ExitThread`, `OpenThread`, `GetCurrentThread`, `GetCurrentThreadId`, `SetThreadPriority`, `GetThreadPriority`, `SetThreadIdealProcessor`, `Sleep`, `SleepEx`, `InitializeCriticalSection`, `InitializeCriticalSectionAndSpinCount`, `EnterCriticalSection`, `TryEnterCriticalSection`, `LeaveCriticalSection`, `DeleteCriticalSection`, `CreateMutexA`, `ReleaseMutex`, `CreateSemaphoreA`, `ReleaseSemaphore`, `CreateEventA`, `SetEvent`, `ResetEvent`, `WaitForSingleObject`, `InterlockedIncrement`, `InterlockedDecrement`, `InterlockedExchange`, `InterlockedExchangeAdd`, `InterlockedCompareExchange`, `TlsAlloc`, `TlsGetValue`, `TlsSetValue`, `TlsFree`
- [ ] **Time & Multimedia Timer (M2/M3):** `QueryPerformanceCounter`, `QueryPerformanceFrequency`, `GetTickCount`, `GetSystemTimeAsFileTime`, `GetTimeZoneInformation`, `WINMM`: `timeGetTime`, `timeBeginPeriod`, `timeEndPeriod`, `timeGetDevCaps`, `timeSetEvent`, `timeKillEvent`
- [ ] **SEH & Exception (M2):** `RaiseException`, `RtlUnwind`, `SetUnhandledExceptionFilter`, `UnhandledExceptionFilter`, `GetLastError`, `SetLastError`
- [ ] **Locale & Strings (M2):** `MultiByteToWideChar`, `WideCharToMultiByte`, `LCMapStringA/W`, `CompareStringA/W`, `GetStringTypeA/W`, `GetLocaleInfoA/W`, `EnumSystemLocalesA`, `GetUserDefaultLCID`, `IsValidLocale`, `IsValidCodePage`, `GetACP`, `GetOEMCP`, `GetCPInfo`, `lstrcpyA`, `lstrcatA`
- [ ] **Windowing & Display (`USER32`, M2/M3):** `RegisterClassExA`, `CreateWindowExA`, `DestroyWindow`, `DefWindowProcA`, `ShowWindow`, `UpdateWindow`, `IsWindow`, `IsWindowVisible`, `IsIconic`, `GetClientRect`, `GetWindowRect`, `AdjustWindowRectEx`, `SetRect`, `SetWindowPos`, `GetWindowPlacement`, `SetWindowPlacement`, `GetWindowLongA`, `SetWindowLongA`, `SetClassLongA`, `SetWindowTextA`, `GetParent`, `EnumWindows`, `EnumDisplaySettingsA`, `EnumDisplayDevicesA`, `ChangeDisplaySettingsExA`, `MonitorFromWindow`, `GetMonitorInfoA`, `InvalidateRect`, `LoadIconA`, `LoadCursorA`, `PostMessageA`, `SendMessageA`, `PostQuitMessage`, `WaitMessage`, `GetGUIThreadInfo`, `MessageBoxA`, `MessageBoxW`, `wsprintfA`, clipboard (`IsClipboardFormatAvailable`, `OpenClipboard`, `GetClipboardData`, `CloseClipboard`)
- [ ] **Lainnya (`GDI32`, `WS2_32`, `VERSION`, `SHELL32`, `ADVAPI32`, `IMM32`, `sgw.dll`):**
  - [ ] `GDI32` (10 fn): `CreatePen`, `CreateFontIndirectA`, `SelectObject`, `DeleteObject`, `GetStockObject`, `MoveToEx`, `LineTo`, `Ellipse`, `TextOutA`, `GetTextExtentPoint32A`
  - [ ] `WS2_32` (11 ordinal `#2,3,4,8,9,11,16,19,21,23,115`): resolve nama ordinal & buat offline stub
  - [ ] `VERSION` (3 fn), `SHELL32` (2 fn), `ADVAPI32` (1 fn), `IMM32` (1 fn), `sgw.dll` (`white_steam_init`)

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

### M3 — Host Full Bring-Up (First `Present()` → Title Screen → Gameplay di Windows) `[ ] BELUM`
- [ ] **M3.1 `d3d9_bridge` (Backend Native Windows D3D9):**
  - Adaptasi `refs/Skyrim_Android/tools/gen_d3d9_bridge.py` + `d3d9_bridge.cpp` untuk guest 32-bit → host 64-bit `IDirect3D9` / `IDirect3DDevice9` / `IDirect3DVertexBuffer9` / `IDirect3DIndexBuffer9` / `IDirect3DTexture9` / `IDirect3DSurface9` / `IDirect3DVertexDeclaration9` / `IDirect3DVertexShader9` / `IDirect3DPixelShader9` / `IDirect3DStateBlock9` / `IDirect3DQuery9`.
  - **Aturan Kritis:** Jangan stub no-op API recording seperti `BeginStateBlock`/`EndStateBlock`/`ApplyStateBlock`; teruskan langsung ke device atau rekam penuh.
- [ ] **M3.2 Implementasi 13 Fungsi `d3dx9_43.dll`:**
  - Log setiap panggilan `d3dx9_43` saat boot → implementasi penuh mulai dari yang benar-benar terpanggil (prioritas tinggi: `D3DXGetShaderConstantTable`, `D3DXCreateTexture*`, `D3DXLoadSurface*`).
- [ ] **M3.3 Message Pump & Anti-Deadlock Threading:**
  - Pastikan window pump tidak deadlock pada `SendMessageA`/`UpdateWindow`/`ShowWindow`/`SetWindowPos` dari worker thread (pelajaran dari `PIPELINE.md`).
  - Implementasi `WINMM` `timeSetEvent` memakai reusable timer slot stack jika dipakai engine.
- [ ] **M3.4 Audio XAudio2 COM HLE:**
  - Tangkap CLSID/IID nyata di `CoCreateInstance`, lalu sambungkan ke HLE XAudio2 (referensi `refs/Skyrim_Android/runtime/xaudio2.c`) dengan output audio Host.
- [ ] **M3.5 Input HLE (`DirectInput8Create` + Keyboard/Mouse):**
  - Implementasi `DINPUT8` + `USER32` (`GetAsyncKeyState`, cursor/window focus) agar menu Title Screen dan gameplay bisa dikendalikan penuh.
- [ ] **M3.6 Uji Stabilitas Visual, Save & Gameplay di Host:**
  - Cek semua shader `vs_3_0`/`ps_3_0` ter-compile dan ter-bind tanpa error.
  - Uji buat/load save file (verifikasi `SHGetFolderPathA` → direktori save tidak menimpa save asli user!).
- [ ] **M3.7 Exit Gate M3:**
  - First `Present()` muncul benar (bukan layar hitam), Title Screen responsif, New Game / Load Save masuk 3D gameplay dengan audio & kontrol berjalan stabil tanpa crash.

---

### M4 — Android ARM64 Bring-Up (NDK + DXVK-Native Vulkan + APK) `[ ] BELUM`
- [ ] **M4.1 Portabilitas 64-bit ARM64 & Cross-Compile (`arm64-v8a`):**
  - Setup CMake Android NDK toolchain (`arm64-v8a`, Clang `-O3` + LTO), audit seluruh asumsi x86/Windows (alignment, `long` 64-bit di LP64 vs 32-bit di LLP64, `wchar_t` 4-byte di Linux/Android vs 2-byte UTF-16 di Windows!).
  - Jalankan unit/difftest ARM64 (via `adb shell` binary CLI kecil) untuk memastikan lifted CPU + SSE1/x87 menghasilkan bit yang sama di ARM64.
- [ ] **M4.2 Integrasi DXVK-Native (D3D9 → Vulkan):**
  - Build DXVK-Native D3D9 untuk Android ARM64 (referensi `refs/Skyrim_Android` & `refs/mafia2-re/android/patches/dxvk19-native-android.patch`).
  - Integrasikan `libadrenotools` untuk opsi driver Turnip (Adreno) maupun System Vulkan.
  - Sambungkan `d3d9_bridge` dari native D3D9 ke DXVK-Native `ANativeWindow`.
- [ ] **M4.3 Platform Layer Android:**
  - Window & Lifecycle: SDL2 / NativeActivity (`ANativeWindow`, pause/resume, surface recreate).
  - Audio: XAudio2 HLE → **AAudio** / SDL2 Audio.
  - Input: Android Gamepad + Touch Overlay (referensi `refs/Skyrim_Android/runtime/touch.cpp`) → `DirectInput8` + keyboard bridge.
  - Storage: Mapping path aset `white_data` (uji awal tanpa folder `.wmp` 20.36 GB untuk iterasi cepat; hanya 8.61 GB `white_*.win32.bin` + 697 MB `.sdat`).
- [ ] **M4.4 Packaging APK & Deploy via `adb`:**
  - Build APK debug/release, deploy via `adb install`, verifikasi log boot via `adb logcat`.
- [ ] **M4.5 Exit Gate M4:**
  - APK berjalan di perangkat Android ARM64 nyata sampai First `Present()`, Title Screen, dan masuk gameplay 3D.

---

### M5 — Profiling, Optimasi Performa & Bink2 Video Playback `[ ] BELUM`
- [ ] **M5.1 Profiling Nyata di Perangkat Target:**
  - Ambil trace CPU (`simpleperf`), frame timeline (`Perfetto`), dan GPU counters; catat baseline FPS & frame time di beberapa adegan (Title, Field, Battle).
- [ ] **M5.2 Perbaikan Bottleneck Sistemik & Quirk FF13Fix:**
  - Eliminasi busy-spin `Sleep(0)` / spin-wait CPU.
  - Minimalkan lock contention & overhead syscall/TLS.
  - Optimasi dynamic UI vertex buffer discard pada DXVK (mencegah stall GPU sesuai temuan `FF13Fix.ini`).
  - Terapkan frame pacer stabil (hormati batas 59.94 FPS / cutscene facial animation safety).
  - Aktifkan Vulkan pipeline cache & audit TBDR render-pass split pada GPU mobile.
- [ ] **M5.3 Optimasi Hot Function CPU (SSE1 → ARM64 NEON):**
  - Berdasarkan hasil `simpleperf`, identifikasi 10–30 fungsi terpanas di `.text` (skinning, math matriks, decompression arsip, audio mixing) dan ganti/optimalkan dengan C++ NEON intrinsics.
- [ ] **M5.4 Integrasi Bink2 Video Playback (`.wmp`):**
  - Ganti stub `bink2w32.dll` (22 fungsi) dengan decoder Bink2 berbasis FFmpeg `libavcodec`, upload frame YUV ke texture D3D9/DXVK, dan sinkronisasi audio ke XAudio2.
- [ ] **M5.5 Exit Gate M5:**
  - Gameplay berjalan mulus dengan FPS terukur & stabil, cutscene `.wmp` terputar tersinkronisasi, tidak ada memory leak pada sesi main panjang.

---

## 6. Unknowns & Data yang Masih Harus Diukur (Ground Truth Tracker)

Setiap item di bawah **dilarang ditebak** — wajib diisi setelah diukur di milestone terkait:

| Item | Status | Rencana Pengukuran | Nilai Terukur |
|---|---|---|---|
| Jumlah final fungsi (termasuk `E9` tail-call, jump tables, vtable slots, adjustor thunks) | `[x] MEASURED` | **M1.3** — `tools/recomp/discover.py` | **`62,366` fungsi**, **`1,133` jump tables**, `335` unresolved indirect jumps, **`99.747%`** non-pad `.text` (`config/reports/discovery_summary.json`) |
| Daftar lengkap mnemonic unik di seluruh `.text` `ffxiiiimg.exe` | `[x] MEASURED` | **M1.4** — `tools/recomp/audit_opcodes.py` | **`312` mnemonic unik** (`3,390,376` insn); **`295` didukung (`99.9876%`)**, hanya `loop` (42) & `jecxz` (4) + 15 junk (`config/reports/opcode_audit.json`) |
| Nama eksak 11 ordinal `WS2_32.dll` (`#2,3,4,8,9,11,16,19,21,23,115`) & 5 ordinal `OLEAUT32.dll` (`#2,6,8,9,12`) | `[x] MEASURED` | **M1.2** — `tools/recomp/pe_analyze.py` (`SysWOW64`) | `WS2_32`: `bind, closesocket, connect, htonl, htons, inet_addr, recv, send, setsockopt, socket, WSAStartup`; `OLEAUT32`: `SysAllocString, SysFreeString, VariantInit, VariantClear, VariantChangeType` |
| Daftar fungsi `d3dx9_43.dll` (dari 13 import) yang benar-benar dipanggil di boot & gameplay | `UNKNOWN` | **M2.7 / M3.2** — Runtime IAT call logger di Host | — |
| CLSID & IID COM persis yang diminta untuk `XAudio2_0.dll` + format codec suara di `.sdat` | `UNKNOWN` | **M3.4** — Log argumen `CoCreateInstance` & inspect header `.sdat` | — |
| Daftar method COM `IDirect3DDevice9` yang dipakai Crystal Tools + apakah memakai `StateBlock` / `OcclusionQuery` / `StretchRect` | `UNKNOWN` | **M3.1** — Instrumentasi vtable `d3d9_bridge` di Host | — |
| Lokasi & format save file PC (`SHGetFolderPathA` CSIDL + path subfolder) | `[~] PARTIAL` | **M2.6 / M3.6** — Log argumen `SHGetFolderPathA` & `CreateFileA` | CSIDL terukur **`0x001C` (`CSIDL_LOCAL_APPDATA`)** saat boot (`M2.6`); subfolder & format save dicek saat M3.6 |
| Target perangkat Android (SoC, GPU Adreno/Mali, Android API, RAM) | `UNKNOWN` | **M4.1** — Konfirmasi dari user / `adb shell getprop` | — |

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
