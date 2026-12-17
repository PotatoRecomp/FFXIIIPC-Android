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
         │                       config/reports/lift_summary.json
         ▼
tools/verify/difftest.py    ──>  build/tests/difftest/ (x86-32 silicon vs 64-bit C)
         │
         ▼
runtime/ (C11/C++20 HLE: CPU, Loader, Win32, COM, D3D9/D3DX9, XAudio2, DInput8, Bink2)
         │
         ├──> Windows x64 Host (build/win/)        [M2/M3: native D3D9 validation]
         └──> Android ARM64 APK (build/android/)   [M4/M5: DXVK-Native Vulkan + SDL2/AAudio]
```

---

## 3. Locked Architectural Decisions

| ID | Topic | Locked Decision | Rationale |
|---|---|---|---|
| **D1** | Lifter Model (`x86-32 -> C`) | Reentrant `CPU *c` struct + local-variable flags + 4 GiB base-offset memory (`MEM + addr`), derived from `refs/Skyrim_Android/tools/lift.py` and extended via `FF13Lifter` (`tools/recomp/lift.py`) with 7 FF13 SSE2 ops (`cvtss2sd`, `cvtsd2ss`, `cvtps2pd`, `cvtpd2ps`, `psubusw`, `minsd`, `movmskpd`, plus `maxsd`). | Portable across Windows x64 and Android ARM64; supports multi-threaded Crystal Tools via per-thread `CPU *c`, `__atomic_*` ops, and `c->fs_base` TIB. Achieved `61,945` lifted functions, `0` user-mode `rt_unimpl()` traps, and `45/45` hardware x86-32 difftest pass. |
| **D2** | Guest Memory Model | Contiguous 4 GiB host reservation (`g_mem_base`) with explicit 32-bit guest VA translation (`MEM32(va)`). | Eliminates OS low-address mapping assumptions and keeps identical guest pointer semantics on Windows x64 (LLP64) and Android ARM64 (LP64). |
| **D3** | Graphics Backend Strategy | **M2/M3 Host:** 32-to-64 COM bridge directly to native Windows `d3d9.dll`. **M4/M5 Android:** swap backend to **DXVK-Native** (D3D9 -> Vulkan) with `libadrenotools` Turnip/system driver support. | Isolates lifter/HLE bugs from Vulkan/DXVK driver issues during bring-up. |
| **D4** | Bink2 Video (`.wmp`, 20.36 GB) | **M2–M4:** clean 22-function `bink2w32.dll` stub (immediate safe skip). **M5:** FFmpeg `libavcodec` Bink2 decoder uploading YUV frames to D3D9/DXVK + PCM to XAudio2 HLE. | Cuts time to first playable and avoids deploying 20 GB of video assets during early Android iteration. |
| **D5** | Target Binary & FF13Fix Quirk Policy | Recompile `ffxiiiimg.exe` only. Never recompile `untouched.exe` or `FF13Fix` (`d3d9.dll`). Implement FF13Fix lessons (59.94 FPS cutscene-safe frame pacing and dynamic UI vertex buffer discard behavior) natively in M3/M5 runtime. | Guarantees clean upstream input without SteamStub DRM or proxy indirection. |

---

## 4. Repository & Directory Standard

Every file in `ff13-recomp` belongs to one strictly defined top-level directory.

| Path | Git Status | Purpose & Standard Layout |
|---|---|---|
| `RULES.md` | Tracked | Mandatory project, coding, verification, legal, and Git/commit rules. |
| `ARCHITECTURE.md` | Tracked | Locked technical architecture, binary identity, pipeline, directory standard, and runtime contracts (this file). |
| `CHANGELOG.md` | Tracked | Chronological log of every notable change across milestones and commits. |
| `ROADMAP.md` | Tracked | Living milestone tracker (M0–M5), HLE checklist, unknowns table, and session log. |
| `LICENSES/` | Tracked | Third-party notices and upstream license texts (`README.md`, `THIRD-PARTY-NOTICES.md`, `*.txt`). |
| `config/` | Tracked | Declarative target config and compact verification metrics only (`config/ff13/ff13_config.json`, `config/ff13/overrides.json`, `config/reports/*.json`). Never store raw game bytes or disassembly. |
| `tools/` | Tracked | Permanent, reusable pipeline and build scripts. Single path registry at `tools/paths.py`; grouped into `tools/recomp/` (analysis/lift), `tools/verify/` (difftest/checks), and `tools/build/` (Windows/Android build drivers). No one-off throwaway scripts. |
| `runtime/` | Tracked | Portable C11/C++20 host & Android runtime: `cpu/`, `loader/`, `win32/`, `com/`, `graphics/`, `input/`, `middleware/`. |
| `android/` | Tracked (M4) | Gradle/NDK CMake module, JNI/SDL2 glue, DXVK-Native integration, `libadrenotools`. |
| `docs/` | **Git-ignored** *(temp)* | Local census and research notes (`ff13-census.md`, `starting-playbook.md`, `base-comparison.md`, `performance-analysis.md`). |
| `generated/` | **Git-ignored** | Local generated non-build artifacts: `analysis/`, `lifted/`, `cache/{pgo,shaders}/`, `data/{saves,symbols}/`, `logs/`, `runs/`, `tasks/<milestone>/<task>/`. |
| `build/` | **Git-ignored** | Disposable compiler/linker/test build trees: `win/`, `android/`, `android-native/`, `tests/{difftest,m1_check}/`. |
| `refs/` | **Git-ignored** | Read-only external reference repositories (`pcrecomp`, `Skyrim_Android`, `mafia2-re`, `nfsmwpc-recompiled`). Never edit files inside `refs/`. |
| `AGENTS.md` | **Git-ignored** | Local agent persona/session configuration. Must remain untracked. |

---

## 5. Runtime Architecture & HLE Surface

### 5.1 CPU, Memory & Threading (`runtime/cpu/`, `runtime/loader/`)
- **CPU State:** Portable `CPU` struct (`runtime/cpu/x86.h`) holding 8 GPRs, 128-bit `XMM0..7`, x87 FPU stack (`runtime/cpu/fpu.c`), `fs_base`, and direct/indirect dispatch hooks (`runtime/cpu/rt_table.h`).
- **PE Loader (M2):** Maps `.text`, `.rdata`, `.data`, `.bss`, `.rsrc` into the 4 GiB guest window at `ImageBase = 0x00400000` after validating `ffxiiiimg.exe` SHA-256.
- **Threads & TIB:** Each guest thread owns a dedicated guest stack, `CPU` context, and simulated TIB (`FS:[0]` SEH chain, `FS:[0x18]` self pointer, `FS:[0x24]` TID, `FS:[0x2C]` TLS array).
- **Bring-Up Diagnostics (mandatory from M2.3):**
  - Vectored Exception Handler (Windows) / signal handler (Android) dumping guest EIP, 8 GPRs, flags, guest stack trace, and host stack.
  - Fixed-size ICALL ring buffer (32–64 entries) with fail-fast logging on any unresolved indirect call target.
  - Unconditional logging of failed `CreateFileA` / `FindFirstFileA` calls and runtime CLI trace flags (`--firsthit`, `--calltrace`).

### 5.2 HLE Subsystem Map (15 Static DLLs / 271 Functions + 2 Dynamic DLLs)
- **Win32 Core (`runtime/win32/`):** `KERNEL32` (135), `USER32` (52), `GDI32` (10), `WINMM` (6), `WS2_32` (11 resolved ordinals, offline stub), `VERSION` (3), `SHELL32` (2), `ADVAPI32` (1), `IMM32` (1).
- **COM & Audio (`runtime/com/`):** `ole32` (6), `OLEAUT32` (5 resolved ordinals), dynamic `XAudio2_0.dll` via `CoCreateInstance` -> host audio (M3) / Android AAudio or SDL2 Audio (M4).
- **Graphics (`runtime/graphics/`):** `d3d9.dll` (3: `Direct3DCreate9` COM vtable bridge + `D3DPERF_*` no-op) and `d3dx9_43.dll` (13 texture/surface/volume/shader CTAB utilities).
- **Input (`runtime/input/`):** `DINPUT8.dll` (1: `DirectInput8Create` COM bridge) + `USER32` keyboard/mouse -> SDL2 / Android gamepad + touch overlay.
- **Middleware (`runtime/middleware/`):** `bink2w32.dll` (22 `_Bink*` functions: clean stub M2–M4, FFmpeg M5) and dynamic `sgw.dll` (`white_steam_init` offline stub).

---

## 6. Cross-Platform & Performance Standards

1. **LLP64 vs LP64 Safety (Windows x64 vs Android ARM64):** Never use bare `long`, `unsigned long`, `size_t`, or `wchar_t` in guest-facing structs or HLE parameter decoding. Always use fixed-width types (`int32_t`, `uint32_t`, `uint64_t`) and `uint16_t` for guest UTF-16 strings.
2. **No No-Op Recording APIs:** D3D9 recording APIs (`BeginStateBlock`, `EndStateBlock`, `ApplyStateBlock`, queries) must forward to the real device or record full state; never stub them as silent no-ops.
3. **Anti-Deadlock Window Pumping:** Keep the window message pump on the window-owning thread and avoid blocking cross-thread `SendMessageA`/`ShowWindow`/`UpdateWindow`/`SetWindowPos` calls from worker threads.
4. **FF13 Engine Quirks:** Respect the 59.94 FPS frame-pacing ceiling (cutscene facial animation stability), eliminate `Sleep(0)` busy-spin waits, and handle dynamic UI vertex buffer discard cleanly on DXVK/Vulkan.
5. **Profile-Guided Optimization (M5):** Hot-function NEON rewrites must be driven by measured `simpleperf`/`Perfetto` profiles on real Android hardware, never guesswork.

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
