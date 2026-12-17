#!/usr/bin/env python3
"""M5.4 — Static x86-32 -> C recompilation driver for bink2w32.dll (RAD Bink 2 / KB2i).

Relocates bink2w32.dll from its default ImageBase (0x10000000, which overlaps
GUEST_STACK_BASE) to BINK2_BASE = 0x04000000 using its verified .reloc table,
discovers every function across all 8 executable sections (seeded from DllMain,
all 81 exports, and every .reloc pointer targeting code), lifts them with the
shared Skyrim_Android + FF13 SSE2 lifter, and emits:
  - generated/lifted/bink2_lifted.c
  - generated/lifted/bink2_table.c
  - generated/lifted/bink2_iat.h / bink2_iat.c
"""
from __future__ import annotations

import argparse
import hashlib
import os
import struct
import sys
import time
import types
from collections import Counter, deque
from pathlib import Path

import capstone

_TOOLS_DIR = Path(__file__).resolve().parent.parent
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))
from paths import DEFAULT_EXE, LIFTED_DIR, SKYRIM_TOOLS_DIR  # noqa: E402

BINK2_EXPECTED_SHA256 = "6FCA2816B77584A5CFC96F567C0B808890CDEB85CBB390810CE26FA7CB531E66"
BINK2_TARGET_BASE = 0x04000000
DEFAULT_BINK2_DLL = Path(DEFAULT_EXE).parent / "bink2w32.dll"

FF13_BINK2_EXPORTS = [
    "_BinkOpenXAudio2@4",
    "_BinkSetSoundSystem@8",
    "_BinkSetSoundTrack@8",
    "_BinkStartAsyncThread@8",
    "_RADTimerRead@0",
    "_BinkGetRealtime@12",
    "_BinkGetFrameBuffersInfo@8",
    "_BinkNextFrame@4",
    "_BinkPause@8",
    "_BinkRegisterFrameBuffers@8",
    "_BinkDoFrameAsync@12",
    "_BinkWait@4",
    "_BinkShouldSkip@4",
    "_BinkDoFrameAsyncWait@8",
    "_BinkClose@4",
    "_BinkSetIO@4",
    "_BinkSetIOSize@4",
    "_BinkWaitStopAsyncThread@4",
    "_BinkOpen@8",
    "_BinkSetSpeakerVolumes@20",
    "_BinkRequestStopAsyncThread@4",
    "_BinkSetMemory@8",
]


def load_and_relocate_bink2(dll_path: Path):
    raw = dll_path.read_bytes()
    sha = hashlib.sha256(raw).hexdigest().upper()
    if sha != BINK2_EXPECTED_SHA256:
        raise RuntimeError(f"bink2w32.dll SHA-256 mismatch: got {sha}, expected {BINK2_EXPECTED_SHA256}")

    pe_off = struct.unpack_from("<I", raw, 0x3C)[0]
    _, nsec, _, _, _, opt_sz, _ = struct.unpack_from("<HHIIIHH", raw, pe_off + 4)
    opt_off = pe_off + 24
    entry_rva = struct.unpack_from("<I", raw, opt_off + 16)[0]
    orig_base = struct.unpack_from("<I", raw, opt_off + 28)[0]
    img_size = struct.unpack_from("<I", raw, opt_off + 56)[0]

    secs = []
    img = bytearray(img_size)
    hdr_sz = struct.unpack_from("<I", raw, opt_off + 60)[0]
    img[:hdr_sz] = raw[:hdr_sz]

    exec_ranges = []
    for i in range(nsec):
        name, vsz, rva, rsz, rptr, _, _, _, _, schars = struct.unpack_from(
            "<8sIIIIIIHHI", raw, opt_off + opt_sz + i * 40
        )
        sname = name.rstrip(b"\0").decode("ascii", "replace")
        n = min(rsz, img_size - rva)
        if n > 0 and rptr + n <= len(raw):
            img[rva : rva + n] = raw[rptr : rptr + n]
        secs.append((sname, rva, vsz, schars))
        if schars & 0x20000000:
            exec_ranges.append((BINK2_TARGET_BASE + rva, BINK2_TARGET_BASE + rva + vsz))

    def in_exec(va: int) -> bool:
        return any(lo <= va < hi for lo, hi in exec_ranges)

    # Apply .reloc HIGHLOW entries and harvest code pointers referenced by relocations.
    delta = (BINK2_TARGET_BASE - orig_base) & 0xFFFFFFFF
    dd_off = opt_off + 96
    exp_rva, _ = struct.unpack_from("<II", raw, dd_off)
    imp_rva, _ = struct.unpack_from("<II", raw, dd_off + 8)
    rel_rva, rel_sz = struct.unpack_from("<II", raw, dd_off + 40)

    reloc_code_targets: set[int] = set()
    reloc_sites_in_data: list[tuple[int, int]] = []
    off = rel_rva
    end = rel_rva + rel_sz
    while off < end:
        page_rva, blk_sz = struct.unpack_from("<II", img, off)
        if blk_sz == 0:
            break
        for j in range((blk_sz - 8) // 2):
            ent = struct.unpack_from("<H", img, off + 8 + j * 2)[0]
            rtype = ent >> 12
            if rtype == 3:
                site_rva = page_rva + (ent & 0xFFF)
                old_val = struct.unpack_from("<I", img, site_rva)[0]
                new_val = (old_val + delta) & 0xFFFFFFFF
                struct.pack_into("<I", img, site_rva, new_val)
                if in_exec(new_val):
                    reloc_code_targets.add(new_val)
                    if not in_exec(BINK2_TARGET_BASE + site_rva):
                        reloc_sites_in_data.append((BINK2_TARGET_BASE + site_rva, new_val))
        off += blk_sz

    # Parse exports
    exports: dict[str, int] = {}
    if exp_rva:
        _, _, _, _, _, _, nnames, af_rva, an_rva, ao_rva = struct.unpack_from("<IIIIIIIIII", img, exp_rva)
        for i in range(nnames):
            nrva = struct.unpack_from("<I", img, an_rva + i * 4)[0]
            ord_idx = struct.unpack_from("<H", img, ao_rva + i * 2)[0]
            frva = struct.unpack_from("<I", img, af_rva + ord_idx * 4)[0]
            nul = img.index(b"\0", nrva)
            ename = img[nrva:nul].decode("ascii", "replace")
            exports[ename] = BINK2_TARGET_BASE + frva

    # Parse imports (IAT VAs after relocation)
    iat: dict[int, tuple[str, str]] = {}
    if imp_rva:
        ioff = imp_rva
        while True:
            orig, _, _, name_rva, ft_rva = struct.unpack_from("<IIIII", img, ioff)
            if not (orig or name_rva or ft_rva):
                break
            nul = img.index(b"\0", name_rva)
            dname = img[name_rva:nul].decode("ascii", "replace")
            src_rva = orig if orig else ft_rva
            k = 0
            while True:
                val = struct.unpack_from("<I", img, src_rva + k * 4)[0]
                if not val:
                    break
                if val & 0x80000000:
                    fname = f"#{val & 0xFFFF}"
                else:
                    fnul = img.index(b"\0", val + 2)
                    fname = img[val + 2 : fnul].decode("ascii", "replace")
                iat[BINK2_TARGET_BASE + ft_rva + k * 4] = (dname, fname)
                k += 1
            ioff += 20

    return {
        "img": bytes(img),
        "base": BINK2_TARGET_BASE,
        "size": img_size,
        "entry_va": BINK2_TARGET_BASE + entry_rva,
        "secs": secs,
        "exec_ranges": exec_ranges,
        "exports": exports,
        "iat": iat,
        "reloc_code_targets": reloc_code_targets,
        "reloc_sites_in_data": reloc_sites_in_data,
    }


def discover_bink2_functions(info: dict):
    img = info["img"]
    base = info["base"]
    exec_ranges = info["exec_ranges"]

    def in_exec(va: int) -> bool:
        return any(lo <= va < hi for lo, hi in exec_ranges)

    def read_code(va: int, n: int) -> bytes:
        off = va - base
        return img[off : off + n]

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = True

    # Identify jump tables in data/code from consecutive reloc sites targeting exec.
    jtable_entries: dict[int, list[int]] = {}
    sites = sorted(info["reloc_sites_in_data"])
    i = 0
    while i < len(sites):
        j = i
        while j + 1 < len(sites) and sites[j + 1][0] == sites[j][0] + 4:
            j += 1
        if j - i + 1 >= 3:
            tbl_va = sites[i][0]
            jtable_entries[tbl_va] = [sites[k][1] for k in range(i, j + 1)]
        i = j + 1

    # Also detect in-section jump tables (code sections may contain inline jump tables!)
    # Any 4-byte aligned run of 3+ pointers inside an exec range referenced by jmp [reg*4 + disp].
    seeds: set[int] = {info["entry_va"]}
    seeds.update(info["exports"].values())
    # Reloc code targets that are NOT inside a jump table are function pointers!
    jt_targets = {t for ts in jtable_entries.values() for t in ts}
    for t in info["reloc_code_targets"]:
        if t not in jt_targets:
            seeds.add(t)

    # First pass: recursive descent from seeds to collect all direct call targets & jump tables.
    discovered_funcs: set[int] = set(seeds)
    func_blocks: dict[int, list[tuple[int, int]]] = {}
    jtables: dict[int, list[int]] = {}
    used_jtable_vas: set[int] = set()
    pending = deque(sorted(discovered_funcs))
    visited_funcs: set[int] = set()

    # Track jump-table indirect jumps: jmp [disp + reg*4]
    def scan_function(fva: int):
        blocks: dict[int, int] = {}
        q = deque([fva])
        while q:
            bva = q.popleft()
            if bva in blocks or not in_exec(bva):
                continue
            # Find containing exec range end
            end_lim = next(hi for lo, hi in exec_ranges if lo <= bva < hi)
            cur = bva
            while cur < end_lim:
                chunk = read_code(cur, min(16, end_lim - cur))
                insns = list(md.disasm(chunk, cur, count=1))
                if not insns:
                    break
                ins = insns[0]
                nxt = ins.address + ins.size
                mn = ins.mnemonic
                if mn == "call":
                    if ins.operands and ins.operands[0].type == capstone.x86.X86_OP_IMM:
                        tgt = ins.operands[0].imm & 0xFFFFFFFF
                        if in_exec(tgt) and tgt not in discovered_funcs:
                            discovered_funcs.add(tgt)
                            pending.append(tgt)
                    cur = nxt
                    continue
                if mn in ("ret", "retn", "retf", "int3", "ud2"):
                    cur = nxt
                    break
                if mn == "jmp":
                    if ins.operands and ins.operands[0].type == capstone.x86.X86_OP_IMM:
                        tgt = ins.operands[0].imm & 0xFFFFFFFF
                        if in_exec(tgt):
                            # Tail call vs intra-function jump: if tgt is another known export/func
                            # or jumps outside current section, treat as tail call; else local block.
                            if tgt in discovered_funcs and tgt != fva:
                                pass
                            elif abs(tgt - fva) > 0x4000:
                                if tgt not in discovered_funcs:
                                    discovered_funcs.add(tgt)
                                    pending.append(tgt)
                            else:
                                q.append(tgt)
                    elif ins.operands and ins.operands[0].type == capstone.x86.X86_OP_MEM:
                        m = ins.operands[0].mem
                        if m.scale == 4 and m.disp:
                            tva = m.disp & 0xFFFFFFFF
                            # Check if tva is in data jtable_entries or inline in image
                            if tva in jtable_entries:
                                tgts = jtable_entries[tva]
                                jtables[ins.address] = tgts
                                used_jtable_vas.add(tva)
                                for t in tgts:
                                    q.append(t)
                            elif base <= tva < base + len(img) - 8:
                                tgts = []
                                p_off = tva - base
                                while p_off + 4 <= len(img) and len(tgts) < 256:
                                    v = struct.unpack_from("<I", img, p_off)[0]
                                    if not in_exec(v) or abs(v - fva) > 0x4000:
                                        break
                                    tgts.append(v)
                                    p_off += 4
                                if len(tgts) >= 2:
                                    jtables[ins.address] = tgts
                                    for t in tgts:
                                        q.append(t)
                    cur = nxt
                    break
                if mn.startswith("j") or mn in ("loop", "loope", "loopne", "jecxz"):
                    if ins.operands and ins.operands[0].type == capstone.x86.X86_OP_IMM:
                        tgt = ins.operands[0].imm & 0xFFFFFFFF
                        if in_exec(tgt):
                            q.append(tgt)
                    q.append(nxt)
                    cur = nxt
                    break
                cur = nxt
            if cur > bva:
                blocks[bva] = cur

        # Split overlapping blocks cleanly
        starts = sorted(blocks)
        cleaned: list[tuple[int, int]] = []
        for idx, s in enumerate(starts):
            e = blocks[s]
            if idx + 1 < len(starts) and e > starts[idx + 1]:
                e = starts[idx + 1]
            if e > s:
                cleaned.append((s, e))
        return cleaned

    def drain_pending():
        while pending:
            fva = pending.popleft()
            if fva in visited_funcs:
                continue
            visited_funcs.add(fva)
            blks = scan_function(fva)
            if blks:
                func_blocks[fva] = blks

    drain_pending()

    # Any consecutive reloc pointer table in data NOT referenced by an indirect switch jmp
    # is a function-pointer dispatch table (e.g. Bink2 SIMD/block decoder kernels).
    # Promote all its targets (and any remaining unvisited reloc code targets not in real jtables).
    for _ in range(4):
        real_jt_targets = {t for ts in jtables.values() for t in ts}
        interior = set()
        for fva, blks in func_blocks.items():
            for s, _ in blks:
                if s != fva:
                    interior.add(s)
        added = 0
        for tva, tgts in jtable_entries.items():
            if tva in used_jtable_vas:
                continue
            for t in tgts:
                if t not in discovered_funcs and t not in real_jt_targets and t not in interior:
                    discovered_funcs.add(t)
                    pending.append(t)
                    added += 1
        if not added:
            break
        drain_pending()

    # Re-scan once so tail calls to newly discovered functions don't merge bodies
    final_blocks: dict[int, list[tuple[int, int]]] = {}
    for fva in sorted(func_blocks):
        final_blocks[fva] = scan_function(fva)

    return final_blocks, jtables


def main() -> int:
    t0 = time.perf_counter()
    ap = argparse.ArgumentParser(description="Statically recompile bink2w32.dll to portable C")
    ap.add_argument("--dll", default=str(DEFAULT_BINK2_DLL))
    ap.add_argument("--out", default=str(LIFTED_DIR))
    args = ap.parse_args()

    dll_path = Path(args.dll)
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)

    info = load_and_relocate_bink2(dll_path)
    funcs, jtables = discover_bink2_functions(info)
    print(
        f"[lift_bink2] relocated base=0x{info['base']:08X}, size=0x{info['size']:X}, "
        f"entry=0x{info['entry_va']:08X}, discovered {len(funcs)} funcs, {len(jtables)} jtables",
        flush=True,
    )

    # Wire Skyrim_Android/tools/lift.py in-process with our relocated bink2 image.
    import json as _json
    tmp_funcs = out_dir / "bink2_functions.json"
    bink2_data = {
        "image_base": info["base"],
        "entry": info["entry_va"],
        "functions": {f"{k:x}": [[s, e] for s, e in v] for k, v in funcs.items()},
        "jump_tables": {f"{k:x}": [f"{t:x}" for t in v] for k, v in jtables.items()},
        "iat": {f"{va:x}": f"{d}!{f}" for va, (d, f) in info["iat"].items()},
    }
    tmp_funcs.write_text(_json.dumps(bink2_data), encoding="utf-8")

    sys.modules["pefile"] = types.ModuleType("pefile")
    fake_peimg = types.ModuleType("peimg")
    fake_peimg.load = lambda exe, nb=None: (None, info["base"], bytearray(info["img"]))
    sys.modules["peimg"] = fake_peimg
    os.environ["LIFT_FILES"] = "1"
    os.environ["LIFT_GAME"] = "skyrim"
    if str(SKYRIM_TOOLS_DIR) not in sys.path:
        sys.path.insert(0, str(SKYRIM_TOOLS_DIR))
    sys.argv = ["lift.py", str(dll_path), str(tmp_funcs), str(out_dir), "bink2"]
    import lift as sky_lift  # noqa: E402
    from capstone import x86 as cs_x86  # noqa: E402

    sky_lift.HOST_OVERRIDES = {"bink2": set()}

    class Bink2Lifter(sky_lift.Lifter):
        def lift_string(self, i):
            ops = i.operands
            if i.mnemonic == "movsd" and len(ops) == 2 and any(
                op.type == cs_x86.X86_OP_REG and cs_x86.X86_REG_XMM0 <= op.reg <= cs_x86.X86_REG_XMM7
                for op in ops
            ):
                return self.lift_sse(i)
            return super().lift_string(i)

        def lift_sse(self, i):
            mn = i.mnemonic
            ops = i.operands
            isx = lambda o: o.type == cs_x86.X86_OP_REG and cs_x86.X86_REG_XMM0 <= o.reg <= cs_x86.X86_REG_XMM7
            if mn == "movsd" and len(ops) == 2 and (isx(ops[0]) or isx(ops[1])):
                if isx(ops[0]) and isx(ops[1]):
                    return [f"{self.xmm(i, ops[0])}.q[0] = {self.xmm(i, ops[1])}.q[0];"]
                if isx(ops[0]):
                    x = self.xmm(i, ops[0])
                    return [f"{x}.q[0] = M64({self.addr(i, ops[1])}); {x}.q[1] = 0;"]
                return [f"M64({self.addr(i, ops[0])}) = {self.xmm(i, ops[1])}.q[0];"]
            if mn == "psubusw" and isx(ops[0]):
                x = self.xmm(i, ops[0])
                s_init = (
                    f"Xmm s_ = {self.xmm(i, ops[1])};"
                    if isx(ops[1])
                    else f"Xmm s_; memcpy(&s_, MEM + (uint32_t)({self.addr(i, ops[1])}), 16);"
                )
                return [
                    f"{{ {s_init} for (int k_ = 0; k_ < 8; k_++) "
                    f"{x}.w[k_] = {x}.w[k_] > s_.w[k_] ? (uint16_t)({x}.w[k_] - s_.w[k_]) : 0; }}"
                ]
            if mn in ("pmulhw", "pavgb", "pavgw", "pcmpgtb", "pcmpgtw", "psubb", "pmaddubsw") and isx(ops[0]):
                x = self.xmm(i, ops[0])
                s_init = (
                    f"Xmm s_ = {self.xmm(i, ops[1])};"
                    if isx(ops[1])
                    else f"Xmm s_; memcpy(&s_, MEM + (uint32_t)({self.addr(i, ops[1])}), 16);"
                )
                if mn == "pmulhw":
                    body = f"for (int k_ = 0; k_ < 8; k_++) {x}.w[k_] = (uint16_t)(((int32_t)(int16_t){x}.w[k_] * (int32_t)(int16_t)s_.w[k_]) >> 16);"
                elif mn == "pavgb":
                    body = f"for (int k_ = 0; k_ < 16; k_++) {x}.b[k_] = (uint8_t)(((uint32_t){x}.b[k_] + (uint32_t)s_.b[k_] + 1u) >> 1);"
                elif mn == "pavgw":
                    body = f"for (int k_ = 0; k_ < 8; k_++) {x}.w[k_] = (uint16_t)(((uint32_t){x}.w[k_] + (uint32_t)s_.w[k_] + 1u) >> 1);"
                elif mn == "pcmpgtb":
                    body = f"for (int k_ = 0; k_ < 16; k_++) {x}.b[k_] = ((int8_t){x}.b[k_] > (int8_t)s_.b[k_]) ? 0xFFu : 0u;"
                elif mn == "pcmpgtw":
                    body = f"for (int k_ = 0; k_ < 8; k_++) {x}.w[k_] = ((int16_t){x}.w[k_] > (int16_t)s_.w[k_]) ? 0xFFFFu : 0u;"
                elif mn == "pmaddubsw":
                    body = (
                        f"Xmm d_ = {x}; for (int k_ = 0; k_ < 8; k_++) {{ "
                        f"int32_t v_ = (int32_t)(uint8_t)d_.b[2*k_] * (int32_t)(int8_t)s_.b[2*k_] + "
                        f"(int32_t)(uint8_t)d_.b[2*k_+1] * (int32_t)(int8_t)s_.b[2*k_+1]; "
                        f"if (v_ > 32767) v_ = 32767; else if (v_ < -32768) v_ = -32768; "
                        f"{x}.w[k_] = (uint16_t)(int16_t)v_; }}"
                    )
                else:
                    body = f"for (int k_ = 0; k_ < 16; k_++) {x}.b[k_] = (uint8_t)({x}.b[k_] - s_.b[k_]);"
                return [f"{{ {s_init} {body} }}"]
            if mn == "psrldq" and isx(ops[0]):
                x = self.xmm(i, ops[0])
                n = ops[1].imm & 0xFF
                if n >= 16:
                    return [f"{x}.q[0] = 0; {x}.q[1] = 0;"]
                if n == 0:
                    return []
                return [f"{{ uint8_t t_[16] = {{0}}; memcpy(t_, {x}.b + {n}, {16 - n}); memcpy({x}.b, t_, 16); }}"]
            if mn == "movntps":
                return [f"memcpy(MEM + (uint32_t)({self.addr(i, ops[0])}), &{self.xmm(i, ops[1])}, 16);"]
            return super().lift_sse(i)

        def lift_one(self, i):
            if i.mnemonic in ("prefetchnta", "prefetcht0", "prefetcht1", "prefetcht2", "sfence", "lfence", "mfence"):
                return ["/* prefetch/fence */"]
            if i.mnemonic == "movntps":
                return self.lift_sse(i)
            if i.mnemonic in ("repz", "repz ret"):
                return ["esp += 4; SPILL(); return;"]
            return super().lift_one(i)

    good: dict[int, tuple[list[str], set[int]]] = {}
    failed: dict[int, str] = {}
    all_funcs = set(funcs)
    for fa, blocks in sorted(funcs.items()):
        try:
            L = Bink2Lifter(fa, blocks, all_funcs)
            good[fa] = (L.emit(), L.calls)
        except sky_lift.Unsupported as ex:
            failed[fa] = str(ex)

    # Re-lift callers of rejected functions if any
    newly_rejected = set(failed)
    while newly_rejected:
        all_funcs = set(good)
        dirty = [fa for fa, (_l, calls) in good.items() if calls & newly_rejected]
        if not dirty:
            break
        next_rej = set()
        for fa in dirty:
            try:
                L = Bink2Lifter(fa, funcs[fa], all_funcs)
                good[fa] = (L.emit(), L.calls)
            except sky_lift.Unsupported as ex:
                del good[fa]
                failed[fa] = str(ex)
                next_rej.add(fa)
        newly_rejected = next_rej

    # Audit rt_unimpl traps
    traps = Counter()
    for lines, _ in good.values():
        for ln in lines:
            if "rt_unimpl(" in ln:
                q1 = ln.find('"')
                q2 = ln.find('"', q1 + 1)
                traps[ln[q1 + 1 : q2] if q1 != -1 and q2 != -1 else "?"] += 1

    # Verify all 22 FF13 exports + DllMain were lifted!
    missing_exp = [e for e in FF13_BINK2_EXPORTS if info["exports"].get(e) not in good]
    print(
        f"[lift_bink2] lifted {len(good)}/{len(funcs)} funcs (rejected={len(failed)}), "
        f"traps={dict(traps)}, missing_ff13_exports={missing_exp}, elapsed={time.perf_counter()-t0:.2f}s",
        flush=True,
    )
    if failed:
        for fa, why in sorted(failed.items())[:15]:
            print(f"  rejected 0x{fa:08X}: {why}")

    # Emit generated/lifted/bink2_lifted.c
    c_out = [
        "/* Auto-generated by tools/recomp/lift_bink2.py from bink2w32.dll (relocated to 0x04000000). */",
        '#include "x86.h"',
        '#include "lift_prelude.h"',
        "",
    ]
    for fa in sorted(good):
        c_out.append(f"void f_{fa:X}(CPU *c);")
    c_out.append("")
    for fa in sorted(good):
        c_out.extend(good[fa][0])
        c_out.append("")
    (out_dir / "bink2_lifted.c").write_text("\n".join(c_out), encoding="utf-8")

    # Emit generated/lifted/bink2_table.c
    t_out = [
        '#include "x86.h"',
        '#include "rt_table.h"',
        "",
    ]
    for fa in sorted(good):
        t_out.append(f"void f_{fa:X}(CPU *c);")
    t_out.append("")
    t_out.append("const FnEntry g_fn_table_bink2[] = {")
    for fa in sorted(good):
        t_out.append(f"    {{0x{fa:08X}u, f_{fa:X}}},")
    t_out.append("};")
    t_out.append(f"const unsigned g_fn_count_bink2 = {len(good)}u;")
    t_out.append("")
    (out_dir / "bink2_table.c").write_text("\n".join(t_out), encoding="utf-8")

    # Emit generated/lifted/bink2_iat.h and bink2_iat.c (imports + 22 FF13 export VAs)
    ih = [
        "#pragma once",
        "#include <stdint.h>",
        '#include "ff13_iat.h"',
        '#include "rt_table.h"',
        "",
        f"#define BINK2_EXPECTED_SHA256 \"{BINK2_EXPECTED_SHA256}\"",
        f"#define BINK2_IMAGE_BASE      0x{info['base']:08X}u",
        f"#define BINK2_IMAGE_SIZE      0x{info['size']:08X}u",
        f"#define BINK2_ENTRY_VA        0x{info['entry_va']:08X}u",
        "",
        "typedef struct {",
        "    const char *name;",
        "    uint32_t va;",
        "} Bink2ExportEntry;",
        "",
        "extern const FnEntry g_fn_table_bink2[];",
        "extern const unsigned g_fn_count_bink2;",
        "extern const FF13ImportEntry g_bink2_imports[];",
        "extern const unsigned g_bink2_import_count;",
        "extern const Bink2ExportEntry g_bink2_exports[];",
        "extern const unsigned g_bink2_export_count;",
        "",
    ]
    (out_dir / "bink2_iat.h").write_text("\n".join(ih), encoding="utf-8")

    ic = ['#include "bink2_iat.h"', "", "const FF13ImportEntry g_bink2_imports[] = {"]
    for va, (d, f) in sorted(info["iat"].items()):
        ic.append(f'    {{0x{va:08X}u, "{d}", "{f}"}},')
    ic.append("};")
    ic.append(f"const unsigned g_bink2_import_count = {len(info['iat'])}u;")
    ic.append("")
    ic.append("const Bink2ExportEntry g_bink2_exports[] = {")
    for ename in FF13_BINK2_EXPORTS:
        ic.append(f'    {{"{ename}", 0x{info["exports"][ename]:08X}u}},')
    ic.append("};")
    ic.append(f"const unsigned g_bink2_export_count = {len(FF13_BINK2_EXPORTS)}u;")
    ic.append("")
    (out_dir / "bink2_iat.c").write_text("\n".join(ic), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
