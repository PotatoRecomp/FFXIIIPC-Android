#!/usr/bin/env python3
"""M1.3 & M1.4 — Full function discovery and opcode census for ffxiiiimg.exe.

Stdlib + Capstone only (no pefile dependency). Follows the code from every address that
is known to start a function: the entry point, pointers in data, pointers in instructions,
the first byte after padding, and finally every call target. Jump tables are resolved on the
way, a jump to the start of another function (MSVC 9.0 tail call) ends the function, and all
discovered instructions are counted by mnemonic.

Performance notes:
  - Decodes in 128-byte chunks via Capstone and caches compact per-address
    records (`insn_size`, `insn_mn`, `insn_imm_targets`) so Pass 2–4 and
    coverage/census passes never re-disassemble 12.5 MB of .text.

Outputs:
  - generated/analysis/functions.json       (full function/block/jump-table map for lifter)
  - generated/analysis/functions.json.gaps  (uncovered non-padding byte ranges in .text)
  - config/reports/discovery_summary.json   (compact git-tracked M1.3/M1.4 metrics & opcode census)
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import sys
import time
from array import array
from collections import Counter, deque
from pathlib import Path

import capstone
from capstone import x86

_TOOLS_DIR = Path(__file__).resolve().parent.parent
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))
from paths import (  # noqa: E402
    DEFAULT_EXE,
    DISCOVERY_SUMMARY_FILE,
    EXPECTED_SHA256,
    FF13_CONFIG_FILE,
    FUNCTIONS_JSON_FILE,
    ROOT,
)
from recomp.pe_analyze import PE32  # noqa: E402

NORETURN = {
    "_CxxThrowException",
    "abort",
    "exit",
    "_exit",
    "_amsg_exit",
    "ExitProcess",
    "_invoke_watson",
    "TerminateProcess",
}

JUNK = {
    "in", "out", "insb", "insd", "insw", "outsb", "outsd", "outsw",
    "hlt", "iretd", "arpl", "cli", "sti", "bound", "into", "lcall",
    "ljmp", "salc", "sldt",
}


def load_image(pe: PE32) -> bytearray:
    img = bytearray(pe.size_of_image)
    hdr_sz = min(pe.size_of_headers, len(pe.data), pe.size_of_image)
    img[:hdr_sz] = pe.data[:hdr_sz]
    for s in pe.sections:
        va = s["va_rva"]
        ro = s["raw_offset"]
        rs = s["raw_size"]
        if rs > 0 and ro < len(pe.data):
            n = min(rs, len(pe.data) - ro, pe.size_of_image - va)
            if n > 0:
                img[va : va + n] = pe.data[ro : ro + n]
    return img


def main() -> int:
    t0 = time.perf_counter()
    ap = argparse.ArgumentParser(description="Discover all functions and audit opcodes in ffxiiiimg.exe")
    ap.add_argument("--config", default=str(FF13_CONFIG_FILE))
    ap.add_argument("--exe", default=None)
    ap.add_argument("--out", default=str(FUNCTIONS_JSON_FILE))
    ap.add_argument("--summary", default=str(DISCOVERY_SUMMARY_FILE))
    args = ap.parse_args()

    cfg_path = Path(args.config)
    cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
    exe_path = Path(args.exe or cfg["binary"]["path"] or DEFAULT_EXE)
    if not exe_path.is_file():
        print(f"ERROR: binary not found: {exe_path}", file=sys.stderr)
        return 1

    raw = exe_path.read_bytes()
    sha256 = hashlib.sha256(raw).hexdigest().upper()
    if sha256 != EXPECTED_SHA256:
        print(f"ERROR: SHA-256 mismatch: {sha256}", file=sys.stderr)
        return 2

    pe = PE32(exe_path)
    BASE = pe.image_base
    img = bytes(load_image(pe))
    iat = {int(k, 16): v for k, v in cfg["iat"].items()}

    CODE = [(s["va"], s["va"] + s["virtual_size"]) for s in pe.sections if s["executable"]]
    TEXT_LO = min(lo for lo, _ in CODE)
    TEXT_HI = max(hi for _, hi in CODE)
    TEXT_SPAN = TEXT_HI - TEXT_LO
    entry = BASE + pe.entry_rva

    print(
        f"Loaded {exe_path.name}: base=0x{BASE:08X} entry=0x{entry:08X} "
        f".text=[0x{TEXT_LO:08X}, 0x{TEXT_HI:08X})",
        flush=True,
    )

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = True

    def in_text(a: int) -> bool:
        return TEXT_LO <= a < TEXT_HI

    def u32(a: int) -> int:
        off = a - BASE
        if 0 <= off <= len(img) - 4:
            return struct.unpack_from("<I", img, off)[0]
        return 0

    # Compact permanent caches so we never re-decode for size/mnemonics/immediates.
    # insn_size[a - TEXT_LO]: 0=unknown, 255=invalid, 1..15=valid instruction length
    insn_size = bytearray(TEXT_SPAN)
    # Compact decoded record:
    # (size, mn, kind, arg1, arg2, extra_imm_targets, pad_nop_lea)
    # kind:
    #   0 = normal
    #   1 = call (arg1=imm target or None, arg2=is_noreturn)
    #   2 = ret/int3/hlt
    #   3 = uncond jmp imm (arg1=target)
    #   4 = cond jmp imm (arg1=target)
    #   5 = jmp [idx*4 + disp] (arg1=reg_name, arg2=disp)
    #   6 = jmp [iat]
    #   7 = other indirect jmp
    #   8 = cmp/and reg, imm (arg1=reg_name, arg2=imm)
    #   9 = movzx reg, byte [base + disp] (arg1=dst_reg, arg2=(base_reg, disp))
    #  -1 = invalid/junk
    dec_cache: dict[int, tuple] = {}
    mn_intern: dict[str, str] = {}

    def intern_mn(s: str) -> str:
        r = mn_intern.get(s)
        if r is None:
            mn_intern[s] = s
            return s
        return r

    def is_iat_noreturn_slot(slot: int) -> bool:
        return iat.get(slot, "!").split("!")[-1] in NORETURN

    def decode_one_raw(addr: int):
        off = addr - BASE
        if off < 0 or off >= len(img):
            return None
        try:
            return next(md.disasm(img[off : off + 16], addr, 1))
        except StopIteration:
            return None

    def classify_insn(i) -> tuple:
        mn = intern_mn(i.mnemonic)
        if mn in JUNK:
            return (-1, mn, -1, None, None, None, False)
        sz = i.size
        ops = i.operands
        g = i.groups
        is_ret = (x86.X86_GRP_RET in g) or (i.id in (x86.X86_INS_INT3, x86.X86_INS_HLT))
        is_jmp = x86.X86_GRP_JUMP in g

        extra_imms = None
        if not is_jmp and i.id != x86.X86_INS_CALL:
            for op in ops:
                if op.type == x86.X86_OP_IMM:
                    v = op.imm & 0xFFFFFFFF
                    if TEXT_LO <= v < TEXT_HI:
                        if extra_imms is None:
                            extra_imms = [v]
                        else:
                            extra_imms.append(v)

        if i.id == x86.X86_INS_CALL:
            op = ops[0]
            target = (op.imm & 0xFFFFFFFF) if op.type == x86.X86_OP_IMM else None
            nr = False
            if op.type == x86.X86_OP_MEM and op.mem.base == 0 and op.mem.index == 0:
                nr = is_iat_noreturn_slot(op.mem.disp & 0xFFFFFFFF)
            elif target is not None and TEXT_LO <= target < TEXT_HI:
                # Check if direct call hits a jmp [iat] thunk to noreturn
                toff = target - BASE
                if toff + 6 <= len(img) and img[toff] == 0xFF and img[toff + 1] == 0x25:
                    slot = struct.unpack_from("<I", img, toff + 2)[0]
                    nr = is_iat_noreturn_slot(slot)
            return (sz, mn, 1, target, nr, extra_imms, False)

        if is_ret:
            return (sz, mn, 2, None, None, extra_imms, False)

        if is_jmp:
            op = ops[0]
            if op.type == x86.X86_OP_IMM:
                t = op.imm & 0xFFFFFFFF
                if i.id == x86.X86_INS_JMP:
                    return (sz, mn, 3, t, None, None, False)
                return (sz, mn, 4, t, None, None, False)
            if op.type == x86.X86_OP_MEM and op.mem.base == 0 and op.mem.scale == 4 and op.mem.index != 0:
                return (sz, mn, 5, i.reg_name(op.mem.index), op.mem.disp & 0xFFFFFFFF, None, False)
            if op.type == x86.X86_OP_MEM and op.mem.base == 0 and op.mem.index == 0 and (op.mem.disp & 0xFFFFFFFF) in iat:
                return (sz, mn, 6, None, None, None, False)
            return (sz, mn, 7, None, None, None, False)

        if i.id in (x86.X86_INS_CMP, x86.X86_INS_AND) and len(ops) == 2:
            a, b = ops
            if a.type == x86.X86_OP_REG and b.type == x86.X86_OP_IMM:
                return (sz, mn, 8, i.reg_name(a.reg), b.imm & 0xFFFFFFFF, extra_imms, False)
            if (
                i.id == x86.X86_INS_CMP
                and a.type == x86.X86_OP_MEM
                and a.mem.base != 0
                and a.mem.index == 0
                and b.type == x86.X86_OP_IMM
            ):
                mem_key = f"[{i.reg_name(a.mem.base)}+{a.mem.disp & 0xFFFFFFFF:x}]"
                return (sz, mn, 8, mem_key, b.imm & 0xFFFFFFFF, extra_imms, False)

        if (
            i.id == x86.X86_INS_MOV
            and len(ops) == 2
            and ops[0].type == x86.X86_OP_REG
            and ops[1].type == x86.X86_OP_MEM
            and ops[1].size == 4
            and ops[1].mem.base != 0
            and ops[1].mem.index == 0
        ):
            mem_key = f"[{i.reg_name(ops[1].mem.base)}+{ops[1].mem.disp & 0xFFFFFFFF:x}]"
            return (sz, mn, 10, i.reg_name(ops[0].reg), mem_key, extra_imms, False)

        if (
            i.id == x86.X86_INS_MOVZX
            and len(ops) == 2
            and ops[0].type == x86.X86_OP_REG
            and ops[1].type == x86.X86_OP_MEM
            and ops[1].size == 1
            and ops[1].mem.base != 0
            and ops[1].mem.index == 0
        ):
            return (
                sz,
                mn,
                9,
                i.reg_name(ops[0].reg),
                (i.reg_name(ops[1].mem.base), ops[1].mem.disp & 0xFFFFFFFF),
                extra_imms,
                False,
            )

        is_pad = False
        if mn == "nop":
            is_pad = True
        elif (
            mn == "lea"
            and len(ops) == 2
            and ops[1].type == x86.X86_OP_MEM
            and ops[1].mem.disp == 0
            and ops[1].mem.base == ops[0].reg
            and ops[1].mem.index in (0, ops[0].reg)
        ):
            is_pad = True

        return (sz, mn, 0, None, None, extra_imms, is_pad)

    def get_insn(addr: int) -> tuple:
        rec = dec_cache.get(addr)
        if rec is not None:
            return rec
        if not (TEXT_LO <= addr < TEXT_HI):
            return (-1, "", -1, None, None, None, False)
        off = addr - BASE
        # Decode up to 128 bytes ahead in one Capstone call to amortize FFI overhead!
        end_off = min(off + 128, TEXT_HI - BASE)
        cur = addr
        first_rec = None
        for i in md.disasm(img[off:end_off], addr):
            ia = i.address
            if ia in dec_cache:
                if first_rec is None:
                    first_rec = dec_cache[ia]
                break
            r = classify_insn(i)
            dec_cache[ia] = r
            if r[0] > 0:
                insn_size[ia - TEXT_LO] = r[0]
            if first_rec is None:
                first_rec = r
            # Stop chunk early at terminator (ret/jmp/invalid) so we don't decode data after jmp tables
            if r[2] in (-1, 2, 3, 5, 6, 7):
                break
            cur = ia + i.size
        if first_rec is None:
            first_rec = (-1, "", -1, None, None, None, False)
            dec_cache[addr] = first_rec
            insn_size[addr - TEXT_LO] = 255
        return first_rec

    def in_text(va: int) -> bool:
        return TEXT_LO <= va < TEXT_HI

    # A `jmp` to one of these is a tail call. They are targets of a direct call (E8 rel32) that are 16-byte aligned or
    # stand behind padding or a `ret`. The scan reads every byte offset, so some hits are not calls.
    TAIL_STARTS: set[int] = set()
    for lo, hi in CODE:
        at = img.find(b"\xE8", lo - BASE, hi - 5 - BASE)
        while at >= 0:
            target = (BASE + at + 5 + int.from_bytes(img[at + 1 : at + 5], "little", signed=True)) & 0xFFFFFFFF
            if in_text(target) and (target % 16 == 0 or img[target - 1 - BASE] in b"\xCC\x90\xC3"):
                TAIL_STARTS.add(target)
            at = img.find(b"\xE8", at + 1, hi - 5 - BASE)
    print(f"Tail-call candidate starts: {len(TAIL_STARTS)} ({time.perf_counter() - t0:.1f}s)", flush=True)

    jump_tables: dict[int, list[int]] = {}
    jt_tbl_addr: dict[int, int] = {}
    indirect_jumps: set[int] = set()
    bad_starts: set[int] = set()

    def find_byte_table_addr(prev_recs: list[tuple], reg: str):
        for k in range(len(prev_recs) - 1, -1, -1):
            r = prev_recs[k]
            if r[2] == 9 and r[3] == reg:
                return r[4][1]
        return None

    def find_table_bound(prev_recs: list[tuple], reg: str):
        for k in range(len(prev_recs) - 1, -1, -1):
            r = prev_recs[k]
            kind = r[2]
            if kind == 8 and r[3] == reg:
                return r[4] + 1
            if kind == 10 and r[3] == reg:
                return find_table_bound(prev_recs[:k], r[4])
            if kind == 9 and r[3] == reg:
                base_reg, bt = r[4]
                n = find_table_bound(prev_recs[:k], base_reg)
                if n is None or n > 4096:
                    return None
                bt_off = bt - BASE
                if bt_off < 0 or bt_off + n > len(img):
                    return None
                return max(img[bt_off + j] for j in range(n)) + 1
        return None

    def read_jump_table(at: int, reg: str, table: int, before: list[tuple]) -> list[int]:
        """Targets of `jmp [reg*4 + table]` at `at`. `before` holds the instructions leading to it, which usually bound
        the index. Without a bound the table ends at the first entry that is no plausible target."""
        count = find_table_bound(before, reg)
        byte_table = find_byte_table_addr(before, reg)
        room = (byte_table - table) // 4 if byte_table is not None and table < byte_table < table + 4096 else 0
        if room and (count is None or count > room):
            count = room  # the byte table that maps the index follows the jump table
        targets = []
        for k in range(1024 if count is None else min(count, 1024)):
            entry_va = table + 4 * k
            if entry_va == byte_table:
                break
            target = u32(entry_va)
            if count is None and not (in_text(target) and abs(target - at) <= 0x40000):
                break
            if in_text(target):
                targets.append(target)
        return targets

    def explore_function(start: int):
        """Follows every path from `start`. Returns its basic blocks {start: instruction addresses} and its call targets,
        or (None, None) when a path runs into bytes that are not code."""
        size_at: dict[int, int] = {}              # every instruction reached
        leaders = {start}                         # block starts
        pending = deque([start])
        context: dict[int, list[tuple]] = {}      # leader after a jcc -> the instructions before it
        calls: set[int] = set()

        def branch_to(target: int) -> None:
            if target not in leaders:
                leaders.add(target)
                pending.append(target)

        def step(at: int, recent: list[tuple]) -> int | None:
            """Handles the instruction at `at`, the last one in `recent`. Returns where execution goes on in a straight
            line, or None at the end of a path."""
            size, _mn, kind, target, extra, _imms, _pad = recent[-1]
            after = at + size
            if kind == 1:  # call; extra: it never returns
                if target is not None:
                    calls.add(target)
                return None if extra else after
            if kind == 3:  # jmp
                if target != start and target in TAIL_STARTS:
                    calls.add(target)
                else:
                    branch_to(target)
            elif kind == 4:  # jcc
                branch_to(target)
                branch_to(after)
                context.setdefault(after, list(recent))
            elif kind == 5:  # jump table: target is the index register, extra the table
                targets = read_jump_table(at, target, extra, recent)
                if targets:
                    jump_tables[at] = targets
                    jt_tbl_addr[at] = extra
                    for t in targets:
                        branch_to(t)
                else:
                    indirect_jumps.add(at)
            elif kind == 7:  # jump through another pointer
                indirect_jumps.add(at)
            if kind in (2, 3, 4, 5, 6, 7):  # 2: ret or int3, 6: jump through an import slot
                return None
            return None if after in leaders else after

        while pending:
            at = pending.popleft()
            if at in size_at:
                continue
            recent = context.pop(at, [])
            while at is not None and at not in size_at:
                record = get_insn(at)
                if record[0] <= 0 or record[2] == -1:
                    if any(r[2] == 1 for r in recent[-3:]):
                        break  # data behind a call that never returns
                    return None, None
                size_at[at] = record[0]
                recent = (recent + [record])[-8:]
                at = step(at, recent)

        blocks: dict[int, array] = {}
        end = None
        for at in sorted(size_at):
            if at != end or at in leaders:
                block = blocks[at] = array("I")
            block.append(at)
            end = at + size_at[at]
        return blocks, calls

    # Pass 1: Entry + data-section pointers (.rdata, .data) + manual overrides
    roots: set[int] = {entry}
    for s in cfg.get("manual_overrides", {}).get("extra_function_seeds", []):
        roots.add(int(s, 16) if isinstance(s, str) else int(s))

    data_ptr_count = 0
    for s in pe.sections:
        if s["executable"] or s["name"] == ".rsrc":
            continue
        lo = s["va"]
        hi = lo + min(s["virtual_size"], s["raw_size"])
        for a in range(lo, hi - 3, 4):
            v = u32(a)
            if TEXT_LO <= v < TEXT_HI:
                roots.add(v)
                data_ptr_count += 1
    print(f"Pass 1 seeds: entry + {len(roots)-1} unique .rdata/.data pointers ({data_ptr_count} raw hits)", flush=True)

    funcs: dict[int, dict[int, array]] = {}

    def add_functions(starts) -> int:
        """Explores `starts` and everything they call. Returns how many functions that added."""
        known = len(funcs)
        queue = deque(sorted(starts))
        while queue:
            start = queue.popleft()
            if start in funcs or start in bad_starts:
                continue
            blocks, calls = explore_function(start)
            if blocks is None:
                bad_starts.add(start)
            else:
                funcs[start] = blocks
                queue.extend(target for target in calls if in_text(target))
        return len(funcs) - known

    add_functions(roots)
    print(
        f"After Pass 1: {len(funcs)} funcs, {len(bad_starts)} bad roots, "
        f"{len(jump_tables)} jump tables ({time.perf_counter() - t0:.1f}s)",
        flush=True,
    )

    # Pass 2: Immediate code pointers inside discovered instructions
    imm_roots: set[int] = set()
    for blocks in funcs.values():
        for insns in blocks.values():
            for a in insns:
                imms = dec_cache[a][5]
                if imms:
                    imm_roots.update(imms)
    imm_added = add_functions(imm_roots)
    print(f"After Pass 2 (imm code ptrs): +{imm_added} -> {len(funcs)} funcs ({time.perf_counter() - t0:.1f}s)", flush=True)

    # Pass 3: whatever follows padding inside uncovered bytes
    covered = bytearray(TEXT_SPAN)
    table_bytes: set[int] = set()
    marked_tables: dict[int, int] = {}  # jump -> entries already marked

    def cover(blocks: dict[int, array]) -> None:
        for insns in blocks.values():
            for a in insns:
                size = insn_size[a - TEXT_LO]
                covered[a - TEXT_LO : a - TEXT_LO + size] = b"\x01" * size

    def cover_tables() -> None:
        for jump, targets in jump_tables.items():
            table = jt_tbl_addr[jump]
            if marked_tables.get(jump, 0) >= len(targets) or not in_text(table):
                continue
            marked_tables[jump] = len(targets)
            span = range(table, min(TEXT_HI, table + 4 * len(targets)))
            table_bytes.update(span)
            covered[span.start - TEXT_LO : span.stop - TEXT_LO] = b"\x01" * len(span)

    def skip_padding(a: int) -> int:
        while a < TEXT_HI:
            if img[a - BASE] in b"\xCC\x90":
                a += 1
            elif get_insn(a)[6]:  # a longer nop, or `lea reg, [reg]`
                a += get_insn(a)[0]
            else:
                break
        return a

    for blocks in funcs.values():
        cover(blocks)
    cover_tables()
    for rnd in range(8):
        known = len(funcs)
        gap = covered.find(0)
        while gap >= 0:
            start = skip_padding(TEXT_LO + gap)
            resume = max(start - TEXT_LO, gap + 1)
            if start < TEXT_HI and not covered[start - TEXT_LO]:
                resume = start - TEXT_LO + 1
                blocks = None
                if start not in funcs and start not in bad_starts:
                    blocks, _calls = explore_function(start)
                # Behind padding or a ret, overlapping known code is fine. Elsewhere it means a wrong start.
                behind_end = img[start - 1 - BASE] in b"\xCC\x90\xC3"
                if blocks is not None and (
                    behind_end or not any(covered[a - TEXT_LO] for insns in blocks.values() for a in insns)
                ):
                    funcs[start] = blocks
                    cover(blocks)
                    cover_tables()
                else:
                    bad_starts.add(start)
            gap = covered.find(0, resume)
        added = len(funcs) - known
        print(f"Gap round {rnd}: +{added} funcs ({time.perf_counter() - t0:.1f}s)", flush=True)
        if not added:
            break

    # Pass 4: Call & immediate target closure
    for rnd in range(8):
        targets: set[int] = set()
        for blocks in funcs.values():
            for insns in blocks.values():
                for a in insns:
                    r = dec_cache[a]
                    if r[2] == 1 and r[3] is not None and TEXT_LO <= r[3] < TEXT_HI:
                        targets.add(r[3])
                    if r[5]:
                        targets.update(r[5])
        added = add_functions(targets)
        print(f"Call closure round {rnd}: +{added} funcs ({time.perf_counter() - t0:.1f}s)", flush=True)
        if not added:
            break

    # Final coverage + unique instruction/mnemonic census
    cov = bytearray(TEXT_SPAN)
    unique_insn_addrs: set[int] = set()
    for blocks in funcs.values():
        for insns in blocks.values():
            unique_insn_addrs.update(insns)

    mn_counter: Counter[str] = Counter()
    total_covered_bytes = 0
    for a in unique_insn_addrs:
        r = dec_cache[a]
        mn_counter[r[1]] += 1
        sz = r[0]
        o = a - TEXT_LO
        for x in range(o, o + sz):
            if not cov[x]:
                cov[x] = 1
                total_covered_bytes += 1

    jt_bytes_in_text = 0
    for x in table_bytes:
        o = x - TEXT_LO
        if not cov[o]:
            cov[o] = 1
            jt_bytes_in_text += 1

    pad_bytes = 0
    gaps: list[list[int]] = []
    for run in re.finditer(rb"\0+", cov):
        lo, hi = (TEXT_LO + p - BASE for p in run.span())
        inner = img[lo:hi].lstrip(b"\xCC\x90")
        first = BASE + hi - len(inner)
        inner = inner.rstrip(b"\xCC\x90")
        pad_bytes += hi - lo - len(inner)
        if inner:
            gaps.append([first, first + len(inner)])

    gap_bytes = sum(b - a for a, b in gaps)
    non_pad_text = TEXT_SPAN - pad_bytes
    code_cov_pct = 100.0 * (total_covered_bytes + jt_bytes_in_text) / max(1, non_pad_text)

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_data = {
        "image_base": BASE,
        "entry": entry,
        "exports": {},
        "functions": {
            hex(f): sorted(
                [b, insns[-1] + insn_size[insns[-1] - TEXT_LO]]
                for b, insns in blocks.items()
            )
            for f, blocks in sorted(funcs.items())
        },
        "jump_tables": {hex(k): [hex(t) for t in v] for k, v in sorted(jump_tables.items())},
        "indirect_jumps": [hex(a) for a in sorted(indirect_jumps)],
        "iat": {hex(k): v for k, v in sorted(iat.items())},
    }
    out_path.write_text(json.dumps(out_data), encoding="utf-8")
    Path(str(out_path) + ".gaps").write_text(json.dumps(gaps), encoding="utf-8")

    summary = {
        "binary_sha256": sha256,
        "elapsed_seconds": round(time.perf_counter() - t0, 2),
        "text_range": [f"0x{TEXT_LO:08X}", f"0x{TEXT_HI:08X}"],
        "text_bytes": TEXT_SPAN,
        "covered_code_bytes": total_covered_bytes,
        "jump_table_bytes_in_text": jt_bytes_in_text,
        "padding_cc_nop_bytes": pad_bytes,
        "uncovered_gap_count": len(gaps),
        "uncovered_gap_bytes": gap_bytes,
        "non_padding_coverage_pct": round(code_cov_pct, 3),
        "function_count": len(funcs),
        "tail_call_candidates": len(TAIL_STARTS),
        "bad_data_roots": len(bad_starts),
        "jump_table_count": len(jump_tables),
        "unresolved_indirect_jump_count": len(indirect_jumps),
        "unresolved_indirect_jumps_sample": [f"0x{a:08X}" for a in sorted(indirect_jumps)[:40]],
        "unique_instruction_count": len(unique_insn_addrs),
        "unique_mnemonic_count": len(mn_counter),
        "mnemonics": dict(mn_counter.most_common()),
    }
    sum_path = Path(args.summary)
    sum_path.parent.mkdir(parents=True, exist_ok=True)
    sum_path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")

    print("\n=== DISCOVERY SUMMARY ===", flush=True)
    print(f"Functions discovered:   {len(funcs)}", flush=True)
    print(f"Jump tables resolved:   {len(jump_tables)}", flush=True)
    print(f"Unresolved ind. jumps:  {len(indirect_jumps)}", flush=True)
    print(f"Unique instructions:    {len(unique_insn_addrs)}", flush=True)
    print(f"Unique mnemonics:       {len(mn_counter)}", flush=True)
    print(f"Non-pad .text coverage: {code_cov_pct:.3f}% (gaps: {len(gaps)} ranges / {gap_bytes} bytes)", flush=True)
    print(f"Elapsed:                {summary['elapsed_seconds']}s", flush=True)
    print(f"Wrote: {out_path}", flush=True)
    print(f"Wrote: {sum_path}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
