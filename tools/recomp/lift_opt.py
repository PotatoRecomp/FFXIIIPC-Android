"""Cheaper C for lifted functions, computing the same results.

Works on the text FF13Lifter emits, one function at a time:

1. flatten(): base+displacement addresses fold into one ARM64 load/store.
2. fold_constants(): reads of fixed .rdata addresses become literals.
3. plan_registers(): registers are copied to and from `CPU` around calls only where abi_plan.py says it matters.

The statement structure (if, do, goto, return, comparisons) must stay exactly as emitted: clang keys PGO data by a
hash of it, and a function whose hash changed silently loses its profile. That is why every SPILL/RELOAD stays a
`do { } while (0)` even when nothing is left inside.

flatten(): the base lifter forms a guest address as `(uint32_t)(ebp + 0xFFFFFFFCu)`. The 32-bit wrap costs an extra
add per access and hides that stack slots are distinct. `esp` and `ebp` become zero-extended 64-bit locals and
base+displacement accesses use `RT_EA(base, disp)` without the wrap. The address is the same for every access that
is valid on x86:
  - general registers: only 0 < disp <= 0xFF00. A wrap would land in the unmapped first 64 KiB, and the unwrapped
    address stays inside the 64 KiB guard after the 4 GiB window (runtime/loader/mem.c).
  - esp, and ebp in frame functions (`mov ebp, esp`): |disp| <= 0x7FFFF, always inside the guest stack.
  - ebp used as a general register follows the general rule.
Everything else (index registers, large displacements) keeps the wrapped form.

plan_registers() keeps two invariants. `c->r[]` holds the guest value of esp, ebx, ebp, esi and edi at every call and
every return, and of eax, ecx, edx and xmm wherever the plan calls them live. So functions called through pointers
and host code see what they always saw.
"""
from __future__ import annotations

import re

from recomp import abi_plan as abi

ORDER = abi.REGS
_N = {r: k for k, r in enumerate(ORDER)}
ESP_BIT = 1 << abi.ESP
GPR = 0xFF
XMM = 0xFF00  # bit 8 + k: xmm register k (whole register; the plan's lanes are folded)
ALL = GPR | XMM

_DECL = re.compile(
    r"^    uint32_t eax = c->r\[0\], ecx = c->r\[1\], edx = c->r\[2\], ebx = c->r\[3\], "
    r"esp = c->r\[4\], ebp = c->r\[5\], esi = c->r\[6\], edi = c->r\[7\];$"
)

# ---- 1. addresses ---------------------------------------------------------------------------------------------

_ACCESS = re.compile(
    r"(\b(?:M8|M16|M32|M64|MF32|MF64|TL8|TL16|TL32|TS8|TS16|TS32)\(|\brt_mem_ \+ )"
    r"\(uint32_t\)\((eax|ecx|edx|ebx|esi|edi|ebp|esp)(?: \+ 0x([0-9A-F]+)u)?\)"
)
_PUSH_POP = re.compile(r"\b(M8|M16|M32|M64|MF32|MF64)\(esp\)")
_ADJUST = re.compile(r"^(\s*)esp = \(uint32_t\)\((add|sub)32\(esp, \(uint32_t\)0x([0-9A-F]+)u, &f\)\);$")
_FRAME = "ebp = (uint32_t)(esp);"
GENERAL_MAX = 0xFF00
STACK_MAX = 0x7FFFF


def _signed(hexval: str | None) -> int:
    v = int(hexval, 16) if hexval else 0
    return v - (1 << 32) if v >= 0x80000000 else v


def flatten(lines: list[str]) -> list[str]:
    frame = any(_FRAME in l for l in lines)

    def access(m: re.Match) -> str:
        pre, reg, disp = m[1], m[2], _signed(m[3])
        if reg == "esp" or (reg == "ebp" and frame):
            if abs(disp) > STACK_MAX:
                return m[0]
        elif not 0 < disp <= GENERAL_MAX:
            return m[0]
        if pre.endswith("+ "):
            return f"RT_EA({reg}, {disp})"
        return f"{pre[:-1]}_D({reg}, {disp}"  # the macro's own closing parenthesis follows

    out = []
    for l in lines:
        m = _ADJUST.match(l)
        if m:
            v = _signed(m[3]) if m[2] == "add" else -_signed(m[3])
            op = "+=" if v >= 0 else "-="
            out.append(f"{m[1]}(void){m[2]}32(esp, (uint32_t)0x{m[3]}u, &f); esp {op} {abs(v)};")
            continue
        if "esp" in l or "ebp" in l or "0x" in l:
            l = l.replace(_FRAME, "ebp = esp;").replace("esp = (uint32_t)(ebp);", "esp = ebp;")
            l = _PUSH_POP.sub(r"\1_D(esp, 0)", _ACCESS.sub(access, l))
        out.append(l)
    return out


_CASTS = ("(uint32_t)", "(int32_t)", "(uint16_t)", "(int16_t)", "(uint8_t)", "(int8_t)")
_U32_HELPER = re.compile(
    r"\b(?:(?:add|sub|adc|sbb|logic|inc|dec|neg|shl|shr|sar)(?:8|16|32)|f80_store|f80_load|rt_movsd)$")
_USE = re.compile(r"\b(esp|ebp)\b")
_SAFE_STMT = re.compile(
    r"(?:_D|RT_EA)\((?:esp|ebp), -?\d+|\besp [+-]= \d+;|\bebp = esp;|\besp = ebp;"
    r"|\buint32_t \w+ = (?:esp|ebp);|\b(?:eax|ecx|edx|ebx|esi|edi) = (?:esp|ebp);|\besp = c->r\[4\]|\bebp = c->r\[5\]"
)


def unsafe_uses(line: str) -> list[str]:
    """esp/ebp uses whose 64-bit type could change a result (no enclosing 32-bit cast or helper)."""
    s = _SAFE_STMT.sub(lambda m: _USE.sub("###", m[0]), line)
    bad = []
    for m in _USE.finditer(s):
        i = m.start()
        if re.match(r"(?:esp|ebp) = ", s[i:]) or s[:i].endswith(_CASTS):
            continue  # assignment target, or cast directly on the register
        depth, ok = 0, False
        for j in range(i - 1, -1, -1):
            if s[j] == ")":
                depth += 1
            elif s[j] == "(":
                if depth:
                    depth -= 1
                elif s[:j].endswith(_CASTS) or _U32_HELPER.search(s[:j]) or \
                        re.search(r"\bM(?:F)?(?:8|16|32|64)$", s[:j]):
                    ok = True
                    break
        if not ok:
            bad.append(line.strip())
    return bad


# ---- 2. read-only data ------------------------------------------------------------------------------------------

_CONST = re.compile(r"(&?)\b(M8|M16|M32|M64|MF32|MF64|TL8|TL16|TL32)\(\(uint32_t\)\(0x([0-9A-F]+)u\)\)(?!\s*[-+*/|&^]?=[^=])")
_CONST_XMM = re.compile(r"\(\*\(Xmm \*\)\(rt_mem_ \+ \(uint32_t\)\(0x([0-9A-F]+)u\)\)\)(?!\s*=[^=])")
_SIZE = {"M8": 1, "TL8": 1, "M16": 2, "TL16": 2, "M32": 4, "TL32": 4, "MF32": 4, "M64": 8, "MF64": 8}


class ReadOnly:
    """The part of the image no guest code can write: .rdata after the import table the loader fills in."""

    def __init__(self, start: int, data: bytes):
        self.start, self.data, self.end = start, data, start + len(data)

    def get(self, addr: int, size: int) -> int | None:
        if self.start <= addr and addr + size <= self.end:
            return int.from_bytes(self.data[addr - self.start:addr - self.start + size], "little")
        return None


def fold_constants(line: str, ro: ReadOnly) -> str:
    def scalar(m: re.Match) -> str:
        n = _SIZE[m[2]]
        v = None if m[1] else ro.get(int(m[3], 16), n)
        if v is None:
            return m[0]
        if m[2].startswith("MF"):
            return f"RT_F32(0x{v:X}u)" if n == 4 else f"RT_F64(0x{v:X}ull)"
        return {1: f"((uint8_t)0x{v:X}u)", 2: f"((uint16_t)0x{v:X}u)", 4: f"0x{v:X}u", 8: f"0x{v:X}ull"}[n]

    def vector(m: re.Match) -> str:
        v = ro.get(int(m[1], 16), 16)
        if v is None:
            return m[0]
        return "RT_X128(" + ", ".join(f"0x{v >> 32 * k & 0xFFFFFFFF:X}u" for k in range(4)) + ")"

    return _CONST_XMM.sub(vector, _CONST.sub(scalar, line))


# ---- 3. registers -------------------------------------------------------------------------------------------------

_REG = re.compile(r"\b(eax|ecx|edx|ebx|esp|ebp|esi|edi)\b")
_WRITE = re.compile(r"&(eax|ecx|edx|ebx|esp|ebp|esi|edi)\b|\b(eax|ecx|edx|ebx|esp|ebp|esi|edi) (?:[-+*/|&^]|<<|>>)?=(?!=)")
_XREG = re.compile(r"\bxmm([0-7])_")
_XCOPY = re.compile(r" ?(?:c->xmm\[\d\] = xmm\d_;|xmm\d_ = c->xmm\[\d\];)")
_LABEL = re.compile(r"^L_(\w+):$")
_GOTO = re.compile(r"\bgoto L_(\w+);")
_DIRECT = re.compile(r"^    esp -= 4; M32(?:_D)?\(esp(?:, 0)?\) = 0x([0-9A-F]+)u; SPILL\(\); f_([0-9A-F]+)\(c\); RELOAD\(\);$")
_POINTER = re.compile(r"= 0x([0-9A-F]+)u; SPILL\(\); \{ static const FnEntry \*ic_;.* RELOAD\(\); \}$")
_RETURN = re.compile(r"^    esp \+= \d+; SPILL\(\); return;$")
OTHER, DIRECT, POINTER, RETURN, LEAVES = range(5)


def _bits(mask: int) -> int:
    """The plan's register mask with each xmm register's four lanes folded into one bit."""
    out = mask & GPR
    for k in range(8):
        if mask >> (abi.XMM_SHIFT + 4 * k) & 0xF:
            out |= 1 << 8 + k
    return out


def _spill(mask: int) -> str:
    s = "".join(f" c->r[{k}] = (uint32_t){ORDER[k]};" if k in (abi.ESP, abi.EBP) else f" c->r[{k}] = {ORDER[k]};"
                for k in range(8) if mask >> k & 1)
    x = "".join(f" c->xmm[{k}] = xmm{k}_;" for k in range(8) if mask >> 8 + k & 1)
    return f"do {{{s} }} while (0);{x}"


def _reload(mask: int) -> str:
    s = "".join(f" {ORDER[k]} = c->r[{k}];" for k in range(8) if mask >> k & 1)
    x = "".join(f" xmm{k}_ = c->xmm[{k}];" for k in range(8) if mask >> 8 + k & 1)
    return f"do {{{s} }} while (0);{x}"


def _poison(mask: int) -> str:
    """Check build: overwrite what the plan calls dead, so that a wrong claim shows."""
    return "".join(f" c->r[{k}] = 0xBAD0C0DEu;" for k in range(8) if mask >> k & 1) + \
        "".join(f" rt_abi_poison(&c->xmm[{k}]);" for k in range(8) if mask >> 8 + k & 1)


VOLATILE = abi.VOLATILE | XMM


def plan_registers(fa: int, lines: list[str], plan: abi.Plan, check: bool = False) -> list[str]:
    """`lines` without XMM copies next to SPILL/RELOAD (see optimize)."""
    d = next(k for k, l in enumerate(lines) if _DECL.match(l))
    body = lines[d + 1:]
    used = 0
    info = []  # per line: (kind, call target, return address, written, goto targets, falls through)
    for l in body:
        if l.startswith("    Xmm "):
            for k in _XREG.findall(l):
                used |= 1 << 8 + int(k)
            info.append((OTHER, 0, 0, 0, (), True))
            continue
        w = 0
        for m in _REG.finditer(l):
            used |= 1 << _N[m[1]]
        for m in _WRITE.finditer(l):
            w |= 1 << _N[m[1] or m[2]]
        for k in _XREG.findall(l):
            w |= 1 << 8 + int(k)  # reads count too: at worst one store too many
        kind, tgt, ret = OTHER, 0, 0
        if "SPILL();" in l:
            m = _DIRECT.match(l)
            p = None if m else _POINTER.search(l)
            if m:
                kind, ret, tgt = DIRECT, int(m[1], 16), int(m[2], 16)
            elif p:
                kind, ret = POINTER, int(p[1], 16)
            elif _RETURN.match(l):
                kind = RETURN
            elif "return;" in l:
                kind = LEAVES
        s = l.strip()
        falls = not (kind == RETURN or s.startswith(("goto ", "switch ", "{ SPILL(); ")) and
                     (kind == LEAVES or s.startswith("goto ")))
        info.append((kind, tgt, ret, w, tuple(_GOTO.findall(l)), falls))
    used |= ESP_BIT
    live_out = _bits(plan.live_out[fa])
    keep = plan.keep.get(fa, 0)

    def step(k: int, dirty: int, clob: int):
        """State after line k, and the registers it stores. dirty: local != c->r[]; clob: c->r[] != value at entry."""
        kind, tgt, ret, w, _g, _f = info[k]
        dirty |= w
        if kind == OTHER:
            if "SPILL();" in body[k]:
                sp = dirty & used
                dirty, clob = 0, clob | sp
                if "RELOAD();" in body[k]:
                    clob = ALL
                return dirty, clob, sp
            return dirty, clob, 0
        if kind == LEAVES:  # leaves the function; if conditional, the other path is untouched
            return dirty, clob, dirty & used
        if kind == RETURN:
            need = GPR & ~abi.VOLATILE | live_out
            return dirty, clob, dirty & used & need & ~(keep & ~clob)
        if kind == DIRECT:
            need = GPR & ~abi.VOLATILE | _bits(plan.live_before[ret])
            kept = plan.keep.get(tgt, 0)
        else:
            need, kept = GPR, abi.SAVED_MASK
        sp = dirty & used & need
        return 0, clob | sp | VOLATILE | ESP_BIT | (abi.SAVED_MASK & ~kept), sp

    label = {m[1]: k for k, l in enumerate(body) if (m := _LABEL.match(l))}
    state = {0: (0, 0)}
    work = [0]
    done: dict[int, tuple[int, int]] = {}
    while work:
        k = work.pop()
        dirty, clob = state[k]
        while True:
            if done.get(k) == (dirty, clob):
                break
            done[k] = (dirty, clob)
            _kind, _t, _r, _w, gotos, falls = info[k]
            nd, nc, _ = step(k, dirty, clob)
            for g in gotos:
                t = label[g]
                old = state.get(t)
                new = (nd, nc) if old is None else (old[0] | nd, old[1] | nc)
                if new != old:
                    state[t] = new
                    work.append(t)
            k += 1
            if not falls or k >= len(body):
                break
            if body[k].startswith("L_"):
                old = state.get(k)
                new = (nd, nc) if old is None else (old[0] | nd, old[1] | nc)
                if new == old:
                    break
                state[k] = new
                nd, nc = new
            dirty, clob = nd, nc

    gpr = [r for k, r in enumerate(ORDER) if used >> k & 1 and r not in ("esp", "ebp")]
    wide = [r for r in ("esp", "ebp") if used >> _N[r] & 1]
    decl = "    "
    if gpr:
        decl += "uint32_t " + ", ".join(f"{r} = c->r[{_N[r]}]" for r in gpr) + "; "
    decl += "uint64_t " + ", ".join(f"{r} = c->r[{_N[r]}]" for r in wide) + ";"
    if check:
        decl += " uint32_t chk_[8]; (void)chk_;"
    out = lines[:d] + [decl]
    for k, l in enumerate(body):
        if "SPILL();" not in l and "RELOAD();" not in l:
            out.append(l)
            continue
        kind, tgt, ret, w, _g, _f = info[k]
        dirty, clob = done.get(k, (ALL, ALL))
        _d, _c, sp = step(k, dirty, clob)
        re_mask = used
        after = ""
        pre = post = ""
        if kind == DIRECT:
            kept, n = plan.keep.get(tgt, 0), plan.ret_n.get(tgt)
            re_mask = used & ~kept
            if n is not None:
                re_mask &= ~ESP_BIT
                after = f" esp += {4 + n};"
            if check:
                pre = f" {_poison(VOLATILE & ~_bits(plan.live_before[ret]))} RT_ABI_PRE(c);"
                post = f" RT_ABI_POST(c, 0x{tgt:X}u, 0x{ret:X}u, {-1 if n is None else n}, 0x{kept:X}u);"
        elif kind == POINTER:
            re_mask = used & ~abi.SAVED_MASK
            if check:
                pre = f" {_poison(XMM)} RT_ABI_PRE(c);"
                post = f" RT_ABI_POST(c, t_, 0x{ret:X}u, -1, 0x{abi.SAVED_MASK:X}u);"
        elif kind == RETURN and check:
            # registers whose store is skipped because c->r[] never changed must match the local copy
            same = dirty & used & keep & ~clob & abi.SAVED_MASK
            pre = "".join(f" RT_ABI_SAME(c, 0x{fa:X}u, {r}, {ORDER[r]});" for r in range(8) if same >> r & 1)
            pre += _poison(VOLATILE & ~live_out)
        l = l.replace("SPILL();", _spill(sp) + pre)
        out.append(l.replace("RELOAD();", post.lstrip() + (" " if post else "") + _reload(re_mask) + after))
    return out


def optimize(fa: int, lines: list[str], plan: abi.Plan, ro: ReadOnly, check: bool = False) -> list[str]:
    """One emitted function, from its `void f_X(CPU *c) {` line to its closing brace."""
    if not any(_DECL.match(l) for l in lines[:4]) or any("setjmp(" in l for l in lines):
        return lines
    out = []
    for l in lines:
        if "c->xmm[" in l and not l.startswith("    Xmm "):
            l = _XCOPY.sub("", l)
        out.append(fold_constants(l, ro) if "(uint32_t)(0x" in l else l)
    return plan_registers(fa, flatten(out), plan, check)
