# Final Fantasy XIII Static Recompilation (`ff13-recomp`)

An unofficial static recompilation port of *Final Fantasy XIII (PC)* (`ffxiiiimg.exe`) to native 64-bit C/C++ for **Windows x64** (host validation and debugging) and **Android ARM64** (target APK).

The game's x86-32 machine code is lifted ahead of time into portable C and compiled natively. A custom HLE runtime replaces the Win32, Direct3D 9 / D3DX9, XAudio2, DirectInput8, and Bink2 layers, targeting native D3D9 on Windows and DXVK-Native (Vulkan) on Android. No dynamic CPU emulator or JIT runs at runtime.

> [!NOTE]
> This repository contains **no game assets, no game binaries, and no recompiled game code**. You must supply your own legally acquired PC installation of *Final Fantasy XIII* (`white_data/prog/win/bin/ffxiiiimg.exe`).
>
> This is an unofficial fan project and is not affiliated with or endorsed by Square Enix. *Final Fantasy XIII*, its characters, assets, and trademarks belong to Square Enix.

**Contents:** [Status](#status) · [Target Binary](#target-binary) · [Repository Layout](#repository-layout) · [Pipeline & Usage](#pipeline--usage) · [Documentation](#documentation) · [Credits & Licenses](#credits--licenses)

---

## Status

**Early Bring-Up (M2 complete, ready for M3).** The Windows x64 host executable builds and boots cleanly through engine renderer init (`Direct3DCreate9`); rendering (`Present()`), audio, and gameplay are **not implemented yet**.

| Milestone | Scope | Status | Verified Result |
|---|---|---|---|
| **M0** | Binary census & workspace setup | Done | PE32 audit, ISA/shader/import census of `ffxiiiimg.exe` |
| **M1** | Function discovery, C lifter & difftest | Done | `62,329` functions discovered (`99.817%` `.text`), `61,928` functions lifted to 64 C chunks (`0` user-mode `rt_unimpl()` traps), **`45/45` hardware x86-32 difftest pass** |
| **M2** | Windows x64 host validation build | Done | Full 64-chunk `ff13_host.exe` (`82.05 MB`, `exit 0`), SHA-256 PE/TLS loader, VEH/ICALL diagnostics, all 271 static imports + `sgw.dll` + `IDxDiagProvider`; boots through CRT, `SQEX.CDev.Engine.Framework.MainWindow` (`1280x720`), 8 worker threads (`T2..T9`), and reaches engine `Direct3DCreate9 #2` (`0x00EB8D74`, `HOST_EXIT=0`) |
| **M3** | Windows full bring-up | Planned | Native D3D9 bridge, `d3dx9_43`, XAudio2, DirectInput8, first `Present()` to 3D gameplay |
| **M4** | Android ARM64 bring-up | Planned | NDK `arm64-v8a` cross-compile, DXVK-Native (Vulkan), SDL2/AAudio/gamepad/touch APK |
| **M5** | Profiling, optimization & Bink2 video | Planned | `simpleperf`/`Perfetto` profiling, hot-function NEON, 59.94 FPS pacing, FFmpeg Bink2 `.wmp` playback |

---

## Target Binary

The pipeline validates the input binary against a single verified PC build before generating any output:

- **File:** `white_data/prog/win/bin/ffxiiiimg.exe` (do **not** use `untouched.exe` / SteamStub `.bind`)
- **SHA-256:** `0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75`
- **Format:** PE32 (`x86` 32-bit), MSVC 9.0 static CRT, fixed `ImageBase = 0x00400000`, `EntryVA = 0x01013B3C`
- **Imports:** 15 static DLLs (271 functions, 0 delay-load) + 2 dynamic DLLs (`sgw.dll`, `XAudio2_0.dll`)

---

## Repository Layout

| Path | Tracked | Purpose |
|---|---|---|
| [ARCHITECTURE.md](ARCHITECTURE.md) | Yes | Locked technical architecture (D1–D5), pipeline design, and cross-platform contracts |
| [RULES.md](RULES.md) | Yes | Mandatory project, directory, verification, legal, and Git commit rules |
| [ROADMAP.md](ROADMAP.md) | Yes | Detailed M0–M5 checklists, HLE inventory, and `UNKNOWN` measurement tracker |
| [CHANGELOG.md](CHANGELOG.md) | Yes | Chronological log of every notable change |
| [LICENSES/](LICENSES/) | Yes | Third-party notices and upstream license texts |
| [config/](config/) | Yes | Verified PE metadata (`config/ff13/`), manual overrides, and compact pipeline reports (`config/reports/`) |
| [tools/](tools/) | Yes | Permanent pipeline scripts (`paths.py`, `recomp/`, `verify/`, `build/`) |
| `runtime/` | Yes | Portable C11/C++20 runtime (`cpu/`, plus M2+ `loader/`, `win32/`, `com/`, `graphics/`, `input/`, `middleware/`) |
| `generated/` | Git-ignored | Local analysis maps (`analysis/`), lifted C chunks (`lifted/`), caches, logs, saves, and agent task scratch |
| `build/` | Git-ignored | Disposable compiler/linker/test build outputs (`win/`, `android/`, `android-native/`, `tests/`) |
| `refs/` | Git-ignored | Read-only local clones of upstream reference projects |

---

## Pipeline & Usage

### Prerequisites (Windows Host)
- Legal PC installation of *Final Fantasy XIII* (set `FF13_EXE` environment variable to point to `ffxiiiimg.exe`, or pass `--exe`)
- Python 3.10+ with `capstone` (`pip install capstone`)
- Visual Studio 2022 Build Tools with Clang-CL (`clang-cl` x86 & x64), CMake, and Ninja
- Local read-only clone of `Skyrim_Android` at `refs/Skyrim_Android/` (used by `tools/recomp/lift.py`)

### Run the M1 Static Recompilation & Verification Pipeline

```powershell
# Optional: point to your own ffxiiiimg.exe path
$env:FF13_EXE = "D:\path\to\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe"

# 1. Verify PE32 SHA-256, sections, IAT, and SysWOW64 ordinals -> config/ff13/ff13_config.json
python tools/recomp/pe_analyze.py

# 2. Discover all functions, jump tables, and mnemonic census -> generated/analysis/functions.json
python tools/recomp/discover.py

# 3. Audit lifter opcode coverage across all discovered mnemonics -> config/reports/opcode_audit.json
python tools/recomp/audit_opcodes.py

# 4. Lift all functions to 64 C chunks + dispatch & IAT tables -> generated/lifted/
python tools/recomp/lift.py

# 5. Run hardware x86-32 silicon vs lifted 64-bit C bit-for-bit difftest -> build/tests/difftest/
python tools/verify/difftest.py

# 6. Build the Windows x64 host executable -> build/win/ff13_host.exe
powershell -ExecutionPolicy Bypass -File tools/build/build_win.ps1

# 7. Run the M2 host boot validation test (stops cleanly at engine Direct3DCreate9 #2)
.\build\win\ff13_host.exe --log generated/logs/m2_boot.log --stop-at-d3d9 -FullScreenMode=Disable -Width=1280 -Height=720
```

---

## Documentation

- [ARCHITECTURE.md](ARCHITECTURE.md) — Architecture, locked decisions (D1–D5), memory/threading/HLE design, and LP64/LLP64 rules
- [RULES.md](RULES.md) — Mandatory contributor & AI agent rules (directory standards, ground truth, legal, `Co-Authored-By:` trailer)
- [ROADMAP.md](ROADMAP.md) — Milestone progress, 271-import HLE checklist, unknowns tracker, and risk log
- [CHANGELOG.md](CHANGELOG.md) — Full history of changes

---

## Credits & Licenses

See [LICENSES/THIRD-PARTY-NOTICES.md](LICENSES/THIRD-PARTY-NOTICES.md) and [LICENSES/README.md](LICENSES/README.md) for full third-party attribution and upstream license texts (`Skyrim_Android`, `pcrecomp`, `Capstone`).

A root project license for `ff13-recomp` itself has not yet been selected.
