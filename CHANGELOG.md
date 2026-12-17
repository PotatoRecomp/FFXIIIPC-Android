# Changelog

All notable changes to `ff13-recomp` are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/). Every notable change or commit must add an entry under `[Unreleased]` (or the active milestone/release heading).

---

## [Unreleased]

### Added
- Root [README.md](README.md) summarizing project scope, verified M0–M1 status, target binary identity, layout, pipeline commands, and legal notices.
- Root [CHANGELOG.md](CHANGELOG.md) to track all project changes.
- Root [LICENSES/](LICENSES/) directory with `README.md`, `THIRD-PARTY-NOTICES.md`, and upstream license texts (`Skyrim_Android-LICENSE.txt`, `pcrecomp-MIT.txt`).

### Changed
- Moved and renamed `docs/architecture.md` to root [ARCHITECTURE.md](ARCHITECTURE.md).
- Temporarily added `/docs/` to [.gitignore](.gitignore) and untracked local research notes from Git while keeping them on disk.
- Updated [RULES.md](RULES.md), [ROADMAP.md](ROADMAP.md), and [HANDOFF.md](HANDOFF.md) to reflect root `ARCHITECTURE.md`, `CHANGELOG.md`, `LICENSES/`, and git-ignored `docs/`.

---

## [M1-Standards] — 2026-12-17

### Added
- Root [RULES.md](RULES.md) establishing mandatory directory, ground-truth, coding, verification, legal, and Git `Co-Authored-By:` trailer rules.
- `tools/paths.py` as the single source of truth for repository paths and verified target binary SHA-256.
- `config/ff13/overrides.json` template for bring-up overrides and directory READMEs (`config/`, `tools/`, `tools/build/`, local `generated/`, local `build/`).

### Changed
- Standardized repository folders:
  - `config/` split into `config/ff13/` and `config/reports/`.
  - `tools/` split into `tools/recomp/`, `tools/verify/`, and `tools/build/`.
  - `generated/` organized into `analysis/`, `lifted/`, `cache/`, `data/`, `logs/`, `runs/`, and `tasks/`.
  - `build/` organized into `win/`, `android/`, `android-native/`, and `tests/`.
- Untracked and git-ignored local `AGENTS.md` (kept intact on disk).
- Re-verified `tools/recomp/pe_analyze.py`, `tools/recomp/audit_opcodes.py` (`99.9876%`), and `tools/verify/difftest.py` (`45/45` hardware x86-32 pass).

---

## [M1] — 2026-12-17

### Added
- **M1.1–M1.4 (`1dca364`):**
  - Locked lifter decision **D1** (`CPU *c` struct + 4 GiB `MEM + addr` model).
  - PE32 stdlib analyzer (`pe_analyze`) producing `ff13_config.json` with SHA-256 verification, 271 static imports, and resolved `WS2_32.dll` (11) / `OLEAUT32.dll` (5) ordinals from `SysWOW64`.
  - Full `.text` function discovery (`62,366` functions, `1,133` jump tables, `3,390,376` unique instructions, `99.747%` non-padding coverage).
  - Opcode dry-run audit across all `312` unique mnemonics (`99.9876%` coverage).
- **M1.5–M1.6 (`12e0b9c`):**
  - `FF13Lifter` (`x86-32 -> C`) adding 7 missing FF13 SSE2 ops (`cvtss2sd`, `cvtsd2ss`, `cvtps2pd`, `cvtpd2ps`, `psubusw`, `minsd`, `movmskpd`, plus `maxsd`) -> `61,945` functions lifted across 64 C chunks (`5,968,506` lines), `271` IAT entries, and `0` user-mode `rt_unimpl()` traps.
  - Portable CPU runtime (`runtime/cpu/x86.h`, `rt_table.h`, `lift_prelude.h`, `fpu.c`), verified with `clang-cl` x64 (`0` warnings / `0` errors).
  - Hardware x86-32 silicon (`clang-cl -m32`) vs lifted 64-bit C (`clang-cl` x64) differential test harness passing `45/45` cases (39 ISA tests + 6 real `ffxiiiimg.exe` leaf functions).

---

## [M0] — 2026-12-17

### Added
- Initialized `ff13-recomp` Git repository (`fcc16c3`) with M0 binary census of `ffxiiiimg.exe`, `ROADMAP.md`, and `HANDOFF.md`.
