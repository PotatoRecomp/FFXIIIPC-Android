# Architecture — Final Fantasy XIII Static Recompilation (`ff13-recomp`)

A static recompilation port of **Final Fantasy XIII (PC)** (`ffxiiiimg.exe`) to native 64-bit C/C++ for **Windows x64** (fast host validation and debugging) and **Android ARM64** (final APK target). The x86-32 machine code in `ffxiiiimg.exe` is lifted ahead-of-time into portable C and compiled natively; no dynamic CPU emulator or JIT runs at runtime.

This document defines the canonical technical architecture, locked design decisions, directory standards, and cross-platform engineering contracts migrated from [ROADMAP.md](ROADMAP.md). Mandatory contributor and agent rules live in [RULES.md](RULES.md), change history in [CHANGELOG.md](CHANGELOG.md), and upstream license notices in [LICENSES/](LICENSES/).

---

## 1. Verified Target Binary Identity

All static analysis, lifting, and runtime bring-up target a single verified build (measured in M0 census, local `docs/ff13-census.md`):

| Field | Verified Value |
|---|---|
| Executable | `white_data/prog/win/bin/ffxiiiimg.exe` |
| SHA-256 | `0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75` |
| Format / ISA | `PE32` (`x86` 32-bit, `0x014C`/`0x010B`), MSVC 9.0 (VS 2008), static CRT |
| ImageBase / Entry | Fixed `0x00400000` (`ASLR=False`, `BaseReloc=0`, `TLS=[]`), `EntryVA = 0x01013B3C` |
| Sections | `.text` 12.57 MB, `.rdata` 22.04 MB (124 `vs_3_0`, 180 `ps_3_0`, 3 `ps_2_0`), `.data` 0.29 MB + ~1.6 MB `.bss`, `.rsrc` 0.09 MB |
| ISA Profile | `0` AVX/FMA, `0` MSVC RTTI, `5` SEH (`FS:[0]`), SSE1 8.53%, x87 1.12%, SSE2 0.41%, MMX 0.02% |
| Import Surface | `15` static DLLs / `271` functions / `0` delay-load DLLs + `2` dynamic DLLs (`sgw.dll`, `XAudio2_0.dll`) |
| Excluded Binaries | `untouched.exe` (SteamStub `.bind`, entropy `8.00`), `d3d9.dll` (FF13Fix proxy — design reference only) |
| Companion Middleware | `white_data/prog/win/bin/bink2w32.dll` (`SHA-256: 6FCA2816B77584A5CFC96F567C0B808890CDEB85CBB390810CE26FA7CB531E66`, statically recompiled into `bink2_lifted.c`) |

---

## 2. Build & Recompilation Pipeline

```text
User's own PC install (never committed)
  └─ white_data/prog/win/bin/ffxiiiimg.exe (SHA-256 verified)
         │
         ▼
tools/recomp/pe_analyze.py  ──>  config/ff13/ff13_config.json
         │
         ▼
tools/recomp/discover.py    ──>  generated/analysis/functions.json
         │                       config/reports/discovery_summary.json
         ▼
tools/recomp/audit_opcodes.py -> config/reports/opcode_audit.json
         │
         ▼
tools/recomp/lift.py        ──>  generated/lifted/ (64 C chunks, table, IAT)
  ├─ lift_core.py                translates one function to C
  ├─ abi_plan.py                 register plan proved over all functions
  └─ lift_opt.py                 applies it; keeps the C statement structure (PGO hash)
tools/recomp/lift_bink2.py  ──>  generated/lifted/ (bink2_lifted.c, 659 funcs)
         │                       config/reports/lift_summary.json
         ▼
tools/verify/difftest.py    ──>  build/tests/difftest/ (x86-32 silicon vs 64-bit C)
         │
         ▼
runtime/ (C11/C++20 HLE: CPU, Loader, Win32, COM, D3D9/D3DX9, XAudio2, DInput8, Bink2)
         │
         ├──> Windows x64 Host (build/win/)        [Native D3D9 validation + PGO/ThinLTO]
         └──> Android ARM64 APK (build/android/)   [DXVK-Native Vulkan TBDR/Async + Turnip + FSR 1.0 + LSFG + PGO/ThinLTO]
```

`libdxvk_d3d9.so` for the APK is built by `android/jni/dxvk/CMakeLists.txt`: it unpacks the official DXVK-Native commit from `refs/dxvk-native` into the build folder, applies `android/jni/dxvk_patches/android.patch`, compiles the shaders with `tools/build/gen_dxvk_shaders.py`, and swaps in the replacement files from `android/jni/dxvk_patches/`. SDL2 is built unmodified from `refs/SDL2`.

---

## 3. Locked Architectural Decisions

| ID | Topic | Locked Decision | Rationale |
|---|---|---|---|
| **D1** | Lifter Model (`x86-32 -> C`) | Reentrant `CPU *c` struct + local-variable flags + 4 GiB base-offset memory (`MEM + addr`), implemented in `tools/recomp/lift_core.py` and extended via `FF13Lifter` (`tools/recomp/lift.py`) with 7 FF13 SSE2 ops (`cvtss2sd`, `cvtsd2ss`, `cvtps2pd`, `cvtpd2ps`, `psubusw`, `minsd`, `movmskpd`, plus `maxsd`), reversible `wrap_overrides`, and verified `host_overrides`. | Portable across Windows x64 and Android ARM64; supports multi-threaded Crystal Tools via per-thread `CPU *c`, `__atomic_*` ops, and `c->fs_base` TIB. Achieved `61,928` lifted functions (`99.817%` `.text`), `0` user-mode `rt_unimpl()` traps, and `62/62` hardware x86-32 difftest pass. |
| **D2** | Guest Memory Model | Contiguous 4 GiB host reservation (`g_mem_base`) with explicit 32-bit guest VA translation (`MEM32(va)`). | Eliminates OS low-address mapping assumptions and keeps identical guest pointer semantics on Windows x64 (LLP64) and Android ARM64 (LP64). |
| **D3** | Graphics Backend Strategy | **Windows Host:** 32-to-64 COM bridge directly to native Windows `d3d9.dll`. **Android ARM64:** **DXVK-Native** (D3D9 -> Vulkan) via a single unified Vulkan `1.1–1.3` loader (`ff13_vk_get_instance_proc_addr` / `ff13_vk_select_api_version`) with strict per-GPU-profile policies (`ff13_gpu_profile.h`: `Stock-Adreno`, `Stock-Mali-Legacy`, `Stock-Mali-Modern`, `Stock-PowerVR`, custom `Turnip`, `PanVK`) and out-of-tree mobile patches (dynamic `VK_EXT_graphics_pipeline_library` 4-library fast-linking + runtime circuit-breaker + mandatory 1× Full `White_Data/` SM3.0 pre-compiler in `:precompile` scanning all 56 archives including `sys/white_scru.win32.bin` with 128-bit `FullShaderKey` & `8 MiB` zlib lookahead, automatic low-RAM streaming-filtered Hybrid Fallback with `m_pipelineMap` dedup, immediate `destroyPipeline` tombstones, 2-thread low-RAM guard, UUID-validated anti-shrink dirty-tracked per-driver `VkPipelineCache` with throttled `180 s` / `dirty >= 64` gameplay async saves + `onPause`/exit flushes, and losslessly merged **`18,045`-entry `ff13_seed.dxvk-cache`** for non-GPL / Mali / PanVK drivers + on-demand async bypass for `Stock-PowerVR`, TBDR `VK_KHR_load_store_op_none` + `D24S8` stencil `DONT_CARE` fast clear, 128-entry `VkFramebuffer` cache + `[perf-mem]` stats export `ff13_dxvk_get_mem_stats()`, null-surface `CreateAndroidSurfaceKHR` guards, flicker-free async VFX pipeline compiler, proprietary-only Mali G99-stable safe D3D9 preset without penalizing `Stock-Mali-Modern` or Mesa PanVK, `shaderClipDistance=0` & VS `texldl` SPIR-V guards, opt-in hardened FP16 pixel shader pass preserving UV/depth/`FDiv`/transcendentals/comparisons at FP32, hardware `BC1–BC5 -> ETC2/EAC` transcoding, 1:1 `SurfaceView` fixed buffer sizing, and Android DXVK log routing), live Draw Distance v2 (`near_dist_sq` prop culling), `libadrenotools` Turnip/PanVK/system driver support with capability badges, `mediump` AMD FSR 1.0 (`<=720p` intermediate + `576p FSR Q`), and optional async Vulkan 1.1–1.3 LSFG (SPIR-V 1.3 fallback, `>= 1×1` clamped pyramid extents, `ImageMemorySlab` suballocator, per-slot `VkCommandPool` recycling with zero per-frame allocations, smooth continuous MAILBOX pacing, safe memory-type filter, LIFO teardown, OOM `3.1 -> 3.1P` fallback, `R8` storage check) with decoupled compute resolution & crisp full-res native copies, and atomic frame-boundary latching (`rt_gfx_latch_frame()`) with `RadialBlur` pointer guards for safe live effect toggling. | Isolates lifter/HLE bugs from Vulkan/DXVK driver issues during bring-up, eliminates shader compilation stutter on both Vulkan 1.3 GPL and Vulkan 1.1/1.2 Hybrid drivers without shipping Square Enix shader binaries, prevents ARM Mali-G57 SPIR-V compiler crashes (`shaderClipDistance=0` and VS `texldl`) and PowerVR upfront OOM stalls, keeps Hybrid `:precompile` memory low (`~168 MB` compile PSS / `~230 MB` scan peak) on 4 GB devices, eliminates LSFG `error -2` OOM failures and Mali command-pool memory leaks (`0 MB/s` steady RAM), maximizes low-end mobile GPU efficiency at 720p and below, and keeps `refs/` strictly read-only. |
| **D4** | Bink2 Video (`.wmp`, 20.36 GB) | **M2–M4:** clean 22-function `bink2w32.dll` stub (immediate safe skip). **M5+:** **statically recompiled `bink2w32.dll`** (`tools/recomp/lift_bink2.py`, relocated to `0x04000000`, `659` functions, `0` traps) decoding proprietary RAD Bink 2 (`KB2i`) frames + 5.1 XAudio2 audio natively, with automatic 1-frame skip fallback when `White_Data/movie/` is omitted. | FF13 `.win32.wmp` files use proprietary RAD Bink 2 (`KB2i`), which stock FFmpeg cannot decode; static recompilation provides 60 FPS native playback on both Windows x64 and Android ARM64 while keeping Lite installs (without movies) fully playable. |
| **D5** | Target Binary & CLEAN Policy | Recompile CLEAN PC `ffxiiiimg.exe` and `bink2w32.dll` only (verified by SHA-256). Never recompile `untouched.exe` (SteamStub `.bind`) or `FF13Fix` (`d3d9.dll`). Implement frame-pacing unlock (`0x00E8D220`/`0x00E8D460`) and dynamic UI vertex buffer discard natively in the runtime. | Guarantees clean upstream input without SteamStub DRM or proxy indirection. |

---

## 4. Repository & Directory Standard

Every file in `ff13-recomp` belongs to one strictly defined top-level directory.

| Path | Git Status | Purpose & Standard Layout |
|---|---|---|
| `RULES.md` | Tracked | Mandatory project, coding, verification, legal, and Git/commit rules. |
| `ARCHITECTURE.md` | Tracked | Locked technical architecture, binary identity, pipeline, directory standard, and runtime contracts (this file). |
| `CHANGELOG.md` | Tracked | Chronological log of every notable change across milestones and commits. |
| `ROADMAP.md` | Tracked | Living milestone tracker (M0–M7), HLE checklist, unknowns table, and session log. |
| `LICENSE` | Tracked | Project license: GNU General Public License v3.0 (`GPL-3.0-only`). |
| `LICENSES/` | Tracked | Third-party notices and upstream license texts (`README.md`, `THIRD-PARTY-NOTICES.md`, `*.txt`). Copied into the APK. |
| `config/` | Tracked | Declarative target config and compact verification metrics only (`config/ff13/ff13_config.json`, `config/ff13/overrides.json`, `config/reports/*.json`). Never store raw game bytes or disassembly. |
| `tools/` | Tracked | Permanent, reusable pipeline and build scripts. Single path registry at `tools/paths.py`; grouped into `tools/recomp/` (analysis/lift), `tools/verify/` (difftest/checks), and `tools/build/` (Windows/Android build drivers & code generators). No one-off throwaway scripts. |
| `runtime/` | Tracked | Portable C11/C++20 host & Android runtime: `cpu/`, `loader/`, `cheats/`, `mods/`, `win32/`, `com/`, `graphics/`, `input/`, `middleware/`, `platform/`. |
| `android/` | Tracked | Android `com.shiinobu.ff13` (Release/Beta/Test channels), unified single-gate cross-process settings (`AppSettings` atomic `ff13_settings.properties`; `LauncherPanel` has the technical settings, `SettingsPanel` the 8 tabs of the in-game menu, `SavesPanel` the saves), isolated in-game `CheatGate` (`ff13_cheats.properties` + `Logs/cheats.log`), `ModsGate` (`ff13_mods.properties`, writes `Cache/Mods/gate.plan`) with `TrainerReader` (reads trainers, never runs them), `BetaGate`, `SaveStore` (save backups in `Saves_Backup/`), `LogShareProvider`, unified `FF13Log`, NDK CMake, out-of-tree DXVK patches, `libadrenotools`, AMD FSR 1.0, and Vulkan LSFG. |
| `docs/` | **Git-ignored** *(temp)* | Local census and research notes (`ff13-census.md`, `starting-playbook.md`, `base-comparison.md`, `performance-analysis.md`). |
| `generated/` | **Git-ignored** | Local generated non-build artifacts: `analysis/`, `lifted/`, `cache/{pgo,shaders}/`, `data/{saves,symbols}/`, `logs/`, `runs/`, `tasks/<milestone>/<task>/`. |
| `build/` | **Git-ignored** | Disposable compiler/linker/test build trees: `win/`, `android/`, `android-native/`, `tests/{difftest,m1_check}/`. |
| `refs/` | **Git-ignored** | Read-only clones: `dxvk-native` and `SDL2` for the Android build, the others (`pcrecomp`, `Skyrim_Android`, `mafia2-re`, `nfsmwpc-recompiled`) as references. Never edit files inside `refs/`. |
| `AGENTS.md` | **Git-ignored** | Local agent persona/session configuration. Must remain untracked. |

---

## 5. Runtime Architecture & HLE Surface

### 5.1 CPU, Memory & Threading (`runtime/cpu/`, `runtime/loader/`)
- **CPU State:** Portable `CPU` struct (`runtime/cpu/x86.h`) holding 8 GPRs, 128-bit `XMM0..7`, x87 FPU stack (`runtime/cpu/fpu.c`), `fs_base`, and direct/indirect dispatch hooks (`runtime/cpu/rt_table.h`).
- **PE Loader (M2):** Maps `.text`, `.rdata`, `.data`, `.bss`, `.rsrc` into the 4 GiB guest window at `ImageBase = 0x00400000` after validating `ffxiiiimg.exe` SHA-256.
- **Threads & TIB:** Each guest thread owns a dedicated guest stack, `CPU` context, and simulated TIB (`FS:[0]` SEH chain, `FS:[0x18]` self pointer, `FS:[0x24]` TID, `FS:[0x2C]` TLS array).
- **Bring-Up Diagnostics (mandatory from M2.3):**
  - Vectored Exception Handler (Windows) / POSIX signal handler (Android `diag_posix.c`) dumping guest EIP, 8 GPRs, flags, guest stack trace, and full native ARM64 host context (thread name, `si_code`, `PC`/`LR`/`SP`/`FP`/`PSTATE`/`X0..X30`, `dladdr()` module+offset, 24-frame `_Unwind_Backtrace`), then re-raising the fatal signal for Android `debuggerd` tombstone capture (`last_crash_tombstone.pb`).
  - Freeze recorder (Android `diag_posix.c`): when no frame is presented for 5 s, and again at 15 s, the call stacks of the present, DXVK and engine threads are logged as `[freeze]`. Paused and minimised games are ignored.
  - Fixed-size ICALL ring buffer (32–64 entries) with fail-fast logging on any unresolved indirect call target.
  - Unconditional logging of failed `CreateFileA` / `FindFirstFileA` calls, DXVK diagnostic logs (`Logs/*_d3d9.log`), and runtime CLI trace flags (`--firsthit`, `--calltrace`).

### 5.2 HLE Subsystem Map (15 Static DLLs / 271 Functions + 2 Dynamic DLLs)
- **Win32 Core (`runtime/win32/`):** `KERNEL32` (135), `USER32` (52), `GDI32` (10), `WINMM` (6), `WS2_32` (11 resolved ordinals, offline stub), `VERSION` (3), `SHELL32` (2), `ADVAPI32` (1), `IMM32` (1).
- **COM & Audio (`runtime/com/`):** `ole32` (6), `OLEAUT32` (5 resolved ordinals), dynamic `XAudio2_0.dll` via `CoCreateInstance` -> host audio (M3) / Android AAudio or SDL2 Audio (M4).
- **Graphics (`runtime/graphics/`):** `d3d9.dll` (3: `Direct3DCreate9` COM vtable bridge with lock-free slot table, parent-child sub-object lifecycle cleanup via `com_register_subobject()`, `[perf]`/`[perf-lock]`/`[perf-wait]`/`[perf-pipe]`/`[perf-mem]` telemetry + `D3DPERF_*` no-op), `d3dx9_43.dll` (13 texture/surface/volume/shader CTAB utilities with zero-bump-leak `ct->buf_va` string addressing), and `ff13_shader_scanner.{h,cpp}` (portable multi-threaded SM3.0 bytecode scanner for user-owned `White_Data/` archives).
- **Input (`runtime/input/`):** `DINPUT8.dll` (1: `DirectInput8Create` COM bridge) + `USER32` keyboard/mouse -> SDL2 / Android gamepad + touch overlay.
- **Middleware (`runtime/middleware/`):** `bink2w32.dll` (22 `_Bink*` functions backed by statically recompiled `bink2_lifted.c` for native `KB2i` video + 5.1 XAudio2 playback, with automatic 1-frame skip fallback when `movie/` is absent) and dynamic `sgw.dll` (`white_steam_init` offline stub).

### 5.3 Main Loop & Frameskip (`runtime/loader/frame_skip.c`)
- One turn of the main loop (`0x00E8A090`): four groups of `DRAW_*` phases, the time step, `UPDATE_*`, `INTERVAL_*`, then present and wait (`0x00E8D460`). All phases run through `0x00E8B910`, which is wrapped.
- **Time step:** the real length of the last frame, but at most `1/15 s`. Below `15 FPS` the game runs in slow motion. `[perf-skip]` in the log shows the game speed when that happens.
- **Frameskip (experimental, off):** leaves out the four `DRAW_*` groups and the present of a frame, as the game's own flag at `[loop+0x3C]` does. The FPS cap counts skipped frames too. Time lost to the limit is given back in the next steps, never above the limit, and not while the game is paused, in slow motion or in a movie.

### 5.4 Mods (`runtime/mods/`)
- **Gate (`rt_mods_gate.c`):** reads the plan that `ModsGate.java` writes (format in `rt_mods_gate.h`) and nothing else. Features change on the main guest thread between two logic frames (`0x00E8B910`). With the gate off no mod file is opened and no guest memory is written.
- **File mods (`rt_mods_files.c`):** the game opens a patched copy of the file list. Replaced files get virtual positions behind the end of their archive and are served by `ReadFile`. Positions stay below 2 GiB, because the game seeks with signed 32-bit offsets.
- **Code changes (`rt_mods_code.c`, `rt_mods_x86.c`):** the game runs as compiled C, so patched x86 bytes alone change nothing. While a change is on, the compiled function starts with a jump into an x86 interpreter that works on the same `CPU` struct. Callers that hold an inlined copy are found by counting calls in their machine code and are interpreted too. New code lies in `0xE8000000..0xE8FFFFFF`.

---

## 6. Cross-Platform & Performance Standards

1. **LLP64 vs LP64 Safety (Windows x64 vs Android ARM64):** Never use bare `long`, `unsigned long`, `size_t`, or `wchar_t` in guest-facing structs or HLE parameter decoding. Always use fixed-width types (`int32_t`, `uint32_t`, `uint64_t`) and `uint16_t` for guest UTF-16 strings.
2. **No No-Op Recording APIs:** D3D9 recording APIs (`BeginStateBlock`, `EndStateBlock`, `ApplyStateBlock`, queries) must forward to the real device or record full state; never stub them as silent no-ops.
3. **Anti-Deadlock Window Pumping:** Keep the window message pump on the window-owning thread and avoid blocking cross-thread `SendMessageA`/`ShowWindow`/`UpdateWindow`/`SetWindowPos` calls from worker threads.
4. **FF13 Engine Quirks:**
   - **Guest QPC Frequency & Epoch (`runtime/win32/kernel32.c`, `runtime/loader/crt_overrides.c`):** Non-Windows builds must expose a Windows-standard **10 MHz (`10,000,000 Hz`)** guest `QueryPerformanceCounter` clock rebased to process start (`rt_guest_qpc_now()`, shared with `crt_qpc_raw()`). Raw `1 GHz` `CLOCK_MONOTONIC` overflows Crystal Tools's signed 64-bit `(qpc * 1,000,000LL) / qpf` arithmetic after `2.56` hours of uptime and wraps `[SceneObject + 0x108]` low-32-bit timestamps every `4.29 s`, causing all 3D characters to vanish/pop in simultaneously.
   - **Frame Pacer, State Cache & `MSAA=0` Alpha-Test:** Break the `16.683 ms` (`59.94 Hz`) frame-pacer quantization trap safely while pumping Crystal Tools streaming queues (`0x0040E880`), eliminate `Sleep(0)` busy-spin waits, deduplicate redundant D3D9 state/sampler/stream calls, promote dynamic UI/managed VB/IBs cleanly on DXVK/Vulkan, and suppress `ATOC`/`A2M1` alpha-to-coverage while `MSAA=0` so D3D9 alpha-tested hair/eyelashes render solid.
   - **Android Vulkan Surface & Audio:** Keep `SDL_WINDOW_VULKAN` on Android so SDL2 does not attach an `EGLSurface` to `ANativeWindow` before DXVK creates `VkSurfaceKHR`, and decode XAudio2 MS-ADPCM lock-free with 5.1-to-2.0 soft-knee limiting at full sample rate.
5. **Profile-Guided Optimization (M5–M7):** Hot-function NEON/SSE2 overrides and full-program `-fprofile-instr-use` + ThinLTO builds must be driven by measured `simpleperf`/`llvm-profdata` profiles on real hardware, never guesswork.

---

## 7. Not in This Repository

| Path / Pattern | Reason |
|---|---|
| `ffxiiiimg.exe`, `*.bin`, `*.wmp`, `*.sdat`, `*.img`, `*.iso` | Copyrighted Square Enix game files (user's own PC install only) |
| `generated/` | Recompiled game C code, analysis maps, logs, local saves, and agent task scratch |
| `build/`, `*.obj`, `*.o`, `*.exe`, `*.dll`, `*.so`, `*.apk` | Disposable build outputs and binaries containing lifted game code |
| `refs/` | External reference repositories cloned locally for read-only study |
| `docs/` | Local research and census notes (temporarily git-ignored) |
| `AGENTS.md`, `CLAUDE.md`, `.agents/`, `.claude/` | Local agent instructions and personal workflow settings |
