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

**All Milestones M0–M5 Complete (Windows x64 + Android ARM64).** Both the Windows x64 executable and the Android `arm64-v8a` Vulkan APK (`0.5-m5`) boot and run *Final Fantasy XIII* live with native Touch HUD, ARM64 NEON optimizations, XAudio2 5.1/stereo audio, and **statically recompiled Bink2 (`KB2i`) `.win32.wmp` video playback**, using zero dynamic emulator or JIT.

| Milestone | Scope | Status | Verified Result |
|---|---|---|---|
| **M0** | Binary census & workspace setup | Done | PE32 audit, ISA/shader/import census of `ffxiiiimg.exe` |
| **M1** | Function discovery, C lifter & difftest | Done | `62,329` functions discovered (`99.817%` `.text`), `61,928` functions lifted to 64 C chunks (`0` user-mode `rt_unimpl()` traps), **`46/46` hardware x86-32 difftest pass** |
| **M2** | Windows x64 host validation build | Done | Full 64-chunk `ff13_host.exe` (`exit 0`), SHA-256 PE/TLS loader, VEH/ICALL diagnostics, all 271 static imports + `sgw.dll` + `IDxDiagProvider`; `--stop-at-d3d9` regression gate passes cleanly (`exit 0`) |
| **M3** | Windows full bring-up | Done | 297-method / 15-interface native D3D9 bridge, full `d3dx9_43` HLE (SM3.0 `CTAB`), XAudio2 2.7 COM HLE + software mixer (`waveOut`), `DINPUT8`, real Win32 `HWND`, O(1) page bitmap (~60 FPS); live verified through Title Screen, Chapter 1 3D Hanging Edge, and live 3D Manasvin Warmech battle (3,400 frames, 978 PS / 594 VS / 412 textures / 350,646 `DrawIndexedPrimitive`, `exit 0`) |
| **M4** | Android ARM64 bring-up | Done | NDK `arm64-v8a` cross-compile of all 64 chunks (`libmain.so` 85.0 MB) + `libdxvk_d3d9.so` + `libSDL2.so` + software BC1–BC5 fallback, signed `ff13-recomp-debug.apk` (119.0 MB, `exit 0`), real Snapdragon 732G ARM64 CPU difftest (`45/46` exact + 1 IEEE-754 qNaN sign bit), and **live on-device 3D verification** on `2209116AG` (Adreno 618 Vulkan, Android 13, 4,290+ frames, 1,300+ shaders, AAudio, touch controls, `TOTAL PSS 1.00 GB`, 0 crashes) |
| **M5** | Profiling, optimization & Bink2 `KB2i` video | Done | `simpleperf`-driven optimization on `2209116AG`: per-`Waitable` fair sync, lock-free COM table, `FastEventQuery` (`vkGetEventStatus` `5.36% -> 0%`), XAudio2 NEON mixer, big-core affinity, `-O2 -march=armv8.2-a` LSE, 4 NEON/`qsort` overrides (**-53% CPU samples**, Title **25–43.2 FPS**, 3D Hanging Edge **21.3–28.0 FPS**, `595 MB` PSS), native Android Touch HUD + FPS badge, and **statically recompiled `bink2w32.dll` (`659` funcs, `0` traps)** decoding real `1280x736` `KB2i` FMVs + 5.1 XAudio2 audio at **60.0 FPS** |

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

# 4. Lift all functions to 64 C chunks + dispatch & IAT tables, plus bink2w32.dll -> generated/lifted/
python tools/recomp/lift.py
python tools/recomp/lift_bink2.py

# 5. Run hardware x86-32 silicon vs lifted 64-bit C bit-for-bit difftest -> build/tests/difftest/
python tools/verify/difftest.py

# 6. Build the Windows x64 host executable -> build/win/ff13_host.exe
powershell -ExecutionPolicy Bypass -File tools/build/build_win.ps1

# 7. Run Final Fantasy XIII on Windows x64 (windowed 1280x720, isolated saves in generated/data/saves)
.\build\win\ff13_host.exe -FullScreenMode=Disable -Width=1280 -Height=720

# Optional: run the M2 regression gate (stops cleanly at engine Direct3DCreate9 #2)
.\build\win\ff13_host.exe --log generated/logs/m2_boot.log --stop-at-d3d9 -FullScreenMode=Disable -Width=1280 -Height=720

# 8. Build and verify the Android ARM64 debug APK (0.5-m5, -O2 ARMv8.2-A) -> build/android/ff13-recomp-debug.apk
#    Requires Android SDK (platforms/android-34, build-tools/34.0.0), Android NDK 28+, JDK 17, CMake, and Ninja
powershell -ExecutionPolicy Bypass -File tools/build/build_android.ps1 -LiftedOpt -O2 -LiftedJobs 4

# 9. Install on an ARM64 Android device (Vulkan 1.1+, API 28+) after copying white_data to /sdcard/ff13
adb install -r build/android/ff13-recomp-debug.apk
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
