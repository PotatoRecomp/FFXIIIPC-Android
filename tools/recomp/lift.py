#!/usr/bin/env python3
"""M1.5 — Static x86-32 -> C lifter driver for Final Fantasy XIII (ffxiiiimg.exe).

Uses the verified Skyrim_Android CPU-struct lifter (refs/Skyrim_Android/tools/lift.py)
with our stdlib PE32 loader (no pefile dependency), SHA-256 verification, empty
HOST_OVERRIDES, incremental dirty-only re-lift after rejection pass, and emits:
  - generated/lifted/funcs_ff13.h
  - generated/lifted/ff13_00.c .. ff13_63.c
  - generated/lifted/ff13_table.c
  - generated/lifted/ff13_iat.h / ff13_iat.c (271 verified static imports)
  - generated/lifted/ff13_rejected.json
  - config/reports/lift_summary.json (compact git-tracked M1.5 verification metrics)
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import sys
import time
import types
from collections import Counter
from pathlib import Path

_TOOLS_DIR = Path(__file__).resolve().parent.parent
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))
from paths import (  # noqa: E402
    DEFAULT_EXE,
    EXPECTED_SHA256,
    FF13_CONFIG_FILE,
    FUNCTIONS_JSON_FILE,
    LIFT_SUMMARY_FILE,
    LIFTED_DIR,
    ROOT,
    SKYRIM_TOOLS_DIR,
)
from recomp.discover import load_image  # noqa: E402
from recomp.pe_analyze import PE32  # noqa: E402


def emit_iat_table(cfg: dict, out_dir: Path) -> int:
    iat_items = sorted(
        ((int(va_hex, 16), sym) for va_hex, sym in cfg["iat"].items()),
        key=lambda kv: kv[0],
    )
    h_lines = [
        "#pragma once",
        "#include <stdint.h>",
        "",
        "typedef struct {",
        "    uint32_t iat_va;",
        "    const char *dll;",
        "    const char *name;",
        "} FF13ImportEntry;",
        "",
        "extern const FF13ImportEntry g_ff13_imports[];",
        "extern const unsigned g_ff13_import_count;",
        "",
    ]
    c_lines = [
        '#include "ff13_iat.h"',
        "",
        "const FF13ImportEntry g_ff13_imports[] = {",
    ]
    for va, sym in iat_items:
        dll, fn = sym.split("!", 1)
        c_lines.append(f'    {{0x{va:08X}u, "{dll}", "{fn}"}},')
    c_lines.append("};")
    c_lines.append(f"const unsigned g_ff13_import_count = {len(iat_items)}u;")
    c_lines.append("")

    (out_dir / "ff13_iat.h").write_text("\n".join(h_lines), encoding="utf-8")
    (out_dir / "ff13_iat.c").write_text("\n".join(c_lines), encoding="utf-8")
    return len(iat_items)


def main() -> int:
    t0 = time.perf_counter()
    ap = argparse.ArgumentParser(description="Lift all discovered ffxiiiimg.exe functions to C")
    ap.add_argument("--config", default=str(FF13_CONFIG_FILE))
    ap.add_argument("--funcs", default=str(FUNCTIONS_JSON_FILE))
    ap.add_argument("--out", default=str(LIFTED_DIR))
    ap.add_argument("--files", type=int, default=64)
    ap.add_argument("--summary", default=str(LIFT_SUMMARY_FILE))
    args = ap.parse_args()

    cfg = json.loads(Path(args.config).read_text(encoding="utf-8"))
    exe_path = Path(cfg["binary"]["path"] or DEFAULT_EXE)
    if not exe_path.is_file():
        print(f"ERROR: target binary not found: {exe_path}", file=sys.stderr)
        return 1

    raw = exe_path.read_bytes()
    sha256 = hashlib.sha256(raw).hexdigest().upper()
    if sha256 != EXPECTED_SHA256:
        print(f"ERROR: SHA-256 mismatch: {sha256}", file=sys.stderr)
        return 2

    funcs_path = Path(args.funcs)
    if not funcs_path.is_file():
        print(f"ERROR: functions.json not found: {funcs_path}", file=sys.stderr)
        return 1

    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)

    pe = PE32(exe_path)
    BASE = pe.image_base
    img = bytearray(load_image(pe))

    # Inject stdlib peimg shim so Skyrim_Android/tools/lift.py runs without external pefile.
    sys.modules["pefile"] = types.ModuleType("pefile")
    fake_peimg = types.ModuleType("peimg")
    fake_peimg.load = lambda exe, nb=None: (None, BASE, img)
    sys.modules["peimg"] = fake_peimg

    os.environ["LIFT_FILES"] = str(args.files)
    os.environ["LIFT_GAME"] = "skyrim"
    sys.path.insert(0, str(SKYRIM_TOOLS_DIR))
    sys.argv = ["lift.py", str(exe_path), str(funcs_path), str(out_dir), "ff13"]

    import lift as sky_lift  # noqa: E402
    from capstone import x86 as cs_x86  # noqa: E402

    overrides_path = Path(args.config).parent / "overrides.json"
    host_override_vas: set[int] = set()
    wrap_override_vas: set[int] = set()
    if overrides_path.is_file():
        ov = json.loads(overrides_path.read_text(encoding="utf-8"))
        for va_hex in ov.get("host_overrides", {}).keys():
            host_override_vas.add(int(va_hex, 16))
        for va_hex in ov.get("wrap_overrides", {}).keys():
            wrap_override_vas.add(int(va_hex, 16))
    sky_lift.HOST_OVERRIDES = {"ff13": host_override_vas}

    class FF13Lifter(sky_lift.Lifter):
        """Extends Skyrim_Android's Lifter with SSE2 ops, local XMM/MEM register promotion,
        and ARM64-safe pause barriers."""

        def __init__(self, fstart, blocks, all_funcs):
            super().__init__(fstart, blocks, all_funcs)
            self.used_xmm: set[int] = set()

        def xmm(self, i, op):
            idx = op.reg - cs_x86.X86_REG_XMM0
            self.used_xmm.add(idx)
            return f"xmm{idx}_"

        def lift(self, i):
            if i.mnemonic == "pause":
                return ["RT_PAUSE();"]
            return super().lift(i)

        def emit(self):
            lines = super().emit()
            if len(lines) < 3:
                return lines
            # Inject local MEM base pointer and local XMM shadows for only the XMM regs used.
            inject = ["    RT_MEM_LOCAL"]
            xs = sorted(self.used_xmm)
            if xs:
                decls = ", ".join(f"xmm{k}_ = c->xmm[{k}]" for k in xs)
                inject.append(f"    Xmm {decls};")
                spill_xmm = " ".join(f"c->xmm[{k}] = xmm{k}_;" for k in xs)
                reload_xmm = " ".join(f"xmm{k}_ = c->xmm[{k}];" for k in xs)
            else:
                spill_xmm = ""
                reload_xmm = ""

            out = [lines[0], lines[1]] + inject
            for line in lines[2:]:
                if "MEM + " in line:
                    line = line.replace("MEM + ", "rt_mem_ + ")
                if xs:
                    if "SPILL();" in line:
                        line = line.replace("SPILL();", f"SPILL(); {spill_xmm}")
                    if "RELOAD();" in line:
                        line = line.replace("RELOAD();", f"RELOAD(); {reload_xmm}")
                out.append(line)
            return out

        def lift_string(self, i):
            ops = i.operands
            if i.mnemonic == "movsd" and len(ops) == 2 and any(
                op.type == cs_x86.X86_OP_REG and cs_x86.X86_REG_XMM0 <= op.reg <= cs_x86.X86_REG_XMM7
                for op in ops
            ):
                return self.lift_sse(i)
            if i.mnemonic == "cmpsd" and len(ops) == 3 and ops[0].type == cs_x86.X86_OP_REG:
                return self.lift_sse(i)
            return super().lift_string(i)

        def lift_sse(self, i):
            mn = i.mnemonic
            ops = i.operands
            isx = lambda op: op.type == cs_x86.X86_OP_REG and cs_x86.X86_REG_XMM0 <= op.reg <= cs_x86.X86_REG_XMM7

            if mn == "cvtss2sd":
                x = self.xmm(i, ops[0])
                src = f"{self.xmm(i, ops[1])}.f[0]" if isx(ops[1]) else f"MF32({self.addr(i, ops[1])})"
                return [f"{x}.d[0] = (double)({src});"]

            if mn == "cvtsd2ss":
                x = self.xmm(i, ops[0])
                src = f"{self.xmm(i, ops[1])}.d[0]" if isx(ops[1]) else f"MF64({self.addr(i, ops[1])})"
                return [f"{x}.f[0] = (float)({src});"]

            if mn == "cvtps2pd":
                x = self.xmm(i, ops[0])
                if isx(ops[1]):
                    s = self.xmm(i, ops[1])
                    return [f"{{ float a_ = {s}.f[0], b_ = {s}.f[1]; {x}.d[0] = (double)a_; {x}.d[1] = (double)b_; }}"]
                a = self.addr(i, ops[1])
                return [f"{{ uint32_t a_ = {a}; float f0_ = MF32(a_), f1_ = MF32(a_ + 4u); {x}.d[0] = (double)f0_; {x}.d[1] = (double)f1_; }}"]

            if mn == "cvtpd2ps":
                x = self.xmm(i, ops[0])
                if isx(ops[1]):
                    s = self.xmm(i, ops[1])
                    return [f"{{ double a_ = {s}.d[0], b_ = {s}.d[1]; {x}.f[0] = (float)a_; {x}.f[1] = (float)b_; {x}.q[1] = 0; }}"]
                a = self.addr(i, ops[1])
                return [f"{{ uint32_t a_ = {a}; double d0_ = MF64(a_), d1_ = MF64(a_ + 8u); {x}.f[0] = (float)d0_; {x}.f[1] = (float)d1_; {x}.q[1] = 0; }}"]

            if mn in ("minsd", "maxsd"):
                x = self.xmm(i, ops[0])
                src = f"{self.xmm(i, ops[1])}.d[0]" if isx(ops[1]) else f"MF64({self.addr(i, ops[1])})"
                cmp_op = "<" if mn == "minsd" else ">"
                return [f"{{ double a_ = {x}.d[0], b_ = {src}; {x}.d[0] = (a_ {cmp_op} b_) ? a_ : b_; }}"]

            if mn == "psubusw" and isx(ops[0]):
                x = self.xmm(i, ops[0])
                if isx(ops[1]):
                    s_init = f"Xmm s_ = {self.xmm(i, ops[1])};"
                else:
                    s_init = f"Xmm s_; memcpy(&s_, MEM + (uint32_t)({self.addr(i, ops[1])}), 16);"
                return [
                    f"{{ {s_init} for (int k_ = 0; k_ < 8; k_++) "
                    f"{x}.w[k_] = {x}.w[k_] > s_.w[k_] ? (uint16_t)({x}.w[k_] - s_.w[k_]) : 0; }}"
                ]

            if mn == "movmskpd":
                s = self.xmm(i, ops[1])
                expr = f"(uint32_t)((({s}.q[0] >> 63) & 1u) | (({s}.q[1] >> 62) & 2u))"
                return [self.set(i, ops[0], expr)]

            return super().lift_sse(i)

    funcs = {int(k, 16): [tuple(b) for b in v] for k, v in sky_lift.data["functions"].items()}
    total_in = len(funcs)
    print(f"Lifting {total_in} functions into {args.files} C chunks -> {out_dir}", flush=True)

    good: dict[int, tuple[list[str], set[int]]] = {}
    failed: dict[int, str] = {}
    all_funcs = set(funcs)

    # Pass 1: lift all functions once with live progress.
    for idx, (fa, blocks) in enumerate(sorted(funcs.items()), 1):
        try:
            L = FF13Lifter(fa, blocks, all_funcs)
            good[fa] = (L.emit(), L.calls)
        except sky_lift.Unsupported as ex:
            failed[fa] = str(ex)
        if idx % 10000 == 0 or idx == total_in:
            print(
                f"  Pass 1: {idx}/{total_in} ({len(good)} lifted, {len(failed)} rejected, {time.perf_counter() - t0:.1f}s)",
                flush=True,
            )

    # Pass 2+: only re-lift functions that directly called a newly rejected function
    # (so their direct f_X(c) call turns into rt_call(c, 0xX)).
    newly_rejected = set(failed)
    rnd = 1
    while newly_rejected:
        all_funcs = set(good)
        dirty = [fa for fa, (_lines, calls) in good.items() if calls & newly_rejected]
        print(f"  Pass {rnd + 1}: re-lifting {len(dirty)} callers of {len(newly_rejected)} rejected funcs", flush=True)
        if not dirty:
            break
        next_rejected = set()
        for fa in dirty:
            try:
                L = FF13Lifter(fa, funcs[fa], all_funcs)
                good[fa] = (L.emit(), L.calls)
            except sky_lift.Unsupported as ex:
                failed[fa] = str(ex)
                del good[fa]
                next_rejected.add(fa)
        newly_rejected = next_rejected
        rnd += 1

    # Emit header, chunk C files, dispatch table, rejected JSON, and IAT table.
    names = sorted(good)
    sky_lift.write_if_changed(
        str(out_dir / "funcs_ff13.h"),
        '#pragma once\n#include "x86.h"\n' + "".join(f"void f_{fa:X}(CPU *c);\n" for fa in names),
    )

    lo, hi = names[0], names[-1] + 1
    buckets: list[list[int]] = [[] for _ in range(args.files)]
    for fa in names:
        buckets[(fa - lo) * args.files // (hi - lo)].append(fa)

    unimpl_counts: Counter[str] = Counter()
    total_c_bytes = 0
    total_c_lines = 0
    pat_unimpl = re.compile(r'rt_unimpl\(c,\s*0x[0-9A-Fa-f]+u,\s*"([^"]+)"\)')

    for k in range(args.files):
        chunk = buckets[k]
        text = '#define FF13_USE_LOCAL_MEM 1\n#include "funcs_ff13.h"\n#include "lift_prelude.h"\n\n'
        parts: list[str] = []
        for fa in chunk:
            lines = good[fa][0]
            if fa in wrap_override_vas and lines and lines[0].startswith(f"void f_{fa:X}("):
                wrapped = [f"static void f_{fa:X}_orig(CPU *c) {{"] + lines[1:] + [
                    f"extern void rt_wrap_{fa:X}(CPU *c, void (*orig)(CPU *));",
                    f"void f_{fa:X}(CPU *c) {{ rt_wrap_{fa:X}(c, f_{fa:X}_orig); }}",
                ]
                parts.append("\n".join(wrapped) + "\n\n")
            else:
                parts.append("\n".join(lines) + "\n\n")
        text += "".join(parts)
        sky_lift.write_if_changed(str(out_dir / f"ff13_{k:02d}.c"), text)
        total_c_bytes += len(text.encode("utf-8"))
        total_c_lines += text.count("\n")
        for m in pat_unimpl.finditer(text):
            unimpl_counts[m.group(1)] += 1

    tbl_text = '#include "funcs_ff13.h"\n#include "rt_table.h"\nconst FnEntry g_fn_table_ff13[] = {\n'
    tbl_text += "".join(f"    {{0x{fa:X}u, f_{fa:X}}},\n" for fa in names)
    tbl_text += f"}};\nconst unsigned g_fn_count_ff13 = {len(names)};\n"
    sky_lift.write_if_changed(str(out_dir / "ff13_table.c"), tbl_text)

    (out_dir / "ff13_rejected.json").write_text(
        json.dumps({hex(k): v for k, v in sorted(failed.items())}, indent=2) + "\n",
        encoding="utf-8",
    )

    iat_count = emit_iat_table(cfg, out_dir)

    rej_reasons = Counter()
    for reason in failed.values():
        parts = reason.split()
        key = " ".join(parts[:2]) if len(parts) > 1 else reason
        rej_reasons[key] += 1

    entry_va = int(cfg["binary"]["entry_va"], 16)
    elapsed = round(time.perf_counter() - t0, 2)
    summary = {
        "binary_sha256": sha256,
        "lifter_base": "refs/Skyrim_Android/tools/lift.py",
        "elapsed_seconds": elapsed,
        "input_functions": total_in,
        "lifted_functions": len(good),
        "rejected_functions": len(failed),
        "rejected_reasons_top": dict(rej_reasons.most_common(25)),
        "chunk_files": args.files,
        "total_c_lines": total_c_lines,
        "total_c_megabytes": round(total_c_bytes / (1024 * 1024), 2),
        "iat_entries_emitted": iat_count,
        "rt_unimpl_trap_total": sum(unimpl_counts.values()),
        "rt_unimpl_by_mnemonic": dict(unimpl_counts.most_common()),
        "entry_va": cfg["binary"]["entry_va"],
        "entry_lifted": entry_va in good,
    }
    Path(args.summary).write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")

    print("\n=== LIFT SUMMARY ===", flush=True)
    print(f"Lifted functions:   {len(good)} / {total_in} (rejected: {len(failed)})", flush=True)
    print(f"Top reject reasons: {dict(rej_reasons.most_common(10))}", flush=True)
    print(f"Entry VA lifted:    {summary['entry_lifted']} ({summary['entry_va']})", flush=True)
    print(f"Generated C:        {args.files} chunks, {total_c_lines:,} lines ({summary['total_c_megabytes']} MB)", flush=True)
    print(f"IAT entries:        {iat_count}", flush=True)
    print(f"rt_unimpl() traps:  {summary['rt_unimpl_trap_total']} ({dict(unimpl_counts.most_common(10))})", flush=True)
    print(f"Elapsed:            {elapsed}s", flush=True)
    print(f"Wrote: {args.summary}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
