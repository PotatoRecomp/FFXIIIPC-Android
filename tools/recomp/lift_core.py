"""The core of the lifter: translates x86-32 machine code to C, one guest function at a time.

`GuestImage` holds what the lifter has to know about the program: its bytes, jump tables and import slots.
`Lifter` turns one function (a list of basic blocks) into C text that works on the types and helpers of
runtime/cpu/x86.h and runtime/cpu/lift_prelude.h. Instruction semantics follow the Intel SDM, volume 2.

Shape of the output, which lift.py, lift_opt.py and the recorded PGO profile rely on:
  - guest registers and flags are C locals. SPILL() copies them to `CPU`, RELOAD() copies them back;
  - every basic block starts with a label L_<address>, a branch inside the function is a `goto`;
  - a branch out of the function copies the registers, calls the target and returns;
  - a jump through a pointer sets `jt_` and goes to one `switch` over all block addresses.

Memory operands use M8/M16/M32 for the guest stack and for the thread block (fs), because no other thread touches
them, and TL*/TS* everywhere else.
"""
from __future__ import annotations

import capstone
from capstone import x86

OP_REG, OP_IMM, OP_MEM = x86.X86_OP_REG, x86.X86_OP_IMM, x86.X86_OP_MEM


class Unsupported(Exception):
    """The function contains something this lifter does not translate. The text says what."""


# ---- registers -----------------------------------------------------------------------------------------------------
GPR = ("eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi")  # index = position in CPU.r


def _register_views() -> dict[int, tuple[str, int, int]]:
    """capstone register id -> (32-bit local, width in bits, shift inside it)."""
    views = {getattr(x86, f"X86_REG_{r.upper()}"): (r, 32, 0) for r in GPR}
    views |= {getattr(x86, f"X86_REG_{r[1:].upper()}"): (r, 16, 0) for r in GPR}
    for r in GPR[:4]:
        views[getattr(x86, f"X86_REG_{r[1].upper()}L")] = (r, 8, 0)
        views[getattr(x86, f"X86_REG_{r[1].upper()}H")] = (r, 8, 8)
    return views


VIEW = _register_views()
ESP, EBP, FS = x86.X86_REG_ESP, x86.X86_REG_EBP, x86.X86_REG_FS
# Selectors a 32-bit process sees on 64-bit Windows. ds, es, ss and gs share the flat data segment.
SELECTOR = {x86.X86_REG_CS: 0x23, x86.X86_REG_DS: 0x2B, x86.X86_REG_ES: 0x2B, x86.X86_REG_SS: 0x2B,
            x86.X86_REG_GS: 0x2B, FS: 0x53}
FLAT = {0, x86.X86_REG_CS, x86.X86_REG_DS, x86.X86_REG_ES, x86.X86_REG_SS}
_XMM0, _MM0 = x86.X86_REG_XMM0, x86.X86_REG_MM0


def is_xmm(op) -> bool:
    return op.type == OP_REG and _XMM0 <= op.reg <= _XMM0 + 7


def is_mmx(op) -> bool:
    return op.type == OP_REG and _MM0 <= op.reg <= _MM0 + 7


# ---- conditions ----------------------------------------------------------------------------------------------------
_CONDITION = {
    "o": "f.of", "b": "f.cf", "e": "f.zf", "s": "f.sf", "p": "f.pf",
    "no": "!f.of", "ae": "!f.cf", "ne": "!f.zf", "ns": "!f.sf", "np": "!f.pf",
    "be": "(f.cf || f.zf)", "a": "(!f.cf && !f.zf)",
    "l": "(f.sf != f.of)", "ge": "(f.sf == f.of)",
    "le": "(f.zf || f.sf != f.of)", "g": "(!f.zf && f.sf == f.of)",
}
JCC = {"j" + cc: text for cc, text in _CONDITION.items()}
SETCC = {"set" + cc: text for cc, text in _CONDITION.items()}
CMOV = {"cmov" + cc: text for cc, text in _CONDITION.items()}
FCMOV = {0xDA: ("b", "e", "be", "p"), 0xDB: ("ae", "ne", "a", "np")}  # opcode -> condition by modrm.reg

# ---- instructions that compilers do not emit in 32-bit user code ---------------------------------------------------
# Meeting one means data was decoded as code, so the function is rejected.
NOT_USER_CODE = {
    "aaa", "aad", "aam", "aas", "arpl", "bound", "cli", "daa", "das", "enter", "hlt", "in", "insb", "insd", "insw",
    "int1", "into", "iret", "iretd", "lcall", "lds", "les", "lfs", "lgs", "loope", "loopne", "lss", "out", "outsb",
    "outsd", "outsw", "retf", "salc", "sti",
}

# ---- integer tables ------------------------------------------------------------------------------------------------
_CARRYING = {"add": "add", "adc": "adc", "sub": "sub", "sbb": "sbb"}  # helper takes both operands and the flags
_BITWISE = {"and": "&", "or": "|", "xor": "^"}
_ONE_OPERAND = {"inc", "dec", "neg"}
_SHIFT = {"shl": "shl", "sal": "shl", "shr": "shr", "sar": "sar", "rol": "rol", "ror": "ror", "rcl": "rcl", "rcr": "rcr"}
_STRING_BITS = {"b": 8, "w": 16, "d": 32}
_STRING_OPS = {k + s for k in ("movs", "stos", "lods", "scas", "cmps") for s in _STRING_BITS}
_FLAGS_LOW = "(f.pf << 2) | (f.zf << 6) | (f.sf << 7)"
_COMPARE_FLOATS = ("if (a_ != a_ || b_ != b_) { f.zf = f.pf = f.cf = 1; } "
                   "else { f.zf = a_ == b_; f.pf = 0; f.cf = a_ < b_; } f.of = f.sf = 0;")
_FIXED = {  # no operands, or operands implied by the opcode
    "nop": [], "wait": [], "pause": [],
    "prefetchnta": [], "prefetcht0": [], "prefetcht1": [], "prefetcht2": [],
    "sfence": ["ST_FENCE();"], "lfence": ["LD_FENCE();"], "mfence": ["FULL_FENCE();"],
    "clc": ["f.cf = 0;"], "stc": ["f.cf = 1;"], "cmc": ["f.cf = !f.cf;"],
    "cld": ["c->df = 0;"], "std": ["c->df = 1;"],
    "cdq": ["edx = (uint32_t)((int32_t)eax >> 31);"],
    "cwde": ["eax = (uint32_t)(int32_t)(int16_t)eax;"],
    "cbw": ["eax = (eax & 0xFFFF0000u) | (uint16_t)((int16_t)(int8_t)eax);"],
    "cwd": ["edx = (edx & 0xFFFF0000u) | (uint16_t)((int32_t)(int16_t)eax >> 16);"],
    "leave": ["esp = ebp; ebp = M32(esp); esp += 4;"],
    "xlatb": ["eax = (eax & 0xFFFFFF00u) | (uint8_t)(M8(ebx + (uint8_t)eax));"],
    "cpuid": ["rt_cpuid(c, &eax, &ebx, &ecx, &edx);"],
    "rdtsc": ["{ uint64_t t_ = rt_rdtsc(); eax = (uint32_t)t_; edx = (uint32_t)(t_ >> 32); }"],
    "emms": ["c->top = 0;"],
    "lahf": [f"eax = (eax & 0xFFFF00FFu) | ((uint32_t)(uint8_t)((f.cf | 2 | {_FLAGS_LOW})) << 8);"],
    "sahf": ["{ uint32_t h_ = (eax >> 8) & 0xFF; f.cf = h_ & 1; f.pf = (h_ >> 2) & 1; f.zf = (h_ >> 6) & 1; "
             "f.sf = (h_ >> 7) & 1; }"],
    "pushfd": [f"esp -= 4; M32(esp) = f.cf | 2 | {_FLAGS_LOW} | (c->df << 10) | (f.of << 11) | 0x200 | c->eflags_hi;"],
    "popfd": ["{ uint32_t v_ = M32(esp); esp += 4; f.cf = v_ & 1; f.pf = (v_ >> 2) & 1; f.zf = (v_ >> 6) & 1; "
              "f.sf = (v_ >> 7) & 1; c->df = (v_ >> 10) & 1; f.of = (v_ >> 11) & 1; c->eflags_hi = v_ & 0x00200000u; }"],
    "pushal": ["{ uint32_t s_ = esp; esp -= 32; M32(esp + 28) = eax; M32(esp + 24) = ecx; M32(esp + 20) = edx; "
               "M32(esp + 16) = ebx; M32(esp + 12) = s_; M32(esp + 8) = ebp; M32(esp + 4) = esi; M32(esp) = edi; }"],
    "popal": ["edi = M32(esp); esi = M32(esp + 4); ebp = M32(esp + 8); ebx = M32(esp + 16); edx = M32(esp + 20); "
              "ecx = M32(esp + 24); eax = M32(esp + 28); esp += 32;"],
}

# ---- SSE tables: element = (Xmm member, lanes, C type) -------------------------------------------------------------
_PS, _PD, _SS, _SD = ("f", 4, "float"), ("d", 2, "double"), ("f", 1, "float"), ("d", 1, "double")
_FLOAT_KIND = {"ps": _PS, "pd": _PD, "ss": _SS, "sd": _SD}
_FLOAT_ARITH = {"add": "+", "sub": "-", "mul": "*", "div": "/"}
_FLOAT_PICK = {"min": "<", "max": ">"}
_FLOAT_UNARY = {"sqrtps": "sqrtf({})", "sqrtss": "sqrtf({})", "sqrtsd": "sqrt({})", "rcpps": "1.0f / ({})",
                "rcpss": "1.0f / ({})", "rsqrtps": "1.0f / sqrtf({})", "rsqrtss": "1.0f / sqrtf({})"}
_PREDICATE = {"eq": "a_ == b_", "lt": "a_ < b_", "le": "a_ <= b_", "unord": "a_ != a_ || b_ != b_",
              "neq": "!(a_ == b_)", "nlt": "!(a_ < b_)", "nle": "!(a_ <= b_)", "ord": "a_ == a_ && b_ == b_"}
_PREDICATE_BY_IMM = tuple(_PREDICATE)
_WHOLE_MOVES = {"movaps", "movups", "movapd", "movupd", "movdqa", "movdqu", "movntps", "movntpd", "movntdq", "lddqu"}
_WHOLE_LOGIC = {"andps": "&=", "andpd": "&=", "pand": "&=", "orps": "|=", "orpd": "|=", "por": "|=",
                "xorps": "^=", "xorpd": "^=", "pxor": "^="}
_WHOLE_ANDNOT = {"andnps", "andnpd", "pandn"}
_LANE = {"b": ("b", 16), "w": ("w", 8), "d": ("u", 4), "q": ("q", 2)}
_LANE_ONES = {"b": "0xFF", "w": "0xFFFF", "d": "~0u"}
_INT_ADDSUB = {"paddw": ("+=", "w"), "paddd": ("+=", "d"), "paddq": ("+=", "q"),
               "psubw": ("-=", "w"), "psubd": ("-=", "d"), "psubq": ("-=", "q")}
_INT_SHIFT = {"psllw": ("<<", "w"), "pslld": ("<<", "d"), "psllq": ("<<", "q"), "psrlw": (">>", "w"),
              "psrld": (">>", "d"), "psrlq": (">>", "q"), "psraw": ("sar", "w"), "psrad": ("sar", "d")}
_INTERLEAVE = {"punpcklbw": ("b", 0), "punpckhbw": ("b", 1), "punpcklwd": ("w", 0), "punpckhwd": ("w", 1),
               "punpckldq": ("d", 0), "punpckhdq": ("d", 1), "punpcklqdq": ("q", 0), "punpckhqdq": ("q", 1)}
_MMX_HELPERS = {
    "paddb", "paddw", "paddd", "paddsw", "paddusb", "paddusw", "psubb", "psubw", "psubd", "psubsw", "psubusb",
    "psubusw", "pmulhw", "pmullw", "pmaddwd", "pavgb", "pcmpeqb", "pcmpeqw", "pcmpgtw", "packuswb", "packsswb",
    "packssdw", "punpcklbw", "punpckhbw", "punpcklwd", "punpckhwd", "punpckldq", "punpckhdq", "psllw", "pslld",
    "psllq", "psrlw", "psrld", "psrlq", "psraw", "psrad",
}

# ---- x87 tables, by opcode byte and modrm.reg (Intel SDM volume 2, appendix B.17) ----------------------------------
_X87_ARITH = {0: "{a} + {b}", 1: "{a} * {b}", 4: "{a} - {b}", 5: "{b} - {a}", 6: "{a} / {b}", 7: "{b} / {a}"}
_X87_SOURCE = {0xD8: "(double)MF32({})", 0xDC: "MF64({})", 0xDA: "(double)(int32_t)M32({})", 0xDE: "(double)(int16_t)M16({})"}
_X87_D9 = {
    0xD0: "", 0xE0: "ST(0) = -ST(0);", 0xE1: "ST(0) = fabs(ST(0));", 0xE4: "fcompare(c, ST(0), 0.0);", 0xE5: "fxam(c);",
    0xE8: "fpush(c, 1.0);", 0xEA: "fpush(c, M_LOG2E);", 0xEB: "fpush(c, M_PI);",
    0xEC: "fpush(c, 0.301029995663981195214);", 0xED: "fpush(c, M_LN2);", 0xEE: "fpush(c, 0.0);",
    0xF0: "ST(0) = exp2(ST(0)) - 1.0;", 0xF1: "ST(1) = ST(1) * log2(ST(0)); fpop(c);",
    0xF2: "ST(0) = tan(ST(0)); fpush(c, 1.0); c->c2 = 0;", 0xF3: "ST(1) = atan2(ST(1), ST(0)); fpop(c);",
    0xF5: "fprem(c, 1);", 0xF6: "c->top = (c->top - 1) & 7;", 0xF7: "c->top = (c->top + 1) & 7;", 0xF8: "fprem(c, 0);",
    0xF9: "ST(1) = ST(1) * log2(ST(0) + 1.0); fpop(c);", 0xFA: "ST(0) = sqrt(ST(0));",
    0xFB: "{ double v_ = ST(0); ST(0) = sin(v_); fpush(c, cos(v_)); c->c2 = 0; }", 0xFC: "ST(0) = fround(c, ST(0));",
    0xFD: "ST(0) = ldexp(ST(0), (int)trunc(ST(1)));", 0xFE: "ST(0) = sin(ST(0)); c->c2 = 0;",
    0xFF: "ST(0) = cos(ST(0)); c->c2 = 0;",
}
_X87_MEMORY = {  # (opcode, modrm.reg) of loads, stores and control instructions; {} is the guest address
    (0xD9, 0): "fpush(c, (double)MF32({}));", (0xDD, 0): "fpush(c, MF64({}));", (0xDB, 5): "fpush(c, f80_load({}));",
    (0xDF, 0): "fpush(c, (double)(int16_t)M16({}));", (0xDB, 0): "fpush(c, (double)(int32_t)M32({}));",
    (0xDF, 5): "fpush(c, (double)(int64_t)M64({}));",
    (0xD9, 2): "MF32({}) = (float)ST(0);", (0xD9, 3): "MF32({}) = (float)ST(0); fpop(c);",
    (0xDD, 2): "MF64({}) = ST(0);", (0xDD, 3): "MF64({}) = ST(0); fpop(c);", (0xDB, 7): "f80_store({}, ST(0)); fpop(c);",
    (0xDF, 2): "M16({}) = (uint16_t)fist16(c, ST(0));", (0xDF, 3): "M16({}) = (uint16_t)fist16(c, ST(0)); fpop(c);",
    (0xDB, 2): "M32({}) = (uint32_t)fist32(c, ST(0));", (0xDB, 3): "M32({}) = (uint32_t)fist32(c, ST(0)); fpop(c);",
    (0xDF, 7): "M64({}) = (uint64_t)fist64(c, ST(0)); fpop(c);",
    (0xDF, 1): "M16({}) = (uint16_t)fistt16(ST(0)); fpop(c);", (0xDB, 1): "M32({}) = (uint32_t)fistt32(ST(0)); fpop(c);",
    (0xDD, 1): "M64({}) = (uint64_t)fistt64(ST(0)); fpop(c);",
    (0xD9, 4): "fpu_env(c, {}, 1);", (0xD9, 5): "c->fpu_cw = M16({});", (0xD9, 6): "fpu_env(c, {}, 0);",
    (0xD9, 7): "M16({}) = c->fpu_cw;", (0xDD, 4): "fpu_env(c, {}, 3);", (0xDD, 6): "fpu_env(c, {}, 2);",
    (0xDD, 7): "M16({}) = fstatus(c);",
}


class GuestImage:
    """The program being lifted: `image` is laid out as in memory, starting at `base`."""

    def __init__(self, base: int, image, jump_tables: dict[int, list[int]], iat: dict[int, str]):
        self.base, self.image, self.jump_tables, self.iat = base, image, jump_tables, iat
        self._cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self._cs.detail = True

    @classmethod
    def from_analysis(cls, base: int, image, data: dict) -> "GuestImage":
        """`data` is the JSON discover.py writes (addresses are hex strings)."""
        return cls(base, image, {int(k, 16): [int(t, 16) for t in v] for k, v in data["jump_tables"].items()},
                   {int(k, 16): name for k, name in data["iat"].items()})

    def decode(self, lo: int, hi: int) -> list:
        return list(self._cs.disasm(bytes(self.image[lo - self.base:hi - self.base]), lo))

    def byte_at(self, va: int) -> int:
        at = va - self.base
        return self.image[at] if 0 <= at < len(self.image) else 0

    def import_at(self, va: int) -> str:
        """'dll!name' when `va` is an import slot or a stub that jumps through one, else ''."""
        if va in self.iat:
            return self.iat[va]
        at = va - self.base
        if 0 <= at and at + 6 <= len(self.image) and self.image[at] == 0xFF and self.image[at + 1] == 0x25:
            return self.iat.get(int.from_bytes(self.image[at + 2:at + 6], "little"), "")
        return ""


def ends_block(i) -> bool:
    """Calls count too: discover.py closes a block after some of them."""
    mn = i.mnemonic
    return (mn == "call" or mn == "loop" or mn == "jecxz" or mn in JCC or mn.endswith("jmp") or mn.startswith("bnd ")
            or x86.X86_GRP_RET in i.groups)


class Lifter:
    """One guest function. `emit()` returns its C lines; `calls` then holds the functions it refers to by name."""

    def __init__(self, image: GuestImage, start: int, blocks, functions, host_overrides=frozenset()):
        self.image, self.start, self.blocks = image, start, blocks
        self.functions, self.host_overrides = functions, host_overrides
        self.labels = {lo for lo, _hi in blocks}
        self.calls: set[int] = set()
        self.dispatches = False  # some jump goes through L_dispatch
        self.has_frame = False   # opens with push ebp; mov ebp, esp, so ebp points into the stack
        self._locked: int | None = None  # address of the instruction whose memory operand is held in old_/new_

    # -- operands --
    def addr(self, i, op) -> str:
        m = op.mem
        if i.addr_size != 4:
            raise Unsupported("addr16")
        if m.segment not in FLAT and m.segment != FS:
            raise Unsupported("segment")
        parts = [VIEW[m.base][0]] if m.base else []
        if m.index and m.index in VIEW:
            parts.append(VIEW[m.index][0] + (f"*{m.scale}" if m.scale > 1 else ""))
        disp = m.disp & 0xFFFFFFFF
        if disp or not parts:
            parts.append(f"0x{disp:X}u")
        if m.segment == FS:
            parts.append("c->fs_base")
        return f"(uint32_t)({' + '.join(parts)})"

    def _private(self, op) -> bool:
        """Whether only the current thread uses this memory operand: its stack or its thread block."""
        m = op.mem
        if m.segment:
            return m.segment == FS
        return m.base == ESP or (m.base == EBP and self.has_frame)

    def read_reg(self, reg) -> str:
        if reg in SELECTOR:
            return f"((uint16_t)0x{SELECTOR[reg]:X})"
        name, bits, shift = VIEW[reg]
        if bits == 32:
            return name
        return f"((uint{bits}_t)({name} >> {shift}))" if shift else f"((uint{bits}_t){name})"

    def write_reg(self, i, reg, value: str) -> str:
        if reg not in VIEW:
            raise Unsupported(f"reg {i.reg_name(reg)}")
        name, bits, shift = VIEW[reg]
        if bits == 32:
            return f"{name} = (uint32_t)({value});"
        if shift:
            return f"{name} = ({name} & 0xFFFF00FFu) | ((uint32_t)(uint8_t)({value}) << {shift});"
        return f"{name} = ({name} & 0x{0xFFFFFFFF << bits & 0xFFFFFFFF:X}u) | (uint{bits}_t)({value});"

    def get(self, i, op, bits: int | None = None) -> str:
        """The operand's value. `bits` overrides the width of an immediate or a memory operand."""
        if op.type == OP_REG:
            return self.read_reg(op.reg)
        bits = bits or op.size * 8
        if op.type == OP_IMM:
            return f"(uint{bits}_t)0x{op.imm & ((1 << bits) - 1):X}u"
        if self._locked == i.address:
            return "old_"
        return f"{'M' if self._private(op) else 'TL'}{bits}({self.addr(i, op)})"

    def set(self, i, op, value: str) -> str:
        if op.type == OP_REG:
            return self.write_reg(i, op.reg, value)
        bits = op.size * 8
        if self._locked == i.address:
            return f"new_ = (uint{bits}_t)({value});"
        if self._private(op):
            return f"M{bits}({self.addr(i, op)}) = (uint{bits}_t)({value});"
        return f"TS{bits}({self.addr(i, op)}, (uint{bits}_t)({value}));"

    def xmm(self, i, op) -> str:
        return f"c->xmm[{op.reg - _XMM0}]"

    def _xmm_whole(self, i, op) -> str:
        return self.xmm(i, op) if is_xmm(op) else f"(*(Xmm *)(MEM + {self.addr(i, op)}))"

    def _xmm_scalar(self, i, op, kind) -> str:
        member, _n, ctype = kind
        if is_xmm(op):
            return f"{self.xmm(i, op)}.{member}[0]"
        return f"{'MF32' if ctype == 'float' else 'MF64'}({self.addr(i, op)})"

    def _xmm_lanes(self, i, op, kind) -> str:
        """The source of a lane loop. A scalar in memory is read alone, not with the 12 or 8 bytes behind it."""
        if kind[1] > 1 and kind in (_PS, _PD) or is_xmm(op):
            return self._xmm_whole(i, op)
        return f"({{ Xmm t_ = {{0}}; t_.{kind[0]}[0] = {self._xmm_scalar(i, op, kind)}; t_; }})"

    # -- control flow --
    def leave_to(self, target: int) -> str:
        """Continue at a guest address outside this function."""
        if target in self.functions:
            self.calls.add(target)
            return f"{{ SPILL(); f_{target:X}(c); return; }}"
        return f"{{ SPILL(); rt_call(c, 0x{target:X}u); return; }}"

    def goto(self, target: int) -> str:
        return f"goto L_{target:X};" if target in self.labels else self.leave_to(target)

    def _call(self, i, after: int) -> list[str]:
        op = i.operands[0]
        enter = f"esp -= 4; M32(esp) = 0x{after:X}u; SPILL();"
        slot = op.imm if op.type == OP_IMM else op.mem.disp if op.type == OP_MEM and not op.mem.base and not op.mem.index else None
        if slot is not None and self.image.import_at(slot & 0xFFFFFFFF).endswith("!_setjmp3"):
            raise Unsupported("setjmp")  # returns twice: a plain host call would lose the second return
        if op.type != OP_IMM:
            return [f"{{ uint32_t t_ = {self.get(i, op, 32)}; {enter} {{ static const FnEntry *ic_; const FnEntry *e_ = "
                    "__atomic_load_n(&ic_, __ATOMIC_RELAXED); if (e_ && e_->addr == t_) e_->fn(c); "
                    "else rt_call_ic(c, t_, &ic_); } RELOAD(); }"]
        target = op.imm & 0xFFFFFFFF
        if target in self.functions:
            self.calls.add(target)
            return [f"{enter} f_{target:X}(c); RELOAD();"]
        return [f"{enter} rt_call(c, 0x{target:X}u); RELOAD();"]

    def _jump(self, i) -> list[str]:
        op = i.operands[0]
        if op.type == OP_IMM:
            return [self.goto(op.imm & 0xFFFFFFFF)]
        if op.type == OP_MEM and not op.mem.base and not op.mem.index:
            slot = op.mem.disp & 0xFFFFFFFF
            if slot in self.image.iat:
                return [f"{{ SPILL(); rt_call(c, M32(0x{slot:X}u)); return; }}"]
        self.dispatches = True
        return [f"{{ jt_ = {self.get(i, op, 32)}; goto L_dispatch; }}"]

    def branch(self, i, after: int) -> list[str]:
        """Calls, jumps and returns. `after` is the address of the next instruction."""
        mn = i.mnemonic
        if mn == "call":
            return self._call(i, after)
        if x86.X86_GRP_RET in i.groups:
            return [f"esp += {4 + (i.operands[0].imm if i.operands else 0)}; SPILL(); return;"]
        if mn == "jmp":
            return self._jump(i)
        condition = JCC.get(mn) or {"loop": "--ecx", "jecxz": "!ecx"}.get(mn)
        if condition is None:
            raise Unsupported(mn)
        return [f"if ({condition}) {self.goto(i.operands[0].imm & 0xFFFFFFFF)}", self.goto(after)]

    # -- instructions --
    def lift(self, i) -> list[str]:
        """C statements for one instruction that does not end a block."""
        mn = i.mnemonic.rsplit(" ", 1)[-1]  # without lock/rep
        if mn in NOT_USER_CODE:
            raise Unsupported(f"junk {mn}")
        if mn in _FIXED:
            return list(_FIXED[mn])
        ops = i.operands
        if 0xD8 <= i.opcode[0] <= 0xDF:
            return self.lift_x87(i, i.opcode[0], i.modrm)
        if mn in _STRING_OPS and not any(is_xmm(op) for op in ops):
            return self.lift_string(i)
        if any(is_mmx(op) for op in ops):
            return self.lift_mmx(i)
        if any(is_xmm(op) for op in ops) or mn.startswith("cvt"):
            return self.lift_sse(i)
        if i.prefix[0] == x86.X86_PREFIX_LOCK and ops and ops[0].type == OP_MEM and mn not in ("xchg", "xadd", "cmpxchg"):
            return self._locked_update(i, mn)
        lines = self._integer(i, mn, ops)
        return self._not_implemented(i) if lines is None else lines

    @staticmethod
    def _not_implemented(i) -> list[str]:
        return [f'SPILL(); rt_unimpl(c, 0x{i.address:X}u, "{i.mnemonic}");']

    def _locked_update(self, i, mn) -> list[str]:
        """lock <op> mem, x: redo the operation until nobody changed the memory in between."""
        op = i.operands[0]
        t, at, order = f"uint{op.size * 8}_t", self.addr(i, op), "__ATOMIC_SEQ_CST"
        self._locked = i.address
        try:
            body = self._integer(i, mn, i.operands)
        finally:
            self._locked = None
        if body is None:
            return self._not_implemented(i)
        return [f"{{ uint32_t la_ = {at}; {t} old_, new_; Flags f0_ = f; do {{ f = f0_; "
                f"old_ = __atomic_load_n(({t} *)(MEM + la_), {order}); new_ = old_; {' '.join(body)} }} "
                f"while (!__atomic_compare_exchange_n(({t} *)(MEM + la_), &old_, new_, 0, {order}, {order})); }}"]

    def _integer(self, i, mn, ops) -> list[str] | None:
        bits = ops[0].size * 8 if ops else 0
        if mn == "mov" or mn == "movzx":
            return [self.set(i, ops[0], self.get(i, ops[1]))]
        if mn == "movsx":
            return [self.set(i, ops[0], f"(uint{bits}_t)(int{ops[1].size * 8}_t){self.get(i, ops[1])}")]
        if mn == "lea":
            return [self.set(i, ops[0], self.addr(i, ops[1]))]
        if mn in _CARRYING:
            return [self.set(i, ops[0], f"{mn}{bits}({self.get(i, ops[0])}, {self.get(i, ops[1])}, &f)")]
        if mn == "cmp":
            return [f"(void)sub{bits}({self.get(i, ops[0])}, {self.get(i, ops[1])}, &f);"]
        if mn in _BITWISE:
            if mn == "xor" and ops[0].type == ops[1].type == OP_REG and ops[0].reg == ops[1].reg:
                return [self.set(i, ops[0], f"logic{bits}(0, &f)")]
            both = f"{self.get(i, ops[0])} {_BITWISE[mn]} {self.get(i, ops[1])}"
            return [self.set(i, ops[0], f"logic{bits}((uint{bits}_t)({both}), &f)")]
        if mn == "test":
            return [f"(void)logic{bits}((uint{bits}_t)({self.get(i, ops[0])} & {self.get(i, ops[1])}), &f);"]
        if mn in _ONE_OPERAND:
            return [self.set(i, ops[0], f"{mn}{bits}({self.get(i, ops[0])}, &f)")]
        if mn == "not":
            return [self.set(i, ops[0], f"~{self.get(i, ops[0])}")]
        if mn in _SHIFT:
            return [self.set(i, ops[0], f"{_SHIFT[mn]}{bits}({self.get(i, ops[0])}, {self.get(i, ops[1], 8)}, &f)")]
        if mn in ("shld", "shrd") and bits == 32:
            return [self.set(i, ops[0], f"{mn}32({self.get(i, ops[0])}, {self.get(i, ops[1])}, {self.get(i, ops[2], 8)}, &f)")]
        if mn == "push" or mn == "pop":
            return self._stack(i, mn, ops[0])
        if mn in SETCC:
            return [self.set(i, ops[0], SETCC[mn])]
        if mn in CMOV:
            return [f"if ({CMOV[mn]}) {{ {self.set(i, ops[0], self.get(i, ops[1]))} }}"]
        if mn in ("mul", "imul", "div", "idiv"):
            return self._multiply(i, mn, ops) if mn.endswith("mul") else self._divide(i, mn, ops[0])
        if mn in ("xchg", "xadd", "cmpxchg"):
            return self._exchange(i, mn, ops)
        if mn in ("bsf", "bsr") and bits == 32:
            found = "__builtin_ctz(v_)" if mn == "bsf" else "31 - __builtin_clz(v_)"
            return [f"{{ uint32_t v_ = {self.get(i, ops[1])}; f.zf = v_ == 0; if (v_) {{ {self.set(i, ops[0], found)} }} }}"]
        if mn == "bswap":
            return [self.set(i, ops[0], f"__builtin_bswap32({self.get(i, ops[0])})")]
        if mn in ("bt", "bts", "btr", "btc") and ops[0].type == OP_MEM and ops[1].type == OP_REG and bits == 32:
            return self._bit_in_memory(i, mn, ops)
        if mn == "ldmxcsr":
            return [f"c->mxcsr = M32({self.addr(i, ops[0])});"]
        if mn == "stmxcsr":
            return [f"M32({self.addr(i, ops[0])}) = c->mxcsr;"]
        if mn == "int3":
            return [f"SPILL(); rt_int3(c, 0x{i.address:X}u);"]
        return None

    def _stack(self, i, mn, op) -> list[str]:
        if mn == "pop":
            if op.size != 4:
                raise Unsupported(f"reg {i.reg_name(op.reg)}" if op.type == OP_REG else "pop16")
            if op.type == OP_REG and op.reg == ESP:
                return ["esp = M32(esp);"]
            return [f"{{ uint32_t v_ = M32(esp); esp += 4; {self.set(i, op, 'v_')} }}"]
        if op.type == OP_REG and op.reg in SELECTOR:
            return [f"esp -= 4; M16(esp) = {self.read_reg(op.reg)};"]
        if op.size != 4:
            raise Unsupported("push16")
        value = f"0x{op.imm & 0xFFFFFFFF:X}u" if op.type == OP_IMM else self.get(i, op)
        return [f"{{ uint32_t v_ = {value}; esp -= 4; M32(esp) = v_; }}"]

    def _multiply(self, i, mn, ops) -> list[str] | None:
        bits = ops[0].size * 8
        src = self.get(i, ops[0])
        pair = "eax = (uint32_t)r_; edx = (uint32_t)(r_ >> 32);"
        ax = "eax = (eax & 0xFFFF0000u) | (uint16_t)(r_);"
        if mn == "mul":
            if bits == 32:
                return [f"{{ uint64_t r_ = (uint64_t)eax * {src}; {pair} f.cf = f.of = edx != 0; }}"]
            if bits == 8:
                return [f"{{ uint32_t r_ = (uint8_t)eax * (uint32_t){src}; {ax} f.cf = f.of = (r_ >> 8) != 0; }}"]
            return None
        overflow = f"f.cf = f.of = r_ != (int{bits}_t)r_;"
        if len(ops) == 1:
            if bits == 32:
                return [f"{{ int64_t r_ = (int64_t)(int32_t)eax * (int32_t){src}; {pair} {overflow} }}"]
            if bits == 8:
                return [f"{{ int32_t r_ = (int8_t)eax * (int8_t){src}; {ax} {overflow} }}"]
            return None
        a, b = ops[-2:]
        return [f"{{ int64_t r_ = (int64_t)(int{bits}_t){self.get(i, a)} * (int{bits}_t){self.get(i, b)}; "
                f"{self.set(i, ops[0], 'r_')} {overflow} }}"]

    def _divide(self, i, mn, op) -> list[str] | None:
        src = self.get(i, op)
        if op.size == 4:
            wide = "((uint64_t)edx << 32) | eax"
            if mn == "div":
                return [f"{{ uint64_t n_ = {wide}; uint32_t d_ = {src}; eax = (uint32_t)(n_ / d_); edx = (uint32_t)(n_ % d_); }}"]
            return [f"{{ int64_t n_ = (int64_t)({wide}); int32_t d_ = (int32_t){src}; "
                    "eax = (uint32_t)(int32_t)(n_ / d_); edx = (uint32_t)(int32_t)(n_ % d_); }"]
        if op.size == 1 and mn == "idiv":
            return [f"{{ int32_t n_ = (int32_t)(int16_t)(uint16_t)eax; int32_t d_ = (int8_t){src}; "
                    "eax = (eax & 0xFFFFFF00u) | (uint8_t)(n_ / d_); eax = (eax & 0xFFFF00FFu) | ((uint32_t)(uint8_t)(n_ % d_) << 8); }"]
        return None

    def _exchange(self, i, mn, ops) -> list[str] | None:
        dst, src = ops
        t = f"uint{dst.size * 8}_t"
        if mn == "xchg" and src.type == OP_MEM:
            dst, src = src, dst
        if dst.type == OP_REG:
            if mn != "xchg":
                return None
            return [f"{{ {t} t_ = {self.get(i, dst)}; {self.set(i, dst, self.get(i, src))} {self.set(i, src, 't_')} }}"]
        at, order = f"({t} *)(MEM + {self.addr(i, dst)})", "__ATOMIC_SEQ_CST"
        value = self.get(i, src)
        if mn == "xchg":  # locked even without the prefix
            return [f"{{ {t} o_ = __atomic_exchange_n({at}, ({t}){value}, {order}); {self.set(i, src, 'o_')} }}"]
        bits = dst.size * 8
        if mn == "xadd":
            return [f"{{ {t} s_ = {value}; {t} o_ = __atomic_fetch_add({at}, s_, {order}); "
                    f"(void)add{bits}(o_, s_, &f); {self.set(i, src, 'o_')} }}"]
        acc = self.write_reg(i, {1: x86.X86_REG_AL, 2: x86.X86_REG_AX, 4: x86.X86_REG_EAX}[dst.size], "exp_")
        return [f"{{ {t} exp_ = ({t})eax; __atomic_compare_exchange_n({at}, &exp_, ({t}){value}, 0, {order}, {order}); "
                f"(void)sub{bits}(({t})eax, exp_, &f); if (!f.zf) {{ {acc} }} }}"]

    def _bit_in_memory(self, i, mn, ops) -> list[str]:
        """The bit offset is signed and may point outside the addressed dword."""
        n = self.get(i, ops[1])
        change = {"bt": [], "bts": [f"M32(w_) |= 1u << ({n} & 31);"], "btr": [f"M32(w_) &= ~(1u << ({n} & 31));"],
                  "btc": [f"M32(w_) ^= 1u << ({n} & 31);"]}[mn]
        return [f"{{ uint32_t w_ = ({self.addr(i, ops[0])} + (uint32_t)(((int32_t){n} >> 5) * 4)); "
                f"f.cf = (M32(w_) >> ({n} & 31)) & 1;", *change, "}"]

    def lift_string(self, i) -> list[str]:
        kind, bits = i.mnemonic.rsplit(" ", 1)[-1][:4], _STRING_BITS[i.mnemonic[-1]]
        if i.addr_size != 4:
            raise Unsupported("addr16")
        if any(op.type == OP_MEM and op.mem.segment not in FLAT for op in i.operands):
            raise Unsupported("segment")
        n = bits // 8
        si, di = (f"{r} += (c->df ? -{n} : {n});" for r in ("esi", "edi"))
        load = f"M{bits}(esi)"
        body = {
            "movs": f"M{bits}(edi) = {load}; {si} {di}",
            "stos": f"M{bits}(edi) = (uint{bits}_t)eax; {di}",
            "lods": f"{self.write_reg(i, {8: x86.X86_REG_AL, 16: x86.X86_REG_AX, 32: x86.X86_REG_EAX}[bits], load)} {si}",
            "scas": f"(void)sub{bits}((uint{bits}_t)eax, M{bits}(edi), &f); {di}",
            "cmps": f"(void)sub{bits}({load}, M{bits}(edi), &f); {si} {di}",
        }[kind]
        if i.prefix[0] not in (x86.X86_PREFIX_REP, x86.X86_PREFIX_REPNE):
            return [body]
        stop = ""
        if kind in ("scas", "cmps"):
            stop = " if (!f.zf) break;" if i.prefix[0] == x86.X86_PREFIX_REP else " if (f.zf) break;"
        loop = f"while (ecx) {{ {body} ecx--;{stop} }}"
        if kind == "movs" and bits == 32:  # the usual inlined memcpy
            loop = "if (!c->df) { rt_movsd(ecx, edi, esi); edi += ecx * 4; esi += ecx * 4; ecx = 0; } else " + loop
        return [loop]

    # -- x87 --
    def lift_x87(self, i, opcode: int, modrm: int) -> list[str]:
        field, st = modrm >> 3 & 7, f"ST({modrm & 7})"
        if modrm < 0xC0:
            at = self.addr(i, i.operands[0])
            text = _X87_MEMORY.get((opcode, field))
            if text is None and opcode in _X87_SOURCE:
                value = _X87_SOURCE[opcode].format(at)
                if field in _X87_ARITH:
                    text = f"ST(0) = {_X87_ARITH[field].format(a='ST(0)', b=value)};"
                else:
                    text = f"fcompare(c, ST(0), {value});" + (" fpop(c);" if field == 3 else "")
                return [text]
            return [text.format(at)] if text else self._not_implemented(i)
        text = self._x87_register(opcode, modrm, field, st)
        if text is None:
            return self._not_implemented(i)
        return [text] if text else []

    @staticmethod
    def _x87_register(opcode, modrm, field, st) -> str | None:
        flags = f"{{ double a_ = ST(0), b_ = {st}; {_COMPARE_FLOATS}"
        if opcode == 0xD8:
            if field in _X87_ARITH:
                return f"ST(0) = {_X87_ARITH[field].format(a='ST(0)', b=st)};"
            return f"fcompare(c, ST(0), {st});" + (" fpop(c);" if field == 3 else "")
        if opcode in (0xDC, 0xDE) and field in _X87_ARITH:
            # Here ST(i) is the destination, and the encodings of sub/subr and div/divr are swapped.
            form = _X87_ARITH[field ^ 1 if field >= 4 else field]
            return f"{st} = {form.format(a=st, b='ST(0)')};" + (" fpop(c);" if opcode == 0xDE else "")
        if opcode == 0xD9:
            if field == 0:
                return f"{{ double v_ = {st}; fpush(c, v_); }}"
            if field == 1:
                return f"{{ double v_ = ST(0); ST(0) = {st}; {st} = v_; }}"
            return _X87_D9.get(modrm)
        if opcode in FCMOV and field < 4:
            return f"if ({_CONDITION[FCMOV[opcode][field]]}) ST(0) = {st};"
        if (opcode, modrm) in ((0xDA, 0xE9), (0xDE, 0xD9)):
            return "fcompare(c, ST(0), ST(1)); fpop(c); fpop(c);"
        if opcode == 0xDB:
            if modrm == 0xE2:
                return "c->c0 = c->c1 = c->c2 = c->c3 = 0;"
            if modrm == 0xE3:
                return "c->top = 0; c->fpu_cw = 0x37F; c->c0 = c->c1 = c->c2 = c->c3 = 0;"
            return f"{flags} }}" if field in (5, 6) else None
        if opcode == 0xDD:
            return {0: "", 2: f"{st} = ST(0);", 3: f"{st} = ST(0); fpop(c);", 4: f"fcompare(c, ST(0), {st});",
                    5: f"fcompare(c, ST(0), {st}); fpop(c);"}.get(field)
        if opcode == 0xDF:
            if modrm == 0xE0:
                return "eax = (eax & 0xFFFF0000u) | (uint16_t)(fstatus(c));"
            return "fpop(c);" if field == 0 else f"{flags} fpop(c); }}" if field in (5, 6) else None
        return None

    # -- MMX --
    def lift_mmx(self, i) -> list[str]:
        mn, ops = i.mnemonic, i.operands
        reg = lambda op: f"c->mm[{op.reg - _MM0}]"
        dst = ops[0]
        if mn == "movd":
            if is_mmx(dst):
                return [f"{reg(dst)} = (uint64_t){self.get(i, ops[1])};"]
            return [self.set(i, dst, f"(uint32_t){reg(ops[1])}")]
        if mn == "movq" and dst.type == OP_MEM or mn == "movntq":
            return [f"M64({self.addr(i, dst)}) = {reg(ops[1])};"]
        if mn == "cvtpi2ps" and is_mmx(ops[1]):
            x = self.xmm(i, dst)
            return [f"{{ uint64_t s_ = {reg(ops[1])}; {x}.f[0] = (float)(int32_t)(uint32_t)s_; "
                    f"{x}.f[1] = (float)(int32_t)(uint32_t)(s_ >> 32); }}"]
        if mn in ("cvttps2pi", "cvtps2pi"):
            if is_xmm(ops[1]):
                lanes = [f"{self.xmm(i, ops[1])}.f[{k}]" for k in (0, 1)]
            else:
                at = self.addr(i, ops[1])
                lanes = [f"MF32({at})", f"MF32({at} + 4)"]
            cast = "(float)({})" if mn == "cvttps2pi" else "nearbyintf({})"
            lo, hi = (f"(uint64_t)(uint32_t)cvt_f2i({cast.format(v)})" for v in lanes)
            return [f"{reg(dst)} = {lo} | {hi} << 32;"]
        if not is_mmx(dst) or len(ops) != 2:
            return self._not_implemented(i)
        src = ops[1]
        value = reg(src) if is_mmx(src) else f"(uint64_t){src.imm & 0xFF}u" if src.type == OP_IMM else f"M64({self.addr(i, src)})"
        if mn == "movq":
            return [f"{reg(dst)} = {value};"]
        if mn in ("pand", "por", "pxor"):
            return [f"{reg(dst)} {_WHOLE_LOGIC[mn]} {value};"]
        if mn == "pandn":
            return [f"{reg(dst)} = ~{reg(dst)} & {value};"]
        if mn in _MMX_HELPERS:
            return [f"{reg(dst)} = x86_{mn}({reg(dst)}, {value});"]
        return self._not_implemented(i)

    # -- SSE --
    def lift_sse(self, i) -> list[str]:
        mn, ops = i.mnemonic, i.operands
        for form in (self._sse_move, self._sse_float, self._sse_convert, self._sse_integer, self._sse_shuffle):
            lines = form(i, mn, ops)
            if lines is not None:
                return lines
        return self._not_implemented(i)

    def _sse_move(self, i, mn, ops) -> list[str] | None:
        dst, src = ops[0], ops[1]
        store = dst.type == OP_MEM
        if mn in _WHOLE_MOVES:
            if store:
                return [f"memcpy(MEM + {self.addr(i, dst)}, &{self.xmm(i, src)}, 16);"]
            return [f"{self.xmm(i, dst)} = {self._xmm_whole(i, src)};"]
        if mn == "movss" or mn == "movsd" and len(ops) == 2:
            lane, mem = ("u", "M32") if mn == "movss" else ("q", "M64")
            if store:
                return [f"{mem}({self.addr(i, dst)}) = {self.xmm(i, src)}.{lane}[0];"]
            x = self.xmm(i, dst)
            if is_xmm(src):  # register to register keeps the upper lanes
                return [f"{x}.{lane}[0] = {self.xmm(i, src)}.{lane}[0];"]
            clear = f"{x}.u[1] = {x}.u[2] = {x}.u[3] = 0;" if mn == "movss" else f"{x}.q[1] = 0;"
            return [f"{x}.{lane}[0] = {mem}({self.addr(i, src)}); {clear}"]
        if mn == "movd":
            if not is_xmm(dst):
                return [self.set(i, dst, f"{self.xmm(i, src)}.u[0]")]
            x = self.xmm(i, dst)
            return [f"{x}.u[0] = {self.get(i, src)}; {x}.u[1] = {x}.u[2] = {x}.u[3] = 0;"]
        if mn == "movq":
            if store:
                return [f"M64({self.addr(i, dst)}) = {self.xmm(i, src)}.q[0];"]
            x = self.xmm(i, dst)
            low = f"{self.xmm(i, src)}.q[0]" if is_xmm(src) else f"M64({self.addr(i, src)})"
            return [f"{x}.q[0] = {low}; {x}.q[1] = 0;"]
        if mn in ("movlps", "movlpd", "movhps", "movhpd"):
            half = 0 if mn[3] == "l" else 1
            if store:
                return [f"M64({self.addr(i, dst)}) = {self.xmm(i, src)}.q[{half}];"]
            return [f"{self.xmm(i, dst)}.q[{half}] = M64({self.addr(i, src)});"]
        if mn in ("movhlps", "movlhps"):
            to, of = (0, 1) if mn == "movhlps" else (1, 0)
            return [f"{{ Xmm s_ = {self.xmm(i, src)}; {self.xmm(i, dst)}.q[{to}] = s_.q[{of}]; }}"]
        return None

    @staticmethod
    def _each(lanes: int, body: str) -> str:
        return f"for (int k_ = 0; k_ < {lanes}; k_++) {body}"

    def _sse_float(self, i, mn, ops) -> list[str] | None:
        if mn in ("comiss", "ucomiss", "comisd", "ucomisd"):
            kind = _FLOAT_KIND[mn[-2:]]
            return [f"{{ {kind[2]} a_ = {self._xmm_scalar(i, ops[0], kind)}, b_ = {self._xmm_scalar(i, ops[1], kind)}; "
                    f"{_COMPARE_FLOATS} }}"]
        if mn in _FLOAT_UNARY:
            kind, x = _FLOAT_KIND[mn[-2:]], self.xmm(i, ops[0])
            if kind[1] == 1:
                return [f"{x}.{kind[0]}[0] = {_FLOAT_UNARY[mn].format(self._xmm_scalar(i, ops[1], kind))};"]
            loop = self._each(kind[1], f"{x}.{kind[0]}[k_] = {_FLOAT_UNARY[mn].format(f's_.{kind[0]}[k_]')};")
            return [f"{{ Xmm s_ = {self._xmm_whole(i, ops[1])}; {loop} }}"]
        base, kind = mn[:-2], _FLOAT_KIND.get(mn[-2:])
        if kind is None:
            return None
        member, lanes, ctype = kind
        if base in _FLOAT_ARITH:
            x, sign = self.xmm(i, ops[0]), _FLOAT_ARITH[base]
            if lanes == 1:
                return [f"{x}.{member}[0] = {x}.{member}[0] {sign} {self._xmm_scalar(i, ops[1], kind)};"]
            loop = self._each(lanes, f"{x}.{member}[k_] {sign}= s_.{member}[k_];")
            return [f"{{ Xmm s_ = {self._xmm_whole(i, ops[1])}; {loop} }}"]
        if base in _FLOAT_PICK and kind is not _SD:
            x = f"{self.xmm(i, ops[0])}.{member}[k_]"
            loop = self._each(lanes, f"{x} = {x} {_FLOAT_PICK[base]} s_.{member}[k_] ? {x} : s_.{member}[k_];")
            return [f"{{ Xmm s_ = {self._xmm_lanes(i, ops[1], kind)}; {loop} }}"]
        if base.startswith("cmp"):
            name = base[3:] or _PREDICATE_BY_IMM[ops[2].imm & 7]
            if name not in _PREDICATE:
                return None
            x = self.xmm(i, ops[0])
            result, ones = ("u", "~0u") if ctype == "float" else ("q", "~0ull")
            loop = self._each(lanes, f"{{ {ctype} a_ = {x}.{member}[k_], b_ = s_.{member}[k_]; "
                                     f"{x}.{result}[k_] = ({_PREDICATE[name]}) ? {ones} : 0; }}")
            return [f"{{ Xmm s_ = {self._xmm_lanes(i, ops[1], kind)}; {loop} }}"]
        return None

    def _sse_convert(self, i, mn, ops) -> list[str] | None:
        dst, src = ops[0], ops[1]
        if mn in ("cvtsi2ss", "cvtsi2sd"):
            member, _n, ctype = _FLOAT_KIND[mn[-2:]]
            return [f"{self.xmm(i, dst)}.{member}[0] = ({ctype})(int32_t){self.get(i, src)};"]
        to_int = {"cvttss2si": (_SS, "cvt_f2i(truncf({}))"), "cvtss2si": (_SS, "cvt_f2i(nearbyintf({}))"),
                  "cvttsd2si": (_SD, "cvt_d2i(trunc({}))"), "cvtsd2si": (_SD, "cvt_d2i(nearbyint({}))")}.get(mn)
        if to_int:
            return [self.set(i, dst, "(uint32_t)" + to_int[1].format(self._xmm_scalar(i, src, to_int[0])))]
        lanes = {"cvtdq2ps": ("f", "(float)s_.i[k_]"), "cvtps2dq": ("i", "cvt_f2i(nearbyintf(s_.f[k_]))"),
                 "cvttps2dq": ("i", "cvt_f2i(truncf(s_.f[k_]))")}.get(mn)
        if lanes:
            loop = self._each(4, f"{self.xmm(i, dst)}.{lanes[0]}[k_] = {lanes[1]};")
            return [f"{{ Xmm s_ = {self._xmm_whole(i, src)}; {loop} }}"]
        if mn == "cvtdq2pd" and is_xmm(src):
            x = self.xmm(i, dst)
            return [f"{{ Xmm s_ = {self.xmm(i, src)}; {x}.d[0] = s_.i[0]; {x}.d[1] = s_.i[1]; }}"]
        return None

    def _sse_integer(self, i, mn, ops) -> list[str] | None:
        dst, src = ops[0], ops[1]
        if mn == "pmovmskb":
            bits = f"m_ |= (uint32_t)({self.xmm(i, src)}.b[k_] >> 7) << k_;"
            return [self.set(i, dst, f"({{ uint32_t m_ = 0; {self._each(16, bits)} m_; }})")]
        if mn == "movmskps":
            bits = " | ".join(f"({self.xmm(i, src)}.u[{k}] >> 31)" + (f" << {k}" if k else "") for k in range(4))
            return [self.set(i, dst, bits)]
        if mn == "pextrw":
            return [self.set(i, dst, f"{self.xmm(i, src)}.w[{ops[2].imm & 7}]")]
        if not is_xmm(dst):
            return None
        x = self.xmm(i, dst)
        if mn == "pinsrw":
            return [f"{x}.w[{ops[2].imm & 7}] = (uint16_t){self.get(i, src, 16 if src.type == OP_MEM else None)};"]
        if mn in _INT_SHIFT:
            return self._sse_shift(i, x, src, *_INT_SHIFT[mn])
        if src.type == OP_IMM:
            return None
        take = f"Xmm s_ = {self._xmm_whole(i, src)};"
        if mn in _WHOLE_LOGIC:
            return [f"{{ {take} " + " ".join(f"{x}.q[{k}] {_WHOLE_LOGIC[mn]} s_.q[{k}];" for k in (0, 1)) + " }"]
        if mn in _WHOLE_ANDNOT:
            return [f"{{ {take} " + " ".join(f"{x}.q[{k}] = ~{x}.q[{k}] & s_.q[{k}];" for k in (0, 1)) + " }"]
        if mn in _INT_ADDSUB:
            sign, (member, n) = _INT_ADDSUB[mn][0], _LANE[_INT_ADDSUB[mn][1]]
            return [f"{{ {take} {self._each(n, f'{x}.{member}[k_] {sign} s_.{member}[k_];')} }}"]
        if mn in ("pcmpeqb", "pcmpeqw", "pcmpeqd"):
            (member, n), ones = _LANE[mn[-1]], _LANE_ONES[mn[-1]]
            return [f"{{ {take} {self._each(n, f'{x}.{member}[k_] = {x}.{member}[k_] == s_.{member}[k_] ? {ones} : 0;')} }}"]
        if mn in ("pmaxsw", "pminsw"):
            sign = ">" if mn == "pmaxsw" else "<"
            return [f"{{ {take} {self._each(8, f'if ((int16_t)s_.w[k_] {sign} (int16_t){x}.w[k_]) {x}.w[k_] = s_.w[k_];')} }}"]
        if mn == "pmullw":
            return [f"{{ {take} {self._each(8, f'{x}.w[k_] = (uint16_t)((int16_t){x}.w[k_] * (int16_t)s_.w[k_]);')} }}"]
        both = f"Xmm d_ = {x}, s_ = {self._xmm_whole(i, src)};"
        if mn == "packssdw":
            pick = "int32_t v_ = k_ < 4 ? d_.i[k_] : s_.i[k_ - 4];"
            keep = f"{x}.w[k_] = (uint16_t)(int16_t)(v_ > 32767 ? 32767 : v_ < -32768 ? -32768 : v_);"
            return [f"{{ {both} {self._each(8, f'{{ {pick} {keep} }}')} }}"]
        if mn == "packuswb":
            pick = "int16_t v_ = (int16_t)(k_ < 8 ? d_.w[k_] : s_.w[k_ - 8]);"
            keep = f"{x}.b[k_] = (uint8_t)(v_ > 255 ? 255 : v_ < 0 ? 0 : v_);"
            return [f"{{ {both} {self._each(16, f'{{ {pick} {keep} }}')} }}"]
        if mn in _INTERLEAVE:
            size, high = _INTERLEAVE[mn]
            member, n = _LANE[size][0], _LANE[size][1] // 2
            at = n if high else 0
            pair = f"{x}.{member}[2 * k_] = d_.{member}[{at} + k_]; {x}.{member}[2 * k_ + 1] = s_.{member}[{at} + k_];"
            return [f"{{ {both} {self._each(n, f'{{ {pair} }}')} }}"]
        return None

    def _sse_shift(self, i, x, src, how, size) -> list[str]:
        member, lanes = _LANE[size]
        bits = 128 // lanes
        if src.type == OP_IMM:
            n = src.imm & 0xFF
            if size == "q":
                if n > 63:
                    return [f"{x}.q[0] = 0; {x}.q[1] = 0;"]
                return [f"{x}.q[0] {how}= {n}; {x}.q[1] {how}= {n};"]
            count = str(n)
        else:
            amount = f"{self._xmm_whole(i, src)}.q[0]"
            count = f"({amount} > 64 ? 64 : (int){amount})"  # saturate before narrowing: the count is 64 bits wide
        lane = f"{x}.{member}[k_]"
        if how == "sar":  # counts past the width fill with the sign bit
            loop = self._each(lanes, f"{lane} = (uint{bits}_t)((int{bits}_t){lane} >> n_);")
            return [f"{{ int n_ = {count}; if (n_ > {bits - 1}) n_ = {bits - 1}; {loop} }}"]
        return [f"{{ int n_ = {count}; {self._each(lanes, f'{lane} = n_ >= {bits} ? 0 : {lane} {how} n_;')} }}"]

    def _sse_shuffle(self, i, mn, ops) -> list[str] | None:
        if not is_xmm(ops[0]) or ops[1].type == OP_IMM:
            return None
        x, src = self.xmm(i, ops[0]), self._xmm_whole(i, ops[1])
        both, take = f"Xmm d_ = {x}, s_ = {src};", f"Xmm s_ = {src};"
        if mn in ("shufps", "pshufd"):
            pick = [ops[2].imm >> 2 * k & 3 for k in range(4)]
            old = "d_" if mn == "shufps" else "s_"
            body = " ".join(f"{x}.u[{k}] = {old if k < 2 else 's_'}.u[{p}];" for k, p in enumerate(pick))
            return [f"{{ {both if mn == 'shufps' else take} {body} }}"]
        if mn == "shufpd":
            return [f"{{ {both} {x}.q[0] = d_.q[{ops[2].imm & 1}]; {x}.q[1] = s_.q[{ops[2].imm >> 1 & 1}]; }}"]
        if mn in ("unpcklps", "unpckhps"):
            k = 0 if mn == "unpcklps" else 2
            return [f"{{ {both} {x}.u[0] = d_.u[{k}]; {x}.u[1] = s_.u[{k}]; {x}.u[2] = d_.u[{k + 1}]; {x}.u[3] = s_.u[{k + 1}]; }}"]
        if mn == "unpcklpd":
            return [f"{{ {take} {x}.q[1] = s_.q[0]; }}"]
        if mn == "unpckhpd":
            return [f"{{ {take} {x}.q[0] = {x}.q[1]; {x}.q[1] = s_.q[1]; }}"]
        return None

    # -- the function --
    def emit(self) -> list[str]:
        code = {lo: self.image.decode(lo, hi) for lo, hi in self.blocks}
        opening = [f"{i.mnemonic} {i.op_str}" for i in code[self.start][:3]]
        if opening[:1] == ["mov edi, edi"]:  # room for a hot patch, in the CRT and in system libraries
            del opening[0]
        self.has_frame = opening[:2] == ["push ebp", "mov ebp, esp"]
        body = []
        for at, (lo, hi) in enumerate(self.blocks):
            body.append(f"L_{lo:X}:")
            insns = code[lo]
            for i in insns:
                after = i.address + i.size
                lines = self.branch(i, after) if ends_block(i) else self.lift(i)
                body += ["    " + line for line in lines]
            # A block that ends in a call and has no block behind it: the call never returns. The one exception is
            # data decoded as code, where blocks overlap. That never runs, and a goto would change its PGO hash.
            adjacent = at + 1 < len(self.blocks) and self.blocks[at + 1][0] == hi
            if not adjacent and not (insns and ends_block(insns[-1])):
                body.append("    " + self.goto(insns[-1].address + insns[-1].size if insns else hi))
        if self.blocks[0][0] != self.start:
            body.insert(0, f"    goto L_{self.start:X};")
        if self.dispatches:
            cases = " ".join(f"case 0x{lo:X}u: goto L_{lo:X};" for lo, _hi in self.blocks)
            body += ["L_dispatch:", f"    switch (jt_) {{ {cases} default: SPILL(); rt_call(c, jt_); return; }}"]
        name = f"f_{self.start:X}" + ("_guest" if self.start in self.host_overrides else "")
        registers = ", ".join(f"{r} = c->r[{k}]" for k, r in enumerate(GPR))
        return [f"void {name}(CPU *c) {{", f"    uint32_t {registers};", "    Flags f = {0};", "    uint32_t jt_ = 0;",
                "    (void)f; (void)jt_;", *body, "}"]


def write_if_changed(path, text: str) -> None:
    """Keeps the timestamp of unchanged files, so that only changed chunks are compiled again."""
    data = text.encode("utf-8")
    try:
        with open(path, "rb") as fh:
            if fh.read().replace(b"\r\n", b"\n") == data:
                return
    except FileNotFoundError:
        pass
    with open(path, "w", encoding="utf-8") as fh:
        fh.write(text)
