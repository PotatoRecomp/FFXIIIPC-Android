#!/usr/bin/env python3
"""M1.6 — Hardware x86-32 Silicon vs Lifted 64-bit C Differential Tester.

Compiles two binaries on Windows using VS 2022 Clang-CL:
  1. oracle32.exe (vcvars32 + clang-cl -m32): executes raw x86-32 machine bytes
     directly on the host x86 CPU via VirtualAlloc(PAGE_EXECUTE_READWRITE).
  2. dut64.exe    (vcvars64 + clang-cl): lifts the EXACT same machine bytes via
     FF13Lifter (tools/recomp/lift.py) into C against runtime/cpu/x86.h + fpu.c
     and executes them on 64-bit host code.

Compares GPRs (eax, ecx, edx, ebx, esi, edi), arithmetic flags (CF,PF,ZF,SF,OF),
all 8 XMM registers (1024 bits), and 256 bytes of scratch memory bit-for-bit!

Also harvests real pure-math/leaf instruction sequences directly from ffxiiiimg.exe.
"""

from __future__ import annotations

import json
import os
import random
import struct
import subprocess
import sys
import types
from pathlib import Path

import capstone

_TOOLS_DIR = Path(__file__).resolve().parent.parent
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))
from paths import (  # noqa: E402
    BUILD_DIFFTEST_DIR,
    DEFAULT_EXE,
    FUNCTIONS_JSON_FILE,
    ROOT,
    RUNTIME_CPU_DIR,
    SKYRIM_TOOLS_DIR,
)
from recomp import abi_plan, lift_opt  # noqa: E402
from recomp.discover import load_image  # noqa: E402
from recomp.lift import make_lifter  # noqa: E402
from recomp.pe_analyze import PE32  # noqa: E402

VCVARS32 = r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat"
VCVARS64 = r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
CLANG_CL_32 = r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\Llvm\bin\clang-cl.exe"
CLANG_CL_64 = r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe"

# Curated x86-32 test snippets covering FF13's ISA + all 7 newly added SSE2 ops.
# Each snippet ends with RET (0xC3) and uses ESI as a pointer to a 256-byte scratch
# buffer (16-byte aligned) when testing memory operands.
# flag_mask: bitmask of EFLAGS bits to compare (CF=0x001, PF=0x004, ZF=0x040, SF=0x080, OF=0x800).
FLAG_ALL = 0x001 | 0x004 | 0x040 | 0x080 | 0x800
FLAG_NONE = 0

SYNTHETIC_TESTS: list[tuple[str, bytes, int]] = [
    # --- GPR arithmetic, flags, shifts, bitops ---
    ("add_sub_flags", bytes.fromhex("01 C8 29 D0 C3"), FLAG_ALL),                         # add eax,ecx; sub eax,edx; ret
    ("adc_sbb_chain", bytes.fromhex("F9 11 C8 19 D0 C3"), FLAG_ALL),                      # stc; adc eax,ecx; sbb eax,edx; ret
    ("inc_dec_neg", bytes.fromhex("40 49 F7 DA C3"), FLAG_ALL),                           # inc eax; dec ecx; neg edx; ret
    ("and_or_xor_test", bytes.fromhex("21 C8 09 D0 31 D8 85 C0 C3"), FLAG_ALL),           # and; or; xor; test eax,eax; ret
    ("imul_3op_mul", bytes.fromhex("69 C1 37 13 00 00 F7 E2 C3"), FLAG_NONE),             # imul eax,ecx,0x1337; mul edx; ret
    ("shl_shr_sar", bytes.fromhex("C1 E0 05 C1 E9 03 C1 FA 07 C3"), FLAG_ALL),            # shl eax,5; shr ecx,3; sar edx,7; ret
    ("rol_ror", bytes.fromhex("C1 C0 09 C1 C9 0B C3"), FLAG_NONE),                        # rol eax,9; ror ecx,11; ret
    ("shld_shrd", bytes.fromhex("0F A4 C8 07 0F AC D1 05 C3"), FLAG_ALL),                 # shld eax,ecx,7; shrd ecx,edx,5; ret
    ("bswap_cdq_movsx", bytes.fromhex("0F C8 99 0F BE D9 0F B7 C2 C3"), FLAG_NONE),       # bswap eax; cdq; movsx ebx,cl; movzx eax,dx; ret
    ("cmp_setcc_cmov", bytes.fromhex("39 C8 0F 9C C3 0F 4F C2 C3"), FLAG_NONE),           # cmp eax,ecx; setl bl; cmovg eax,edx; ret
    ("loop_sum", bytes.fromhex("B9 08 00 00 00 31 C0 01 C8 E2 FC C3"), FLAG_NONE),        # mov ecx,8; xor eax,eax; L: add eax,ecx; loop L; ret
    ("jecxz_skip", bytes.fromhex("31 C9 E3 05 B8 11 00 00 00 C3"), FLAG_NONE),            # xor ecx,ecx; jecxz +5; mov eax,0x11; ret
    # --- SSE1 (8.53% of FF13) ---
    ("sse1_scalar_arith", bytes.fromhex("F3 0F 58 C1 F3 0F 59 C2 F3 0F 5C C3 F3 0F 5E C4 C3"), FLAG_NONE),  # addss/mulss/subss/divss
    ("sse1_packed_arith", bytes.fromhex("0F 58 C1 0F 59 C2 0F 5C C3 0F 5E C4 C3"), FLAG_NONE),              # addps/mulps/subps/divps
    ("sse1_shuf_unpck", bytes.fromhex("0F C6 C1 E4 0F 14 D3 0F 15 DC 0F 16 C2 0F 12 C8 C3"), FLAG_NONE),    # shufps/unpcklps/unpckhps/movlhps/movhlps
    ("sse1_logic_cmp", bytes.fromhex("0F 57 C1 0F 54 C2 0F 55 C3 0F 56 C4 0F C2 C1 01 0F 50 C0 C3"), FLAG_NONE),  # xorps/andps/andnps/orps/cmpltps/movmskps
    ("sse1_minmax_sqrt", bytes.fromhex("0F 5D C1 0F 5F C2 F3 0F 51 C0 0F 51 C9 C3"), FLAG_NONE),            # minps/maxps/sqrtss/sqrtps
    ("sse1_comiss", bytes.fromhex("0F 2F C1 C3"), FLAG_ALL),                                                 # comiss xmm0, xmm1; ret
    ("sse1_cvtsi_cvtss", bytes.fromhex("F3 0F 2A C0 F3 0F 2C C8 C3"), FLAG_NONE),                           # cvtsi2ss xmm0,eax; cvttss2si ecx,xmm0; ret
    ("sse1_mem_ops", bytes.fromhex("0F 28 06 0F 58 46 10 0F 29 46 20 C3"), FLAG_NONE),                      # movaps xmm0,[esi]; addps xmm0,[esi+16]; movaps [esi+32],xmm0
    # --- SSE2: ALL 7 newly added FF13 instructions! ---
    ("sse2_cvtss2sd_reg", bytes.fromhex("F3 0F 5A C1 C3"), FLAG_NONE),                    # cvtss2sd xmm0, xmm1; ret
    ("sse2_cvtss2sd_mem", bytes.fromhex("F3 0F 5A 06 C3"), FLAG_NONE),                    # cvtss2sd xmm0, [esi]; ret
    ("sse2_cvtsd2ss_reg", bytes.fromhex("F2 0F 5A C1 C3"), FLAG_NONE),                    # cvtsd2ss xmm0, xmm1; ret
    ("sse2_cvtsd2ss_mem", bytes.fromhex("F2 0F 5A 06 C3"), FLAG_NONE),                    # cvtsd2ss xmm0, [esi]; ret
    ("sse2_cvtps2pd_reg", bytes.fromhex("0F 5A C1 0F 5A C9 C3"), FLAG_NONE),              # cvtps2pd xmm0,xmm1; cvtps2pd xmm1,xmm1 (self-alias!); ret
    ("sse2_cvtps2pd_mem", bytes.fromhex("0F 5A 06 C3"), FLAG_NONE),                       # cvtps2pd xmm0, [esi]; ret
    ("sse2_cvtpd2ps_reg", bytes.fromhex("66 0F 5A C1 66 0F 5A D2 C3"), FLAG_NONE),        # cvtpd2ps xmm0,xmm1; cvtpd2ps xmm2,xmm2 (self-alias!); ret
    ("sse2_cvtpd2ps_mem", bytes.fromhex("66 0F 5A 06 C3"), FLAG_NONE),                    # cvtpd2ps xmm0, [esi]; ret
    ("sse2_minsd_maxsd_reg", bytes.fromhex("F2 0F 5D C1 F2 0F 5F D3 C3"), FLAG_NONE),     # minsd xmm0,xmm1; maxsd xmm2,xmm3; ret
    ("sse2_minsd_maxsd_mem", bytes.fromhex("F2 0F 5D 06 F2 0F 5F 4E 08 C3"), FLAG_NONE),  # minsd xmm0,[esi]; maxsd xmm1,[esi+8]; ret
    ("sse2_psubusw_reg", bytes.fromhex("66 0F D9 C1 C3"), FLAG_NONE),                     # psubusw xmm0, xmm1; ret
    ("sse2_psubusw_mem", bytes.fromhex("66 0F D9 06 C3"), FLAG_NONE),                     # psubusw xmm0, [esi]; ret
    ("sse2_movmskpd", bytes.fromhex("66 0F 50 C0 66 0F 50 CB C3"), FLAG_NONE),            # movmskpd eax,xmm0; movmskpd ecx,xmm3; ret
    ("sse2_movsd_load_store", bytes.fromhex("F2 0F 10 06 F2 0F 11 46 20 C3"), FLAG_NONE), # movsd xmm0,[esi]; movsd [esi+32],xmm0; ret
    # --- SSE2 core packed int & double ---
    ("sse2_double_arith", bytes.fromhex("F2 0F 58 C1 F2 0F 59 C2 66 0F 58 D3 66 0F 59 DC C3"), FLAG_NONE),  # addsd/mulsd/addpd/mulpd
    ("sse2_int_packed", bytes.fromhex("66 0F FE C1 66 0F FA C2 66 0F 76 C3 66 0F 70 C0 1B C3"), FLAG_NONE), # paddd/psubd/pcmpeqd/pshufd
    ("sse2_cvtdq_ps", bytes.fromhex("0F 5B C1 66 0F 5B D2 F3 0F 5B DB C3"), FLAG_NONE),                     # cvtdq2ps/cvtps2dq/cvttps2dq
    # --- x87 FPU (1.12% of FF13) ---
    ("x87_arith_mem", bytes.fromhex("D9 06 D8 46 04 D8 4E 08 D9 E0 D9 E1 D9 FA D9 5E 10 C3"), FLAG_NONE),   # fld [esi]; fadd; fmul; fchs; fabs; fsqrt; fstp [esi+16]
    ("x87_fild_fistp", bytes.fromhex("DB 06 D9 E8 DE C1 DB 5E 10 C3"), FLAG_NONE),                          # fild [esi]; fld1; faddp; fistp [esi+16]
    # --- Stack frames and base+displacement addresses ---
    # push ebp; mov ebp,esp; sub esp,16; locals at -4/-8/-12 with a byte store into the last one; leave via mov esp,ebp
    ("frame_locals", bytes.fromhex("55 8B EC 83 EC 10 89 45 FC 89 4D F8 8B 45 FC 03 45 F8 89 55 F4 88 45 F5 8B 4D F4 8B 55 08 8B E5 5D C3"), FLAG_ALL),
    # sub esp,32; push eax; push ecx; [esp+16]=edx; edx=[esp+4]; pop ecx; add esp,4; eax=[esp+8]; add esp,-8; sub esp,-8; add esp,32
    ("esp_frame_push_pop", bytes.fromhex("83 EC 20 50 51 89 54 24 10 8B 54 24 04 59 83 C4 04 8B 44 24 08 83 C4 F8 83 EC F8 83 C4 20 C3"), FLAG_NONE),
    # ebp as a data register: lea ecx,[ebp+ebp*2+7]; shl; add; not; imul; sar; ror; xchg ebp,ebx
    ("ebp_as_data", bytes.fromhex("55 8B 2E 8D 4C 6D 07 C1 E5 03 03 E8 F7 D5 8B D5 6B ED 13 C1 FD 05 C1 CD 07 8B C5 87 DD 5D C3"), FLAG_NONE),
    # ebp=-4 as an index: eax=[esi+ebp+8]; ecx=[esi+ebp*4+32]; ebp=esi+4: edx=[ebp+12]; ebx=[ebp-4]
    ("ebp_negative_index", bytes.fromhex("55 BD FC FF FF FF 8B 44 2E 08 8B 4C AE 20 8D 6E 04 8B 55 0C 8B 5D FC 5D C3"), FLAG_NONE),
    # ecx=-8 as an index: eax=[esi+ecx*2+32]; movzx ecx,word[esi+18]; dl=[esi+127]; movaps xmm0,[esi+16]; movss [esi+36],xmm0
    ("base_disp_mixed", bytes.fromhex("B9 F8 FF FF FF 8B 44 4E 20 0F B7 4E 12 8A 56 7F 0F 28 46 10 F3 0F 11 46 24 C3"), FLAG_NONE),
    # and esp,-16; movaps [esp+16],xmm1; movss xmm0,[esp+24]; fld dword[esp+20]; fstp qword[esp]; movsd xmm2,[esp]
    ("aligned_frame_sse_x87", bytes.fromhex("55 8B EC 83 E4 F0 83 EC 20 0F 29 4C 24 10 F3 0F 10 44 24 18 D9 44 24 14 DD 1C 24 F2 0F 10 14 24 8B E5 5D C3"), FLAG_NONE),
    # stack arguments through ebp, one overwritten; push/pop esi inside the frame; leave
    ("frame_args_leave", bytes.fromhex("55 8B EC 83 EC 08 56 8B 45 08 8B 4D 0C 89 4D 08 8B 55 08 5E C9 C3"), FLAG_NONE),
    ("x87_fcomi", bytes.fromhex("D9 06 D9 46 04 DF F1 DD D8 C3"), FLAG_ALL),                                # fld [esi]; fld [esi+4]; fcomip; fstp st0; ret
]

# Several functions calling each other: (name, bytes, offsets of the functions after the first). They test what
# abi_plan.py proves about registers across calls. ecx and xmm are dead when the first function returns, so the
# tests leave what they want compared in memory, eax, edx, ebx, esi or edi.
CALL_TESTS: list[tuple[str, bytes, list[int]]] = [
    # stdcall callee with a frame (ret 8); the caller keeps esp-relative locals and ebx/edi across two calls
    ("call_stdcall_esp_locals", bytes.fromhex("53 57 83 EC 10 89 44 24 04 89 54 24 08 BB 34 12 00 00 51 50 E8 1A 00 00 00 03 44 24 04 33 44 24 08 01 D8 50 53 E8 09 00 00 00 89 46 40 83 C4 10 5F 5B C3 55 89 E5 53 8B 5D 08 8D 44 9B 07 2B 45 0C 89 DA 5B 5D C2 08 00"), [51]),
    # ecx set by the caller survives a callee that never touches it, and is an input of the next one
    ("call_ecx_through", bytes.fromhex("B9 AA 55 00 00 50 E8 16 00 00 00 83 C4 04 01 C8 89 4E 44 89 C1 52 E8 0D 00 00 00 83 C4 04 01 C8 C3 8B 44 24 04 F7 D0 C3 53 89 CB 8B 4C 24 08 8D 04 0B 5B C3"), [33, 40]),
    # callee returns results in ebx and ebp
    ("call_clobbers_saved", bytes.fromhex("53 55 BB 05 00 00 00 BD 09 00 00 00 E8 10 00 00 00 01 EB 89 D8 E8 07 00 00 00 01 D8 29 E8 5D 5B C3 8D 1C 5D 03 00 00 00 89 D5 C3"), [33]),
    # vector arguments in xmm1/xmm2, result in xmm0, xmm5 live across; then a scalar in and out of xmm3
    ("call_xmm_args_result", bytes.fromhex("0F 28 0E 0F 28 56 10 0F 28 6E 20 E8 1B 00 00 00 0F 58 C5 0F 29 46 40 0F 29 56 50 F3 0F 10 5E 04 E8 0D 00 00 00 F3 0F 11 5E 60 C3 0F 28 C1 0F 59 C2 C3 F3 0F 58 DB 0F 28 E3 C3"), [43, 50]),
    # callee addresses memory through the caller's ebp, which the loop changes between calls
    ("call_loop_shared_frame", bytes.fromhex("55 53 57 89 E5 31 FF BB 04 00 00 00 8D 6E 40 89 D8 E8 14 00 00 00 01 C7 83 C5 04 4B 75 F1 89 6E 60 29 76 60 89 F8 5F 5B 5D C3 89 C1 0F AF CB 89 4D 00 8B 45 FC C3"), [42]),
    # callee that returns early without saving anything, or saves ebx/edi and calls on
    ("call_early_out", bytes.fromhex("52 B8 00 00 00 00 E8 15 00 00 00 89 46 40 B8 03 00 00 00 E8 08 00 00 00 89 46 44 89 5E 48 5A C3 85 C0 74 11 53 57 89 C3 89 D7 E8 07 00 00 00 01 D8 01 F8 5F 5B C3 55 89 E5 57 8D 3C 00 89 DB 89 F8 5F 5D C3"), [32, 54]),
    # callee that leaves through a tail jump into a stdcall function
    ("call_tail_jump", bytes.fromhex("53 89 D3 6A 03 50 E8 0E 00 00 00 01 D8 6A 07 51 E8 04 00 00 00 29 D8 5B C3 83 44 24 04 11 EB 00 8B 44 24 04 0F AF 44 24 08 31 C9 C2 08 00"), [25, 32]),
    # factorial, ebx live across the recursion
    ("call_recursive", bytes.fromhex("6A 06 E8 07 00 00 00 83 C4 04 89 46 40 C3 55 89 E5 53 8B 5D 08 B8 01 00 00 00 83 FB 01 7E 0F 8D 4B FF 51 E8 E6 FF FF FF 83 C4 04 0F AF C3 5B 5D C3"), [14]),
    # callee that allocates on the caller's stack, as _alloca_probe does
    ("call_moves_esp", bytes.fromhex("55 89 E5 53 89 D3 B8 20 00 00 00 E8 14 00 00 00 89 1C 24 89 4C 24 1C 8B 04 24 03 44 24 1C 8D 65 FC 5B 5D C3 59 29 C4 51 89 C1 C3"), [36]),
]


def harvest_ff13_leaf_funcs(pe: PE32, img: bytes, max_funcs: int = 24) -> list[tuple[str, int, bytes]]:
    """Harvest genuine pure leaf functions from ffxiiiimg.exe (no calls, no globals, no fs:)."""
    funcs_path = FUNCTIONS_JSON_FILE
    data = json.loads(funcs_path.read_text(encoding="utf-8"))
    BASE = pe.image_base
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = True
    from capstone import x86 as cs_x86

    harvested: list[tuple[str, int, bytes]] = []
    for f_hex, blocks in sorted(data["functions"].items()):
        if len(harvested) >= max_funcs:
            break
        # Single-block contiguous pure leaf functions (no branches outside, easy to execute standalone)
        if len(blocks) != 1:
            continue
        a, b = blocks[0]
        size = b - a
        if size < 8 or size > 96:
            continue
        raw = img[a - BASE : b - BASE]
        insns = list(md.disasm(raw, a))
        if not insns or insns[-1].mnemonic != "ret" or insns[-1].operands:
            continue  # only plain `ret` (cdecl / register leaf)
        ok = True
        has_math = False
        for i in insns:
            g = set(i.groups)
            if i.mnemonic in ("call", "int3", "int", "rdtsc", "cpuid", "div", "idiv", "push", "pop", "leave", "enter", "movaps", "movapd", "movdqa"):
                ok = False
                break
            if any(op.type == cs_x86.X86_OP_REG and i.reg_name(op.reg) == "esp" for op in i.operands):
                ok = False
                break
            if cs_x86.X86_GRP_JUMP in g:
                # only allow intra-block jumps
                op = i.operands[0]
                if op.type != cs_x86.X86_OP_IMM or not (a <= (op.imm & 0xFFFFFFFF) < b):
                    ok = False
                    break
            for op in i.operands:
                if op.type == cs_x86.X86_OP_MEM:
                    # Only allow safe stack/esp-relative reads (no arbitrary pointer derefs)
                    if op.mem.segment != 0 or op.mem.index != 0 or i.reg_name(op.mem.base) != "esp":
                        ok = False
                        break
                    if op.mem.disp < 0 or op.mem.disp > 64:
                        ok = False
                        break
            if not ok:
                break
            if any(i.mnemonic.startswith(p) for p in ("add", "sub", "mul", "imul", "sh", "and", "or", "xor", "movss", "mulss", "addps", "shufps", "cvt")):
                has_math = True
        if ok and has_math:
            harvested.append((f"ff13_leaf_{a:08X}", a, raw))
    return harvested


def make_test_inputs(seed: int = 20261217) -> dict:
    rng = random.Random(seed)
    regs = [0x12345678, 0x00000017, 0x80000005, 0x7FFFFFF1, 0x00000000, 0x00000000]  # eax,ecx,edx,ebx,esi,edi
    # Nice non-NaN, non-denormal float/double/int values for XMM0..7
    xmms = [
        struct.pack("<4f", 1.5, -2.25, 3.75, -0.5),
        struct.pack("<4f", -4.125, 2.5, 0.25, 8.0),
        struct.pack("<2d", 12.75, -3.125),
        struct.pack("<2d", -0.5, 42.25),
        struct.pack("<4f", 2.0, 4.0, 0.5, -1.0),
        struct.pack("<8H", 10, 500, 65535, 0, 100, 200, 300, 400),
        struct.pack("<8H", 20, 100, 10, 1, 100, 500, 50, 999),
        struct.pack("<4i", 17, -42, 1024, -1),
    ]
    scratch = bytearray(256)
    # Fill first 64 bytes with clean floats/doubles/ints
    struct.pack_into("<4f", scratch, 0, 6.25, -1.5, 3.0, 2.5)
    struct.pack_into("<4f", scratch, 16, 1.25, 4.5, -2.0, 0.75)
    struct.pack_into("<2d", scratch, 32, -9.5, 18.25)
    struct.pack_into("<8H", scratch, 48, 5, 600, 300, 1, 200, 200, 10, 800)
    for off in range(64, 256, 4):
        struct.pack_into("<I", scratch, off, rng.getrandbits(32))
    # Stack arguments for harvested FF13 leaf functions (16 dwords at [esp+4..esp+64])
    stack_args = [
        0x3F800000, 0x40000000, 0xBF000000, 0x40A00000,
        0x00000007, 0x0000002A, 0xFFFFFFF0, 0x00001234,
        0x00000001, 0x00000002, 0x00000003, 0x00000004,
        0x11223344, 0x55667788, 0x99AABBCC, 0xDDEEFF00,
    ]
    return {"regs": regs, "xmms": xmms, "scratch": bytes(scratch), "stack_args": stack_args}


def build_and_run_oracle32(work: Path, cases: list[tuple[str, bytes, int]], inp: dict) -> list[dict]:
    c_lines = [
        "#include <windows.h>",
        "#include <stdint.h>",
        "#include <stdio.h>",
        "#include <string.h>",
        "",
        "typedef struct __declspec(align(16)) {",
        "    uint32_t eax, ecx, edx, ebx, esi, edi, eflags, pad;",
        "    uint8_t xmm[8][16];",
        "} State32;",
        "",
        "static __attribute__((noinline)) void run_snippet(void *code, State32 *st, uint32_t *stack_args) {",
        "    void *a_ = code; State32 *c_ = st; uint32_t *d_ = stack_args;",
        "    __asm__ volatile(",
        '        "pushl %%ebx\\n\\t"',
        '        "pushl %%esi\\n\\t"',
        '        "pushl %%edi\\n\\t"',
        '        "pushl %%ebp\\n\\t"',
        '        "movl %%ecx, %%ebp\\n\\t"',
        '        "pushl %%ebp\\n\\t"',
        '        "pushl %%eax\\n\\t"',
        '        "subl $64, %%esp\\n\\t"',
        '        "movl $15, %%ecx\\n\\t"',
        '        "1:\\n\\t"',
        '        "movl (%%edx, %%ecx, 4), %%ebx\\n\\t"',
        '        "movl %%ebx, (%%esp, %%ecx, 4)\\n\\t"',
        '        "decl %%ecx\\n\\t"',
        '        "jns 1b\\n\\t"',
        '        "movdqu 32(%%ebp), %%xmm0\\n\\t"',
        '        "movdqu 48(%%ebp), %%xmm1\\n\\t"',
        '        "movdqu 64(%%ebp), %%xmm2\\n\\t"',
        '        "movdqu 80(%%ebp), %%xmm3\\n\\t"',
        '        "movdqu 96(%%ebp), %%xmm4\\n\\t"',
        '        "movdqu 112(%%ebp), %%xmm5\\n\\t"',
        '        "movdqu 128(%%ebp), %%xmm6\\n\\t"',
        '        "movdqu 144(%%ebp), %%xmm7\\n\\t"',
        '        "movl 0(%%ebp), %%eax\\n\\t"',
        '        "movl 4(%%ebp), %%ecx\\n\\t"',
        '        "movl 8(%%ebp), %%edx\\n\\t"',
        '        "movl 12(%%ebp), %%ebx\\n\\t"',
        '        "movl 16(%%ebp), %%esi\\n\\t"',
        '        "movl 20(%%ebp), %%edi\\n\\t"',
        '        "pushl $0x202\\n\\t"',
        '        "popfl\\n\\t"',
        '        "call *64(%%esp)\\n\\t"',
        '        "pushfl\\n\\t"',
        '        "movl 72(%%esp), %%ebp\\n\\t"',
        '        "popl 24(%%ebp)\\n\\t"',
        '        "movl %%eax, 0(%%ebp)\\n\\t"',
        '        "movl %%ecx, 4(%%ebp)\\n\\t"',
        '        "movl %%edx, 8(%%ebp)\\n\\t"',
        '        "movl %%ebx, 12(%%ebp)\\n\\t"',
        '        "movl %%esi, 16(%%ebp)\\n\\t"',
        '        "movl %%edi, 20(%%ebp)\\n\\t"',
        '        "movdqu %%xmm0, 32(%%ebp)\\n\\t"',
        '        "movdqu %%xmm1, 48(%%ebp)\\n\\t"',
        '        "movdqu %%xmm2, 64(%%ebp)\\n\\t"',
        '        "movdqu %%xmm3, 80(%%ebp)\\n\\t"',
        '        "movdqu %%xmm4, 96(%%ebp)\\n\\t"',
        '        "movdqu %%xmm5, 112(%%ebp)\\n\\t"',
        '        "movdqu %%xmm6, 128(%%ebp)\\n\\t"',
        '        "movdqu %%xmm7, 144(%%ebp)\\n\\t"',
        '        "addl $72, %%esp\\n\\t"',
        '        "popl %%ebp\\n\\t"',
        '        "popl %%edi\\n\\t"',
        '        "popl %%esi\\n\\t"',
        '        "popl %%ebx\\n\\t"',
        '        : "+a"(a_), "+c"(c_), "+d"(d_) : : "memory", "cc"',
        "    );",
        "}",
        "",
        "int main(void) {",
        "    uint8_t *rwx = (uint8_t *)VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);",
        "    uint8_t *scratch = (uint8_t *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);",
        "    if (!rwx || !scratch) return 99;",
        "    uint32_t sargs[16] = {" + ", ".join(f"0x{x:08X}u" for x in inp["stack_args"]) + "};",
        "    static const uint8_t init_scratch[256] = {" + ", ".join(str(b) for b in inp["scratch"]) + "};",
        "    static const uint8_t init_xmm[8][16] = {",
    ]
    for xm in inp["xmms"]:
        c_lines.append("        {" + ", ".join(str(b) for b in xm) + "},")
    c_lines += [
        "    };",
        '    printf("[\\n");',
    ]
    for idx, (name, raw_bytes, _fmask) in enumerate(cases):
        arr = ", ".join(f"0x{b:02X}" for b in raw_bytes)
        comma = "," if idx + 1 < len(cases) else ""
        c_lines += [
            "    {",
            f"        static const uint8_t code[] = {{{arr}}};",
            "        memcpy(rwx, code, sizeof(code));",
            "        memcpy(scratch, init_scratch, 256);",
            "        State32 st;",
            "        memset(&st, 0, sizeof(st));",
            f"        st.eax = 0x{inp['regs'][0]:08X}u; st.ecx = 0x{inp['regs'][1]:08X}u; st.edx = 0x{inp['regs'][2]:08X}u; st.ebx = 0x{inp['regs'][3]:08X}u;",
            "        st.esi = (uint32_t)(uintptr_t)scratch; st.edi = (uint32_t)(uintptr_t)(scratch + 128);",
            "        memcpy(st.xmm, init_xmm, sizeof(init_xmm));",
            "        run_snippet(rwx, &st, sargs);",
            "        st.esi -= (uint32_t)(uintptr_t)scratch; st.edi -= (uint32_t)(uintptr_t)scratch;",
            f'        printf("  {{\\"name\\":\\"{name}\\",\\"regs\\":[%u,%u,%u,%u,%u,%u],\\"eflags\\":%u,\\"xmm\\":\\"", st.eax, st.ecx, st.edx, st.ebx, st.esi, st.edi, st.eflags);',
            '        for (int i = 0; i < 8; i++) for (int j = 0; j < 16; j++) printf("%02x", st.xmm[i][j]);',
            '        printf("\\",\\"mem\\":\\"");',
            '        for (int i = 0; i < 256; i++) printf("%02x", scratch[i]);',
            f'        printf("\\"}}{comma}\\n");',
            "    }",
        ]
    c_lines += ['    printf("]\\n");', "    return 0;", "}"]

    src = work / "oracle32.c"
    exe = work / "oracle32.exe"
    src.write_text("\n".join(c_lines) + "\n", encoding="utf-8")

    bat = work / "build_oracle32.bat"
    bat.write_text(
        f'@echo off\r\ncall "{VCVARS32}" >nul\r\n"{CLANG_CL_32}" -m32 /nologo /O1 "{src}" /Fe:"{exe}"\r\n',
        encoding="utf-8",
    )
    r = subprocess.run([str(bat)], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"oracle32 build failed ({r.returncode}):\n{r.stdout}\n{r.stderr}")
    run = subprocess.run([str(exe)], capture_output=True, text=True)
    if run.returncode != 0:
        raise RuntimeError(f"oracle32 run failed ({run.returncode}):\n{run.stderr}")
    return json.loads(run.stdout)


def build_and_run_dut64(work: Path, cases: list[tuple[str, bytes, int]], inp: dict) -> list[dict]:
    # Lift each snippet using our exact FF13Lifter (with 7 SSE2 extensions)
    BASE = 0x00400000
    img = bytearray(0x20000)
    addrs = []
    cur = 0x00401000
    for _name, raw_bytes, _fmask in cases:
        img[cur - BASE : cur - BASE + len(raw_bytes)] = raw_bytes
        addrs.append((cur, cur + len(raw_bytes)))
        cur = (cur + len(raw_bytes) + 15) & ~15

    md_dt = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md_dt.detail = True
    from capstone import x86 as cs_x86_dt

    def split_blocks(start_va: int, raw_bytes: bytes) -> list[list[int]]:
        end_va = start_va + len(raw_bytes)
        insns = list(md_dt.disasm(raw_bytes, start_va))
        leaders = {start_va}
        for ins in insns:
            g = set(ins.groups)
            if ins.mnemonic in ("loop", "jecxz") or cs_x86_dt.X86_GRP_JUMP in g:
                op = ins.operands[0]
                if op.type == cs_x86_dt.X86_OP_IMM:
                    t = op.imm & 0xFFFFFFFF
                    if start_va <= t < end_va:
                        leaders.add(t)
                nxt = ins.address + ins.size
                if nxt < end_va:
                    leaders.add(nxt)
        s_leaders = sorted(leaders)
        blocks = []
        for idx_l, lo in enumerate(s_leaders):
            hi = s_leaders[idx_l + 1] if idx_l + 1 < len(s_leaders) else end_va
            blocks.append([lo, hi])
        return blocks

    inner = {name: offsets for name, _raw, offsets in CALL_TESTS}
    block_map = {}
    for (name, raw_bytes, _fm), (a, _b) in zip(cases, addrs):
        bounds = [0, *inner.get(name, []), len(raw_bytes)]
        for lo, hi in zip(bounds, bounds[1:]):
            block_map[a + lo] = split_blocks(a + lo, raw_bytes[lo:hi])
    fake_funcs = {
        "image_base": BASE,
        "entry": 0x00401000,
        "exports": {},
        "functions": {hex(a): blocks for a, blocks in block_map.items()},
        "jump_tables": {},
        "indirect_jumps": [],
        "iat": {},
    }
    tmp_funcs = work / "difftest_funcs.json"
    tmp_funcs.write_text(json.dumps(fake_funcs), encoding="utf-8")

    sys.modules["pefile"] = types.ModuleType("pefile")
    fake_peimg = types.ModuleType("peimg")
    fake_peimg.load = lambda exe, nb=None: (None, BASE, img)
    sys.modules["peimg"] = fake_peimg
    os.environ["LIFT_GAME"] = "skyrim"
    sys.path.insert(0, str(SKYRIM_TOOLS_DIR))
    sys.argv = ["lift.py", "dummy.exe", str(tmp_funcs), str(work), "dt"]

    if "lift" in sys.modules:
        del sys.modules["lift"]
    import lift as sky_lift  # noqa: E402

    sky_lift.HOST_OVERRIDES = {}

    FF13Lifter = make_lifter(sky_lift)

    # Emit lifted functions + expose final flags via a wrapper hook on `return;`
    lifted_code = []
    funcs = {a: [tuple(bl) for bl in blocks] for a, blocks in block_map.items()}
    prog = abi_plan.Program(funcs, sky_lift.decode_block, lambda i: sky_lift.Lifter.is_term(None, i),
                            sky_lift.import_via, sky_lift.jump_tables, lambda va: img[va - BASE])
    plan = abi_plan.build(prog, set(funcs), set())
    tests = {a: name for (name, _raw, _fm), (a, _b) in zip(cases, addrs)}
    optimized = os.environ.get("LIFT_OPT", "1") == "1"
    for a, blocks in funcs.items():
        lines = FF13Lifter(a, blocks, set(funcs)).emit()
        if a in tests and tests[a] not in inner:
            plan.live_out[a] = abi_plan.TRACKED  # the comparison reads every register
        patched = []
        for ln in lines:
            if a in tests and "SPILL(); return;" in ln:
                # Export the flags before the final return so they can be compared too.
                patched.append("    c->eflags_hi = (f.cf) | (f.pf << 2) | (f.zf << 6) | (f.sf << 7) | (f.of << 11);")
            patched.append(ln)
        if optimized:
            patched = lift_opt.optimize(a, patched, plan, lift_opt.ReadOnly(0, b""))
        lifted_code.append("\n".join(patched))
    lifted_code = [f"void f_{a:X}(CPU *c);" for a in funcs] + lifted_code

    c_lines = [
        "#include <stdint.h>",
        "#include <stdio.h>",
        "#include <stdlib.h>",
        "#include <string.h>",
        '#include "x86.h"',
        '#include "lift_prelude.h"',
        "",
        "uint8_t *MEM = NULL;",
        "void rt_call(CPU *c, uint32_t t) { fprintf(stderr, \"UNEXPECTED rt_call 0x%X\\n\", t); exit(91); }",
        "void rt_call_ic(CPU *c, uint32_t t, const FnEntry **cache) { (void)cache; rt_call(c, t); }",
        "void rt_unimpl(CPU *c, uint32_t addr, const char *what) { (void)c; fprintf(stderr, \"UNIMPL 0x%X %s\\n\", addr, what); exit(92); }",
        "void rt_int3(CPU *c, uint32_t addr) { (void)c; fprintf(stderr, \"INT3 0x%X\\n\", addr); exit(93); }",
        "void rt_cpuid(CPU *c, uint32_t *a, uint32_t *b, uint32_t *cc, uint32_t *d) { (void)c; *a=*b=*cc=*d=0; }",
        "uint64_t rt_rdtsc(void) { return 0; }",
        "jmp_buf *rt_setjmp_slot(CPU *c, uint32_t g) { (void)c; (void)g; return NULL; }",
        "void rt_setjmp3(CPU *c) { (void)c; }",
        "",
        *lifted_code,
        "",
        "int main(void) {",
        "    MEM = (uint8_t *)calloc(1, 0x00600000u);",
        "    if (!MEM) return 99;",
        "    const uint32_t SCR = 0x00500000u;",
        "    const uint32_t STK = 0x00580000u;",
        "    uint32_t sargs[16] = {" + ", ".join(f"0x{x:08X}u" for x in inp["stack_args"]) + "};",
        "    static const uint8_t init_scratch[256] = {" + ", ".join(str(b) for b in inp["scratch"]) + "};",
        "    static const uint8_t init_xmm[8][16] = {",
    ]
    for xm in inp["xmms"]:
        c_lines.append("        {" + ", ".join(str(b) for b in xm) + "},")
    c_lines += [
        "    };",
        '    printf("[\\n");',
    ]
    for idx, ((name, _raw, _fmask), (a, _b)) in enumerate(zip(cases, addrs)):
        comma = "," if idx + 1 < len(cases) else ""
        c_lines += [
            "    {",
            "        CPU c;",
            "        memset(&c, 0, sizeof(c));",
            "        c.fpu_cw = 0x037Fu;",
            "        memcpy(MEM + SCR, init_scratch, 256);",
            "        M32(STK) = 0xDEADBEEFu;",
            "        for (int k = 0; k < 16; k++) M32(STK + 4u + 4u * (uint32_t)k) = sargs[k];",
            f"        c.r[0] = 0x{inp['regs'][0]:08X}u; c.r[1] = 0x{inp['regs'][1]:08X}u; c.r[2] = 0x{inp['regs'][2]:08X}u; c.r[3] = 0x{inp['regs'][3]:08X}u;",
            "        c.r[4] = STK; c.r[5] = 0; c.r[6] = SCR; c.r[7] = SCR + 128u;",
            "        memcpy(c.xmm, init_xmm, sizeof(init_xmm));",
            f"        f_{a:X}(&c);",
            "        uint32_t esi_rel = c.r[6] - SCR, edi_rel = c.r[7] - SCR;",
            f'        printf("  {{\\"name\\":\\"{name}\\",\\"regs\\":[%u,%u,%u,%u,%u,%u],\\"eflags\\":%u,\\"xmm\\":\\"", c.r[0], c.r[1], c.r[2], c.r[3], esi_rel, edi_rel, c.eflags_hi);',
            '        for (int i = 0; i < 8; i++) for (int j = 0; j < 16; j++) printf("%02x", c.xmm[i].b[j]);',
            '        printf("\\",\\"mem\\":\\"");',
            '        for (int i = 0; i < 256; i++) printf("%02x", MEM[SCR + i]);',
            f'        printf("\\"}}{comma}\\n");',
            "    }",
        ]
    c_lines += ['    printf("]\\n");', "    free(MEM);", "    return 0;", "}"]

    src = work / "dut64.c"
    exe = work / "dut64.exe"
    src.write_text("\n".join(c_lines) + "\n", encoding="utf-8")

    fpu_c = RUNTIME_CPU_DIR / "fpu.c"
    inc_cpu = RUNTIME_CPU_DIR
    bat = work / "build_dut64.bat"
    bat.write_text(
        f'@echo off\r\ncall "{VCVARS64}" >nul\r\n"{CLANG_CL_64}" /nologo /O1 /I"{inc_cpu}" "{src}" "{fpu_c}" /Fe:"{exe}"\r\n',
        encoding="utf-8",
    )
    r = subprocess.run([str(bat)], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"dut64 build failed ({r.returncode}):\n{r.stdout}\n{r.stderr}")
    run = subprocess.run([str(exe)], capture_output=True, text=True)
    if run.returncode != 0:
        raise RuntimeError(f"dut64 run failed ({run.returncode}):\n{run.stderr}")
    return json.loads(run.stdout)


def main() -> int:
    work = BUILD_DIFFTEST_DIR
    work.mkdir(parents=True, exist_ok=True)

    pe = PE32(Path(DEFAULT_EXE))
    img = bytes(load_image(pe))
    ff13_leaves = harvest_ff13_leaf_funcs(pe, img, max_funcs=24)

    cases: list[tuple[str, bytes, int]] = list(SYNTHETIC_TESTS)
    for name, _va, raw_bytes in ff13_leaves:
        cases.append((name, raw_bytes, FLAG_NONE))
    cases += [(name, raw_bytes, FLAG_NONE) for name, raw_bytes, _offsets in CALL_TESTS]
    call_names = {name for name, _raw, _offsets in CALL_TESTS}

    print(f"Running hardware x86-32 vs lifted 64-bit C difftest ({len(SYNTHETIC_TESTS)} ISA cases + {len(ff13_leaves)} real FF13 leaf funcs + {len(CALL_TESTS)} call graphs = {len(cases)} total)...", flush=True)
    inp = make_test_inputs()
    ref_results = build_and_run_oracle32(work, cases, inp)
    dut_results = build_and_run_dut64(work, cases, inp)

    reg_names = ["eax", "ecx", "edx", "ebx", "esi", "edi"]
    passed = 0
    failed = 0
    for (name, _raw, fmask), ref, dut in zip(cases, ref_results, dut_results):
        diffs = []
        for idx, rn in enumerate(reg_names):
            if ref["regs"][idx] != dut["regs"][idx] and not (rn == "ecx" and name in call_names):
                diffs.append(f"{rn}: ref=0x{ref['regs'][idx]:08X} dut=0x{dut['regs'][idx]:08X}")
        if fmask:
            rf = ref["eflags"] & fmask
            df = dut["eflags"] & fmask
            if rf != df:
                diffs.append(f"eflags(mask=0x{fmask:X}): ref=0x{rf:03X} dut=0x{df:03X}")
        if ref["xmm"] != dut["xmm"] and name not in call_names:
            for xi in range(8):
                rx = ref["xmm"][xi * 32 : (xi + 1) * 32]
                dx = dut["xmm"][xi * 32 : (xi + 1) * 32]
                if rx != dx:
                    diffs.append(f"xmm{xi}: ref={rx} dut={dx}")
        if ref["mem"] != dut["mem"]:
            diffs.append("scratch_mem differs")
        if diffs:
            failed += 1
            print(f"  [FAIL] {name}: " + "; ".join(diffs))
        else:
            passed += 1

    print(f"\n=== DIFFTEST RESULT: {passed}/{len(cases)} PASSED, {failed} FAILED ===")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
