#!/usr/bin/env python3
"""M1.4 — Dry-run audit of Skyrim_Android/tools/lift.py on every unique mnemonic
discovered in ffxiiiimg.exe (plus real sample instructions for each).
"""

from __future__ import annotations

import json
import sys
import types
from pathlib import Path

import capstone

_TOOLS_DIR = Path(__file__).resolve().parent.parent
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))
from paths import (  # noqa: E402
    DEFAULT_EXE,
    DISCOVERY_SUMMARY_FILE,
    FUNCTIONS_JSON_FILE,
    GENERATED_DIR,
    OPCODE_AUDIT_FILE,
    SKYRIM_TOOLS_DIR,
)
from recomp.discover import load_image  # noqa: E402
from recomp.pe_analyze import PE32  # noqa: E402


def main() -> int:
    summary = json.loads(DISCOVERY_SUMMARY_FILE.read_text(encoding="utf-8"))
    funcs_path = FUNCTIONS_JSON_FILE
    funcs_data = json.loads(funcs_path.read_text(encoding="utf-8"))

    pe = PE32(Path(DEFAULT_EXE))
    BASE = pe.image_base
    img = bytes(load_image(pe))
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = True

    needed = set(summary["mnemonics"].keys())
    samples: dict[str, list[tuple[int, object]]] = {}
    for f_hex, blocks in funcs_data["functions"].items():
        if not needed:
            break
        fva = int(f_hex, 16)
        for a, b in blocks:
            for insn in md.disasm(img[a - BASE : b - BASE], a):
                mn = insn.mnemonic
                if mn in needed:
                    lst = samples.setdefault(mn, [])
                    if len(lst) < 3:
                        lst.append((fva, insn))
                    if len(lst) >= 3:
                        needed.discard(mn)
                if not needed:
                    break
            if not needed:
                break

    # Import Skyrim_Android/tools/lift.py without requiring external pefile
    fake_pefile = types.ModuleType("pefile")
    sys.modules["pefile"] = fake_pefile
    fake_peimg = types.ModuleType("peimg")
    fake_peimg.load = lambda exe, nb=None: (None, BASE, bytearray(img))
    sys.modules["peimg"] = fake_peimg

    sys.path.insert(0, str(SKYRIM_TOOLS_DIR))
    sys.argv = ["lift.py", DEFAULT_EXE, str(funcs_path), str(GENERATED_DIR / "tmp_audit")]
    import lift as sky_lift  # noqa: E402

    all_funcs = {int(k, 16) for k in funcs_data["functions"]}
    ok_mns = []
    junk_mns = {}
    unsupported = {}
    errors = {}

    for mn, count in summary["mnemonics"].items():
        s_list = samples.get(mn, [])
        if not s_list:
            errors[mn] = {"count": count, "error": "no sample harvested"}
            continue
        failed = None
        for fva, insn in s_list:
            L = sky_lift.Lifter(fva, [(insn.address, insn.address + insn.size)], all_funcs)
            try:
                _ = L.lift(insn)
            except sky_lift.Unsupported as ex:
                why = str(ex)
                failed = ("Junk" if why.startswith("junk ") else "Unsupported", why, f"0x{insn.address:08X}: {insn.mnemonic} {insn.op_str}")
                break
            except Exception as ex:
                failed = (type(ex).__name__, str(ex), f"0x{insn.address:08X}: {insn.mnemonic} {insn.op_str}")
                break
        if failed is None:
            ok_mns.append((mn, count))
        elif failed[0] == "Junk":
            junk_mns[mn] = {"count": count, "reason": failed[1], "sample": failed[2]}
        elif failed[0] == "Unsupported":
            unsupported[mn] = {"count": count, "reason": failed[1], "sample": failed[2]}
        else:
            errors[mn] = {"count": count, "reason": f"{failed[0]}: {failed[1]}", "sample": failed[2]}

    total_insns = sum(summary["mnemonics"].values())
    ok_insns = sum(c for _, c in ok_mns)
    junk_insns = sum(v["count"] for v in junk_mns.values())
    unsup_insns = sum(v["count"] for v in unsupported.values())
    err_insns = sum(v["count"] for v in errors.values())

    report = {
        "lifter_candidate": "refs/Skyrim_Android/tools/lift.py",
        "total_unique_mnemonics": len(summary["mnemonics"]),
        "total_unique_instructions": total_insns,
        "supported_mnemonics": len(ok_mns),
        "supported_instructions": ok_insns,
        "supported_pct": round(100.0 * ok_insns / total_insns, 4),
        "junk_data_mnemonics_count": len(junk_mns),
        "junk_data_instructions": junk_insns,
        "unsupported_real_mnemonics_count": len(unsupported),
        "unsupported_real_instructions": unsup_insns,
        "exception_mnemonics_count": len(errors),
        "exception_instructions": err_insns,
        "unsupported_real": dict(sorted(unsupported.items(), key=lambda kv: -kv[1]["count"])),
        "junk_data": dict(sorted(junk_mns.items(), key=lambda kv: -kv[1]["count"])),
        "exceptions": dict(sorted(errors.items(), key=lambda kv: -kv[1]["count"])),
    }

    out_path = OPCODE_AUDIT_FILE
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    print(f"=== M1.4 OPCODE AUDIT ({report['lifter_candidate']}) ===")
    print(f"Supported:        {len(ok_mns):3d} mnemonics ({ok_insns:,} / {total_insns:,} insns = {report['supported_pct']:.4f}%)")
    print(f"Unsupported real: {len(unsupported):3d} mnemonics ({unsup_insns:,} insns)")
    print(f"Junk/data-in-txt: {len(junk_mns):3d} mnemonics ({junk_insns:,} insns)")
    print(f"Exceptions:       {len(errors):3d} mnemonics ({err_insns:,} insns)")
    if unsupported:
        print("\n--- UNSUPPORTED REAL MNEMONICS ---")
        for mn, info in report["unsupported_real"].items():
            print(f"  {mn:18s} count={info['count']:6d}  reason={info['reason']:22s}  sample={info['sample']}")
    if junk_mns:
        print("\n--- JUNK (DATA-IN-TEXT) MNEMONICS ---")
        for mn, info in report["junk_data"].items():
            print(f"  {mn:18s} count={info['count']:6d}  sample={info['sample']}")
    if errors:
        print("\n--- EXCEPTIONS ---")
        for mn, info in report["exceptions"].items():
            print(f"  {mn:18s} count={info['count']:6d}  reason={info['reason']}  sample={info['sample']}")
    print(f"\nWrote: {out_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
