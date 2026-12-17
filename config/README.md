# `config/`

Git-tracked declarative configuration and compact deterministic verification reports for `ff13-recomp`.

| Path | Purpose | Generated / Maintained By |
|---|---|---|
| `ff13/ff13_config.json` | Verified PE32 sections, `EntryVA`, SHA-256, and 271-entry IAT map (with resolved `WS2_32` and `OLEAUT32` ordinals) | `tools/recomp/pe_analyze.py` |
| `ff13/overrides.json` | Manual bring-up overrides (extra function seeds, jump tables, noreturn functions, host overrides) with mandatory proof | Manual (verified on disassembly/runtime) |
| `reports/discovery_summary.json` | Function discovery metrics, `.text` coverage, jump table counts, and mnemonic histogram | `tools/recomp/discover.py` |
| `reports/opcode_audit.json` | Lifter opcode dry-run audit across all unique mnemonics | `tools/recomp/audit_opcodes.py` |
| `reports/lift_summary.json` | Full C lifting summary (lifted/rejected function counts, chunk count, `rt_unimpl()` trap audit) | `tools/recomp/lift.py` |

## Rules
- Never place raw game bytes, full disassembly dumps, or unverified offsets in `config/`.
- Every build-dependent value must record the target binary SHA-256 (`0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75`).
