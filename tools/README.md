# `tools/`

Permanent, reusable automation scripts for the `ff13-recomp` static recompilation pipeline, verification, and builds.

| Path | Purpose | Primary Output |
|---|---|---|
| `paths.py` | Single source of truth for all repository paths and target binary SHA-256 | Imported by all scripts in `tools/` |
| `recomp/pe_analyze.py` | Stdlib PE32 analyzer, SHA-256 verifier, and SysWOW64 ordinal resolver | `config/ff13/ff13_config.json` |
| `recomp/discover.py` | Full `.text` function discovery (recursive descent, tail-calls, jump tables, data pointers, gap-fill) | `generated/analysis/functions.json`, `config/reports/discovery_summary.json` |
| `recomp/audit_opcodes.py` | Dry-run opcode coverage audit across every discovered mnemonic | `config/reports/opcode_audit.json` |
| `recomp/lift.py` | `FF13Lifter` (`x86-32 -> C`) driver emitting 64 C chunks, dispatch table, and IAT table | `generated/lifted/`, `config/reports/lift_summary.json` |
| `recomp/lift_core.py` | The lifter itself: translates one x86-32 function to C; used by `lift.py`, `lift_bink2.py` and `verify/difftest.py` | in memory |
| `recomp/abi_plan.py` | Whole-program proof of what each function does to registers (kept registers, argument bytes, liveness); used by `lift.py` | in memory, counts in `config/reports/lift_summary.json` |
| `recomp/lift_opt.py` | Text passes over the lifted C: address folding, `.rdata` literals, register copies per `abi_plan.py`; used by `lift.py` (`--plain` skips it) | `generated/lifted/` |
| `recomp/lift_bink2.py` | Static recompilation driver for `bink2w32.dll` (`KB2i`, relocated to `0x04000000`, `659` functions) | `generated/lifted/bink2_lifted.c` |
| `verify/difftest.py` | Hardware x86-32 silicon (`clang-cl -m32`) vs lifted 64-bit C (`clang-cl` x64) bit-for-bit difftest | `build/tests/difftest/` |
| `build/` | Host Windows, Android NDK (Release/Beta/PGO/ThinLTO), D3D9 bridge, and FSR SPIR-V build scripts. `build_android.ps1 -ArmV80` builds the APK for ARMv8.0 phones | `build/win/`, `build/android/` |
| `build/gen_dxvk_shaders.py` | Compiles the GLSL shaders of DXVK with the NDK; run by `android/jni/dxvk/CMakeLists.txt` | Android build folder |

## Rules
- All scripts must import paths and binary constants from `tools/paths.py`.
- Python scripts use Python 3 standard library + `capstone` only.
- One-off or exploratory scripts belong in `generated/tasks/<milestone>/<task>/`, never in `tools/`.
