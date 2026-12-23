"""What each guest function does to registers, proved from its own instructions and its callees.

The lifter keeps guest registers in C locals and copies all of them to and from `CPU` around every call.
Most of those copies carry values nobody reads. This module computes, for the whole program at once:

  ret_n[F]   F always returns with esp = esp at entry + 4 + n (None: not proved)
  keep[F]    the registers among ebx, ebp, esi, edi that F returns unchanged
  gen[F]     registers F may read before writing them (its register inputs)
  through[F] registers for which some path through F writes nothing
  live_before[site], live_out[F]   registers whose value still matters at a call and at a return

`ret_n` and `keep` are a greatest fixpoint: start from "every function is well behaved", drop every claim that
some path contradicts, and repeat until the remaining claims prove each other. The rest is ordinary
interprocedural liveness (least fixpoint). Calls through pointers follow the x86 calling conventions: they may
read eax, ecx and edx, return in eax and edx (or x87), and keep ebx, ebp, esi and edi.

Calls through pointers are also taken to pass nothing in xmm registers. MSVC does pass __m128 that way, so this is a
property of this game, not of the convention. build() reports code that reads xmm right after such a call ("pointer
calls with an xmm result"): in ffxiiiimg.exe the only two are junk bytes whose call target lies outside the image.
None of the functions with xmm inputs has its address stored in data or in an instruction, apart from numbers that
happen to match and the CRT's test for SSE2, which ignores the value.

Assumed, and checked at run time by the FF13_ABI_CHECK build:
  - a store through a pointer that is not provably stack-relative does not overwrite a saved register;
  - a function called through a pointer keeps ebx, ebp, esi and edi;
  - where a call through a pointer removed an unknown number of arguments, a following `ret` still returns to the
    function's caller, so esp there is its value at entry;
  - the CRT helpers in CRT_FACTS do what their names say.
"""
from __future__ import annotations

from collections import defaultdict

from capstone import x86

EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI = range(8)
REGS = ("eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi")
SAVED = (EBX, EBP, ESI, EDI)
SAVED_MASK = sum(1 << r for r in SAVED)
VOLATILE = 1 << EAX | 1 << ECX | 1 << EDX
XMM_SHIFT = 8  # four bits per xmm register, one per 32-bit lane
XMM_MASK = 0xFFFFFFFF << XMM_SHIFT
# Registers the liveness part tracks. The others are always copied.
TRACKED = VOLATILE | XMM_MASK

_PARENT: dict[int, tuple[int, bool]] = {}  # capstone id -> (register index, writes the whole register)
for _i, _names in enumerate(
    (("EAX", "AX", "AL", "AH"), ("ECX", "CX", "CL", "CH"), ("EDX", "DX", "DL", "DH"), ("EBX", "BX", "BL", "BH"),
     ("ESP", "SP"), ("EBP", "BP"), ("ESI", "SI"), ("EDI", "DI"))
):
    for _k, _n in enumerate(_names):
        _PARENT[getattr(x86, "X86_REG_" + _n)] = (_i, _k == 0)
_XMM = {getattr(x86, f"X86_REG_XMM{_i}"): _i for _i in range(8)}
_ZERO_IDIOM = {"xor", "sub", "xorps", "xorpd", "pxor"}


def xmm_bits(k, lanes=0xF):
    return lanes << (XMM_SHIFT + 4 * k)


# MSVC 9.0 CRT helpers of ffxiiiimg.exe whose bodies this analysis cannot follow (jump tables into copy loops,
# frames built in the caller, a path that never returns). Value: (ret_n, keep, gen, through).
CRT_FACTS = {
    0x0100DD36: (0, SAVED_MASK, 1 << ECX, TRACKED),               # __security_check_cookie: returns or never returns
    0x0100F9D0: (0, SAVED_MASK, VOLATILE, XMM_MASK),              # memcpy (host override)
    0x01010CE0: (0, SAVED_MASK, VOLATILE, XMM_MASK),              # memmove (host override)
    0x01016A55: (0, SAVED_MASK, VOLATILE, TRACKED),               # _invalid_parameter: jumps to a cdecl handler
    0x0101692D: (0, SAVED_MASK, VOLATILE, TRACKED),               # _invoke_watson: ends the process
    0x01016D02: (0, SAVED_MASK, VOLATILE, TRACKED),               # abort: raise(SIGABRT), then _exit(3)
}
# Direct3D proxy methods replaced by runtime/loader/xrc_bvh_simd_overrides.c (XRC_DEFINE_PROXY): stdcall, so the
# argument bytes they remove are fixed. The guest bodies end in `jmp eax`, which hides the number.
HOST_RET_N = {0x00EC2890: 16, 0x00EC25F0: 16, 0x00EC2950: 12, 0x00EC29B0: 16, 0x00EC24D0: 12, 0x00EC3370: 20,
              0x00EC3230: 12}
# From here on the image is the static CRT. Its math routines take scalars in xmm0/xmm1 and copy the unused upper
# lanes along; those lanes are not inputs.
CRT_START = 0x0100D000
UPPER_LANES = 0xCCCCCCCC << XMM_SHIFT
NORETURN_IMPORTS = {"ExitProcess", "ExitThread", "FreeLibraryAndExitThread"}
SEH_EPILOG = {0x0101A2C1}  # __SEH_epilog4: restores ebx, ebp, esi, edi and esp to their values at function entry

# Instruction kinds of the compact form: (kind, a, b, c, reads, writes)
NOP, PUSH, POP, MOV, LEA, ADDI, STORE, LOAD, LEAVE, CALL, ICALL, SETJMP = range(12)


# Lanes an instruction reads from its xmm source. Everything not listed reads and writes whole registers.
_LANE0 = {"movss", "movd", "addss", "subss", "mulss", "divss", "minss", "maxss", "sqrtss", "rcpss", "rsqrtss", "comiss",
          "ucomiss", "cmpss", "cvtss2sd", "cvtss2si", "cvttss2si", "cvtsi2ss",
          "cvtps2pd"}  # cvtps2pd: MSVC's scalar float -> double, after `movss x, y` left a stale lane 1
_LANE01 = {"movsd", "movq", "movlps", "movlpd", "addsd", "subsd", "mulsd", "divsd", "minsd", "maxsd", "sqrtsd", "comisd",
           "ucomisd", "cmpsd", "cvtsd2ss", "cvtsd2si", "cvttsd2si", "cvtsi2sd", "cvtpd2ps", "cvtdq2pd", "movlhps",
           "unpcklps", "unpcklpd"}
_LANE23 = {"movhps", "movhpd", "movhlps", "unpckhps", "unpckhpd"}
_UNARY = {"sqrtss", "rcpss", "rsqrtss", "cvtss2sd", "cvtsi2ss", "sqrtsd", "cvtsd2ss", "cvtsi2sd", "movss", "movsd", "movd",
          "movq", "movlps", "movlpd", "movhps", "movhpd", "movhlps", "movlhps", "movaps", "movups", "movapd", "movupd",
          "movdqa", "movdqu", "sqrtps", "rcpps", "rsqrtps", "cvtdq2ps", "cvtps2dq", "cvttps2dq", "cvtps2pd", "cvtdq2pd",
          "cvtpd2ps", "pshufd", "pshuflw", "pshufhw"}
_LANES_WRITTEN = {"movlps": 0x3, "movlpd": 0x3, "movhlps": 0x3, "movhps": 0xC, "movhpd": 0xC, "movlhps": 0xC,
                  "cvtss2sd": 0x3, "cvtsd2ss": 0x1, "cvtps2pd": 0xF, "cvtpd2ps": 0xF, "cvtdq2pd": 0xF, "movq": 0xF, "unpcklps": 0xF,
                  "unpcklpd": 0xF, "unpckhps": 0xF, "unpckhpd": 0xF}
_COMPARE = {"comiss", "ucomiss", "comisd", "ucomisd"}


def _sse(i):
    """(lanes read, lanes written) as register masks, for the xmm operands of `i`."""
    mn, ops = i.mnemonic, i.operands
    if not any(op.type == x86.X86_OP_REG and op.reg in _XMM for op in ops):
        return 0, 0
    d = _XMM.get(ops[0].reg) if ops[0].type == x86.X86_OP_REG else None
    s = _XMM.get(ops[1].reg) if len(ops) > 1 and ops[1].type == x86.X86_OP_REG else None
    if mn in _ZERO_IDIOM and d is not None and d == s:
        return 0, xmm_bits(d)
    src = 0x1 if mn in _LANE0 else 0x3 if mn in _LANE01 else 0xC if mn in _LANE23 else 0xF
    old = 0 if mn in _UNARY else src
    if mn in _LANES_WRITTEN:
        new = _LANES_WRITTEN[mn]
    elif mn in ("movss", "movsd", "movd"):
        new = 0xF if s is None else src  # a register source merges into the old upper lanes
    elif mn in _COMPARE:
        new = 0
    else:
        new = src
    if mn.startswith("pinsr"):
        old = 0xF
    elif mn in ("shufps", "pshufd"):
        sel = [ops[2].imm >> k & 3 for k in (0, 2, 4, 6)]
        old = 0 if mn == "pshufd" else 1 << sel[0] | 1 << sel[1]
        src = 1 << sel[2] | 1 << sel[3] | (1 << sel[0] | 1 << sel[1] if mn == "pshufd" else 0)
        new = 0xF
    reads = xmm_bits(s, src) if s is not None else 0
    writes = 0
    if d is not None:
        reads |= xmm_bits(d, old)
        writes = xmm_bits(d, new)
    return reads, writes


_LOW = 0x11111111 << XMM_SHIFT


def crossing(mask):
    """Registers that carry a value across a call. A vector or scalar argument or result always uses lane 0; upper
    lanes alone are leftovers that a scalar instruction merges and nothing reads."""
    low = mask & _LOW
    return mask & (VOLATILE | low | low << 1 | low << 2 | low << 3)


def _access(i):
    """(read mask, fully written mask, touched mask) over the tracked registers."""
    rd, wr = i.regs_access()
    reads = full = touched = 0
    for r in rd:
        p = _PARENT.get(r)
        if p:
            reads |= 1 << p[0]
    for r in wr:
        p = _PARENT.get(r)
        if p:
            touched |= 1 << p[0]
            if p[1]:
                full |= 1 << p[0]
            else:
                reads |= 1 << p[0]  # a partial write keeps the other bits
    ops = i.operands
    if i.mnemonic in _ZERO_IDIOM and len(ops) == 2 and ops[0].type == ops[1].type == x86.X86_OP_REG and \
            ops[0].reg == ops[1].reg:
        p = _PARENT.get(ops[0].reg)
        if p and p[1]:
            reads &= ~(1 << p[0])
    if i.mnemonic.startswith(("cmov", "rep", "loop")):
        reads |= touched  # may leave the old value in place
    xr, xw = _sse(i)
    return reads | xr, full | xw, touched


def _reg(op):
    p = _PARENT.get(op.reg) if op.type == x86.X86_OP_REG else None
    return p[0] if p and p[1] and p[0] < 8 else None


def _base_disp(i, op):
    """(base register, displacement) of a plain [reg + disp] operand, else None."""
    m = op.mem
    if m.index or not m.base or (m.segment and i.reg_name(m.segment) not in ("ds", "ss", "es", "cs")):
        return None
    p = _PARENT.get(m.base)
    if not p or not p[1]:
        return None
    d = m.disp & 0xFFFFFFFF
    return p[0], d - (1 << 32) if d & 0x80000000 else d


def compact(i):
    """One non-terminator instruction or call -> (kind, a, b, c, reads, writes, touched)."""
    reads, writes, touched = _access(i)
    mn, ops = i.mnemonic, i.operands
    rw = (reads, writes, touched)
    if mn == "push" and i.size and ops[0].size == 4:
        return (PUSH, _reg(ops[0]), None, None, *rw)
    if mn == "pop" and ops[0].size == 4:
        return (POP, _reg(ops[0]), None, None, *rw)
    if mn == "leave":
        return (LEAVE, None, None, None, *rw)
    if mn == "mov" and len(ops) == 2 and ops[0].size == 4:
        d, s = _reg(ops[0]), _reg(ops[1])
        if d is not None and s is not None:
            return (MOV, d, s, None, *rw)
        if ops[0].type == x86.X86_OP_MEM:
            bd = _base_disp(i, ops[0])
            if bd:
                return (STORE, bd, 4, s, *rw)
        elif d is not None and ops[1].type == x86.X86_OP_MEM:
            bd = _base_disp(i, ops[1])
            if bd:
                return (LOAD, d, bd, None, *rw)
    if mn == "lea" and _reg(ops[0]) is not None:
        bd = _base_disp(i, ops[1])
        if bd:
            return (LEA, _reg(ops[0]), bd, None, *rw)
    if mn in ("add", "sub") and _reg(ops[0]) is not None and ops[1].type == x86.X86_OP_IMM:
        v = ops[1].imm & 0xFFFFFFFF
        v = v - (1 << 32) if v & 0x80000000 else v
        return (ADDI, _reg(ops[0]), v if mn == "add" else -v, None, *rw)
    for op in ops:
        if op.type == x86.X86_OP_MEM and (op.access & 2 or mn.startswith(("fst", "fist"))):
            bd = _base_disp(i, op)
            if bd:
                return (STORE, bd, op.size, None, *rw)
    return (NOP, None, None, None, *rw)


class Plan:
    def __init__(self):
        self.ret_n: dict[int, int | None] = {}
        self.keep: dict[int, int] = {}
        self.gen: dict[int, int] = {}
        self.through: dict[int, int] = {}
        self.live_out: dict[int, int] = {}
        self.live_before: dict[int, int] = {}  # by return address of the call
        self.setjmp: set[int] = set()
        self.stats: dict[str, int] = {}


class Program:
    """Compact form of every function: blocks of instructions plus their exits.

    An exit is ("ret", n), ("tail", target), ("itail",) for a jump through a pointer, or ("goto", block start).
    A block without exits ends in a call that never returns.
    """

    def __init__(self, funcs, decode_block, is_term, import_via, jump_tables, byte_at):
        self._byte = byte_at
        self.funcs = funcs
        self._decode = decode_block
        self._is_term = is_term
        self._import = import_via
        self._tables = jump_tables
        self.body: dict[int, dict[int, tuple[list, list]]] = {}
        self._cache: dict[tuple[int, int], tuple[list, tuple]] = {}

    def _block(self, a, b):
        r = self._cache.get((a, b))
        if r is None:
            insns = self._decode(a, b)
            code, exits = [], []
            for i in insns:
                nxt = i.address + i.size
                last = i is insns[-1]
                if not self._is_term(i):
                    code.append(compact(i))
                    if last:
                        exits.append(("goto", nxt))
                    continue
                mn, op = i.mnemonic, i.operands[0] if i.operands else None
                if mn == "call":
                    reads, writes, touched = _access(i)
                    direct = op.type == x86.X86_OP_IMM
                    slot = (op.imm if direct else op.mem.disp) & 0xFFFFFFFF
                    plain = direct or (op.type == x86.X86_OP_MEM and not op.mem.base and not op.mem.index)
                    name = (self._import(slot) if plain else "") or ""
                    if name.endswith("!_setjmp3"):
                        kind, tgt = SETJMP, None
                    elif direct:
                        kind, tgt = CALL, slot
                    else:
                        kind, tgt = ICALL, None
                    code.append((kind, tgt, nxt, None, reads, writes, touched))
                    # The compiler puts int3 or the next function after a call it knows never returns.
                    if last and self._byte(nxt) != 0xCC and name.split("!")[-1] not in NORETURN_IMPORTS:
                        exits.append(("goto", nxt))
                elif x86.X86_GRP_RET in i.groups:
                    exits.append(("ret", op.imm if op else 0))
                elif mn == "jmp":
                    if op.type == x86.X86_OP_IMM:
                        exits.append(("goto", op.imm & 0xFFFFFFFF))
                    else:
                        # the registers the jump target expression reads
                        code.append((NOP, None, None, None, *_access(i)))
                        if i.address in self._tables:
                            exits += [("goto", t) for t in self._tables[i.address]]
                        else:
                            exits.append(("itail",))
                else:  # conditional branch, loop, jecxz
                    if mn in ("loop", "jecxz"):
                        code.append((NOP, None, None, None, 1 << ECX, 0, 1 << ECX if mn == "loop" else 0))
                    exits.append(("goto", op.imm & 0xFFFFFFFF))
                    exits.append(("goto", nxt))
            self._reserve(code)
            r = self._cache[(a, b)] = (code, exits)
        return r

    @staticmethod
    def _reserve(code):
        """`push ecx; fstp dword [esp]` only makes room for an argument: the pushed value is never read."""
        for at, ins in enumerate(code):
            if ins[0] != PUSH or ins[1] not in (EAX, ECX, EDX):
                continue
            for nxt in code[at + 1:at + 12]:
                if nxt[0] == STORE and nxt[1] == (ESP, 0) and nxt[2] >= 4:
                    code[at] = (*ins[:4], ins[4] & ~(1 << ins[1]), *ins[5:])
                    break
                if nxt[0] in (PUSH, POP, LEAVE, CALL, ICALL, SETJMP) or nxt[4] >> ESP & 1 or nxt[6] >> ESP & 1:
                    break

    def load(self, fa):
        starts = {a for a, _ in self.funcs[fa]}
        body = {}
        for a, b in self.funcs[fa]:
            code, exits = self._block(a, b)
            body[a] = (code, [e if e[0] != "goto" or e[1] in starts else ("tail", e[1]) for e in exits])
        self.body[fa] = body


# ---- esp balance and callee-saved registers -------------------------------------------------------------------
# A register value is None (unknown), ("s", k) = entry esp + k, or ("i", r) = r's value at entry. esp is LOST after
# a call that removed an unknown number of arguments: unknown, but still a well-formed stack.
LOST = ("lost", 0)


def _to_ret(code, at):
    """How far esp moves from instruction `at` to the end of a block, or None if that is not certain."""
    d = 0
    for kind, p, q, _s, _rd, _wr, touched in code[at:]:
        if kind == PUSH:
            d -= 4
        elif kind == POP and p != ESP:
            d += 4
        elif kind == ADDI and p == ESP:
            d += q
        elif touched >> ESP & 1 or kind in (LEAVE, CALL, ICALL, SETJMP) or (kind in (MOV, LEA, LOAD) and p == ESP):
            return None
    return d


def _merge(x, y):
    if x == y:
        return x
    if x is not None and y is not None and LOST in (x, y) and (x[0] == "s" or y[0] == "s"):
        return LOST
    return None

def _check(prog, plan, fa, lifted, followed=None):
    """Re-derive F's claims from the current claims about its callees. Returns (ret_n, keep).

    A jump out of F with its frame still on the stack continues in code that discovery filed as another function;
    the flow follows it there. `followed` collects those functions."""
    if fa in CRT_FACTS:
        return CRT_FACTS[fa][:2]
    if fa in HOST_RET_N:
        return HOST_RET_N[fa], SAVED_MASK
    entry = (tuple(("s", 0) if r == ESP else ("i", r) for r in range(8)), {})
    states = {(fa, fa): entry}  # (function, block)
    work = [(fa, fa)]
    ret_n: int | None | str = "any"
    keep = SAVED_MASK

    def leave(regs, n, callee_keep):
        nonlocal ret_n, keep
        if regs[ESP] != ("s", 0) or n is None:
            ret_n = None
        elif ret_n == "any":
            ret_n = n
        elif ret_n != n:
            ret_n = None
        for r in SAVED:
            if regs[r] != ("i", r) or not callee_keep >> r & 1:
                keep &= ~(1 << r)

    while work:
        fn, a = at_block = work.pop()
        regs, slots = states[at_block]
        regs, slots = list(regs), dict(slots)
        code, exits = prog.body[fn][a]
        returns = bool(exits) and exits[0][0] == "ret"
        for at, (kind, p, q, s, _rd, _wr, touched) in enumerate(code):
            if returns and regs[ESP] == LOST:
                d = _to_ret(code, at)
                if d is not None:
                    regs[ESP] = ("s", -d)
            if kind == PUSH:
                v = regs[p] if p is not None else None
                e = regs[ESP]
                if e is not None and e[0] == "s":
                    k = e[1] - 4
                    regs[ESP] = ("s", k)
                    if v is not None:
                        slots[k] = v
                    else:
                        slots.pop(k, None)
            elif kind == POP:
                e = regs[ESP]
                v = None
                if e is not None and e[0] == "s":
                    v = slots.get(e[1])
                    regs[ESP] = ("s", e[1] + 4)
                if p is not None:
                    regs[p] = v
            elif kind == MOV:
                regs[p] = regs[q]
            elif kind == LEAVE:
                b = regs[EBP]
                if b is not None and b[0] == "s":
                    regs[EBP] = slots.get(b[1])
                    regs[ESP] = ("s", b[1] + 4)
                else:
                    regs[EBP] = regs[ESP] = None
            elif kind == ADDI:
                v = regs[p]
                regs[p] = ("s", v[1] + q) if v is not None and v[0] == "s" else v if v == LOST else None
            elif kind == LEA:
                v = regs[q[0]]
                regs[p] = ("s", v[1] + q[1]) if v is not None and v[0] == "s" else None
            elif kind == LOAD:
                v = regs[q[0]]
                regs[p] = slots.get(v[1] + q[1]) if v is not None and v[0] == "s" else None
            elif kind == STORE:
                v = regs[p[0]]
                if v is not None and v[0] == "s":
                    k = v[1] + p[1]
                    for o in [o for o in slots if o < k + q and k < o + 4]:
                        del slots[o]
                    if s is not None and regs[s] is not None:
                        slots[k] = regs[s]
                for r in range(8):
                    if touched >> r & 1:
                        regs[r] = None
            elif kind in (CALL, ICALL, SETJMP):
                if kind == SETJMP:
                    return None, 0
                known = kind == CALL and p in lifted
                n = plan.ret_n.get(p) if known else None
                k = plan.keep.get(p, 0) if known else (0 if kind == CALL else SAVED_MASK)
                e = regs[ESP]
                if e is not None:
                    regs[ESP] = ("s", e[1] + n) if n is not None and e[0] == "s" else LOST
                for r in (EAX, ECX, EDX):
                    regs[r] = None
                for r in SAVED:
                    if not k >> r & 1:
                        regs[r] = None
                if kind == CALL and p in SEH_EPILOG:
                    regs[ESP] = ("s", 0)
                    for r in SAVED:
                        regs[r] = ("i", r)
                if regs[ESP] is not None and regs[ESP] != LOST:
                    for o in [o for o in slots if o < regs[ESP][1]]:
                        del slots[o]
            else:
                for r in range(8):
                    if touched >> r & 1:
                        regs[r] = None
        if returns and regs[ESP] == LOST:
            regs[ESP] = ("s", 0)
        for ex in exits:
            if ex[0] == "ret":
                leave(regs, ex[1], SAVED_MASK)
            elif ex[0] == "tail" and (regs[ESP] == ("s", 0) or ex[1] not in lifted or ex[1] in CRT_FACTS):
                leave(regs, plan.ret_n.get(ex[1]) if ex[1] in lifted else None,
                      plan.keep.get(ex[1], 0) if ex[1] in lifted else 0)
            elif ex[0] == "itail":
                leave(regs, None, SAVED_MASK)
            else:
                t = (fn, ex[1])
                if ex[0] == "tail":
                    t = (ex[1], ex[1])
                    if followed is not None:
                        followed.add(ex[1])
                old = states.get(t)
                if old is None:
                    states[t] = (tuple(regs), dict(slots))
                    work.append(t)
                else:
                    mr = tuple(map(_merge, old[0], regs))
                    ms = {k: v for k, v in old[1].items() if slots.get(k) == v}
                    if mr != old[0] or len(ms) != len(old[1]):
                        states[t] = (mr, ms)
                        work.append(t)
    return (None if ret_n == "any" else ret_n), keep


def _balance(prog, plan, lifted):
    callers = defaultdict(set)
    tails = {}
    for fa, body in prog.body.items():
        rets = set()
        for code, exits in body.values():
            for ins in code:
                if ins[0] == CALL:
                    callers[ins[1]].add(fa)
                elif ins[0] == SETJMP:
                    plan.setjmp.add(fa)
            for ex in exits:
                if ex[0] == "ret":
                    rets.add(ex[1])
                elif ex[0] == "tail":
                    callers[ex[1]].add(fa)
                    tails.setdefault(fa, ex[1])
        plan.ret_n[fa] = rets.pop() if len(rets) == 1 else None
        plan.keep[fa] = SAVED_MASK
    for fa, n in HOST_RET_N.items():
        assert plan.ret_n.get(fa) in (None, n), f"{fa:X}: ret {plan.ret_n[fa]} in the guest, {n} in HOST_RET_N"
        plan.ret_n[fa] = n
    for fa in list(tails):  # functions that only leave through a tail jump return like their target
        seen, t = set(), fa
        while t in lifted and plan.ret_n.get(t) is None and t in tails and t not in seen:
            seen.add(t)
            t = tails[t]
        if plan.ret_n[fa] is None and t in lifted:
            plan.ret_n[fa] = plan.ret_n.get(t)
    work = set(prog.body)
    known = defaultdict(set)
    rounds = 0
    while work:
        rounds += 1
        changed = set()
        for fa in sorted(work):
            followed = set()
            n, k = _check(prog, plan, fa, lifted, followed)
            for t in followed - known[fa]:
                known[fa].add(t)
                for code, _exits in prog.body[t].values():
                    for ins in code:
                        if ins[0] == CALL:
                            callers[ins[1]].add(fa)
            if plan.ret_n[fa] is not None and n != plan.ret_n[fa]:
                plan.ret_n[fa] = None
                changed.add(fa)
            if k & plan.keep[fa] != plan.keep[fa]:
                plan.keep[fa] &= k
                changed.add(fa)
        work = {c for f in changed for c in callers[f] if c in prog.body}
    plan.stats["balance_rounds"] = rounds


# ---- liveness -------------------------------------------------------------------------------------------------

def _flow(prog, plan, fa, lifted, out_mask, sites=None):
    """Registers live at F's entry when `out_mask` is live at its returns. Optionally records live-after per call."""
    body = prog.body[fa]
    live_in = dict.fromkeys(body, 0)
    preds = defaultdict(set)
    for a, (_c, exits) in body.items():
        for ex in exits:
            if ex[0] == "goto":
                preds[ex[1]].add(a)
    work = list(body)
    queued = set(work)
    while work:
        a = work.pop()
        queued.discard(a)
        code, exits = body[a]
        live = 0
        for ex in exits:
            if ex[0] == "goto":
                live |= live_in[ex[1]]
            elif ex[0] == "ret":
                live |= out_mask
            elif ex[0] == "tail" and ex[1] in lifted:
                live |= plan.gen[ex[1]] | (out_mask & plan.through[ex[1]])
            else:
                live |= VOLATILE | out_mask
        for ins in reversed(code):
            kind = ins[0]
            if kind in (CALL, ICALL, SETJMP):
                live = crossing(live)
                if sites is not None:
                    sites[ins[2]] = (live, ins[1] if kind == CALL else None)
                if kind == CALL and ins[1] in lifted:
                    live = plan.gen[ins[1]] | (live & plan.through[ins[1]])
                else:
                    live |= VOLATILE
                live |= ins[4]
            else:
                live = (live & ~ins[5]) | ins[4]
        live &= TRACKED
        if live & ~live_in[a]:
            live_in[a] |= live
            for p in preds[a]:
                if p not in queued:
                    queued.add(p)
                    work.append(p)
    return crossing(live_in[fa])


def _liveness(prog, plan, lifted, full_input):
    """full_input: functions whose body the runtime replaces or wraps. They may read any volatile register, and
    leave any register as they found it."""
    callers = defaultdict(set)
    for fa, body in prog.body.items():
        for code, exits in body.values():
            for ins in code:
                if ins[0] == CALL:
                    callers[ins[1]].add(fa)
            for ex in exits:
                if ex[0] == "tail":
                    callers[ex[1]].add(fa)
    for fa in prog.body:
        fact = CRT_FACTS.get(fa)
        plan.gen[fa] = fact[2] if fact else VOLATILE if fa in full_input else 0
        plan.through[fa] = fact[3] if fact else TRACKED if fa in full_input else 0
    work = set(prog.body)  # inputs: bottom up
    while work:
        changed = set()
        for fa in sorted(work, reverse=True):
            if fa in CRT_FACTS:
                continue
            gen = _flow(prog, plan, fa, lifted, 0) | plan.gen[fa]
            if fa >= CRT_START:
                gen &= ~UPPER_LANES
            thr = _flow(prog, plan, fa, lifted, TRACKED) | plan.through[fa]
            if gen != plan.gen[fa] or thr != plan.through[fa]:
                plan.gen[fa], plan.through[fa] = gen, thr
                changed.add(fa)
        work = {c for f in changed for c in callers[f] if c in prog.body}
    # What is live after returns: top down. The runtime and callers through pointers read eax and edx.
    for fa in prog.body:
        plan.live_out[fa] = 1 << EAX | 1 << EDX
    work = set(prog.body)
    while work:
        changed = set()
        for fa in sorted(work):
            sites: dict[int, tuple[int, int | None]] = {}
            _flow(prog, plan, fa, lifted, plan.live_out[fa], sites)
            flows = [(t, after) for after, t in sites.values()]
            flows += [(ex[1], plan.live_out[fa]) for _c, exits in prog.body[fa].values() for ex in exits if ex[0] == "tail"]
            for t, after in flows:
                if t in lifted and after & ~plan.live_out[t]:
                    plan.live_out[t] |= after
                    changed.add(t)
        work = changed & set(prog.body)
    plan.stats["pointer_xmm_results"] = []
    for fa in prog.body:
        sites = {}
        _flow(prog, plan, fa, lifted, 0, sites)
        plan.stats["pointer_xmm_results"] += [r for r, (after, t) in sites.items() if t not in lifted and after & XMM_MASK]
        sites = {}
        _flow(prog, plan, fa, lifted, plan.live_out[fa], sites)
        for ret, (after, t) in sites.items():
            if t is not None and t in lifted:
                b = plan.gen[t] | (after & plan.through[t])
            else:
                b = TRACKED
            plan.live_before[ret] = plan.live_before.get(ret, 0) | b


def build(prog, lifted, full_input, log=lambda s: None) -> Plan:
    """`lifted`: functions that exist as f_X. Everything else is an unknown callee."""
    plan = Plan()
    for fa in lifted:
        prog.load(fa)
    log(f"abi: {len(prog.body)} functions loaded")
    _balance(prog, plan, lifted)
    n = sum(v is not None for v in plan.ret_n.values())
    log(f"abi: esp balanced {n}, ebp kept {sum(k >> EBP & 1 for k in plan.keep.values())}, "
        f"all four kept {sum(k == SAVED_MASK for k in plan.keep.values())}, {plan.stats['balance_rounds']} rounds")
    _liveness(prog, plan, lifted, full_input)
    log(f"abi: functions with xmm inputs {sum(bool(v & XMM_MASK) for v in plan.gen.values())}, "
        f"with xmm results {sum(bool(v & XMM_MASK) for v in plan.live_out.values())}, pointer calls with an xmm "
        f"result: {', '.join(f'{r:X}' for r in plan.stats['pointer_xmm_results']) or 'none'}")
    return plan
