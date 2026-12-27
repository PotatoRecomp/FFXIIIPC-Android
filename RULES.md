# Project Rules — `ff13-recomp`

Mandatory engineering, repository, verification, legal, Git, and APK signing rules for all contributors and AI agents working in `D:\Data\Vscode\ff13-recomp`.

Read this file together with [ARCHITECTURE.md](ARCHITECTURE.md), [CHANGELOG.md](CHANGELOG.md), and [ROADMAP.md](ROADMAP.md) before making changes.

---

## 1. Document Hierarchy & Source of Truth

1. **`RULES.md`** (this file) — Mandatory project workflow, folder standards, verification gates, legal boundaries, and Git/commit rules.
2. **`ARCHITECTURE.md`** — Locked technical architecture, binary identity, pipeline design, runtime contracts, and cross-platform standards.
3. **`CHANGELOG.md`** — Chronological log of every notable change (must be updated for every notable change/commit).
4. **`ROADMAP.md`** — Active milestone tracker (M0–M7), HLE checklists, measured vs `UNKNOWN` tracker, and session progress log.
5. **`HANDOFF.md`** — Concise cross-session state snapshot (updated at milestone boundaries or session handoffs).
6. **`LICENSE`** and **`LICENSES/`** — Project license (GPLv3), and third-party notices with upstream license texts.

---

## 2. Mandatory Directory Standards

Every file must live in its designated folder. Do not dump scripts, configs, logs, or scratch outputs at the repository root.

### 2.1 `config/` (Git-Tracked)
- `config/ff13/ff13_config.json` — Verified PE32 metadata, sections, entry VA, and exact 271-entry IAT map for `ffxiiiimg.exe`.
- `config/ff13/overrides.json` — Manual function seeds, jump tables, noreturn annotations, and host overrides discovered during bring-up. Every entry must record disassembly or runtime proof.
- `config/reports/*.json` — Compact deterministic pipeline summaries (`discovery_summary.json`, `opcode_audit.json`, `lift_summary.json`).
- **Forbidden in `config/`:** Raw game bytes, full disassembly dumps, or unverified/guessed offsets.

### 2.2 `tools/` (Git-Tracked)
- **`tools/paths.py`** is the **single source of truth** for all repository paths and target binary constants (`DEFAULT_EXE`, `EXPECTED_SHA256`). Every tool must import paths from `tools/paths.py` rather than hardcoding relative paths.
- `tools/recomp/` — Static recompilation pipeline scripts (`pe_analyze.py`, `discover.py`, `audit_opcodes.py`, `lift.py`, `lift_core.py`, `lift_opt.py`, `abi_plan.py`, `lift_bink2.py`).
- `tools/verify/` — Automated verification & differential testing (`difftest.py`).
- `tools/build/` — Host Windows and Android NDK build/staging drivers, and generators (`gen_d3d9_bridge.py`, `gen_dxvk_shaders.py`, `gen_fsr_spv.py`). Never edit generated files by hand: change the generator.
- **Rules for `tools/`:**
  - Permanent, reusable scripts only. One-off exploratory scripts go in `generated/tasks/<milestone>/<task>/`, never in `tools/`.
  - Python tools use **Python 3 standard library + Capstone only** (no `pefile` or undocumented external dependencies).
  - All CLI scripts validate the target binary SHA-256 (`0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75`) before emitting artifacts.

### 2.3 `generated/` (Git-Ignored)
- Holds all local generated non-build artifacts, caches, logs, saves, and agent task folders:
  - `generated/analysis/` — `functions.json`, `functions.json.gaps`
  - `generated/lifted/` — `ff13_00.c`..`ff13_63.c`, `funcs_ff13.h`, `ff13_table.c`, `ff13_iat.h/.c`, `ff13_rejected.json`
  - `generated/cache/{pgo,shaders}/` — Local PGO profiles and shader caches
  - `generated/data/{saves,symbols}/` — Local test saves and symbol tables
  - `generated/logs/` — Runtime, boot, ICALL, and build logs
  - `generated/runs/` — Saved profiling/benchmark baselines
  - `generated/tasks/<milestone>/<task>/` — One-off research scripts and small notes
- **Never commit or share anything under `generated/`.**

### 2.4 `build/` (Git-Ignored)
- Holds all disposable compiler, linker, and isolated test build outputs:
  - `build/win/` — Windows x64 Host CMake/Ninja build tree
  - `build/android/` — APKs, their staging folder, and the PGO profile
  - `build/android-native/` — Android ARM64 NDK CMake/Ninja build tree, with the unpacked DXVK sources
  - `build/tests/{difftest,m1_check}/` — Isolated verification binaries and object checks
- Deleting `build/` must never destroy source code, config, saves, or lifted C chunks.

### 2.5 `runtime/`, `LICENSES/`, `docs/`, `refs/`
- `runtime/` (tracked): Portable C11/C++20 code (`cpu/`, `loader/`, `win32/`, `com/`, `graphics/`, `input/`, `middleware/`).
- `LICENSES/` (tracked): Third-party notices (`THIRD-PARTY-NOTICES.md`) and upstream license texts. Add license files here before vendoring or linking any new third-party dependency, which must be compatible with the GPLv3.
- `docs/` (temporarily git-ignored): Local research and census notes. Keep public architectural standards in root `ARCHITECTURE.md`.
- `refs/` (git-ignored): official sources for the Android build (`dxvk-native`, `SDL2`) and external reference repos (`pcrecomp`, `Skyrim_Android`, `mafia2-re`, `nfsmwpc-recompiled`). **Strictly read-only — never modify files inside `refs/`.**

---

## 3. Ground Truth & Evidence Rules

1. **Zero Invented Game Data:** Never guess or fabricate virtual addresses, offsets, struct layouts, vtable indices, COM CLSIDs/IIDs, function prototypes, or enum values. Every game-specific constant must be measured from `ffxiiiimg.exe` or observed at runtime, with its source recorded in `config/ff13/` or `ROADMAP.md`.
2. **Explicit `UNKNOWN` Tracking:** Unknown runtime values stay explicitly marked `UNKNOWN` and gated until measured.
3. **Honest Verification Status:** Always distinguish between:
   - Static source inspection
   - Compilation (exact command and real exit code)
   - Isolated unit/differential tests (exact command, pass/fail count, exit code)
   - Live in-game runtime behavior (never claim "works in-game" unless actually executed and observed)

---

## 4. Code & Engineering Standards

1. **Language:** All tracked source code, headers, build scripts, comments, config keys, `ARCHITECTURE.md`, and `CHANGELOG.md` must be written in **English**.
2. **Cross-Platform Types (LLP64 + LP64):** Use explicit fixed-width types (`uint32_t`, `int32_t`, `uint64_t`) for all guest registers, pointers, and Win32 structs, and `uint16_t` for guest UTF-16 strings. Never assume `sizeof(long) == 4` or `sizeof(wchar_t) == 2` on Android ARM64.
3. **Memory & Lifetime Validation:** Validate guest address bounds, null pointers, read/write lengths, and PE SHA-256 at all runtime boundaries.
4. **No Silent Broken Stubs:** Never no-op D3D9 recording APIs (`BeginStateBlock`/`EndStateBlock`/`ApplyStateBlock`). Every unimplemented HLE stub must log loudly on first hit.
5. **Line Endings & Clean Diffs:** Preserve existing file line endings and make surgical edits. Verify `git diff --stat` before committing so diffs contain only intended changes.
6. **One Cause, One Fix:** During bring-up and bug fixing, isolate one root cause per change and verify with a real build or test run.

---

## 5. Git, `.gitignore` & Commit Signing Rules (Mandatory)

1. **Mandatory `.gitignore` Entries:**
   - `AGENTS.md` and `CLAUDE.md` **MUST** remain git-ignored and untracked (local agent persona/config).
     - They **MUST NEVER** reach a remote, not even inside an old commit. `git log --all -- AGENTS.md CLAUDE.md` must print nothing before a push.
   - `docs/` is temporarily git-ignored (local research/census notes).
   - `build/`, `generated/`, `refs/`, `.agents/`, `.claude/`, `CLAUDE.md`, compiled binaries (`*.exe`, `*.dll`, `*.obj`, `*.o`, `*.so`, `*.apk`), signing keys (`*.keystore`, `*.jks`), and game assets (`*.bin`, `*.wmp`, `*.sdat`, `*.img`, `*.iso`) **MUST** remain git-ignored.
2. **Mandatory Changelog Updates:**
   - Every notable code, configuration, tool, or structure change **MUST** be recorded in root `CHANGELOG.md` before committing.
3. **Mandatory Commit Trailer ("Sign Key" — Matching `re4wii-android`):**
   - Every commit made with or by an AI agent **MUST** end with a `Co-Authored-By:` trailer:
     - `Co-Authored-By: Antigravity <noreply@google.com>` (when authored by Antigravity)
     - `Co-Authored-By: Claude <noreply@anthropic.com>` (when authored by Claude)
   - Example commit message format:
     ```text
     chore(standards): standardize build/config/generated/tools and add RULES.md

     - Reorganize config/ and tools/ with tools/paths.py as single source of truth.
     - Add docs/architecture.md and root RULES.md; gitignore AGENTS.md.

     Co-Authored-By: Antigravity <noreply@google.com>
     ```
   - If local cryptographic SSH/GPG commit signing (`commit.gpgsign=true`) is enabled in `.git/config`, every commit must also pass `git commit -S` verification without `--no-gpg-sign`.
4. **Commit & Push Discipline:**
   - Never run `git push`, force-push, or rewrite shared history unless explicitly requested by the repository owner.
   - Before every commit, verify `git status -sb` confirms zero files from `AGENTS.md`, `CLAUDE.md`, `docs/`, `build/`, `generated/`, `refs/`, or game assets are staged.

---

## 6. Legal & Copyright Boundaries

- **Final Fantasy XIII** executable code and assets (`ffxiiiimg.exe`, `white_*.win32.bin`, `.wmp`, `.sdat`) belong to Square Enix. Users must supply their own legal PC copy.
- Never commit, upload, or distribute original game files, recompiled C output (`generated/lifted/`), or compiled binaries containing lifted game code.
- External reference projects under `refs/` are read-only; respect their upstream licenses and never copy proprietary game code. Do not copy code from a project without a GPLv3-compatible license (`Skyrim_Android` has none): read how it works, then write our own.

---

## 7. APK Signing (Mandatory)

1. **Release APKs use our own key.** Every Release APK (`com.shiinobu.ff13`, built without `-Beta`) **MUST** be signed with the project's own release key. The debug key (`build/android/debug.keystore`, alias `androiddebugkey`) is forbidden for Release: its password is public in `build_android.ps1`, so anyone who gets the file can sign a fake update.
2. **No fallback.** A Release build must stop with an error when the release key or its password is missing. It must never fall back to the debug key.
   - `build_android.ps1` without `-Beta` checks the key before it compiles anything, and stops when the key is missing or the password is wrong.
   - The repository owner creates the key once with `tools/build/new_release_key.ps1`. Default place: `%USERPROFILE%\.ff13-release\ff13-release.keystore`, alias `ff13-release`. `FF13_RELEASE_KEYSTORE` names another place.
3. **Keep the key secret.** The release keystore and its passwords stay outside the repository. Never put them in Git, scripts, logs, documents, or chat. The build reads the password from `FF13_RELEASE_PASSWORD` or from a prompt.
4. **Back it up.** Keep at least two copies in different places. Android refuses an update signed with another key, so a lost key means every player has to uninstall first.
5. **One key for good.** Do not change the release key after the first public release.
6. **Check before publishing.** Run `apksigner verify --print-certs` and compare the certificate SHA-256 with the value recorded here:
   - Release key: `25320ad2582aa4a40104082a20f2aa69b5807b2ffb0954529014241bd54ef419` (created 2026-12-27). `$ReleaseCertSha256` in `build_android.ps1` holds the same value: a Release APK with another certificate is deleted.
   - Beta key: `f9e0da2e7bfef1a4f63475bbb9bbdadceaeb88c202c88df1856101246a4cb000`
7. **Beta keeps its current key.** Beta APKs (`com.shiinobu.ff13.beta`) stay on the existing key so testers can update without uninstalling. Only the repository owner may change this. Back this key up too: it lives in `build/`, which is disposable.
