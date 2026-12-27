# Final Fantasy XIII Static Recompilation (`ff13-recomp`)

An unofficial native static recompilation port of **Final Fantasy XIII (PC)** (`ffxiiiimg.exe`) to 64-bit C/C++ for **Android ARM64** and **Windows x64**.

The game's x86-32 machine code (`ffxiiiimg.exe` and `bink2w32.dll`) is lifted ahead of time into portable C and compiled natively with Clang, paired with a custom HLE runtime for Win32, Direct3D 9 / D3DX9, XAudio2, DirectInput8, and Bink2. No dynamic CPU emulator or JIT runs at runtime.

> [!NOTE]
> This repository contains **no game assets, no game binaries, and no recompiled game code**. You must supply your own legally acquired PC installation of *Final Fantasy XIII*.
>
> This is an unofficial fan project and is not affiliated with or endorsed by Square Enix. *Final Fantasy XIII*, its characters, assets, and trademarks belong to Square Enix.

**Contents:** [Features](#features) · [Verified Performance](#verified-performance) · [Known Issues](#known-issues) · [Supported Game Data](#supported-game-data) · [Android Setup](#android-setup) · [Beta Channel](#beta-channel) · [Building from Source](#building-from-source) · [Documentation](#documentation) · [Credits & Licenses](#credits--licenses)

---

## Features

- **Ahead-of-Time Static Recompilation:** Recompiles `61,928` functions from `ffxiiiimg.exe` and `659` functions from `bink2w32.dll` into native x64 and ARM64 machine code with `-O2`, full-program PGO, ThinLTO, and 130+ bit-exact NEON / SSE2 / BVH / CRT / zlib hot-function overrides. A whole-program register plan (`tools/recomp/abi_plan.py`) copies guest registers around calls only where their value is still used.
- **Vulkan Graphics on Android (DXVK-Native + Zero-Record GPL & Low-RAM Hybrid Pre-Compiler):** Translates D3D9 to Vulkan via a unified Vulkan `1.1–1.3` loader with per-GPU-profile runtime policies (`Stock-Adreno`, `Stock-Mali-Legacy`, `Stock-Mali-Modern`, `Stock-PowerVR`, custom `Turnip`, and `PanVK`), dynamic **`VK_EXT_graphics_pipeline_library` (GPL)** 4-library fast-linking on Vulkan 1.3 / custom Turnip drivers, and automatic low-RAM **Hybrid Fallback** (`~168 MB` compile peak PSS via streaming state-cache shader filtering + merged **`18,403`-entry `ff13_seed.dxvk-cache`** across Ch.1–13 & `Performance`/`UltraRaw` presets, in one form that fits every GPU) on Stock Vulkan 1.1/1.2, PanVK, or proprietary Mali drivers (with on-demand async bypass for `Stock-PowerVR`, where pipelines of visible objects compile first). Compiles all `14,237+` built-in Square Enix SM3.0 shaders from the user's own `White_Data/` once per driver via an isolated `:precompile` setup screen with UUID-validated persistent `vk_pipeline_cache_<hash>.bin` (dirty-tracked & throttled async saves + `onPause`/exit flushes), shader-only config signature hashing, and per-driver `MESA_SHADER_CACHE_DIR`, paired with 1:1 `SurfaceView` swapchain sizing, null-surface `CreateAndroidSurfaceKHR` guards, mobile TBDR optimization (`VK_KHR_load_store_op_none` + `D24S8` stencil fast-clear), D3D9 state/constant deduplication that stops redundant state at the sender, HUD uploads limited to new vertices (`Stock-Mali-Legacy`, `Stock-Adreno-6xx`), fixed shader varying locations so pre-compiled pipelines match the game, zero-leak `D3DXGetShaderConstantTable` + COM sub-object cleanup, `[perf]`/`[perf-lock]`/`[perf-wait]`/`[perf-pipe]`/`[perf-mem]` telemetry, safe dynamic VB/IB promotion, flicker-free async VFX compilation, opt-in hardened FP16 pixel shaders, live Draw Distance v2 (`near_dist_sq` prop culling), `MSAA=0` alpha-test preservation (`ATOC`/`A2M1` guard), proprietary-only Mali safe defaults + `shaderClipDistance=0` and VS `texldl` SPIR-V guards, and clean `CheckDeviceFormat`-gated hardware `BC1–BC5 -> ETC2/EAC` transcoding.
- **Custom GPU Drivers, Upscaling & Frame Generation:** Built-in `libadrenotools` Turnip/PanVK driver loader with 20-second crash guard and live capability badges (`[Vk 1.3 · GPL · BC · AHB]` / `[Vk 1.1 · Hybrid · ETC2 · AHB]`), mobile `mediump` AMD FidelityFX FSR 1.0 (`EASU` + `RCAS` with `<=720p` intermediate), clean binary `Shadows ON/OFF` toggle, big-core guest worker pinning (`>= 4`-big SoCs) + bounded-fairness `H_MUTEX` barging (`1..3`-big SoCs) + native NDK ADPF hints, and optional async Vulkan 1.1–1.3 Lossless Frame Generation (LSFG using a user-supplied `Lossless.dll`, with SPIR-V 1.3 fallback, clamped `>= 1×1` pyramids, slab suballocator, zero-leak per-slot `VkCommandPool` recycling, smooth continuous MAILBOX pacing, decoupled `432p/480p/540p/Native` compute resolution, crisp full-res native frame presentation, Canvas-drawn HUD arrow, automatic FMV bypass, an adaptive mode with a 60/90/120 FPS target, never more than 120 FPS on screen, a time limit on every GPU wait, and a warning when the game itself runs below 20 FPS).
- **Native Bink2 (`KB2i`) Video, Clean Audio & PC-Accurate Timing:** Plays `.win32.wmp` FMVs at 60 FPS with 5.1 / stereo XAudio2 audio (lock-free MS-ADPCM + soft-knee limiter over AAudio/SDL2 on Android, WinMM on Windows), skips FMVs with one tap on **SKIP** if the optional movie pack is omitted, and exposes a Windows-standard 10 MHz process-epoch `QueryPerformanceCounter` clock to prevent timer-overflow character blinking on long-uptime Android devices.
- **Unified Single-Gate Android Launcher & In-Game Quick Menu:**
  - Saves tab in the in-game menu: lists the slots, backs up to `Saves_Backup/`, restores, imports and shares saves.
  - Single atomic cross-process settings store (`ff13_settings.properties`) with two menus in English and Indonesian. The launcher has Auto-Optimize, four quality presets and everything technical (resolution, GPU driver, frame pacing and an experimental frameskip, shaders and DXVK, file mods), folded into one line per topic. The in-game Quick Menu has what is changed while playing (`Display`, `Effects`, `LSFG`, `Audio`, `Controls`, `Cheats`, `Mods`, `Saves`) and warns when something needs a restart.
  - Isolated in-game Cheat Gate (`runtime/cheats/` + `CheatGate.java` / `ff13_cheats.properties`, default `OFF`) with 13 reversible live cheats (God Mode, One-Hit Kill, Damage Multiplier, Max Battle Stats, Infinite TP, Max Gil/CP, CP Multiplier, 100% Drops, Game Speed with FMV bypass, Quick Paradigm Shift, Better Camera, Seven Accessories) and dedicated `Logs/cheats.log` tracing.
  - Mods Gate (`runtime/mods/` + `ModsGate.java`, default `OFF`): one switch for the whole `Mods/` folder. File mods hold only the changed files, the game archives stay untouched. Unprotected trainers and Cheat Engine tables in `Mods/Exe` are read, never run, and each cheat gets its own live switch; their x86 code changes run through an interpreter. Some of them change the save for good, so make a backup first.
  - Touch gamepad with a layout editor and remapping. Each button shows the keyboard key it stands for, like the prompts of the game.
  - Portrait launcher with automatic CLEAN SHA-256 verification, folder picker, graphics/driver configuration, and one-tap diagnostic log sharing (`Logs/ff13.log`, `Logs/lsfg.log`, `Logs/cheats.log`, DXVK logs, `.dxvk-cache`, ARM64 crash backtraces/tombstones, and thread call stacks when the picture stops for 5 seconds).
  - Full 16-button + dual-stick touch gamepad with interactive Layout Editor and physical controller auto-hide.
  - 2-column landscape in-game Quick Menu with automatic native game pause, atomic frame-boundary live effect toggles (crash-guarded `RadialBlur`), `Restart`, and clean `Exit Game`.
  - Top-center Performance Overlay (`Off`, `Minimal`, `Compact`, `Full + Graph` with frametime sparkline).

---

## Verified Performance

All figures below were measured on real hardware using the `-O2 + PGO + ThinLTO` build (zero synthetic benchmarks). Each row names its build or setup; older rows were not measured again on newer betas, and the `1024×576` resolution was removed in Beta 26.

| Platform & Test Setup | Scene | Measured Result |
|---|---|---|
| **Windows x64** (`1280×720`, Native D3D9) | Full 3,400-frame run (Boot → Title → Chapter 1 → ATB Battle) | **58.9 FPS avg** (`~60 FPS` steady, `57.7 s` total) |
| **Android ARM64** (Snapdragon 732G / Adreno 618, `2209116AG`, Android 13) | Bink2 `KB2i` `1280×736` FMVs + 5.1 audio | **59.6–60.5 FPS** |
| **Android ARM64** (Snapdragon 732G / Turnip T30, `240p Ultra Raw`, Pacer Unlocked) | Chapter 1 3D Cutscenes & Mid-Battle Cinematics | **32.0–44.4 FPS** (`0` character blink-out) |
| **Android ARM64** (Snapdragon 732G / Turnip T30, `240p Ultra Raw`, Pacer Unlocked) | Full-HUD 3D ATB Battle (`224–264 draws/frame`) | **27.4–32.0 FPS** (`30.4 FPS` avg, `1.08 GB` PSS, `37–39°C`) |
| **Android ARM64** (Snapdragon 732G / Turnip `1.3.363` GPL, `1280×720` Native, LSFG Off) | Mandatory 1× Full Pre-Compile (`14,237` SM3.0 shaders) & 3D Combat | **`14,237/14,237` (`0` fail) in `111 s`** (`74.59 MB` cache); **29 FPS** (`34 ms`, `CPU 17%`, `35°C`, `2,750+` GPL fast-links, `fallbacks=0`) |
| **Android ARM64** (Snapdragon 732G / Turnip `1.3.363` GPL, `1280×720` Default Visuals) | Hanging Edge 3D (`Shadow=1024`, all effects ON) | **24.1 FPS** native (**25.3 FPS** Half-Rate Shadows); **39.3–39.7 fps** with LSFG 2x (`480p/432p` compute + crisp `720p` native frames, `+41–45%` vs full-res LSFG) |
| **Android ARM64** (Snapdragon 732G / Turnip `1.3.363` GPL, `576p FSR Q` `1024×576` Default Visuals) | Hanging Edge 3D (`Shadow=1024`, all effects ON) | **30.3–31.6 FPS** native (`FSR Off` / `mediump EASU+RCAS`, `slow>51ms=0`); **45.4–47.0 fps** with `FSR EASU+RCAS` + LSFG 2x (`480p/35%`) |
| **Android ARM64** (Snapdragon 732G / System Stock Vulkan `1.1.128`, Hybrid Beta 11–13) | Mandatory 1× Full Hybrid Pre-Warm (`6,709`-entry seed) & Hanging Edge 3D (`1024×576`) | **`6,709/6,709` pipelines (`44.3 MB`, `167.6 MB` compile peak PSS, `100.00%` seed coverage) in `108 s`**; **38–41 FPS** native (`Full`/`ULow` Draw Distance v2), **37–40 FPS** clean FP16 v2, LSFG 2x `432p/25%` (`0` `error -2`, **`0 MB/s` leak across 13+ min / 27,420 frames**, steady `3.5–4.7 ms` pacing & `0` freeze on live `2x ↔ Off` toggle) |
| **Android ARM64** (Snapdragon 732G / Turnip T30, `240p Ultra Raw`, Pacer Unlocked) | Hanging Edge 3D Field Exploration (`218 draws/frame`) | **29.7–31.4 FPS** (vs `19.3–19.7 FPS` with Pacer locked) |
| **Android ARM64** (Snapdragon 732G / System Stock Vulkan `1.1.128`, `854×480`, no FPS cap, Beta 28 game code) | 3D field at a save point, alternating runs | **45.6 FPS**, `43.3 FPS` before the register plan (`+5.2%`, 6 old against 5 new runs, CPU cycles per frame `-8.9%`) |
| **Android ARM64** (Xiaomi 15T Pro, `720p`, Beta 26 tester log) | 26-minute session | **52 FPS avg** |
| **Android ARM64** (Dimensity 7300 / Mali-G615 MC2, `Infinix X6876`, Stock Vulkan Beta 21–22) | `1024×576` Default/Balanced & `1920×1080` Balanced (13,440+ frames) | **43.8–45.7 FPS avg** @576p (`0% <20 FPS`); **42.6 FPS avg** @1080p (`min 36.1`, battle `41.5–47.9 FPS`) |
| **Android ARM64** (Helio G99 / Mali-G57 MC2, `Infinix X6885`/`X6837`, Stock Vulkan Beta 22) | `960×540` Performance (`370 draws/frame`) & 21-min multi-zone run (`49,560` frames) | **33.4–42.0 FPS avg** (`mtx` wait `-96%` `3.58 -> 0.12 ms`, `sync_pipes` `-62%/window`, `0` crashes) |

---

## Known Issues

- **Freeze at start-up (rare):** the GPU driver can fail in the first frames, and DXVK then locks itself up. Close the game and open it again.
- **Black title background (about 1 in 8 launches on one Adreno 618 phone):** only the menu text is visible. Restarting the game brings the picture back.
- **Play Protect blocks the installation:** the app targets an older Android version. Tap **More details**, then **Install anyway**.
- **Not verified yet in 1.0:** Mali and PowerVR phones, the ARMv8.0 APK on an ARMv8.0 phone, battles, and long sessions.

Details and measurements are in [CHANGELOG.md](CHANGELOG.md).

---

## Supported Game Data

Only the **CLEAN PC (US/English)** unpacked build of *Final Fantasy XIII* is supported. Do **not** use the SteamStub-encrypted `untouched.exe` or third-party proxy DLLs (such as `d3d9.dll`).

The launcher and runtime verify your game files against these exact SHA-256 hashes:

| Required File | Verified SHA-256 |
|---|---|
| `White_Data/prog/win/bin/ffxiiiimg.exe` | `0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75` |
| `White_Data/prog/win/bin/bink2w32.dll` | `6FCA2816B77584A5CFC96F567C0B808890CDEB85CBB390810CE26FA7CB531E66` |

- **Lite setup (~8.6 GB uncompressed):** Copy `White_Data/prog/`, `White_Data/sys/`, and `White_Data/zone/` without `White_Data/movie/`. A missing pre-rendered FMV shows an empty screen until you tap **SKIP** once. All 3D real-time cutscenes and gameplay remain intact.
- **Full setup (~29 GB uncompressed):** Include `White_Data/movie/` (`*.win32.wmp`) for complete 60 FPS Bink2 FMV playback.

---

## Android Setup

### Requirements
- **CPU / OS:** ARM64 (`arm64-v8a`), Android 9+ (API 28+), Vulkan 1.1+
- **Which APK:** the normal APK needs an ARMv8.2 CPU. Phones with an ARMv8.0 CPU, such as Snapdragon 680 and 685, need the APK with `armv80` in its name. The normal APK checks the CPU and says so.
- **RAM:** 6 GB or more recommended

### Workspace Directory Layout

On first launch, the app initializes its workspace on internal storage (with `.nomedia` files in `Mods/` and `Texture/` so Android Gallery does not scan game assets):

```text
/sdcard/FFXIIIPC/             (or /sdcard/FF13-Recomp-Beta/ for Beta builds)
├── White_Data/               ← Place your CLEAN game data here (lowercase white_data/ also works)
│   ├── prog/win/bin/         ← ffxiiiimg.exe & bink2w32.dll
│   ├── sys/                  ← System & language archives
│   ├── zone/                 ← Chapter / zone archives
│   └── movie/                ← Optional .win32.wmp FMV pack
├── Saves/                    ← Game save files (SquareEnix/FinalFantasyXIII/save/)
├── Saves_Backup/             ← Zip backups from the in-game menu (Saves)
├── Cache/
│   ├── Dxvk/                 ← Persistent Vulkan shader & state cache
│   └── Lsfg_Spv/             ← Cached SPIR-V shaders (when using Lossless.dll)
├── Config/                   ← App settings & custom touch layouts
├── Logs/
│   └── ff13.log              ← Unified newest-first runtime & crash log
├── Mods/                     ← One folder per mod with only the changed files (switch on in Settings, Mods)
│   └── Exe/                  ← Trainers and Cheat Engine tables (.exe, .CT); read, never run
└── Texture/                  ← Texture packs (future/user overrides)
```

1. Install the APK for your CPU (`com.shiinobu.ff13` or `com.shiinobu.ff13.beta`).
2. Grant All Files Access when prompted by the launcher.
3. Copy your CLEAN `White_Data` folder into `/sdcard/FFXIIIPC/White_Data/` (or pick any custom folder via **Browse** in the launcher).
4. Wait for the **CLEAN Verified** badge, adjust graphics/driver settings if desired, and tap **Play** (the app performs a mandatory 1× Full shader pre-compile per active GPU driver before launching the game; PowerVR phones compile while playing instead).

---

## Beta Channel

Release and Beta builds use separate Android package IDs and workspaces so they can be installed side by side without sharing saves or caches:

| Channel | Package ID | Workspace Path |
|---|---|---|
| **Release** | `com.shiinobu.ff13` | `/sdcard/FFXIIIPC/` |
| **Beta** | `com.shiinobu.ff13.beta` | `/sdcard/FF13-Recomp-Beta/` |

Coming from the Beta, tap **Auto-Detect** in the release: it finds the folder of the Beta, so the game and the saves need no copy. Settings and imported GPU drivers have to be set again. Keep the folder when you uninstall the Beta.

Beta builds check channel status online against [`shiinobu/ff13-beta-android`](https://github.com/shiinobu/ff13-beta-android).

---

## Building from Source

Build the newest commit. Commits before `5116248` lack some files on purpose (see "Git History Without the Old Code" in [CHANGELOG.md](CHANGELOG.md)) and do not build.

### Prerequisites (Windows Build Host)
- Your own legal PC copy of *Final Fantasy XIII* (`FF13_EXE` pointing to `white_data/prog/win/bin/ffxiiiimg.exe`)
- Python 3.10+ with `capstone` (`pip install capstone`)
- Visual Studio 2022 Build Tools with Clang-CL (`clang-cl` x86 & x64), CMake, and Ninja
- For Android APKs: the official sources of DXVK-Native and SDL2
  ```bash
  git clone --depth 1 --branch native-1.9.2b https://github.com/Joshua-Ashton/dxvk-native refs/dxvk-native
  git clone --depth 1 --branch release-2.30.9 https://github.com/libsdl-org/SDL refs/SDL2
  ```
- For Android APKs: Android SDK (`platforms/android-34`, `build-tools/34.0.0`), Android NDK 28+, and JDK 17

### 1. Recompile Game Binaries (`ffxiiiimg.exe` & `bink2w32.dll`)

```powershell
$env:FF13_EXE = "D:\path\to\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe"

python tools/recomp/pe_analyze.py
python tools/recomp/discover.py
python tools/recomp/lift.py
python tools/recomp/lift_bink2.py
python tools/verify/difftest.py
```

### 2. Build Windows x64 Executable

```powershell
# Standard build -> build/win/ff13_host.exe
powershell -ExecutionPolicy Bypass -File tools/build/build_win.ps1

# Run windowed 720p (saves isolated under generated/data/saves)
.\build\win\ff13_host.exe -FullScreenMode=Disable -Width=1280 -Height=720
```

### 3. Build Android ARM64 APK

```powershell
# Release APK -> build/android/ff13-recomp-1.0-android-arm64.apk (add -ArmV80 for ARMv8.0 phones)
# It asks for the password of your own release key. Create the key once with tools/build/new_release_key.ps1.
powershell -ExecutionPolicy Bypass -File tools/build/build_android.ps1 -LiftedOpt -O2 -ThinLto -PgoProfile "build\android\ff13_android.profdata" -LiftedJobs 4

# Beta APK -> build/android/ff13-beta1-android-arm64.apk
powershell -ExecutionPolicy Bypass -File tools/build/build_android.ps1 -LiftedOpt -O2 -LiftedJobs 4 -Beta -BetaNumber 1

# Maximum performance build (Full-Program PGO + ThinLTO)
powershell -ExecutionPolicy Bypass -File tools/build/build_android.ps1 -LiftedOpt -O2 -ThinLto -PgoProfile "build\android\ff13_android.profdata" -LiftedJobs 4 -Beta -BetaNumber 1

# The same Beta for ARMv8.0 phones -> build/android/ff13-beta1-armv80-android-arm64.apk
powershell -ExecutionPolicy Bypass -File tools/build/build_android.ps1 -LiftedOpt -O2 -ThinLto -PgoProfile "build\android\ff13_android.profdata" -LiftedJobs 4 -Beta -BetaNumber 1 -ArmV80
```

The Android build stops with an error when the lifted code no longer matches the PGO profile.

---

## Documentation

- [ARCHITECTURE.md](ARCHITECTURE.md) — Technical architecture, locked design decisions (D1–D5), memory/threading/HLE layout, and cross-platform contracts
- [CHANGELOG.md](CHANGELOG.md) — Chronological history of all changes and verified measurements
- [ROADMAP.md](ROADMAP.md) — Milestone progress, HLE surface inventory, and verification log
- [RULES.md](RULES.md) — Repository standards, verification discipline, and contributor guidelines

---

## Credits & Licenses

`ff13-recomp` is licensed under the **GNU General Public License v3.0** (`GPL-3.0-only`). See [LICENSE](LICENSE).

Copyright (C) 2026 shiinobu

The GPL covers the code written for this project. *Final Fantasy XIII*, its artwork and everything extracted or recompiled from it belong to Square Enix and are not covered.

`ff13-recomp` builds on the work of others: [DXVK](https://github.com/doitsujin/dxvk) and [DXVK-Native](https://github.com/Joshua-Ashton/dxvk-native), [SDL2](https://github.com/libsdl-org/SDL), [libadrenotools](https://github.com/bylaws/libadrenotools), [lsfg-vk-android](https://github.com/FrankBarretta/lsfg-vk-android), AMD [FidelityFX FSR](https://github.com/GPUOpen-Effects/FidelityFX-FSR), [XRC](https://github.com/ps4star/XRC) and [Capstone](https://www.capstone-engine.org/). `Skyrim_Android` by Toby Tomkinson and `pcrecomp` by sp00nz served as references. Authors, licenses and details are in [LICENSES/THIRD-PARTY-NOTICES.md](LICENSES/THIRD-PARTY-NOTICES.md).
