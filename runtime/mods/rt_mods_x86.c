/* The x86-32 interpreter of rt_mods_x86.h: decoder, program builder and the loop that runs a program.
 *
 * Results and flags follow the lifter (tools/recomp/lift_core.py, runtime/cpu/x86.h), also where that differs from an
 * Intel CPU: x87 registers are doubles, rcpps and rsqrtps are exact, flags do not survive a call. */
#include "rt_mods_x86.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* ==== Handlers ================================================================================================== */

/* Every operand form of the two-operand instructions gets its own handler. R register, M memory, I immediate; the
 * first one is the destination. The decoder counts on this order. */
#define SIZES(X, name) X(name##_8) X(name##_16) X(name##_32)
#define ALU_FORMS(X, name) SIZES(X, name##_RR) SIZES(X, name##_RM) SIZES(X, name##_MR) SIZES(X, name##_RI) SIZES(X, name##_MI)
#define ALU_OPS(X) \
    ALU_FORMS(X, ADD) ALU_FORMS(X, OR) ALU_FORMS(X, ADC) ALU_FORMS(X, SBB) ALU_FORMS(X, AND) ALU_FORMS(X, SUB) \
    ALU_FORMS(X, XOR) ALU_FORMS(X, CMP) ALU_FORMS(X, TEST) ALU_FORMS(X, MOV)
#define CONDITIONS(X, name) \
    X(name##_O) X(name##_NO) X(name##_B) X(name##_AE) X(name##_E) X(name##_NE) X(name##_BE) X(name##_A) \
    X(name##_S) X(name##_NS) X(name##_P) X(name##_NP) X(name##_L) X(name##_GE) X(name##_LE) X(name##_G)
/* Scalar and packed arithmetic the compiler uses everywhere. The other vector instructions share SSE and LANES. */
#define FLOAT_FORMS(X, name) X(name##_RR) X(name##_RM)
#define FLOAT_OPS(X) \
    FLOAT_FORMS(X, ADDSS) FLOAT_FORMS(X, SUBSS) FLOAT_FORMS(X, MULSS) FLOAT_FORMS(X, DIVSS) \
    FLOAT_FORMS(X, ADDPS) FLOAT_FORMS(X, SUBPS) FLOAT_FORMS(X, MULPS) FLOAT_FORMS(X, DIVPS) FLOAT_FORMS(X, COMISS)
#define OPS(X) \
    X(GOTO) X(CALL_FN) X(CALL_HERE) X(CALL_VA) X(CALL_R) X(CALL_M) X(JUMP_FN) X(JUMP_R) X(JUMP_M) X(RET) \
    X(TRAP) X(INT3) X(LOOP) X(LOOPE) X(LOOPNE) X(JECXZ) CONDITIONS(X, J) \
    ALU_OPS(X) X(NOP) X(PAUSE) X(LEA) X(LEA_BD) X(FENCE) \
    X(PUSH_R) X(PUSH_I) X(PUSH_M) X(PUSH_SEG) X(POP_R) X(POP_M) X(PUSH16) X(POP16) X(PUSHAD) X(POPAD) X(PUSHFD) X(POPFD) X(LEAVE) \
    X(MOVZX8_R) X(MOVZX8_M) X(MOVZX16_R) X(MOVZX16_M) X(MOVSX8_R) X(MOVSX8_M) X(MOVSX16_R) X(MOVSX16_M) X(MOVX_TO16) \
    X(MOV_SEG) X(INC_R) X(DEC_R) X(UNARY) X(SHL_RI) X(SHR_RI) X(SAR_RI) X(SHIFT) X(SHIFT_DOUBLE) \
    X(IMUL_RR) X(IMUL_RM) X(IMUL_RRI) X(IMUL_RMI) X(IMUL16) X(MULDIV) X(SETCC) X(CMOV) X(XCHG_RR) X(EXCHANGE) X(CMPXCHG8B) \
    X(LOCKED) X(BITTEST) X(BITSCAN) X(BSWAP) X(CDQ) X(CWD) X(CWDE) X(CBW) X(LAHF) X(SAHF) X(CLC) X(STC) X(CMC) X(CLD) X(STD) \
    X(XLAT) X(CPUID) X(RDTSC) X(STRING) X(LDMXCSR) X(STMXCSR) \
    X(FLD_M32) X(FLD_M64) X(FSTP_M32) X(FSTP_M64) X(FNSTSW_AX) X(X87_M) X(X87_R) X(X87_FLAGS) \
    X(LOAD_X4) X(LOAD_X8) X(LOAD_X16) X(STORE_X4) X(STORE_X8) X(STORE_XH) X(STORE_X16) X(MOV_XX) X(MOVD_RX) \
    FLOAT_OPS(X) X(COMISD) X(XORPS_RR) X(SSE_RR) X(SSE_RM) X(SSE_RG) X(SSE_TO_R) X(LANES_XX) X(LANES_XM) X(SHIFT_X) \
    X(LANES_PP) X(LANES_PM) X(SHIFT_P) X(MMX_MOVD_PR) X(MMX_LOAD) X(MMX_STORE) X(MMX_MOVD_RP) X(MMX_MOVD_MP) \
    X(CVTPI2PS) X(CVTPS2PI) X(EMMS)

#define NAME_IT(name) OP_##name,
enum { OPS(NAME_IT) OP_COUNT };

enum { ALU_ADD, ALU_OR, ALU_ADC, ALU_SBB, ALU_AND, ALU_SUB, ALU_XOR, ALU_CMP, ALU_TEST, ALU_MOV, ALU_INC, ALU_DEC, ALU_NEG, ALU_NOT };
enum { FORM_RR, FORM_RM, FORM_MR, FORM_RI, FORM_MI };
enum { NO_REG = 8, FS_REG = 9 };  /* r[8] is always 0, r[9] the address of the thread block */
enum { IN_MEMORY = 0xFF };        /* X86Op.a or .b when the operand is the one the address fields describe */
enum { BY_CL = 0x100 };           /* X86Op.imm of a shift whose count is in cl */

/* Vector instructions without a handler of their own, by what they do to the destination register. */
enum {
    S_ADDPD, S_ADDSD, S_MULPD, S_MULSD, S_SUBPD, S_SUBSD, S_DIVPD, S_DIVSD,
    S_MINPS, S_MINPD, S_MINSS, S_MINSD, S_MAXPS, S_MAXPD, S_MAXSS, S_MAXSD,
    S_SQRTPS, S_SQRTPD, S_SQRTSS, S_SQRTSD, S_RCPPS, S_RCPSS, S_RSQRTPS, S_RSQRTSS,
    S_CMPPS, S_CMPPD, S_CMPSS, S_CMPSD, S_AND, S_ANDN, S_OR, S_XOR,
    S_UNPCKLPS, S_UNPCKHPS, S_UNPCKLPD, S_UNPCKHPD, S_SHUFPS, S_SHUFPD, S_PSHUFD, S_PSHUFLW, S_PSHUFHW,
    S_MOVSS, S_MOVSD, S_MOVQ, S_LOW_HALF, S_HIGH_HALF, S_MOVHLPS, S_MOVD,
    S_MOVSLDUP, S_MOVSHDUP, S_MOVDDUP, S_HADDPS, S_HADDPD,
    S_CVTSI2SS, S_CVTSI2SD, S_CVTSS2SD, S_CVTSD2SS, S_CVTPS2PD, S_CVTPD2PS, S_CVTDQ2PS, S_CVTPS2DQ, S_CVTTPS2DQ, S_CVTDQ2PD,
    S_CVTPD2DQ, S_CVTTPD2DQ, S_PINSRW,
    /* a general register as the destination */
    S_CVTSS2SI, S_CVTTSS2SI, S_CVTSD2SI, S_CVTTSD2SI, S_MOVMSKPS, S_MOVMSKPD, S_PMOVMSKB, S_PEXTRW
};

/* ==== Decoder =================================================================================================== */

typedef struct {
    const uint8_t *bytes;
    uint32_t at, room;
    X86Insn *in;
    X86Op *op;
    int op16, rep, lock, seg;  /* prefixes. rep: 0, 0xF2 or 0xF3 */
    int mod, reg, rm;
    int is_mem;
} Decoder;

static uint32_t fetch(Decoder *d, uint32_t n) {
    uint32_t v = 0;
    if (d->at + n <= d->room) memcpy(&v, d->bytes + d->at, n);
    d->at += n;  /* past the end is found once, at the end of x86_decode() */
    return v;
}
static uint32_t fetch_signed8(Decoder *d) { return (uint32_t)(int32_t)(int8_t)fetch(d, 1); }
static uint32_t fetch_immediate(Decoder *d, int bits) { return fetch(d, bits == 8 ? 1u : bits == 16 ? 2u : 4u); }

/* The parts of a register an operand of `bits` covers. */
static uint32_t parts(int reg, int bits) {
    if (bits == 32) return X86_GPR_BITS(reg);
    if (bits == 16) return 0x0101u << reg;
    return reg < 4 ? 1u << reg : 0x100u << (reg - 4);
}
static uint8_t offset(int reg, int bits) { return (uint8_t)(bits == 8 ? (reg & 3) * 4 + (reg >> 2) : reg * 4); }
static uint32_t size_index(int bits) { return bits == 8 ? 0u : bits == 16 ? 1u : 2u; }

static void uses(Decoder *d, uint32_t mask) { d->in->reads |= mask; }
static void sets(Decoder *d, uint32_t mask) { d->in->writes |= mask; }

static void swap_operands(Decoder *d) {
    const int t = d->reg;
    d->reg = d->rm;
    d->rm = t;
}

static void modrm(Decoder *d) {
    const uint32_t b = fetch(d, 1);
    X86Op *op = d->op;
    d->mod = (int)(b >> 6);
    d->reg = (int)(b >> 3 & 7);
    d->rm = (int)(b & 7);
    d->is_mem = d->mod != 3;
    if (!d->is_mem) return;
    int base = d->rm, index = NO_REG;
    if (base == 4) {
        const uint32_t sib = fetch(d, 1);
        base = (int)(sib & 7);
        index = (int)(sib >> 3 & 7);
        op->shift = (uint8_t)(sib >> 6);
        if (index == 4) index = NO_REG;
    }
    if (base == 5 && d->mod == 0) {
        base = NO_REG;
        op->disp = fetch(d, 4);
    } else if (d->mod) {
        op->disp = d->mod == 1 ? fetch_signed8(d) : fetch(d, 4);
    }
    op->base = (uint8_t)base;
    op->index = (uint8_t)index;
    if (base != NO_REG) uses(d, X86_GPR_BITS(base));
    if (index != NO_REG) uses(d, X86_GPR_BITS(index));
}

static int alu_writes(int which) { return which != ALU_CMP && which != ALU_TEST; }

static int locked_alu(Decoder *d, int which, int bits, uint8_t source) {
    if (!d->is_mem || which > ALU_XOR) return X86_JUNK;
    d->op->op = OP_LOCKED;
    d->op->a = (uint8_t)which;
    d->op->b = source;
    d->op->to.target = size_index(bits);
    return X86_OK;
}

/* Two integer operands. `to_reg`: the modrm.reg register is the destination, otherwise the r/m operand is. */
static int alu(Decoder *d, int which, int bits, int to_reg) {
    const uint32_t reg = parts(d->reg, bits), rm = d->is_mem ? 0 : parts(d->rm, bits);
    const uint32_t dst = to_reg ? reg : rm, src = to_reg ? rm : reg;
    const int form = !d->is_mem ? FORM_RR : to_reg ? FORM_RM : FORM_MR;
    const int clears = (which == ALU_XOR || which == ALU_SUB || which == ALU_SBB) && dst == src;
    if (!clears) uses(d, src | (which == ALU_MOV ? 0 : dst));
    if (alu_writes(which)) {
        sets(d, dst);
        if (form == FORM_MR) d->in->stores = 1;
    }
    if (d->lock) return to_reg ? X86_JUNK : locked_alu(d, which, bits, offset(d->reg, bits));
    d->op->a = offset(to_reg ? d->reg : d->rm, bits);
    d->op->b = offset(to_reg ? d->rm : d->reg, bits);
    d->op->op = (uint16_t)(OP_ADD_RR_8 + which * 15 + form * 3 + (int)size_index(bits));
    return X86_OK;
}

/* The r/m operand, decoded before, and a constant. */
static int alu_constant(Decoder *d, int which, int bits, uint32_t imm) {
    const uint32_t dst = d->is_mem ? 0 : parts(d->rm, bits);
    if (which != ALU_MOV) uses(d, dst);
    if (alu_writes(which)) {
        sets(d, dst);
        if (d->is_mem) d->in->stores = 1;
    }
    d->op->imm = imm;
    if (d->lock) return locked_alu(d, which, bits, IN_MEMORY);
    d->op->a = offset(d->rm, bits);
    d->op->op = (uint16_t)(OP_ADD_RR_8 + which * 15 + (d->is_mem ? FORM_MI : FORM_RI) * 3 + (int)size_index(bits));
    return X86_OK;
}

/* Operand a of the handlers that take one r/m operand and look themselves where it is. */
static void place(Decoder *d, int bits, int reads, int writes) {
    const uint32_t mask = d->is_mem ? 0 : parts(d->rm, bits);
    d->op->a = d->is_mem ? IN_MEMORY : offset(d->rm, bits);
    if (reads) uses(d, mask);
    if (writes) sets(d, mask);
    if (writes && d->is_mem) d->in->stores = 1;
}
/* The same for operand b, which is only read. */
static void place_source(Decoder *d, int bits) {
    d->op->b = d->is_mem ? IN_MEMORY : offset(d->rm, bits);
    if (!d->is_mem) uses(d, parts(d->rm, bits));
}

/* `displacement` counts from the next instruction, whose address x86_decode() adds. */
static int flow_to(Decoder *d, int op, int flow, uint32_t displacement) {
    d->op->op = (uint16_t)op;
    d->in->flow = (uint8_t)flow;
    d->in->target = displacement;
    return X86_OK;
}

static int x87_register_known(int opcode, int reg, int rm) {
    /* D9 E0 .. D9 FF: fchs fabs ftst fxam, the constants, and everything from F0 on but fxtract */
    static const uint32_t k_d9 = 0x33u | 0x7Fu << 8 | 0xFFEFu << 16;
    switch (opcode) {
    case 0xD8: return 1;
    case 0xD9:
        if (reg < 2) return 1;
        if (reg == 2) return rm == 0;
        return reg >= 4 && (k_d9 >> ((reg - 4) * 8 + rm) & 1);
    case 0xDA: return reg < 4 || (reg == 5 && rm == 1);
    case 0xDB: return reg < 4 || reg == 5 || reg == 6 || (reg == 4 && (rm == 2 || rm == 3));
    case 0xDC: return reg != 2 && reg != 3;
    case 0xDD: return reg != 1 && reg < 6;
    case 0xDE: return reg != 2 && (reg != 3 || rm == 1);
    default:   return reg == 0 || reg == 5 || reg == 6 || (reg == 4 && rm == 0);
    }
}

static int decode_x87(Decoder *d, int opcode) {
    modrm(d);
    X86Op *op = d->op;
    if (!d->is_mem) {
        if (!x87_register_known(opcode, d->reg, d->rm)) return X86_UNKNOWN;
        const int flags = (opcode == 0xDA && d->reg < 4) || (opcode == 0xDB && d->reg != 4) || (opcode == 0xDF && d->reg >= 5);
        op->op = flags ? OP_X87_FLAGS : OP_X87_R;
        op->a = (uint8_t)opcode;
        op->b = (uint8_t)(d->reg << 3 | d->rm);
        if (opcode == 0xDF && d->reg == 4) {
            op->op = OP_FNSTSW_AX;
            sets(d, parts(0, 16));
        }
        return X86_OK;
    }
    /* Per opcode one bit for each value of modrm.reg. The gaps are fbld, fbstp and undefined ones. */
    static const uint8_t k_known[8] = { 0xFF, 0xFD, 0xFF, 0xAF, 0xFF, 0xDF, 0xFF, 0xAF };
    static const uint8_t k_stores[8] = { 0, 0xCC, 0, 0x8E, 0, 0xCE, 0, 0x8E };
    const int row = opcode & 7;
    if (!(k_known[row] >> d->reg & 1)) return X86_UNKNOWN;
    d->in->stores = k_stores[row] >> d->reg & 1;
    op->a = (uint8_t)(row << 3 | d->reg);
    op->op = OP_X87_M;
    if (row == 1 && d->reg == 0) op->op = OP_FLD_M32;
    if (row == 5 && d->reg == 0) op->op = OP_FLD_M64;
    if (row == 1 && d->reg == 3) op->op = OP_FSTP_M32;
    if (row == 5 && d->reg == 3) op->op = OP_FSTP_M64;
    return X86_OK;
}

/* A vector instruction `what` xmm, xmm/m. `bytes`: how much it reads from memory. `keeps`: the old destination counts.
 * A scalar result counts as a new value of the whole register: nobody looks at the lanes it leaves alone. */
static int sse(Decoder *d, int what, uint32_t bytes, int keeps) {
    X86Op *op = d->op;
    op->op = d->is_mem ? OP_SSE_RM : OP_SSE_RR;
    op->a = (uint8_t)d->reg;
    op->b = (uint8_t)d->rm;
    op->to.target = (uint32_t)what | bytes << 16;
    if (what != S_XOR || d->is_mem || d->reg != d->rm) {
        if (!d->is_mem) uses(d, X86_XMM_BIT(d->rm));
        if (keeps) uses(d, X86_XMM_BIT(d->reg));
    }
    sets(d, X86_XMM_BIT(d->reg));
    return X86_OK;
}
static int float_op(Decoder *d, int op_rr) {
    d->op->op = (uint16_t)(op_rr + d->is_mem);
    d->op->a = (uint8_t)d->reg;
    d->op->b = (uint8_t)d->rm;
    uses(d, X86_XMM_BIT(d->reg) | (d->is_mem ? 0 : X86_XMM_BIT(d->rm)));
    if (op_rr != OP_COMISS_RR) sets(d, X86_XMM_BIT(d->reg));
    return X86_OK;
}
static int load_x(Decoder *d, int op) {
    d->op->op = (uint16_t)op;
    d->op->a = (uint8_t)d->reg;
    sets(d, X86_XMM_BIT(d->reg));
    return X86_OK;
}
static int store_x(Decoder *d, int op) {
    d->op->op = (uint16_t)op;
    d->op->a = (uint8_t)d->reg;
    uses(d, X86_XMM_BIT(d->reg));
    d->in->stores = 1;
    return X86_OK;
}
/* A whole register from or to a register or memory. */
static int move_x16(Decoder *d, int store) {
    if (d->is_mem) return store ? store_x(d, OP_STORE_X16) : load_x(d, OP_LOAD_X16);
    if (store) swap_operands(d);
    d->op->op = OP_MOV_XX;
    d->op->a = (uint8_t)d->reg;
    d->op->b = (uint8_t)d->rm;
    uses(d, X86_XMM_BIT(d->rm));
    sets(d, X86_XMM_BIT(d->reg));
    return X86_OK;
}
/* xmm/m to a general register */
static int sse_to_gpr(Decoder *d, int what, uint32_t bytes) {
    d->op->op = OP_SSE_TO_R;
    d->op->a = offset(d->reg, 32);
    d->op->b = d->is_mem ? IN_MEMORY : (uint8_t)d->rm;
    d->op->to.target = (uint32_t)what | bytes << 16;
    if (!d->is_mem) uses(d, X86_XMM_BIT(d->rm));
    sets(d, parts(d->reg, 32));
    return X86_OK;
}
/* a general register or memory to xmm */
static int sse_from_gpr(Decoder *d, int what, uint32_t bytes, int keeps) {
    if (d->is_mem) return sse(d, what, bytes, keeps);
    d->op->op = OP_SSE_RG;
    d->op->a = (uint8_t)d->reg;
    d->op->b = offset(d->rm, 32);
    d->op->to.target = (uint32_t)what;
    uses(d, parts(d->rm, 32) | (keeps ? X86_XMM_BIT(d->reg) : 0));
    sets(d, X86_XMM_BIT(d->reg));
    return X86_OK;
}

/* The mandatory prefix of a vector instruction: ps and integers in mmx, pd and integers in xmm, ss, sd. */
enum { COL_NONE, COL_66, COL_F3, COL_F2 };
static int column(const Decoder *d) { return d->rep == 0xF3 ? COL_F3 : d->rep == 0xF2 ? COL_F2 : d->op16 ? COL_66 : COL_NONE; }
static const uint8_t k_float_bytes[4] = { 16, 16, 4, 8 };

/* 0F 51 .. 0F 5F */
static int decode_float_arith(Decoder *d, int opcode, int col) {
    const uint32_t bytes = k_float_bytes[col];
    const int packed = col == COL_NONE, scalar = col == COL_F3;
    switch (opcode) {
    case 0x51: return sse(d, S_SQRTPS + col, bytes, 0);
    case 0x52: return packed || scalar ? sse(d, scalar ? S_RSQRTSS : S_RSQRTPS, bytes, 0) : X86_UNKNOWN;
    case 0x53: return packed || scalar ? sse(d, scalar ? S_RCPSS : S_RCPPS, bytes, 0) : X86_UNKNOWN;
    case 0x54: case 0x55: case 0x56: case 0x57:
        if (col > COL_66) return X86_UNKNOWN;
        sse(d, S_AND + (opcode - 0x54), 16, 1);
        if (opcode == 0x57 && !d->is_mem) d->op->op = OP_XORPS_RR;
        return X86_OK;
    case 0x5A: {
        static const uint8_t k_convert[4] = { S_CVTPS2PD, S_CVTPD2PS, S_CVTSS2SD, S_CVTSD2SS };
        return sse(d, k_convert[col], packed ? 8u : bytes, 0);
    }
    case 0x5B:
        if (col == COL_F2) return X86_UNKNOWN;
        return sse(d, packed ? S_CVTDQ2PS : scalar ? S_CVTTPS2DQ : S_CVTPS2DQ, 16, 0);
    case 0x5D: return sse(d, S_MINPS + col, bytes, 1);
    case 0x5F: return sse(d, S_MAXPS + col, bytes, 1);
    case 0x58:
        if (packed || scalar) return float_op(d, scalar ? OP_ADDSS_RR : OP_ADDPS_RR);
        return sse(d, col == COL_66 ? S_ADDPD : S_ADDSD, bytes, 1);
    case 0x59:
        if (packed || scalar) return float_op(d, scalar ? OP_MULSS_RR : OP_MULPS_RR);
        return sse(d, col == COL_66 ? S_MULPD : S_MULSD, bytes, 1);
    case 0x5C:
        if (packed || scalar) return float_op(d, scalar ? OP_SUBSS_RR : OP_SUBPS_RR);
        return sse(d, col == COL_66 ? S_SUBPD : S_SUBSD, bytes, 1);
    default:  /* 5E */
        if (packed || scalar) return float_op(d, scalar ? OP_DIVSS_RR : OP_DIVPS_RR);
        return sse(d, col == COL_66 ? S_DIVPD : S_DIVSD, bytes, 1);
    }
}

/* 0F 10 .. 0F 17 and 0F 28 .. 0F 2F */
static int decode_float_move(Decoder *d, int opcode, int col) {
    const int store = opcode & 1, scalar = col > COL_66;
    switch (opcode) {
    case 0x10: case 0x11:
        if (!scalar) return move_x16(d, store);
        if (d->is_mem && store) return store_x(d, col == COL_F3 ? OP_STORE_X4 : OP_STORE_X8);
        if (d->is_mem) return load_x(d, col == COL_F3 ? OP_LOAD_X4 : OP_LOAD_X8);
        if (store) swap_operands(d);
        return sse(d, col == COL_F3 ? S_MOVSS : S_MOVSD, 0, 0);
    case 0x12:
        if (col == COL_F3) return sse(d, S_MOVSLDUP, 16, 0);
        if (col == COL_F2) return sse(d, S_MOVDDUP, 8, 0);
        if (d->is_mem) return sse(d, S_LOW_HALF, 8, 1);
        return col ? X86_JUNK : sse(d, S_MOVHLPS, 0, 1);
    case 0x13: return scalar || !d->is_mem ? X86_JUNK : store_x(d, OP_STORE_X8);
    case 0x14: return scalar ? X86_JUNK : sse(d, col ? S_UNPCKLPD : S_UNPCKLPS, 16, 1);
    case 0x15: return scalar ? X86_JUNK : sse(d, col ? S_UNPCKHPD : S_UNPCKHPS, 16, 1);
    case 0x16:
        if (col == COL_F3) return sse(d, S_MOVSHDUP, 16, 0);
        if (col == COL_F2 || (!d->is_mem && col)) return X86_JUNK;
        return sse(d, S_HIGH_HALF, 8, 1);  /* movhps from memory and movlhps both fill the high half */
    case 0x17: return scalar || !d->is_mem ? X86_JUNK : store_x(d, OP_STORE_XH);
    case 0x28: case 0x29: return scalar ? X86_JUNK : move_x16(d, store);
    case 0x2A:
        if (scalar) return sse_from_gpr(d, col == COL_F3 ? S_CVTSI2SS : S_CVTSI2SD, 4, 0);
        if (col) return X86_UNKNOWN;  /* cvtpi2pd */
        d->op->op = OP_CVTPI2PS;
        d->op->a = (uint8_t)d->reg;
        d->op->b = d->is_mem ? IN_MEMORY : (uint8_t)d->rm;
        sets(d, X86_XMM_BIT(d->reg));
        return X86_OK;
    case 0x2B: return scalar || !d->is_mem ? X86_JUNK : store_x(d, OP_STORE_X16);
    case 0x2C: case 0x2D:
        if (col == COL_F3) return sse_to_gpr(d, opcode == 0x2C ? S_CVTTSS2SI : S_CVTSS2SI, 4);
        if (col == COL_F2) return sse_to_gpr(d, opcode == 0x2C ? S_CVTTSD2SI : S_CVTSD2SI, 8);
        if (col) return X86_UNKNOWN;  /* cvtpd2pi */
        d->op->op = OP_CVTPS2PI;
        d->op->a = (uint8_t)d->reg;
        d->op->b = d->is_mem ? IN_MEMORY : (uint8_t)d->rm;
        d->op->imm = opcode == 0x2D;
        if (!d->is_mem) uses(d, X86_XMM_BIT(d->rm));
        return X86_OK;
    default:  /* 2E, 2F: comiss, comisd */
        if (scalar) return X86_JUNK;
        float_op(d, OP_COMISS_RR);
        if (col) {
            d->op->op = OP_COMISD;
            d->op->to.target = (uint32_t)d->is_mem;
        }
        return X86_OK;
    }
}

/* Integer lanes, 0F 60 .. 0F FE. The same opcode works on mmx registers without a prefix and on xmm with 66. */
static int lanes_known(int opcode) {
    static const uint8_t k_low[3] = { 0xFF, 0x3F, 0x70 };                       /* rows 60, 68, 70 */
    static const uint8_t k_high[6] = { 0x3E, 0xFF, 0x3F, 0xFF, 0x7E, 0x7F };    /* rows D0 .. F8 */
    if (opcode < 0x78) return k_low[(opcode - 0x60) >> 3] >> (opcode & 7) & 1;
    return opcode >= 0xD0 && (k_high[(opcode - 0xD0) >> 3] >> (opcode & 7) & 1);
}
static int decode_lanes(Decoder *d, int opcode, int col) {
    X86Op *op = d->op;
    if (col > COL_66 || !lanes_known(opcode)) return X86_UNKNOWN;
    if (!col && (opcode == 0x6C || opcode == 0x6D)) return X86_JUNK;
    op->a = (uint8_t)d->reg;
    op->b = (uint8_t)d->rm;
    op->imm = (uint32_t)opcode;
    op->op = (uint16_t)((col ? OP_LANES_XX : OP_LANES_PP) + d->is_mem);
    if (!col) return X86_OK;
    const int clears = !d->is_mem && d->reg == d->rm && (opcode == 0xEF || (opcode >= 0xF8 && opcode <= 0xFB));
    if (!clears) uses(d, X86_XMM_BIT(d->reg) | (d->is_mem ? 0 : X86_XMM_BIT(d->rm)));
    sets(d, X86_XMM_BIT(d->reg));
    return X86_OK;
}

/* 0F 6E, 6F, 7E, 7F, D6, E7: moves of mmx and xmm registers */
static int decode_vector_move(Decoder *d, int opcode, int col) {
    X86Op *op = d->op;
    if (col == COL_F2) return X86_UNKNOWN;
    switch (opcode) {
    case 0x6E:
        if (col == COL_F3) return X86_JUNK;
        if (col) return sse_from_gpr(d, S_MOVD, 4, 0);
        op->op = OP_MMX_MOVD_PR;
        op->a = (uint8_t)d->reg;
        place_source(d, 32);
        return X86_OK;
    case 0x7E:
        if (col == COL_F3) return d->is_mem ? load_x(d, OP_LOAD_X8) : sse(d, S_MOVQ, 8, 0);
        if (col && d->is_mem) return store_x(d, OP_STORE_X4);
        op->op = col ? OP_MOVD_RX : d->is_mem ? OP_MMX_MOVD_MP : OP_MMX_MOVD_RP;
        op->a = offset(d->rm, 32);
        op->b = (uint8_t)d->reg;
        if (col) uses(d, X86_XMM_BIT(d->reg));
        if (d->is_mem) d->in->stores = 1;
        else sets(d, parts(d->rm, 32));
        return X86_OK;
    case 0xD6:
        if (col != COL_66) return X86_UNKNOWN;  /* movq2dq, movdq2q */
        if (d->is_mem) return store_x(d, OP_STORE_X8);
        swap_operands(d);
        return sse(d, S_MOVQ, 8, 0);
    case 0xE7:
        if (!d->is_mem || col == COL_F3) return X86_JUNK;
        break;
    default: break;
    }
    const int store = opcode != 0x6F;
    if (col) return move_x16(d, store);
    if (store && !d->is_mem) swap_operands(d);
    op->op = store ? OP_MMX_STORE : OP_MMX_LOAD;
    op->a = (uint8_t)d->reg;
    op->b = d->is_mem ? IN_MEMORY : (uint8_t)d->rm;
    if (store && !d->is_mem) op->op = OP_MMX_LOAD;
    d->in->stores = store && d->is_mem;
    return X86_OK;
}

/* Opcodes behind 0F. */
static int decode_0f(Decoder *d) {
    X86Op *op = d->op;
    const int opcode = (int)fetch(d, 1), col = column(d), bits = d->op16 ? 16 : 32;
    if (opcode >= 0x80 && opcode <= 0x8F) return d->op16 ? X86_JUNK : flow_to(d, OP_J_O + (opcode & 15), X86_BRANCH, fetch(d, 4));
    if (opcode >= 0xC8 && opcode <= 0xCF) {
        if (d->op16) return X86_UNKNOWN;
        op->op = OP_BSWAP;
        op->a = offset(opcode & 7, 32);
        uses(d, parts(opcode & 7, 32));
        sets(d, parts(opcode & 7, 32));
        return X86_OK;
    }
    switch (opcode) {
    case 0x0B: return flow_to(d, OP_TRAP, X86_STOP, 0);
    case 0x31:
        op->op = OP_RDTSC;
        sets(d, X86_GPR_BITS(0) | X86_GPR_BITS(2));
        return X86_OK;
    case 0x77: op->op = OP_EMMS; return col ? X86_JUNK : X86_OK;
    case 0xA2:
        op->op = OP_CPUID;
        uses(d, X86_GPR_BITS(0) | X86_GPR_BITS(1));
        sets(d, X86_GPR_BITS(0) | X86_GPR_BITS(1) | X86_GPR_BITS(2) | X86_GPR_BITS(3));
        return X86_OK;
    case 0x00: case 0x01: case 0x02: case 0x03: case 0x05: case 0x06: case 0x07: case 0x08: case 0x09:
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x30: case 0x32: case 0x33: case 0x34: case 0x35:
        return X86_JUNK;  /* for the operating system */
    case 0x38: case 0x3A: return X86_UNKNOWN;  /* SSSE3, SSE4 */
    default: break;
    }
    modrm(d);
    if (d->lock && opcode < 0xA0) return X86_JUNK;
    if ((opcode >= 0x10 && opcode <= 0x17) || (opcode >= 0x28 && opcode <= 0x2F)) return decode_float_move(d, opcode, col);
    if (opcode >= 0x51 && opcode <= 0x5F) return decode_float_arith(d, opcode, col);
    if (opcode >= 0x40 && opcode <= 0x4F) {
        op->op = OP_CMOV;
        op->imm = (uint32_t)(opcode & 15) | size_index(bits) << 4;
        op->a = offset(d->reg, bits);
        place_source(d, bits);
        uses(d, parts(d->reg, bits));
        sets(d, parts(d->reg, bits));
        return X86_OK;
    }
    if (opcode >= 0x90 && opcode <= 0x9F) {
        op->op = OP_SETCC;
        op->imm = (uint32_t)(opcode & 15);
        place(d, 8, 0, 1);
        return X86_OK;
    }
    switch (opcode) {
    case 0x0D: case 0x18: case 0x1F:  /* prefetch, long nop */
        op->op = OP_NOP;
        d->in->reads = 0;
        return X86_OK;
    case 0x50: return d->is_mem || col > COL_66 ? X86_JUNK : sse_to_gpr(d, col ? S_MOVMSKPD : S_MOVMSKPS, 0);
    case 0x6E: case 0x6F: case 0x7E: case 0x7F: case 0xD6: case 0xE7: return decode_vector_move(d, opcode, col);
    case 0xF0: return col == COL_F2 && d->is_mem ? load_x(d, OP_LOAD_X16) : X86_JUNK;
    case 0xE6: {
        static const uint8_t k_convert[4] = { 0, S_CVTTPD2DQ, S_CVTDQ2PD, S_CVTPD2DQ };
        return col ? sse(d, k_convert[col], col == COL_F3 ? 8 : 16, 0) : X86_JUNK;
    }
    case 0x7C: return col == COL_F2 ? sse(d, S_HADDPS, 16, 1) : col == COL_66 ? sse(d, S_HADDPD, 16, 1) : X86_JUNK;
    case 0x70: {
        static const uint8_t k_shuffle[4] = { 0, S_PSHUFD, S_PSHUFHW, S_PSHUFLW };
        op->imm = fetch(d, 1);
        return col ? sse(d, k_shuffle[col], 16, 0) : X86_UNKNOWN;
    }
    case 0x71: case 0x72: case 0x73: {
        const int whole = d->reg == 3 || d->reg == 7;  /* psrldq, pslldq */
        if (d->is_mem || col > COL_66 || (d->reg != 2 && d->reg != 4 && d->reg != 6 && !whole)) return X86_JUNK;
        if ((whole && (opcode != 0x73 || !col)) || (opcode == 0x73 && d->reg == 4)) return X86_JUNK;
        op->op = col ? OP_SHIFT_X : OP_SHIFT_P;
        op->a = (uint8_t)d->rm;
        op->b = (uint8_t)(opcode - 0x71);
        op->to.target = (uint32_t)d->reg;
        op->imm = fetch(d, 1);
        if (col) {
            uses(d, X86_XMM_BIT(d->rm));
            sets(d, X86_XMM_BIT(d->rm));
        }
        return X86_OK;
    }
    case 0xC2:
        op->imm = fetch(d, 1);
        return op->imm > 7 ? X86_JUNK : sse(d, S_CMPPS + col, k_float_bytes[col], 1);
    case 0xC3: return !d->is_mem || col ? X86_JUNK : alu(d, ALU_MOV, 32, 0);  /* movnti */
    case 0xC4:
        if (col != COL_66) return X86_UNKNOWN;
        op->imm = fetch(d, 1) & 7;
        return sse_from_gpr(d, S_PINSRW, 2, 1);
    case 0xC5:
        if (col != COL_66 || d->is_mem) return X86_UNKNOWN;
        op->imm = fetch(d, 1) & 7;
        return sse_to_gpr(d, S_PEXTRW, 0);
    case 0xC6:
        op->imm = fetch(d, 1);
        return col > COL_66 ? X86_JUNK : sse(d, col ? S_SHUFPD : S_SHUFPS, 16, 1);
    case 0xD7: return col != COL_66 || d->is_mem ? X86_UNKNOWN : sse_to_gpr(d, S_PMOVMSKB, 0);
    case 0xAE:
        op->op = d->is_mem ? OP_NOP : OP_FENCE;
        if (!d->is_mem) return d->reg >= 5 && !col ? X86_OK : X86_JUNK;
        if (d->reg == 7) return X86_OK;  /* clflush */
        if (d->reg != 2 && d->reg != 3) return X86_UNKNOWN;
        op->op = d->reg == 2 ? OP_LDMXCSR : OP_STMXCSR;
        d->in->stores = d->reg == 3;
        return X86_OK;
    case 0xAF:
        op->op = bits == 16 ? OP_IMUL16 : d->is_mem ? OP_IMUL_RM : OP_IMUL_RR;
        op->a = offset(d->reg, bits);
        place_source(d, bits);
        uses(d, parts(d->reg, bits));
        sets(d, parts(d->reg, bits));
        return X86_OK;
    case 0xB6: case 0xB7: case 0xBE: case 0xBF: {
        const int from = opcode & 1 ? 16 : 8, sign = opcode >= 0xBE;
        op->a = offset(d->reg, bits);
        place_source(d, from);
        sets(d, parts(d->reg, bits));
        op->op = (uint16_t)((sign ? OP_MOVSX8_R : OP_MOVZX8_R) + (from == 16 ? 2 : 0) + d->is_mem);
        if (bits == 16) {
            op->op = OP_MOVX_TO16;
            op->imm = (uint32_t)sign | (uint32_t)(from == 16) << 1;
        }
        return X86_OK;
    }
    case 0xBC: case 0xBD:
        if (d->rep || bits == 16) return X86_UNKNOWN;  /* tzcnt, lzcnt */
        op->op = OP_BITSCAN;
        op->a = offset(d->reg, 32);
        op->imm = opcode == 0xBD;
        place_source(d, 32);
        uses(d, parts(d->reg, 32));
        sets(d, parts(d->reg, 32));
        return X86_OK;
    case 0xA3: case 0xAB: case 0xB3: case 0xBB: case 0xBA: {
        const int constant = opcode == 0xBA, what = constant ? d->reg - 4 : (opcode >> 3) - 0x14;  /* bt bts btr btc */
        if (what < 0 || (d->lock && (!d->is_mem || !what))) return X86_JUNK;
        if (bits == 16) return X86_UNKNOWN;
        op->op = OP_BITTEST;
        place(d, 32, 1, what != 0);
        op->b = constant ? IN_MEMORY : offset(d->reg, 32);
        if (constant) op->imm = fetch(d, 1) & 31;
        else uses(d, parts(d->reg, 32));
        op->to.target = (uint32_t)what;
        return X86_OK;
    }
    case 0xA4: case 0xA5: case 0xAC: case 0xAD:
        if (bits == 16) return X86_UNKNOWN;
        op->op = OP_SHIFT_DOUBLE;
        place(d, 32, 1, 1);
        op->b = offset(d->reg, 32);
        op->imm = opcode & 1 ? BY_CL : fetch(d, 1);
        uses(d, parts(d->reg, 32) | (opcode & 1 ? parts(1, 8) : 0));
        op->to.target = opcode >= 0xAC;
        return X86_OK;
    case 0xB0: case 0xB1: case 0xC0: case 0xC1: {
        const int n = opcode & 1 ? bits : 8, compare = opcode < 0xC0;
        if (!d->is_mem) return d->lock ? X86_JUNK : X86_UNKNOWN;
        d->in->stores = 1;
        op->op = OP_EXCHANGE;
        op->a = offset(d->reg, n);
        op->imm = (compare ? 2u : 1u) | size_index(n) << 4;
        uses(d, parts(d->reg, n) | (compare ? parts(0, n) : 0));
        if (!compare) sets(d, parts(d->reg, n));
        return X86_OK;
    }
    case 0xC7:
        if (d->reg != 1 || !d->is_mem) return X86_UNKNOWN;
        op->op = OP_CMPXCHG8B;
        d->in->stores = 1;
        uses(d, X86_GPR_BITS(0) | X86_GPR_BITS(1) | X86_GPR_BITS(2) | X86_GPR_BITS(3));
        return X86_OK;
    default:
        return opcode >= 0x60 ? decode_lanes(d, opcode, col) : X86_UNKNOWN;
    }
}

enum { STRING_MOVS, STRING_CMPS, STRING_STOS, STRING_LODS, STRING_SCAS };

/* A4 .. AF without test */
static int decode_string(Decoder *d, int opcode, int bits) {
    static const uint8_t k_kind[6] = { STRING_MOVS, STRING_CMPS, 0, STRING_STOS, STRING_LODS, STRING_SCAS };
    const int kind = k_kind[(opcode - 0xA4) >> 1];
    if (d->seg != NO_REG) return X86_UNKNOWN;
    d->op->op = OP_STRING;
    d->op->a = (uint8_t)kind;
    d->op->b = (uint8_t)size_index(bits);
    d->op->imm = (uint32_t)d->rep;
    if (kind != STRING_STOS && kind != STRING_SCAS) uses(d, X86_GPR_BITS(6));
    if (kind != STRING_LODS) uses(d, X86_GPR_BITS(7));
    if (kind == STRING_STOS || kind == STRING_SCAS) uses(d, parts(0, bits));
    if (kind == STRING_LODS && !d->rep) sets(d, parts(0, bits));
    if (d->rep) {
        uses(d, X86_GPR_BITS(1));
        sets(d, X86_GPR_BITS(1));
    }
    d->in->stores = kind == STRING_MOVS || kind == STRING_STOS;
    return X86_OK;
}

/* C0 C1 D0 .. D3 */
static int decode_shift(Decoder *d, int opcode, int bits) {
    static const uint16_t k_quick[8] = { 0, 0, 0, 0, OP_SHL_RI, OP_SHR_RI, OP_SHL_RI, OP_SAR_RI };
    modrm(d);
    place(d, bits, 1, 1);
    d->op->op = OP_SHIFT;
    d->op->b = (uint8_t)((uint32_t)d->reg | size_index(bits) << 4);
    d->op->imm = opcode < 0xD0 ? fetch(d, 1) & 31 : opcode < 0xD2 ? 1u : BY_CL;
    if (d->op->imm == BY_CL) uses(d, parts(1, 8));
    else if (bits == 32 && !d->is_mem && d->op->imm && k_quick[d->reg]) d->op->op = k_quick[d->reg];
    return X86_OK;
}

static int unary(Decoder *d, int which, int bits) {
    if (d->lock && !d->is_mem) return X86_JUNK;
    place(d, bits, 1, 1);
    d->op->op = OP_UNARY;
    d->op->imm = (uint32_t)which | size_index(bits) << 4 | (uint32_t)d->lock << 8;
    if (!d->is_mem && bits == 32 && which == ALU_INC) d->op->op = OP_INC_R;
    if (!d->is_mem && bits == 32 && which == ALU_DEC) d->op->op = OP_DEC_R;
    return X86_OK;
}

/* F6 F7 FE FF */
static int decode_group(Decoder *d, int opcode, int bits) {
    X86Op *op = d->op;
    modrm(d);
    if (opcode < 0xF8) {
        if (d->reg < 2) return d->lock ? X86_JUNK : alu_constant(d, ALU_TEST, bits, fetch_immediate(d, bits));
        if (d->reg < 4) return unary(d, d->reg == 2 ? ALU_NOT : ALU_NEG, bits);
        if (d->lock) return X86_JUNK;
        place(d, bits, 1, 0);
        op->op = OP_MULDIV;
        op->imm = (uint32_t)(d->reg - 4) | size_index(bits) << 4;
        const uint32_t pair = bits == 8 ? parts(0, 16) : parts(0, bits) | parts(2, bits);
        uses(d, d->reg < 6 ? parts(0, bits) : pair);
        sets(d, pair);
        return X86_OK;
    }
    if (d->reg < 2) return unary(d, d->reg ? ALU_DEC : ALU_INC, bits);
    if (opcode == 0xFE || (d->reg != 2 && d->reg != 4 && d->reg != 6) || d->lock) return X86_JUNK;
    if (bits == 16) return X86_UNKNOWN;
    op->a = offset(d->rm, 32);
    if (d->reg == 6) {
        op->op = d->is_mem ? OP_PUSH_M : OP_PUSH_R;
        return X86_OK;
    }
    if (!d->is_mem) uses(d, parts(d->rm, 32));
    op->op = (uint16_t)((d->reg == 2 ? OP_CALL_R : OP_JUMP_R) + d->is_mem);
    d->in->flow = d->reg == 2 ? X86_CALL_PTR : X86_JUMP_PTR;
    d->in->table = d->reg == 4 && d->is_mem && op->base == NO_REG && op->index != NO_REG && op->shift == 2;
    return X86_OK;
}

static int decode_one(Decoder *d) {
    X86Op *op = d->op;
    int opcode;
    for (;;) {
        opcode = (int)fetch(d, 1);
        if (opcode == 0x66) d->op16 = 1;
        else if (opcode == 0xF2 || opcode == 0xF3) d->rep = opcode;
        else if (opcode == 0xF0) d->lock = 1;
        else if (opcode == 0x64) d->seg = FS_REG;
        else if (opcode == 0x65) return X86_JUNK;  /* gs has no meaning in a 32-bit program */
        else if (opcode != 0x26 && opcode != 0x2E && opcode != 0x36 && opcode != 0x3E) break;  /* flat segments */
        if (d->at > 14) return X86_JUNK;
    }
    op->seg = (uint8_t)d->seg;
    const int bits = d->op16 ? 16 : 32, wide = opcode & 1 ? bits : 8;

    if (opcode < 0x40 && (opcode & 7) < 6) {
        const int which = opcode >> 3, form = opcode & 7;
        if (form < 4) {
            modrm(d);
            return alu(d, which, wide, form >= 2);
        }
        d->rm = 0;
        return alu_constant(d, which, wide, fetch_immediate(d, wide));
    }
    switch (opcode) {
    case 0x0F: return decode_0f(d);
    case 0x80: case 0x81: case 0x82: case 0x83:  /* 82 is the same as 80 */
        modrm(d);
        return alu_constant(d, d->reg, wide, opcode == 0x83 ? fetch_signed8(d) : fetch_immediate(d, wide));
    case 0x86: case 0x87:
        modrm(d);
        uses(d, parts(d->reg, wide));
        sets(d, parts(d->reg, wide));
        op->a = offset(d->reg, wide);
        op->imm = size_index(wide);
        if (d->is_mem) {
            d->in->stores = 1;
            op->op = OP_EXCHANGE;
            op->imm <<= 4;
            return X86_OK;
        }
        op->op = OP_XCHG_RR;
        place_source(d, wide);
        sets(d, parts(d->rm, wide));
        return d->lock ? X86_JUNK : X86_OK;
    case 0xF6: case 0xF7: case 0xFE: case 0xFF: return decode_group(d, opcode, wide);
    default: break;
    }
    if (d->lock) return X86_JUNK;
    if (opcode >= 0x40 && opcode < 0x50) {
        d->rm = opcode & 7;
        return unary(d, opcode < 0x48 ? ALU_INC : ALU_DEC, bits);
    }
    if (opcode >= 0x50 && opcode < 0x60) {
        const int push = opcode < 0x58;
        op->a = offset(opcode & 7, 32);
        op->op = bits == 16 ? (push ? OP_PUSH16 : OP_POP16) : push ? OP_PUSH_R : OP_POP_R;
        return X86_OK;  /* saving and restoring is no use of the value, see rt_mods_x86.h */
    }
    if (opcode >= 0x70 && opcode < 0x80) return flow_to(d, OP_J_O + (opcode & 15), X86_BRANCH, fetch_signed8(d));
    if (opcode >= 0x91 && opcode < 0x98) {
        op->op = OP_XCHG_RR;
        op->a = offset(0, bits);
        op->b = offset(opcode & 7, bits);
        op->imm = size_index(bits);
        uses(d, parts(0, bits) | parts(opcode & 7, bits));
        sets(d, parts(0, bits) | parts(opcode & 7, bits));
        return X86_OK;
    }
    if (opcode >= 0xB0 && opcode < 0xC0) {
        const int n = opcode < 0xB8 ? 8 : bits;
        d->rm = opcode & 7;
        return alu_constant(d, ALU_MOV, n, fetch_immediate(d, n));
    }
    if (opcode >= 0xD8 && opcode < 0xE0) return decode_x87(d, opcode);

    switch (opcode) {
    case 0x06: case 0x0E: case 0x16: case 0x1E:
        op->op = OP_PUSH_SEG;
        op->imm = opcode == 0x0E ? 0x23u : 0x2Bu;
        return X86_OK;
    case 0x60: op->op = OP_PUSHAD; return bits == 16 ? X86_UNKNOWN : X86_OK;
    case 0x61: op->op = OP_POPAD; return bits == 16 ? X86_UNKNOWN : X86_OK;
    case 0x68: case 0x6A:
        op->op = OP_PUSH_I;
        op->imm = opcode == 0x68 ? fetch(d, 4) : fetch_signed8(d);
        return bits == 16 ? X86_UNKNOWN : X86_OK;
    case 0x69: case 0x6B:
        modrm(d);
        op->op = bits == 16 ? OP_IMUL16 : d->is_mem ? OP_IMUL_RMI : OP_IMUL_RRI;
        op->a = offset(d->reg, bits);
        op->imm = opcode == 0x6B ? fetch_signed8(d) : fetch_immediate(d, bits);
        op->to.target = 1;  /* for OP_IMUL16: three operands */
        place_source(d, bits);
        sets(d, parts(d->reg, bits));
        return X86_OK;
    case 0x84: case 0x85: modrm(d); return alu(d, ALU_TEST, wide, 0);
    case 0x88: case 0x89: case 0x8A: case 0x8B: modrm(d); return alu(d, ALU_MOV, wide, opcode >= 0x8A);
    case 0x8C: {  /* the selectors of a 32-bit process on 64-bit Windows: es cs ss ds fs gs */
        static const uint8_t k_selector[6] = { 0x2B, 0x23, 0x2B, 0x2B, 0x53, 0x2B };
        modrm(d);
        if (d->reg > 5) return X86_JUNK;
        const int n = d->is_mem ? 16 : bits;
        place(d, n, 0, 1);
        op->op = OP_MOV_SEG;
        op->imm = k_selector[d->reg];
        op->b = n == 16;
        return X86_OK;
    }
    case 0x8D:
        modrm(d);
        if (!d->is_mem) return X86_JUNK;
        op->seg = NO_REG;  /* lea ignores the segment */
        op->a = offset(d->reg, 32);
        op->op = op->index == NO_REG ? OP_LEA_BD : OP_LEA;
        sets(d, parts(d->reg, 32));
        return bits == 16 ? X86_UNKNOWN : X86_OK;
    case 0x8F:
        modrm(d);
        op->op = d->is_mem ? OP_POP_M : OP_POP_R;
        op->a = offset(d->rm, 32);
        d->in->stores = (uint8_t)d->is_mem;
        return d->reg ? X86_JUNK : bits == 16 ? X86_UNKNOWN : X86_OK;
    case 0x90: op->op = d->rep == 0xF3 ? OP_PAUSE : OP_NOP; return X86_OK;
    case 0x98:
        op->op = bits == 16 ? OP_CBW : OP_CWDE;
        uses(d, parts(0, bits == 16 ? 8 : 16));
        sets(d, parts(0, bits));
        return X86_OK;
    case 0x99:
        op->op = bits == 16 ? OP_CWD : OP_CDQ;
        uses(d, parts(0, bits));
        sets(d, parts(2, bits));
        return X86_OK;
    case 0x9B: op->op = OP_NOP; return X86_OK;  /* wait */
    case 0x9C: op->op = OP_PUSHFD; return bits == 16 ? X86_UNKNOWN : X86_OK;
    case 0x9D: op->op = OP_POPFD; return bits == 16 ? X86_UNKNOWN : X86_OK;
    case 0x9E: op->op = OP_SAHF; uses(d, parts(4, 8)); return X86_OK;
    case 0x9F: op->op = OP_LAHF; sets(d, parts(4, 8)); return X86_OK;
    case 0xA0: case 0xA1: case 0xA2: case 0xA3:
        op->disp = fetch(d, 4);
        d->is_mem = 1;
        d->reg = 0;
        return alu(d, ALU_MOV, wide, opcode < 0xA2);
    case 0xA4: case 0xA5: case 0xA6: case 0xA7: case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
        return decode_string(d, opcode, wide);
    case 0xA8: case 0xA9:
        d->rm = 0;
        return alu_constant(d, ALU_TEST, wide, fetch_immediate(d, wide));
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: return decode_shift(d, opcode, wide);
    case 0xC2: case 0xC3:
        op->imm = opcode == 0xC2 ? fetch(d, 2) : 0;
        return flow_to(d, OP_RET, X86_RETURN, 0);
    case 0xC4: case 0xC5: return fetch(d, 1) >= 0xC0 ? X86_UNKNOWN : X86_JUNK;  /* AVX, or les and lds */
    case 0xC6: case 0xC7:
        modrm(d);
        return d->reg ? X86_JUNK : alu_constant(d, ALU_MOV, wide, fetch_immediate(d, wide));
    case 0xC9: op->op = OP_LEAVE; return bits == 16 ? X86_UNKNOWN : X86_OK;
    case 0xCC: return flow_to(d, OP_INT3, X86_STOP, 0);
    case 0xD7:
        op->op = OP_XLAT;
        uses(d, parts(0, 8) | X86_GPR_BITS(3));
        sets(d, parts(0, 8));
        return X86_OK;
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: {
        static const uint16_t k_loop[4] = { OP_LOOPNE, OP_LOOPE, OP_LOOP, OP_JECXZ };
        uses(d, X86_GPR_BITS(1));
        return flow_to(d, k_loop[opcode - 0xE0], X86_BRANCH, fetch_signed8(d));
    }
    case 0xE8: return bits == 16 ? X86_JUNK : flow_to(d, OP_CALL_HERE, X86_CALL, fetch(d, 4));
    case 0xE9: return bits == 16 ? X86_JUNK : flow_to(d, OP_GOTO, X86_JUMP, fetch(d, 4));
    case 0xEB: return bits == 16 ? X86_JUNK : flow_to(d, OP_GOTO, X86_JUMP, fetch_signed8(d));
    case 0xF5: op->op = OP_CMC; return X86_OK;
    case 0xF8: op->op = OP_CLC; return X86_OK;
    case 0xF9: op->op = OP_STC; return X86_OK;
    case 0xFC: op->op = OP_CLD; return X86_OK;
    case 0xFD: op->op = OP_STD; return X86_OK;
    default: return X86_JUNK;
    }
}

/* Whether an instruction that writes its memory operand leaves the old value alone. */
static int only_writes(const Decoder *d) {
    if (!d->in->stores) return 0;
    switch (d->op->op) {
    case OP_UNARY: case OP_SHIFT: case OP_SHIFT_DOUBLE: case OP_LOCKED: case OP_EXCHANGE: case OP_CMPXCHG8B: case OP_BITTEST: return 0;
    default: return d->op->op < OP_ADD_RR_8 || d->op->op >= OP_MOV_RR_8;  /* the others are add .. test */
    }
}

static int decode_bytes(const uint8_t *bytes, uint32_t va, uint32_t room, X86Insn *out) {
    memset(out, 0, sizeof *out);
    out->op.base = out->op.index = NO_REG;
    Decoder d = { .bytes = bytes, .room = room, .in = out, .op = &out->op, .seg = NO_REG };
    const int result = decode_one(&d);
    if (result != X86_OK) return result;
    if (d.at > d.room || d.at > 15) return X86_JUNK;
    out->size = (uint8_t)d.at;
    out->op.va = va;
    out->op.next = va + d.at;
    if (out->flow == X86_JUMP || out->flow == X86_BRANCH || out->flow == X86_CALL) out->target += out->op.next;
    const int no_access = out->op.op == OP_LEA || out->op.op == OP_LEA_BD || out->op.op == OP_NOP;
    out->loads = (d.is_mem && !no_access && !only_writes(&d)) || (out->op.op == OP_STRING && out->op.a != STRING_STOS);
    return X86_OK;
}

int x86_decode(uint32_t va, uint32_t room, X86Insn *out) { return decode_bytes(MEM + va, va, room, out); }

/* ==== Program builder =========================================================================================== */

enum { MAX_PROGRAM = 60000, MAX_LATE = 64 };

typedef struct {
    X86Prog *p;
    uint32_t capacity;
    uint32_t *work;  /* guest addresses to decode from */
    uint32_t works, work_capacity;
    uint32_t late[MAX_LATE];  /* where unchanged code jumps into changed bytes: decoded when the rest is known */
    uint32_t lates;
    char *why;
    size_t why_size;
} Builder;

static int fail(Builder *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int fail(Builder *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b->why, b->why_size, fmt, ap);
    va_end(ap);
    return 0;
}

static uint32_t hash_va(uint32_t va) { return va * 0x9E3779B1u >> 8; }

int32_t x86_prog_find(const X86Prog *p, uint32_t va) {
    for (uint32_t k = hash_va(va);; ++k) {
        const uint32_t v = p->slots[k & p->slot_mask];
        if (!v) return -1;
        if (p->ops[v - 1u].va == va) return (int32_t)(v - 1u);
    }
}

static int grow(Builder *b) {
    X86Prog *p = b->p;
    const uint32_t n = b->capacity ? b->capacity * 2u : 256u, mask = n * 4u - 1u;
    X86Op *ops = realloc(p->ops, n * sizeof *ops);
    if (ops) p->ops = ops;
    X86Insn *insns = realloc(p->insns, n * sizeof *insns);
    if (insns) p->insns = insns;
    uint32_t *slots = calloc(mask + 1u, sizeof *slots);
    if (!ops || !insns || !slots) {
        free(slots);
        return fail(b, "out of memory");
    }
    for (uint32_t k = 0; k <= p->slot_mask; ++k) {
        if (!p->slots[k]) continue;
        uint32_t at = hash_va(ops[p->slots[k] - 1u].va);
        while (slots[at & mask]) ++at;
        slots[at & mask] = p->slots[k];
    }
    free(p->slots);
    p->slots = slots;
    p->slot_mask = mask;
    b->capacity = n;
    return 1;
}

/* Appends an instruction. `known`: x86_prog_find() shall find it. The jumps the builder adds itself have no address. */
static int append(Builder *b, const X86Insn *in, int known) {
    X86Prog *p = b->p;
    if (p->count >= MAX_PROGRAM) return fail(b, "the code from 0x%08X on is too large to follow", p->entry);
    if (p->count == b->capacity && !grow(b)) return 0;
    p->insns[p->count] = *in;
    p->ops[p->count] = in->op;
    ++p->count;
    if (known) {
        uint32_t k = hash_va(in->op.va);
        while (p->slots[k & p->slot_mask]) ++k;
        p->slots[k & p->slot_mask] = p->count;
    }
    return 1;
}

static int follow(Builder *b, uint32_t va) {
    if (b->works == b->work_capacity) {
        const uint32_t n = b->work_capacity ? b->work_capacity * 2u : 128u;
        uint32_t *work = realloc(b->work, n * sizeof *work);
        if (!work) return fail(b, "out of memory");
        b->work = work;
        b->work_capacity = n;
    }
    b->work[b->works++] = va;
    return 1;
}

/* A jump the original does not have: to code that is decoded already, or into another compiled function. */
static int append_jump(Builder *b, uint32_t from, uint32_t to, GuestFn fn) {
    X86Insn in;
    memset(&in, 0, sizeof in);
    in.op.base = in.op.index = in.op.seg = NO_REG;
    in.op.op = fn ? OP_JUMP_FN : OP_GOTO;
    in.op.va = from;
    in.op.next = to;
    in.flow = X86_JUMP;
    in.target = to;
    if (fn) in.op.to.fn = fn;
    return append(b, &in, 0);
}

/* The compiled function a jump from this program to `va` enters, or NULL when it stays inside. */
static GuestFn leaves(const X86Prog *p, uint32_t va) { return p->env->inside(p->owner, va) ? NULL : p->env->compiled(va); }

/* Bytes that are no code. Behind a call that never returns the compiler leaves data, and the compiled code ends there. */
static int append_junk(Builder *b, uint32_t va, int behind_call) {
    if (!b->p->env->room(va)) return fail(b, "0x%08X is reached, but no code is there", va);
    const uint8_t *at = MEM + va;
    if (!behind_call || b->p->env->changed(va, 1))
        return fail(b, "unknown instruction at 0x%08X: %02X %02X %02X %02X %02X", va, at[0], at[1], at[2], at[3], at[4]);
    X86Insn in;
    memset(&in, 0, sizeof in);
    in.op.base = in.op.index = in.op.seg = NO_REG;
    in.op.op = OP_TRAP;
    in.op.va = in.op.next = va;
    in.flow = X86_STOP;
    return append(b, &in, 1);
}

/* What a call enters: a compiled function, a subroutine the mod brings along, or what the compiled code would call. */
static int link_call(Builder *b, X86Insn *in) {
    const X86Env *env = b->p->env;
    const GuestFn fn = env->compiled(in->target);
    if (fn) {
        in->op.op = OP_CALL_FN;
        in->op.to.fn = fn;
    } else if (env->changed(in->op.va, in->size) || env->changed(in->target, 1)) {
        return follow(b, in->target);
    } else {
        in->op.op = OP_CALL_VA;
        in->op.imm = in->target;
    }
    return 1;
}

/* Goes on at the target of a jump inside the program. */
static int follow_jump(Builder *b, const X86Insn *in, uint32_t to) {
    const X86Env *env = b->p->env;
    if (!env->changed(to, 1) || env->changed(in->op.va, in->size)) return follow(b, to);
    for (uint32_t k = 0; k < b->lates; ++k)
        if (b->late[k] == to) return 1;
    if (b->lates == MAX_LATE) return fail(b, "the code jumps into the change at 0x%08X from too many places", to);
    b->late[b->lates++] = to;
    return 1;
}

/* The changed instruction that `va` is in the middle of, or 0. */
static uint32_t changed_around(const X86Prog *p, uint32_t va) {
    for (uint32_t back = 1; back < 15u; ++back) {
        const int32_t at = x86_prog_find(p, va - back);
        if (at >= 0 && p->insns[at].size > back && !p->insns[at].original && p->env->changed(va - back, p->insns[at].size)) return va - back;
    }
    return 0;
}

/* Decodes from `va` until the path ends or meets code that is there already. `original`: with the bytes the game had
 * before the change, until the path leaves the change. */
static int decode_path(Builder *b, uint32_t va, int original) {
    X86Prog *p = b->p;
    const X86Env *env = p->env;
    for (uint32_t since_call = 100;; ++since_call) {
        X86Insn in;
        uint8_t old[X86_ORIGINAL];
        original = original && env->changed(va, 1);
        if (original) env->original(va, old);
        const uint32_t room = original ? X86_ORIGINAL : env->room(va);
        const int result = original ? decode_bytes(old, va, room, &in) : room ? x86_decode(va, room, &in) : X86_JUNK;
        if (result != X86_OK) return append_junk(b, va, result == X86_JUNK && since_call < 3);
        in.original = (uint8_t)original;
        if (in.flow == X86_CALL || in.flow == X86_CALL_PTR) since_call = 0;
        if (in.flow == X86_CALL && !link_call(b, &in)) return 0;
        if (in.flow == X86_JUMP) {
            const GuestFn fn = leaves(p, in.target);
            if (fn) {
                in.op.op = OP_JUMP_FN;
                in.op.to.fn = fn;
            } else if (!follow_jump(b, &in, in.target)) {
                return 0;
            }
        }
        if (in.flow == X86_BRANCH && !leaves(p, in.target) && !follow_jump(b, &in, in.target)) return 0;
        if (!append(b, &in, 1)) return 0;
        if (in.flow == X86_JUMP_PTR) {
            uint32_t n = 0;
            const uint32_t *targets = env->switch_targets(va, &n);
            for (uint32_t k = 0; k < n; ++k)
                if (!leaves(p, targets[k]) && !follow_jump(b, &in, targets[k])) return 0;
        }
        if (in.flow == X86_JUMP || in.flow == X86_JUMP_PTR || in.flow == X86_RETURN || in.flow == X86_STOP) return 1;
        const uint32_t from = va;
        va = in.op.next;
        const GuestFn fn = leaves(p, va);
        const int32_t known = x86_prog_find(p, va);
        if (original && known >= 0 && env->changed(va, 1) && !p->insns[known].original)
            return fail(b, "the code jumps to 0x%08X, which the change replaces only in part", from);
        if (fn || known >= 0) return append_jump(b, from, va, fn);
    }
}

/* Turns guest addresses into indices. A branch into another function goes through a jump of its own. */
static int link_targets(Builder *b) {
    X86Prog *p = b->p;
    for (uint32_t k = 0, n = p->count; k < n; ++k) {
        const int flow = p->insns[k].flow, op = p->ops[k].op;
        if ((flow != X86_JUMP && flow != X86_BRANCH && flow != X86_CALL) || op == OP_JUMP_FN || op == OP_CALL_FN || op == OP_CALL_VA) continue;
        const uint32_t to = p->insns[k].target;
        int32_t at = x86_prog_find(p, to);
        if (at < 0) {
            const GuestFn fn = leaves(p, to);
            if (!fn) return fail(b, "0x%08X is reached but was not decoded", to);
            at = (int32_t)p->count;
            if (!append_jump(b, p->ops[k].va, to, fn)) return 0;
        }
        p->ops[k].to.target = (uint32_t)at;
    }
    return 1;
}

/* On a real CPU a jump into the middle of a changed instruction runs its second half as code. When the game's own code
 * does that, the author of the mod missed it, and the bytes the game had run instead. Anything else is refused. */
static int check_overlaps(Builder *b) {
    const X86Prog *p = b->p;
    for (uint32_t k = 0; k < p->count; ++k) {
        const X86Insn *in = &p->insns[k];
        const uint32_t va = p->ops[k].va;
        if (!in->size || !p->env->changed(va, in->size)) continue;
        const uint32_t around = in->original ? 0u : changed_around(p, va);
        if (around) return fail(b, "the code jumps to 0x%08X, the middle of the changed instruction at 0x%08X", va, around);
        if (in->original || (in->flow != X86_JUMP && in->flow != X86_BRANCH && in->flow != X86_CALL)) continue;
        const int32_t to = x86_prog_find(p, in->target);
        if (to >= 0 && p->insns[to].original) return fail(b, "the new code at 0x%08X jumps to 0x%08X, which it replaces", va, in->target);
    }
    return 1;
}

X86Prog *x86_prog_build(uint32_t owner, uint32_t entry, const X86Env *env, char *why, size_t why_size) {
    X86Prog *p = calloc(1, sizeof *p);
    Builder b = { .p = p, .why = why, .why_size = why_size };
    if (p) p->slots = calloc(1, sizeof *p->slots);  /* an empty table, so that the first lookup finds nothing */
    if (!p || !p->slots) {
        x86_prog_free(p);
        fail(&b, "out of memory");
        return NULL;
    }
    p->env = env;
    p->entry = entry;
    p->owner = owner;
    int ok = follow(&b, entry);
    while (ok && (b.works || b.lates)) {
        const int late = !b.works;
        const uint32_t va = late ? b.late[--b.lates] : b.work[--b.works];
        if (x86_prog_find(p, va) < 0) ok = decode_path(&b, va, late && changed_around(p, va));
    }
    ok = ok && link_targets(&b) && check_overlaps(&b);
    free(b.work);
    if (!ok) {
        x86_prog_free(p);
        return NULL;
    }
    p->start = (uint32_t)x86_prog_find(p, entry);
    return p;
}

uint32_t x86_prog_next(const X86Prog *p, uint32_t index, uint32_t *next, uint32_t room) {
    const X86Insn *in = &p->insns[index];
    const uint32_t op = p->ops[index].op;
    uint32_t n = 0;
    if (in->flow == X86_JUMP_PTR) {
        uint32_t count = 0;
        const uint32_t *targets = p->env->switch_targets(p->ops[index].va, &count);
        for (uint32_t k = 0; k < count && n < room; ++k) {
            const int32_t at = x86_prog_find(p, targets[k]);
            if (at >= 0) next[n++] = (uint32_t)at;
        }
        return n;
    }
    if (op == OP_GOTO || in->flow == X86_BRANCH || op == OP_CALL_HERE) next[n++] = p->ops[index].to.target;
    if (in->flow == X86_NEXT || in->flow == X86_BRANCH || in->flow == X86_CALL_PTR || op == OP_CALL_FN || op == OP_CALL_VA) next[n++] = index + 1u;
    return n;
}

void x86_prog_seal(X86Prog *p) {
    free(p->insns);
    p->insns = NULL;
}

void x86_prog_free(X86Prog *p) {
    if (!p) return;
    free(p->ops);
    free(p->insns);
    free(p->slots);
    free(p);
}

/* ==== Instructions that share a handler ========================================================================= */

/* `code` is the low half of the opcode of jcc, setcc and cmovcc. */
static int condition(uint32_t code, const Flags *f) {
    uint32_t v;
    switch (code >> 1 & 7u) {
    case 0: v = f->of; break;
    case 1: v = f->cf; break;
    case 2: v = f->zf; break;
    case 3: v = f->cf | f->zf; break;
    case 4: v = f->sf; break;
    case 5: v = f->pf; break;
    case 6: v = f->sf ^ f->of; break;
    default: v = f->zf | (f->sf ^ f->of); break;
    }
    return (int)((v ^ code) & 1u);
}

/* Integer operations for the rare forms, and for memory another thread may change at the same time. */
#define INTEGER_OP(N)                                                                                  \
    static uint##N##_t integer##N(uint32_t what, uint##N##_t a, uint##N##_t b, Flags *f) {             \
        switch (what) {                                                                                \
        case ALU_ADD: return add##N(a, b, f);                                                          \
        case ALU_ADC: return adc##N(a, b, f);                                                          \
        case ALU_SUB: return sub##N(a, b, f);                                                          \
        case ALU_SBB: return sbb##N(a, b, f);                                                          \
        case ALU_OR:  return logic##N((uint##N##_t)(a | b), f);                                        \
        case ALU_AND: return logic##N((uint##N##_t)(a & b), f);                                        \
        case ALU_XOR: return logic##N((uint##N##_t)(a ^ b), f);                                        \
        case ALU_INC: return inc##N(a, f);                                                             \
        case ALU_DEC: return dec##N(a, f);                                                             \
        case ALU_NEG: return neg##N(a, f);                                                             \
        default:      return (uint##N##_t)~a;                                                          \
        }                                                                                              \
    }                                                                                                  \
    static void locked##N(uint32_t what, uint8_t *at, uint##N##_t b, Flags *f) {                       \
        uint##N##_t *const p = (uint##N##_t *)(void *)at;                                              \
        const Flags before = *f;                                                                       \
        uint##N##_t old = __atomic_load_n(p, __ATOMIC_SEQ_CST), now;                                   \
        do {                                                                                           \
            *f = before;                                                                               \
            now = integer##N(what, old, b, f);                                                         \
        } while (!__atomic_compare_exchange_n(p, &old, now, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));   \
    }                                                                                                  \
    static uint##N##_t shift##N(uint32_t what, uint##N##_t a, uint32_t n, Flags *f) {                  \
        switch (what) {                                                                                \
        case 0: return rol##N(a, n, f);                                                                \
        case 1: return ror##N(a, n, f);                                                                \
        case 2: return rcl##N(a, n, f);                                                                \
        case 3: return rcr##N(a, n, f);                                                                \
        case 5: return shr##N(a, n, f);                                                                \
        case 7: return sar##N(a, n, f);                                                                \
        default: return shl##N(a, n, f);                                                               \
        }                                                                                              \
    }                                                                                                  \
    /* 0 xchg, 1 xadd, 2 cmpxchg. The first two load the register, cmpxchg may load eax (`acc`). */     \
    static void exchange##N(uint32_t what, uint8_t *at, uint8_t *reg, uint32_t *acc, Flags *f) {       \
        uint##N##_t *const p = (uint##N##_t *)(void *)at, with, old;                                   \
        memcpy(&with, reg, sizeof with);                                                               \
        if (what == 2) {                                                                               \
            old = (uint##N##_t)*acc;                                                                   \
            __atomic_compare_exchange_n(p, &old, with, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);         \
            (void)sub##N((uint##N##_t)*acc, old, f);                                                   \
            memcpy(acc, &old, sizeof old);                                                             \
            return;                                                                                    \
        }                                                                                              \
        old = what ? __atomic_fetch_add(p, with, __ATOMIC_SEQ_CST) : __atomic_exchange_n(p, with, __ATOMIC_SEQ_CST); \
        if (what) (void)add##N(old, with, f);                                                          \
        memcpy(reg, &old, sizeof old);                                                                 \
    }
INTEGER_OP(8)
INTEGER_OP(16)
INTEGER_OP(32)

/* mul, imul, div, idiv by edx:eax with one operand. x86 raises an exception when a quotient does not fit. The compiled
 * code does not, so this does not either. Division by zero gives 0, as ARM64 does. */
static void multiply_divide(uint32_t kind, uint32_t size, uint32_t v, uint32_t *eax, uint32_t *edx, Flags *f) {
    const uint32_t bits = 8u << size, mask = size == 2 ? ~0u : (1u << bits) - 1u;
    const uint64_t uv = v & mask;
    const int64_t sv = size == 2 ? (int32_t)v : size ? (int16_t)v : (int8_t)v;
    const uint32_t a = *eax & mask;
    uint32_t lo, hi;
    if (kind == 0) {
        const uint64_t p = (uint64_t)a * uv;
        lo = (uint32_t)p & mask;
        hi = (uint32_t)(p >> bits) & mask;
        f->cf = f->of = hi != 0;
    } else if (kind == 1) {
        const int64_t p = sv * (size == 2 ? (int32_t)a : size ? (int16_t)a : (int8_t)a);
        lo = (uint32_t)p & mask;
        hi = (uint32_t)((uint64_t)p >> bits) & mask;
        f->cf = f->of = p != (size == 2 ? (int32_t)p : size ? (int16_t)p : (int8_t)p);
    } else {
        const uint64_t n = size ? (uint64_t)(*edx & mask) << bits | a : *eax & 0xFFFFu;
        if (kind == 2) {
            lo = (uint32_t)(uv ? n / uv : 0) & mask;
            hi = (uint32_t)(uv ? n % uv : n) & mask;
        } else {
            const int64_t sn = size == 2 ? (int64_t)n : size ? (int32_t)(uint32_t)n : (int16_t)(uint16_t)n;
            /* -1 apart: the smallest number divided by it does not fit even here */
            const uint64_t q = sv == 0 ? 0 : sv == -1 ? 0u - (uint64_t)sn : (uint64_t)(sn / sv);
            lo = (uint32_t)q & mask;
            hi = (uint32_t)((uint64_t)sn - q * (uint64_t)sv) & mask;
        }
    }
    if (size == 0) {
        *eax = (*eax & 0xFFFF0000u) | hi << 8 | lo;
        return;
    }
    *eax = (*eax & ~mask) | lo;
    *edx = (*edx & ~mask) | hi;
}

/* One string instruction with its repeat prefix. r is the register file. */
static void string_op(const X86Op *o, const CPU *c, uint32_t *r, Flags *f) {
    const uint32_t bytes = 1u << o->b, step = c->df ? 0u - bytes : bytes, kind = o->a;
    const uint64_t length = (uint64_t)r[1] * bytes;
    if (o->imm && !c->df && kind == STRING_MOVS && r[7] - r[6] >= length && r[7] + length <= 0x100000000u && r[6] + length <= 0x100000000u) {
        memmove(MEM + r[7], MEM + r[6], (size_t)length);  /* the usual memcpy: no byte is read after it was written */
        r[6] += (uint32_t)length;
        r[7] += (uint32_t)length;
        r[1] = 0;
        return;
    }
    uint32_t n = o->imm ? r[1] : 1u;
    while (n) {
        uint32_t a = 0, b = 0;
        if (kind == STRING_MOVS || kind == STRING_CMPS || kind == STRING_LODS) memcpy(&a, MEM + r[6], bytes);
        else memcpy(&a, &r[0], bytes);
        if (kind == STRING_CMPS || kind == STRING_SCAS) memcpy(&b, MEM + r[7], bytes);
        else if (kind == STRING_LODS) memcpy(&r[0], &a, bytes);
        else memcpy(MEM + r[7], &a, bytes);
        if (kind != STRING_STOS && kind != STRING_SCAS) r[6] += step;
        if (kind != STRING_LODS) r[7] += step;
        --n;
        if (kind != STRING_CMPS && kind != STRING_SCAS) continue;
        if (bytes == 1) (void)sub8((uint8_t)a, (uint8_t)b, f);
        else if (bytes == 2) (void)sub16((uint16_t)a, (uint16_t)b, f);
        else (void)sub32(a, b, f);
        if (o->imm == 0xF3 ? !f->zf : f->zf) break;
    }
    if (o->imm) r[1] = n;
}

/* -- x87 -- */
static double x87_arith(uint32_t what, double a, double b) {
    switch (what) {
    case 0: return a + b;
    case 1: return a * b;
    case 4: return a - b;
    case 5: return b - a;
    case 6: return a / b;
    default: return b / a;
    }
}

/* `code` is the opcode's low digit and modrm.reg, both in octal. */
static void x87_memory(CPU *c, uint32_t code, uint32_t at) {
    const uint32_t reg = code & 7u;
    if (!(code & 010u)) {  /* D8, DA, DC, DE: arithmetic with float, int32, double, int16 */
        const uint32_t row = code >> 4;
        const double v = row == 0 ? (double)MF32(at) : row == 1 ? (double)(int32_t)M32(at) : row == 2 ? MF64(at) : (double)(int16_t)M16(at);
        if (reg != 2 && reg != 3) {
            ST(0) = x87_arith(reg, ST(0), v);
            return;
        }
        fcompare(c, ST(0), v);
        if (reg == 3) fpop(c);
        return;
    }
    switch (code) {
    case 010: fpush(c, (double)MF32(at)); break;
    case 012: MF32(at) = (float)ST(0); break;
    case 013: MF32(at) = (float)ST(0); fpop(c); break;
    case 014: fpu_env(c, at, 1); break;
    case 015: c->fpu_cw = M16(at); break;
    case 016: fpu_env(c, at, 0); break;
    case 017: M16(at) = c->fpu_cw; break;
    case 030: fpush(c, (double)(int32_t)M32(at)); break;
    case 031: M32(at) = (uint32_t)fistt32(ST(0)); fpop(c); break;
    case 032: M32(at) = (uint32_t)fist32(c, ST(0)); break;
    case 033: M32(at) = (uint32_t)fist32(c, ST(0)); fpop(c); break;
    case 035: fpush(c, f80_load(at)); break;
    case 037: f80_store(at, ST(0)); fpop(c); break;
    case 050: fpush(c, MF64(at)); break;
    case 051: M64(at) = (uint64_t)fistt64(ST(0)); fpop(c); break;
    case 052: MF64(at) = ST(0); break;
    case 053: MF64(at) = ST(0); fpop(c); break;
    case 054: fpu_env(c, at, 3); break;
    case 056: fpu_env(c, at, 2); break;
    case 057: M16(at) = fstatus(c); break;
    case 070: fpush(c, (double)(int16_t)M16(at)); break;
    case 071: M16(at) = (uint16_t)fistt16(ST(0)); fpop(c); break;
    case 072: M16(at) = (uint16_t)fist16(c, ST(0)); break;
    case 073: M16(at) = (uint16_t)fist16(c, ST(0)); fpop(c); break;
    case 075: fpush(c, (double)(int64_t)M64(at)); break;
    default:  M64(at) = (uint64_t)fist64(c, ST(0)); fpop(c); break;
    }
}

/* D9 E0 .. D9 FF, by the low six bits of modrm in octal */
static void x87_function(CPU *c, uint32_t low) {
    switch (low) {
    case 040: ST(0) = -ST(0); break;
    case 041: ST(0) = fabs(ST(0)); break;
    case 044: fcompare(c, ST(0), 0.0); break;
    case 045: fxam(c); break;
    case 050: fpush(c, 1.0); break;
    case 051: fpush(c, 3.32192809488736234787); break;   /* log2(10) */
    case 052: fpush(c, M_LOG2E); break;
    case 053: fpush(c, M_PI); break;
    case 054: fpush(c, 0.301029995663981195214); break;  /* log10(2) */
    case 055: fpush(c, M_LN2); break;
    case 056: fpush(c, 0.0); break;
    case 060: ST(0) = exp2(ST(0)) - 1.0; break;
    case 061: ST(1) = ST(1) * log2(ST(0)); fpop(c); break;
    case 062: ST(0) = tan(ST(0)); fpush(c, 1.0); c->c2 = 0; break;
    case 063: ST(1) = atan2(ST(1), ST(0)); fpop(c); break;
    case 065: fprem(c, 1); break;
    case 066: c->top = (c->top - 1u) & 7u; break;
    case 067: c->top = (c->top + 1u) & 7u; break;
    case 070: fprem(c, 0); break;
    case 071: ST(1) = ST(1) * log2(ST(0) + 1.0); fpop(c); break;
    case 072: ST(0) = sqrt(ST(0)); break;
    case 073: {
        const double v = ST(0);
        ST(0) = sin(v);
        fpush(c, cos(v));
        c->c2 = 0;
        break;
    }
    case 074: ST(0) = fround(c, ST(0)); break;
    case 075: ST(0) = ldexp(ST(0), (int)trunc(ST(1))); break;
    case 076: ST(0) = sin(ST(0)); c->c2 = 0; break;
    case 077: ST(0) = cos(ST(0)); c->c2 = 0; break;
    default: break;  /* fnop */
    }
}

static void compare_flags(double a, double b, Flags *f) {
    const uint32_t nan = a != a || b != b;
    f->zf = nan | (a == b);
    f->pf = nan;
    f->cf = nan | (a < b);
    f->of = f->sf = 0;
}

static void x87_register(CPU *c, uint32_t opcode, uint32_t low, Flags *f) {
    const uint32_t reg = low >> 3, k = low & 7u;
    const double top = ST(0), other = ST(k);
    switch (opcode) {
    case 0xD8:
        if (reg != 2 && reg != 3) {
            ST(0) = x87_arith(reg, top, other);
            return;
        }
        fcompare(c, top, other);
        if (reg == 3) fpop(c);
        return;
    case 0xD9:
        if (reg == 0) {
            fpush(c, other);
        } else if (reg == 1) {
            ST(0) = other;
            ST(k) = top;
        } else {
            x87_function(c, low);
        }
        return;
    case 0xDC: case 0xDE:
        if (reg == 3) {  /* fcompp */
            fcompare(c, top, other);
            fpop(c);
            fpop(c);
            return;
        }
        /* ST(k) is the destination here, and sub/subr and div/divr are swapped in the encoding. */
        ST(k) = x87_arith(reg >= 4 ? reg ^ 1u : reg, other, top);
        if (opcode == 0xDE) fpop(c);
        return;
    case 0xDA: case 0xDB:
        if (reg < 4) {
            static const uint8_t k_condition[4] = { 2, 4, 6, 10 };  /* b e be p */
            if (condition(k_condition[reg] | (opcode & 1u), f)) ST(0) = other;
        } else if (opcode == 0xDA) {  /* fucompp */
            fcompare(c, top, other);
            fpop(c);
            fpop(c);
        } else if (reg == 4) {  /* fnclex, fninit */
            c->c0 = c->c1 = c->c2 = c->c3 = 0;
            if (k == 3) {
                c->top = 0;
                c->fpu_cw = 0x37F;
            }
        } else {
            compare_flags(top, other, f);
        }
        return;
    case 0xDD:
        if (reg == 2 || reg == 3) ST(k) = top;
        if (reg >= 4) fcompare(c, top, other);
        if (reg == 3 || reg == 5) fpop(c);
        return;
    default:  /* DF */
        if (reg >= 5) compare_flags(top, other, f);
        fpop(c);
        return;
    }
}

/* -- vectors -- */
#define EACH(n, body) for (int k = 0; k < (n); ++k) { body; } break

static int float_predicate(uint32_t which, double a, double b) {
    const int v = (which & 3u) == 0 ? a == b : (which & 3u) == 1 ? a < b : (which & 3u) == 2 ? a <= b : a != a || b != b;
    return which & 4u ? !v : v;
}

/* The source is copied first, because it may be the destination. */
static void sse_op(uint32_t what, uint32_t imm, Xmm *d, const Xmm *source) {
    const Xmm s = *source, o = *d;
    switch (what) {
    case S_ADDPD: EACH(2, d->d[k] += s.d[k]);
    case S_ADDSD: d->d[0] += s.d[0]; break;
    case S_MULPD: EACH(2, d->d[k] *= s.d[k]);
    case S_MULSD: d->d[0] *= s.d[0]; break;
    case S_SUBPD: EACH(2, d->d[k] -= s.d[k]);
    case S_SUBSD: d->d[0] -= s.d[0]; break;
    case S_DIVPD: EACH(2, d->d[k] /= s.d[k]);
    case S_DIVSD: d->d[0] /= s.d[0]; break;
    case S_MINPS: EACH(4, d->f[k] = o.f[k] < s.f[k] ? o.f[k] : s.f[k]);
    case S_MINPD: EACH(2, d->d[k] = o.d[k] < s.d[k] ? o.d[k] : s.d[k]);
    case S_MINSS: d->f[0] = o.f[0] < s.f[0] ? o.f[0] : s.f[0]; break;
    case S_MINSD: d->d[0] = o.d[0] < s.d[0] ? o.d[0] : s.d[0]; break;
    case S_MAXPS: EACH(4, d->f[k] = o.f[k] > s.f[k] ? o.f[k] : s.f[k]);
    case S_MAXPD: EACH(2, d->d[k] = o.d[k] > s.d[k] ? o.d[k] : s.d[k]);
    case S_MAXSS: d->f[0] = o.f[0] > s.f[0] ? o.f[0] : s.f[0]; break;
    case S_MAXSD: d->d[0] = o.d[0] > s.d[0] ? o.d[0] : s.d[0]; break;
    case S_SQRTPS: EACH(4, d->f[k] = sqrtf(s.f[k]));
    case S_SQRTPD: EACH(2, d->d[k] = sqrt(s.d[k]));
    case S_SQRTSS: d->f[0] = sqrtf(s.f[0]); break;
    case S_SQRTSD: d->d[0] = sqrt(s.d[0]); break;
    case S_RCPPS: EACH(4, d->f[k] = 1.0f / s.f[k]);
    case S_RCPSS: d->f[0] = 1.0f / s.f[0]; break;
    case S_RSQRTPS: EACH(4, d->f[k] = 1.0f / sqrtf(s.f[k]));
    case S_RSQRTSS: d->f[0] = 1.0f / sqrtf(s.f[0]); break;
    case S_CMPPS: EACH(4, d->u[k] = float_predicate(imm, o.f[k], s.f[k]) ? ~0u : 0u);
    case S_CMPPD: EACH(2, d->q[k] = float_predicate(imm, o.d[k], s.d[k]) ? ~0ull : 0ull);
    case S_CMPSS: d->u[0] = float_predicate(imm, o.f[0], s.f[0]) ? ~0u : 0u; break;
    case S_CMPSD: d->q[0] = float_predicate(imm, o.d[0], s.d[0]) ? ~0ull : 0ull; break;
    case S_AND: EACH(2, d->q[k] = o.q[k] & s.q[k]);
    case S_ANDN: EACH(2, d->q[k] = ~o.q[k] & s.q[k]);
    case S_OR: EACH(2, d->q[k] = o.q[k] | s.q[k]);
    case S_XOR: EACH(2, d->q[k] = o.q[k] ^ s.q[k]);
    case S_UNPCKLPS: d->u[1] = s.u[0]; d->u[2] = o.u[1]; d->u[3] = s.u[1]; break;
    case S_UNPCKHPS: d->u[0] = o.u[2]; d->u[1] = s.u[2]; d->u[2] = o.u[3]; d->u[3] = s.u[3]; break;
    case S_UNPCKLPD: case S_HIGH_HALF: d->q[1] = s.q[0]; break;
    case S_UNPCKHPD: d->q[0] = o.q[1]; d->q[1] = s.q[1]; break;
    case S_SHUFPS: EACH(4, d->u[k] = (k < 2 ? &o : &s)->u[imm >> 2 * k & 3]);
    case S_SHUFPD: d->q[0] = o.q[imm & 1]; d->q[1] = s.q[imm >> 1 & 1]; break;
    case S_PSHUFD: EACH(4, d->u[k] = s.u[imm >> 2 * k & 3]);
    case S_PSHUFLW: d->q[1] = s.q[1]; EACH(4, d->w[k] = s.w[imm >> 2 * k & 3]);
    case S_PSHUFHW: d->q[0] = s.q[0]; EACH(4, d->w[4 + k] = s.w[4 + (imm >> 2 * k & 3)]);
    case S_MOVSS: d->u[0] = s.u[0]; break;
    case S_MOVSD: case S_LOW_HALF: d->q[0] = s.q[0]; break;
    case S_MOVQ: d->q[0] = s.q[0]; d->q[1] = 0; break;
    case S_MOVHLPS: d->q[0] = s.q[1]; break;
    case S_MOVD: d->q[0] = s.u[0]; d->q[1] = 0; break;
    case S_MOVSLDUP: d->u[0] = d->u[1] = s.u[0]; d->u[2] = d->u[3] = s.u[2]; break;
    case S_MOVSHDUP: d->u[0] = d->u[1] = s.u[1]; d->u[2] = d->u[3] = s.u[3]; break;
    case S_MOVDDUP: d->q[0] = d->q[1] = s.q[0]; break;
    case S_HADDPS: EACH(4, const Xmm *const from = k < 2 ? &o : &s; d->f[k] = from->f[2 * k & 3] + from->f[(2 * k & 3) + 1]);
    case S_HADDPD: d->d[0] = o.d[0] + o.d[1]; d->d[1] = s.d[0] + s.d[1]; break;
    case S_CVTSI2SS: d->f[0] = (float)s.i[0]; break;
    case S_CVTSI2SD: d->d[0] = (double)s.i[0]; break;
    case S_CVTSS2SD: d->d[0] = (double)s.f[0]; break;
    case S_CVTSD2SS: d->f[0] = (float)s.d[0]; break;
    case S_CVTPS2PD: d->d[0] = (double)s.f[0]; d->d[1] = (double)s.f[1]; break;
    case S_CVTPD2PS: d->f[0] = (float)s.d[0]; d->f[1] = (float)s.d[1]; d->q[1] = 0; break;
    case S_CVTDQ2PS: EACH(4, d->f[k] = (float)s.i[k]);
    case S_CVTPS2DQ: EACH(4, d->i[k] = cvt_f2i(nearbyintf(s.f[k])));
    case S_CVTTPS2DQ: EACH(4, d->i[k] = cvt_f2i(truncf(s.f[k])));
    case S_CVTDQ2PD: d->d[0] = s.i[0]; d->d[1] = s.i[1]; break;
    case S_CVTPD2DQ: d->i[0] = cvt_d2i(nearbyint(s.d[0])); d->i[1] = cvt_d2i(nearbyint(s.d[1])); d->q[1] = 0; break;
    case S_CVTTPD2DQ: d->i[0] = cvt_d2i(trunc(s.d[0])); d->i[1] = cvt_d2i(trunc(s.d[1])); d->q[1] = 0; break;
    default: d->w[imm & 7] = (uint16_t)s.u[0]; break;  /* S_PINSRW */
    }
}

static uint32_t sse_result(uint32_t what, uint32_t imm, const Xmm *s) {
    uint32_t v = 0;
    switch (what) {
    case S_CVTSS2SI: return (uint32_t)cvt_f2i(nearbyintf(s->f[0]));
    case S_CVTTSS2SI: return (uint32_t)cvt_f2i(truncf(s->f[0]));
    case S_CVTSD2SI: return (uint32_t)cvt_d2i(nearbyint(s->d[0]));
    case S_CVTTSD2SI: return (uint32_t)cvt_d2i(trunc(s->d[0]));
    case S_MOVMSKPS: EACH(4, v |= s->u[k] >> 31 << k);
    case S_MOVMSKPD: EACH(2, v |= (uint32_t)(s->q[k] >> 63) << k);
    case S_PMOVMSKB: EACH(16, v |= (uint32_t)(s->b[k] >> 7) << k);
    default: v = s->w[imm & 7]; break;
    }
    return v;
}

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Shifts every lane by the same count. `what` is modrm.reg of the forms with a constant: 2 right, 4 right with the sign,
 * 6 left. A count of the lane's width or more clears the lane, or fills it with the sign. */
static void shift_lanes(uint32_t what, uint32_t size, uint64_t count, Xmm *d, int bytes) {
    const uint32_t bits = 16u << size;
    for (int k = 0; k < bytes / (2 << size); ++k) {
        uint64_t v = size == 0 ? d->w[k] : size == 1 ? d->u[k] : d->q[k];
        if (what == 4) {
            const int64_t with_sign = size == 0 ? (int16_t)(uint16_t)v : (int32_t)(uint32_t)v;
            v = (uint64_t)(with_sign >> (count >= bits ? bits - 1u : count));
        } else {
            v = count >= bits ? 0 : what == 2 ? v >> count : v << count;
        }
        if (size == 0) d->w[k] = (uint16_t)v;
        else if (size == 1) d->u[k] = (uint32_t)v;
        else d->q[k] = v;
    }
}

/* psrlw .. pslldq with a constant. modrm.reg 3 and 7 shift the whole register by bytes. */
static void shift_by_constant(uint32_t what, uint32_t size, uint32_t count, Xmm *d, int bytes) {
    if (what != 3 && what != 7) {
        shift_lanes(what, size, count, d, bytes);
        return;
    }
    const Xmm o = *d;
    const int n = count > 15u ? 16 : (int)count;
    for (int k = 0; k < 16; ++k) {
        const int from = what == 3 ? k + n : k - n;
        d->b[k] = from >= 0 && from < 16 ? o.b[from] : 0;
    }
}

/* Integer lanes by the opcode behind 0F, for the first `bytes` of the register: 8 for mmx, 16 for xmm. */
static void lanes_op(uint32_t opcode, Xmm *d, const Xmm *source, int bytes) {
    const Xmm s = *source, o = *d;
    const int nb = bytes, nw = bytes / 2, nd = bytes / 4, nq = bytes / 8;
#define SW(v, k) ((int)(int16_t)(v).w[k])
#define SB(v, k) ((int)(int8_t)(v).b[k])
    switch (opcode) {
    case 0x60: EACH(nb / 2, d->b[2 * k] = o.b[k]; d->b[2 * k + 1] = s.b[k]);
    case 0x61: EACH(nw / 2, d->w[2 * k] = o.w[k]; d->w[2 * k + 1] = s.w[k]);
    case 0x62: EACH(nd / 2, d->u[2 * k] = o.u[k]; d->u[2 * k + 1] = s.u[k]);
    case 0x63: EACH(nb, d->b[k] = (uint8_t)clamp(k < nw ? SW(o, k) : SW(s, k - nw), -128, 127));
    case 0x64: EACH(nb, d->b[k] = SB(o, k) > SB(s, k) ? 0xFF : 0);
    case 0x65: EACH(nw, d->w[k] = SW(o, k) > SW(s, k) ? 0xFFFF : 0);
    case 0x66: EACH(nd, d->u[k] = o.i[k] > s.i[k] ? ~0u : 0u);
    case 0x67: EACH(nb, d->b[k] = (uint8_t)clamp(k < nw ? SW(o, k) : SW(s, k - nw), 0, 255));
    case 0x68: EACH(nb / 2, d->b[2 * k] = o.b[nb / 2 + k]; d->b[2 * k + 1] = s.b[nb / 2 + k]);
    case 0x69: EACH(nw / 2, d->w[2 * k] = o.w[nw / 2 + k]; d->w[2 * k + 1] = s.w[nw / 2 + k]);
    case 0x6A: EACH(nd / 2, d->u[2 * k] = o.u[nd / 2 + k]; d->u[2 * k + 1] = s.u[nd / 2 + k]);
    case 0x6B: EACH(nw, d->w[k] = (uint16_t)clamp(k < nd ? o.i[k] : s.i[k - nd], -32768, 32767));
    case 0x6C: d->q[1] = s.q[0]; break;
    case 0x6D: d->q[0] = o.q[1]; d->q[1] = s.q[1]; break;
    case 0x74: EACH(nb, d->b[k] = o.b[k] == s.b[k] ? 0xFF : 0);
    case 0x75: EACH(nw, d->w[k] = o.w[k] == s.w[k] ? 0xFFFF : 0);
    case 0x76: EACH(nd, d->u[k] = o.u[k] == s.u[k] ? ~0u : 0u);
    case 0xD1: case 0xD2: case 0xD3: shift_lanes(2, opcode - 0xD1u, s.q[0], d, bytes); break;
    case 0xE1: case 0xE2: shift_lanes(4, opcode - 0xE1u, s.q[0], d, bytes); break;
    case 0xF1: case 0xF2: case 0xF3: shift_lanes(6, opcode - 0xF1u, s.q[0], d, bytes); break;
    case 0xD4: EACH(nq, d->q[k] += s.q[k]);
    case 0xD5: EACH(nw, d->w[k] = (uint16_t)(SW(o, k) * SW(s, k)));
    case 0xD8: EACH(nb, d->b[k] = (uint8_t)clamp(o.b[k] - s.b[k], 0, 255));
    case 0xD9: EACH(nw, d->w[k] = (uint16_t)clamp(o.w[k] - s.w[k], 0, 65535));
    case 0xDA: EACH(nb, d->b[k] = o.b[k] < s.b[k] ? o.b[k] : s.b[k]);
    case 0xDB: EACH(nq, d->q[k] &= s.q[k]);
    case 0xDC: EACH(nb, d->b[k] = (uint8_t)clamp(o.b[k] + s.b[k], 0, 255));
    case 0xDD: EACH(nw, d->w[k] = (uint16_t)clamp(o.w[k] + s.w[k], 0, 65535));
    case 0xDE: EACH(nb, d->b[k] = o.b[k] > s.b[k] ? o.b[k] : s.b[k]);
    case 0xDF: EACH(nq, d->q[k] = ~o.q[k] & s.q[k]);
    case 0xE0: EACH(nb, d->b[k] = (uint8_t)((o.b[k] + s.b[k] + 1) >> 1));
    case 0xE3: EACH(nw, d->w[k] = (uint16_t)((o.w[k] + s.w[k] + 1) >> 1));
    case 0xE4: EACH(nw, d->w[k] = (uint16_t)((uint32_t)o.w[k] * s.w[k] >> 16));
    case 0xE5: EACH(nw, d->w[k] = (uint16_t)((uint32_t)(SW(o, k) * SW(s, k)) >> 16));
    case 0xE8: EACH(nb, d->b[k] = (uint8_t)clamp(SB(o, k) - SB(s, k), -128, 127));
    case 0xE9: EACH(nw, d->w[k] = (uint16_t)clamp(SW(o, k) - SW(s, k), -32768, 32767));
    case 0xEA: EACH(nw, d->w[k] = SW(o, k) < SW(s, k) ? o.w[k] : s.w[k]);
    case 0xEB: EACH(nq, d->q[k] |= s.q[k]);
    case 0xEC: EACH(nb, d->b[k] = (uint8_t)clamp(SB(o, k) + SB(s, k), -128, 127));
    case 0xED: EACH(nw, d->w[k] = (uint16_t)clamp(SW(o, k) + SW(s, k), -32768, 32767));
    case 0xEE: EACH(nw, d->w[k] = SW(o, k) > SW(s, k) ? o.w[k] : s.w[k]);
    case 0xEF: EACH(nq, d->q[k] ^= s.q[k]);
    case 0xF4: EACH(nq, d->q[k] = (uint64_t)o.u[2 * k] * s.u[2 * k]);
    case 0xF5: EACH(nd, d->u[k] = (uint32_t)(SW(o, 2 * k) * SW(s, 2 * k)) + (uint32_t)(SW(o, 2 * k + 1) * SW(s, 2 * k + 1)));
    case 0xF6:
        for (int k = 0; k < nq; ++k) {
            uint32_t sum = 0;
            for (int j = 8 * k; j < 8 * k + 8; ++j) sum += (uint32_t)(o.b[j] > s.b[j] ? o.b[j] - s.b[j] : s.b[j] - o.b[j]);
            d->q[k] = sum;
        }
        break;
    case 0xF8: EACH(nb, d->b[k] = (uint8_t)(o.b[k] - s.b[k]));
    case 0xF9: EACH(nw, d->w[k] = (uint16_t)(o.w[k] - s.w[k]));
    case 0xFA: EACH(nd, d->u[k] -= s.u[k]);
    case 0xFB: EACH(nq, d->q[k] -= s.q[k]);
    case 0xFC: EACH(nb, d->b[k] = (uint8_t)(o.b[k] + s.b[k]));
    case 0xFD: EACH(nw, d->w[k] = (uint16_t)(o.w[k] + s.w[k]));
    default: EACH(nd, d->u[k] += s.u[k]);  /* FE */
    }
#undef SW
#undef SB
}

/* ==== The loop ================================================================================================== */

#if defined(__aarch64__)
#define PAUSE_CPU() __asm__ volatile("yield" ::: "memory")
#define FENCE_ALL() __asm__ volatile("dmb ish" ::: "memory")
#else
#define PAUSE_CPU() __asm__ volatile("pause" ::: "memory")
#define FENCE_ALL() __asm__ volatile("mfence" ::: "memory")
#endif

typedef uint8_t mem8;
typedef u16u mem16;
typedef u32u mem32;

/* Flags are kept as the values they come from and evaluated by the few instructions that read them:
 * CF = cf, ZF = !zr, SF = top bit of sr, OF = top bit of ov, PF = parity of the low byte of pr. */
#define TOP(N, v) ((uint32_t)(v) << (32 - N))
#define RESULT(N, y) do { zr = pr = (y); sr = TOP(N, y); } while (0)
#define FLAGS_OUT() do { fl.cf = cf; fl.zf = zr == 0; fl.sf = sr >> 31; fl.of = ov >> 31; fl.pf = par8(pr); } while (0)
#define FLAGS_IN() do { cf = fl.cf; zr = !fl.zf; sr = fl.sf << 31; ov = fl.of << 31; pr = !fl.pf; } while (0)

#define AGAIN goto *k_labels[o->op]
#define NEXT do { ++o; AGAIN; } while (0)
#define REG(N, at) (*(mem##N *)((uint8_t *)r + (at)))
#define EA (r[o->base] + (r[o->index] << o->shift) + r[o->seg] + o->disp)
#define MEMORY(N, at) (*(mem##N *)(mem + (uint32_t)(at)))
/* Operand a or b of a handler that looks itself where it is. */
#define PLACE(field) (o->field == IN_MEMORY ? mem + EA : (uint8_t *)r + o->field)
/* The registers move to CPU before anything outside may look at them. */
#define SAVE() memcpy(c->r, r, sizeof c->r)
#define LOAD() memcpy(r, c->r, sizeof c->r)

/* Operand forms: declare a and b, and say where a result goes. */
#define IN_RR(N) const uint##N##_t a = REG(N, o->a), b = REG(N, o->b)
#define IN_RM(N) const uint##N##_t a = REG(N, o->a), b = MEMORY(N, EA)
#define IN_MR(N) mem##N *const at = &MEMORY(N, EA); const uint##N##_t a = *at, b = REG(N, o->b)
#define IN_RI(N) const uint##N##_t a = REG(N, o->a), b = (uint##N##_t)o->imm
#define IN_MI(N) mem##N *const at = &MEMORY(N, EA); const uint##N##_t a = *at, b = (uint##N##_t)o->imm
#define OUT_RR(N, y) REG(N, o->a) = (y)
#define OUT_RM(N, y) REG(N, o->a) = (y)
#define OUT_RI(N, y) REG(N, o->a) = (y)
#define OUT_MR(N, y) *at = (y)
#define OUT_MI(N, y) *at = (y)

#define ARITH(N, value, carry, overflow) \
    const uint##N##_t y = (uint##N##_t)(value); cf = (carry); ov = TOP(N, overflow); RESULT(N, y)
#define DO_ADD(N, OUT) ARITH(N, a + b, y < a, ~(a ^ b) & (a ^ y)); OUT(N, y)
#define DO_ADC(N, OUT) ARITH(N, a + b + cf, cf ? y <= a : y < a, ~(a ^ b) & (a ^ y)); OUT(N, y)
#define DO_SUB(N, OUT) ARITH(N, a - b, a < b, (a ^ b) & (a ^ y)); OUT(N, y)
#define DO_SBB(N, OUT) ARITH(N, a - b - cf, cf ? a <= b : a < b, (a ^ b) & (a ^ y)); OUT(N, y)
#define DO_CMP(N, OUT) ARITH(N, a - b, a < b, (a ^ b) & (a ^ y))
#define DO_AND(N, OUT) ARITH(N, a & b, 0, 0); OUT(N, y)
#define DO_OR(N, OUT) ARITH(N, a | b, 0, 0); OUT(N, y)
#define DO_XOR(N, OUT) ARITH(N, a ^ b, 0, 0); OUT(N, y)
#define DO_TEST(N, OUT) ARITH(N, a & b, 0, 0)

#define ALU_ONE_FORM(name, form, N) L_##name##_##form##_##N: { IN_##form(N); DO_##name(N, OUT_##form); } NEXT;
#define ALU_SIZES(name, form) ALU_ONE_FORM(name, form, 8) ALU_ONE_FORM(name, form, 16) ALU_ONE_FORM(name, form, 32)
#define ALU_HANDLERS(name) ALU_SIZES(name, RR) ALU_SIZES(name, RM) ALU_SIZES(name, MR) ALU_SIZES(name, RI) ALU_SIZES(name, MI)
#define MOV_HANDLERS(N) \
    L_MOV_RR_##N: REG(N, o->a) = REG(N, o->b); NEXT; \
    L_MOV_RM_##N: REG(N, o->a) = MEMORY(N, EA); NEXT; \
    L_MOV_MR_##N: MEMORY(N, EA) = REG(N, o->b); NEXT; \
    L_MOV_RI_##N: REG(N, o->a) = (uint##N##_t)o->imm; NEXT; \
    L_MOV_MI_##N: MEMORY(N, EA) = (uint##N##_t)o->imm; NEXT;

#define GO_IF(test) do { o = (test) ? ops + o->to.target : o + 1; AGAIN; } while (0)
#define LESS ((int32_t)(sr ^ ov) < 0)

#define FLOAT_LOOP(lanes, sign) \
    Xmm *const d = &c->xmm[o->a]; for (int k = 0; k < (lanes); ++k) d->f[k] = d->f[k] sign s.f[k]
#define FLOAT_HANDLERS(name, lanes, sign) \
    L_##name##_RR: { const Xmm s = c->xmm[o->b]; FLOAT_LOOP(lanes, sign); } NEXT; \
    L_##name##_RM: { Xmm s; memcpy(&s, mem + EA, 4 * (lanes)); FLOAT_LOOP(lanes, sign); } NEXT;
#define COMPARE_FLOATS(a, b) do { \
    const int nan = (a) != (a) || (b) != (b); \
    cf = nan || (a) < (b); zr = !(nan || (a) == (b)); pr = !nan; sr = ov = 0; } while (0)

void x86_run(const X86Prog *prog, CPU *c) {
#define LABEL_OF(name) &&L_##name,
    static const void *const k_labels[OP_COUNT] = { OPS(LABEL_OF) };
    uint8_t *const mem = MEM;
    const X86Env *const env = prog->env;
    uint32_t r[10];
    Flags fl = { 0 };
    uint32_t cf = 0, zr = 1, sr = 0, ov = 0, pr = 1;  /* a compiled function starts with all flags clear, too */
    const X86Op *ops = prog->ops, *o = ops + prog->start;
    LOAD();
    r[NO_REG] = 0;
    r[FS_REG] = c->fs_base;
    /* Where the return address of this call lies. A `ret` that takes another one is a jump: `push x; ret`, or the end
     * of a subroutine inside the program. */
    const uint32_t entry_esp = r[4], entry_return = MEMORY(32, entry_esp);
    uint32_t to;
    AGAIN;

    /* -- control flow -- */
    L_GOTO: o = ops + o->to.target; AGAIN;
    L_CALL_FN:
        r[4] -= 4;
        MEMORY(32, r[4]) = o->next;
        SAVE();
        o->to.fn(c);
        LOAD();
        NEXT;
    L_CALL_HERE:
        r[4] -= 4;
        MEMORY(32, r[4]) = o->next;
        o = ops + o->to.target;
        AGAIN;
    L_CALL_VA: to = o->imm; goto call_pointer;
    L_CALL_R: to = REG(32, o->a); goto call_pointer;
    L_CALL_M: to = MEMORY(32, EA); goto call_pointer;
    call_pointer: {
        const int32_t here = x86_prog_find(prog, to);
        r[4] -= 4;
        MEMORY(32, r[4]) = o->next;
        if (here >= 0 && !env->compiled(to)) {  /* a pointer to a subroutine of the mod */
            o = ops + here;
            AGAIN;
        }
        SAVE();
        rt_call(c, to);
        LOAD();
        NEXT;
    }
    L_JUMP_FN: {  /* into another function, which returns for this one */
        const uint32_t slot = r[4], back = MEMORY(32, slot);
        SAVE();
        o->to.fn(c);
        if (slot == entry_esp || back == entry_return) return;
        LOAD();
        to = back;
        goto enter;
    }
    L_JUMP_R: to = REG(32, o->a); goto enter;
    L_JUMP_M: to = MEMORY(32, EA); goto enter;
    L_RET: {
        const uint32_t slot = r[4];
        to = MEMORY(32, slot);
        r[4] = slot + 4u + o->imm;
        if (slot == entry_esp || to == entry_return) {
            SAVE();
            return;
        }
        goto enter;
    }
    enter: {  /* goes on at the guest address `to` */
        const int32_t here = x86_prog_find(prog, to);
        if (here >= 0) {
            o = ops + here;
            AGAIN;
        }
        const X86Prog *const other = env->compiled(to) ? NULL : env->program_at(prog->owner, to);
        if (other) {
            prog = other;
            ops = prog->ops;
            o = ops + x86_prog_find(prog, to);
            AGAIN;
        }
        const uint32_t slot = r[4], back = MEMORY(32, slot);
        SAVE();
        rt_call(c, to);  /* a function, an import, or the end of the game with a message in the log */
        if (slot == entry_esp || back == entry_return) return;
        LOAD();
        to = back;
        goto enter;
    }
    L_TRAP: SAVE(); rt_unimpl(c, o->va, "trap in a changed function");
    L_INT3: SAVE(); rt_int3(c, o->va);
    L_LOOP: --r[1]; GO_IF(r[1]);
    L_LOOPE: --r[1]; GO_IF(r[1] && !zr);
    L_LOOPNE: --r[1]; GO_IF(r[1] && zr);
    L_JECXZ: GO_IF(!r[1]);
    L_J_O: GO_IF((int32_t)ov < 0);
    L_J_NO: GO_IF((int32_t)ov >= 0);
    L_J_B: GO_IF(cf);
    L_J_AE: GO_IF(!cf);
    L_J_E: GO_IF(!zr);
    L_J_NE: GO_IF(zr);
    L_J_BE: GO_IF(cf || !zr);
    L_J_A: GO_IF(!cf && zr);
    L_J_S: GO_IF((int32_t)sr < 0);
    L_J_NS: GO_IF((int32_t)sr >= 0);
    L_J_P: GO_IF(par8(pr));
    L_J_NP: GO_IF(!par8(pr));
    L_J_L: GO_IF(LESS);
    L_J_GE: GO_IF(!LESS);
    L_J_LE: GO_IF(!zr || LESS);
    L_J_G: GO_IF(zr && !LESS);

    /* -- integers -- */
    ALU_HANDLERS(ADD) ALU_HANDLERS(OR) ALU_HANDLERS(ADC) ALU_HANDLERS(SBB) ALU_HANDLERS(AND)
    ALU_HANDLERS(SUB) ALU_HANDLERS(XOR) ALU_HANDLERS(CMP) ALU_HANDLERS(TEST)
    MOV_HANDLERS(8) MOV_HANDLERS(16) MOV_HANDLERS(32)
    L_NOP: NEXT;
    L_PAUSE: PAUSE_CPU(); NEXT;
    L_FENCE: FENCE_ALL(); NEXT;
    L_LEA: REG(32, o->a) = EA; NEXT;
    L_LEA_BD: REG(32, o->a) = r[o->base] + o->disp; NEXT;
    L_PUSH_R: { const uint32_t v = REG(32, o->a); r[4] -= 4; MEMORY(32, r[4]) = v; } NEXT;
    L_PUSH_I: r[4] -= 4; MEMORY(32, r[4]) = o->imm; NEXT;
    L_PUSH_M: { const uint32_t v = MEMORY(32, EA); r[4] -= 4; MEMORY(32, r[4]) = v; } NEXT;
    L_PUSH_SEG: r[4] -= 4; MEMORY(16, r[4]) = (uint16_t)o->imm; NEXT;
    L_POP_R: { const uint32_t v = MEMORY(32, r[4]); r[4] += 4; REG(32, o->a) = v; } NEXT;
    L_POP_M: { const uint32_t v = MEMORY(32, r[4]); r[4] += 4; MEMORY(32, EA) = v; } NEXT;
    L_PUSH16: { const uint16_t v = REG(16, o->a); r[4] -= 2; MEMORY(16, r[4]) = v; } NEXT;
    L_POP16: { const uint16_t v = MEMORY(16, r[4]); r[4] += 2; REG(16, o->a) = v; } NEXT;
    L_PUSHAD:
        for (uint32_t k = 0; k < 8; ++k) MEMORY(32, r[4] - 4u - 4u * k) = r[k];
        r[4] -= 32;
        NEXT;
    L_POPAD: {
        const uint32_t sp = r[4];
        for (uint32_t k = 0; k < 8; ++k)
            if (k != 4) r[k] = MEMORY(32, sp + 28u - 4u * k);
        r[4] = sp + 32;
    } NEXT;
    L_PUSHFD:
        FLAGS_OUT();
        r[4] -= 4;
        MEMORY(32, r[4]) = fl.cf | 2u | fl.pf << 2 | fl.zf << 6 | fl.sf << 7 | c->df << 10 | fl.of << 11 | 0x200u | c->eflags_hi;
        NEXT;
    L_POPFD: {
        const uint32_t v = MEMORY(32, r[4]);
        r[4] += 4;
        fl = (Flags){ .cf = v & 1u, .pf = v >> 2 & 1u, .zf = v >> 6 & 1u, .sf = v >> 7 & 1u, .of = v >> 11 & 1u };
        c->df = v >> 10 & 1u;
        c->eflags_hi = v & 0x00200000u;
        FLAGS_IN();
    } NEXT;
    L_LEAVE: r[4] = r[5]; r[5] = MEMORY(32, r[4]); r[4] += 4; NEXT;
    L_MOVZX8_R: REG(32, o->a) = REG(8, o->b); NEXT;
    L_MOVZX8_M: REG(32, o->a) = MEMORY(8, EA); NEXT;
    L_MOVZX16_R: REG(32, o->a) = REG(16, o->b); NEXT;
    L_MOVZX16_M: REG(32, o->a) = MEMORY(16, EA); NEXT;
    L_MOVSX8_R: REG(32, o->a) = (uint32_t)(int32_t)(int8_t)REG(8, o->b); NEXT;
    L_MOVSX8_M: REG(32, o->a) = (uint32_t)(int32_t)(int8_t)MEMORY(8, EA); NEXT;
    L_MOVSX16_R: REG(32, o->a) = (uint32_t)(int32_t)(int16_t)REG(16, o->b); NEXT;
    L_MOVSX16_M: REG(32, o->a) = (uint32_t)(int32_t)(int16_t)MEMORY(16, EA); NEXT;
    L_MOVX_TO16: {  /* imm: 1 with sign, 2 from 16 bits */
        const uint8_t *const at = PLACE(b);
        REG(16, o->a) = o->imm & 2u ? *(const mem16 *)at : o->imm ? (uint16_t)(int16_t)(int8_t)*at : *at;
    } NEXT;
    L_MOV_SEG:
        if (o->b) *(mem16 *)PLACE(a) = (uint16_t)o->imm;
        else REG(32, o->a) = o->imm;
        NEXT;
    L_INC_R: { const uint32_t y = REG(32, o->a) + 1u; ov = y == 0x80000000u ? y : 0; RESULT(32, y); REG(32, o->a) = y; } NEXT;
    L_DEC_R: { const uint32_t y = REG(32, o->a) - 1u; ov = y == 0x7FFFFFFFu ? ~y : 0; RESULT(32, y); REG(32, o->a) = y; } NEXT;
    L_UNARY: {  /* inc, dec, neg, not. imm: which, size << 4, locked << 8 */
        const uint32_t what = o->imm & 15u, size = o->imm >> 4 & 3u, locked = o->imm >> 8;
        uint8_t *const at = PLACE(a);
        FLAGS_OUT();
        if (locked && size == 0) locked8(what, at, 0, &fl);
        else if (locked && size == 1) locked16(what, at, 0, &fl);
        else if (locked) locked32(what, at, 0, &fl);
        else if (size == 0) *at = integer8(what, *at, 0, &fl);
        else if (size == 1) *(mem16 *)at = integer16(what, *(mem16 *)at, 0, &fl);
        else *(mem32 *)at = integer32(what, *(mem32 *)at, 0, &fl);
        FLAGS_IN();
    } NEXT;
    L_SHL_RI: {
        const uint32_t v = REG(32, o->a), y = v << o->imm;
        cf = v >> (32u - o->imm) & 1u;
        ov = y ^ cf << 31;
        RESULT(32, y);
        REG(32, o->a) = y;
    } NEXT;
    L_SHR_RI: {
        const uint32_t v = REG(32, o->a), y = v >> o->imm;
        cf = v >> (o->imm - 1u) & 1u;
        ov = v;
        RESULT(32, y);
        REG(32, o->a) = y;
    } NEXT;
    L_SAR_RI: {
        const int32_t v = (int32_t)REG(32, o->a);
        const uint32_t y = (uint32_t)(v >> o->imm);
        cf = (uint32_t)(v >> (o->imm - 1u)) & 1u;
        ov = 0;
        RESULT(32, y);
        REG(32, o->a) = y;
    } NEXT;
    L_SHIFT: {  /* b: which, size << 4 */
        const uint32_t what = o->b & 7u, size = o->b >> 4, n = o->imm == BY_CL ? r[1] & 0xFFu : o->imm;
        uint8_t *const at = PLACE(a);
        FLAGS_OUT();
        if (size == 0) *at = shift8(what, *at, n, &fl);
        else if (size == 1) *(mem16 *)at = shift16(what, *(mem16 *)at, n, &fl);
        else *(mem32 *)at = shift32(what, *(mem32 *)at, n, &fl);
        FLAGS_IN();
    } NEXT;
    L_SHIFT_DOUBLE: {
        const uint32_t n = o->imm == BY_CL ? r[1] & 0xFFu : o->imm, with = REG(32, o->b);
        mem32 *const at = (mem32 *)PLACE(a);
        FLAGS_OUT();
        *at = o->to.target ? shrd32(*at, with, n, &fl) : shld32(*at, with, n, &fl);
        FLAGS_IN();
    } NEXT;
#define IMUL32(left, right) do { \
        const int64_t y = (int64_t)(int32_t)(left) * (int32_t)(right); \
        REG(32, o->a) = (uint32_t)y; cf = y != (int32_t)y; ov = cf << 31; } while (0)
    L_IMUL_RR: IMUL32(REG(32, o->a), REG(32, o->b)); NEXT;
    L_IMUL_RM: IMUL32(REG(32, o->a), MEMORY(32, EA)); NEXT;
    L_IMUL_RRI: IMUL32(REG(32, o->b), o->imm); NEXT;
    L_IMUL_RMI: IMUL32(MEMORY(32, EA), o->imm); NEXT;
    L_IMUL16: {
        const int32_t y = (int16_t)*(mem16 *)PLACE(b) * (o->to.target ? (int16_t)o->imm : (int16_t)REG(16, o->a));
        REG(16, o->a) = (uint16_t)y;
        cf = y != (int16_t)y;
        ov = cf << 31;
    } NEXT;
    L_MULDIV: {  /* imm: which, size << 4 */
        const uint32_t size = o->imm >> 4;
        const uint8_t *const at = PLACE(a);
        const uint32_t v = size == 0 ? *at : size == 1 ? *(const mem16 *)at : *(const mem32 *)at;
        FLAGS_OUT();
        multiply_divide(o->imm & 3u, size, v, &r[0], &r[2], &fl);
        FLAGS_IN();
    } NEXT;
    L_SETCC:
        FLAGS_OUT();
        *PLACE(a) = (uint8_t)condition(o->imm, &fl);
        NEXT;
    L_CMOV: {  /* reads its source in any case, as the CPU does */
        const uint8_t *const at = PLACE(b);
        FLAGS_OUT();
        if (o->imm >> 4 == 1) {
            const uint16_t v = *(const mem16 *)at;
            if (condition(o->imm, &fl)) REG(16, o->a) = v;
        } else {
            const uint32_t v = *(const mem32 *)at;
            if (condition(o->imm, &fl)) REG(32, o->a) = v;
        }
    } NEXT;
#define SWAP(N) do { const uint##N##_t t = REG(N, o->a); REG(N, o->a) = REG(N, o->b); REG(N, o->b) = t; } while (0)
    L_XCHG_RR:
        if (o->imm == 0) SWAP(8);
        else if (o->imm == 1) SWAP(16);
        else SWAP(32);
        NEXT;
    L_EXCHANGE: {  /* imm: which, size << 4 */
        const uint32_t what = o->imm & 3u, size = o->imm >> 4;
        uint8_t *const at = mem + EA, *const reg = (uint8_t *)r + o->a;
        FLAGS_OUT();
        if (size == 0) exchange8(what, at, reg, &r[0], &fl);
        else if (size == 1) exchange16(what, at, reg, &r[0], &fl);
        else exchange32(what, at, reg, &r[0], &fl);
        FLAGS_IN();
    } NEXT;
    L_CMPXCHG8B: {
        uint64_t want = (uint64_t)r[2] << 32 | r[0];
        const uint64_t now = (uint64_t)r[1] << 32 | r[3];
        zr = !__atomic_compare_exchange_n((uint64_t *)(void *)(mem + EA), &want, now, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        r[0] = (uint32_t)want;
        r[2] = (uint32_t)(want >> 32);
    } NEXT;
    L_LOCKED: {  /* a: which, b: the register or IN_MEMORY for a constant */
        uint8_t *const at = mem + EA;
        const uint32_t size = o->to.target;
        FLAGS_OUT();
        if (size == 0) locked8(o->a, at, o->b == IN_MEMORY ? (uint8_t)o->imm : REG(8, o->b), &fl);
        else if (size == 1) locked16(o->a, at, o->b == IN_MEMORY ? (uint16_t)o->imm : REG(16, o->b), &fl);
        else locked32(o->a, at, o->b == IN_MEMORY ? o->imm : REG(32, o->b), &fl);
        FLAGS_IN();
    } NEXT;
    L_BITTEST: {  /* the offset in a register is signed and reaches past the operand when that is in memory */
        const uint32_t n = o->b == IN_MEMORY ? o->imm : REG(32, o->b), bit = 1u << (n & 31u);
        mem32 *const at = o->a == IN_MEMORY ? &MEMORY(32, EA + (uint32_t)((int32_t)n >> 5) * 4u) : &REG(32, o->a);
        const uint32_t old = *at;
        if (o->to.target == 1) *at = old | bit;
        if (o->to.target == 2) *at = old & ~bit;
        if (o->to.target == 3) *at = old ^ bit;
        cf = (old & bit) != 0;
    } NEXT;
    L_BITSCAN:
        zr = *(mem32 *)PLACE(b);
        if (zr) REG(32, o->a) = (uint32_t)(o->imm ? 31 - __builtin_clz(zr) : __builtin_ctz(zr));
        NEXT;
    L_BSWAP: REG(32, o->a) = __builtin_bswap32(REG(32, o->a)); NEXT;
    L_CDQ: r[2] = (uint32_t)((int32_t)r[0] >> 31); NEXT;
    L_CWD: REG(16, 8) = (uint16_t)((int16_t)r[0] >> 15); NEXT;
    L_CWDE: r[0] = (uint32_t)(int32_t)(int16_t)r[0]; NEXT;
    L_CBW: REG(16, 0) = (uint16_t)(int16_t)(int8_t)r[0]; NEXT;
    L_LAHF: FLAGS_OUT(); REG(8, 1) = (uint8_t)(fl.cf | 2u | fl.pf << 2 | fl.zf << 6 | fl.sf << 7); NEXT;
    L_SAHF: {
        const uint32_t v = REG(8, 1);
        fl = (Flags){ .cf = v & 1u, .pf = v >> 2 & 1u, .zf = v >> 6 & 1u, .sf = v >> 7 & 1u, .of = ov >> 31 };
        FLAGS_IN();
    } NEXT;
    L_CLC: cf = 0; NEXT;
    L_STC: cf = 1; NEXT;
    L_CMC: cf = !cf; NEXT;
    L_CLD: c->df = 0; NEXT;
    L_STD: c->df = 1; NEXT;
    L_XLAT: REG(8, 0) = MEMORY(8, r[3] + (uint8_t)r[0] + r[o->seg]); NEXT;
    L_CPUID: rt_cpuid(c, &r[0], &r[3], &r[1], &r[2]); NEXT;
    L_RDTSC: { const uint64_t v = rt_rdtsc(); r[0] = (uint32_t)v; r[2] = (uint32_t)(v >> 32); } NEXT;
    L_STRING: FLAGS_OUT(); string_op(o, c, r, &fl); FLAGS_IN(); NEXT;
    L_LDMXCSR: c->mxcsr = MEMORY(32, EA); NEXT;
    L_STMXCSR: MEMORY(32, EA) = c->mxcsr; NEXT;

    /* -- x87 -- */
    L_FLD_M32: fpush(c, (double)*(f32u *)(mem + EA)); NEXT;
    L_FLD_M64: fpush(c, *(f64u *)(mem + EA)); NEXT;
    L_FSTP_M32: *(f32u *)(mem + EA) = (float)ST(0); fpop(c); NEXT;
    L_FSTP_M64: *(f64u *)(mem + EA) = ST(0); fpop(c); NEXT;
    L_FNSTSW_AX: REG(16, 0) = fstatus(c); NEXT;
    L_X87_M: x87_memory(c, o->a, EA); NEXT;
    L_X87_R: x87_register(c, o->a, o->b, &fl); NEXT;
    L_X87_FLAGS: FLAGS_OUT(); x87_register(c, o->a, o->b, &fl); FLAGS_IN(); NEXT;

    /* -- vectors -- */
    L_LOAD_X4: { Xmm *const d = &c->xmm[o->a]; d->q[0] = MEMORY(32, EA); d->q[1] = 0; } NEXT;
    L_LOAD_X8: { Xmm *const d = &c->xmm[o->a]; d->q[0] = *(u64u *)(mem + EA); d->q[1] = 0; } NEXT;
    L_LOAD_X16: memcpy(&c->xmm[o->a], mem + EA, 16); NEXT;
    L_STORE_X4: MEMORY(32, EA) = c->xmm[o->a].u[0]; NEXT;
    L_STORE_X8: *(u64u *)(mem + EA) = c->xmm[o->a].q[0]; NEXT;
    L_STORE_XH: *(u64u *)(mem + EA) = c->xmm[o->a].q[1]; NEXT;
    L_STORE_X16: memcpy(mem + EA, &c->xmm[o->a], 16); NEXT;
    L_MOV_XX: c->xmm[o->a] = c->xmm[o->b]; NEXT;
    L_MOVD_RX: REG(32, o->a) = c->xmm[o->b].u[0]; NEXT;
    FLOAT_HANDLERS(ADDSS, 1, +) FLOAT_HANDLERS(SUBSS, 1, -) FLOAT_HANDLERS(MULSS, 1, *) FLOAT_HANDLERS(DIVSS, 1, /)
    FLOAT_HANDLERS(ADDPS, 4, +) FLOAT_HANDLERS(SUBPS, 4, -) FLOAT_HANDLERS(MULPS, 4, *) FLOAT_HANDLERS(DIVPS, 4, /)
    L_COMISS_RR: { const float a = c->xmm[o->a].f[0], b = c->xmm[o->b].f[0]; COMPARE_FLOATS(a, b); } NEXT;
    L_COMISS_RM: { const float a = c->xmm[o->a].f[0], b = *(f32u *)(mem + EA); COMPARE_FLOATS(a, b); } NEXT;
    L_COMISD: { const double a = c->xmm[o->a].d[0], b = o->to.target ? *(f64u *)(mem + EA) : c->xmm[o->b].d[0]; COMPARE_FLOATS(a, b); } NEXT;
    L_XORPS_RR: { const Xmm s = c->xmm[o->b]; Xmm *const d = &c->xmm[o->a]; d->q[0] ^= s.q[0]; d->q[1] ^= s.q[1]; } NEXT;
    /* to.target: what to do, and how many bytes to read << 16 */
    L_SSE_RR: sse_op(o->to.target & 0xFFFFu, o->imm, &c->xmm[o->a], &c->xmm[o->b]); NEXT;
    L_SSE_RM: {
        Xmm s = { .q = { 0, 0 } };
        memcpy(&s, mem + EA, o->to.target >> 16);
        sse_op(o->to.target & 0xFFFFu, o->imm, &c->xmm[o->a], &s);
    } NEXT;
    L_SSE_RG: { const Xmm s = { .u = { REG(32, o->b), 0, 0, 0 } }; sse_op(o->to.target, o->imm, &c->xmm[o->a], &s); } NEXT;
    L_SSE_TO_R: {
        Xmm s = { .q = { 0, 0 } };
        if (o->b == IN_MEMORY) memcpy(&s, mem + EA, o->to.target >> 16);
        else s = c->xmm[o->b];
        REG(32, o->a) = sse_result(o->to.target & 0xFFFFu, o->imm, &s);
    } NEXT;
    L_LANES_XX: lanes_op(o->imm, &c->xmm[o->a], &c->xmm[o->b], 16); NEXT;
    L_LANES_XM: { Xmm s; memcpy(&s, mem + EA, 16); lanes_op(o->imm, &c->xmm[o->a], &s, 16); } NEXT;
    L_SHIFT_X: shift_by_constant(o->to.target, o->b, o->imm, &c->xmm[o->a], 16); NEXT;
#define MMX_AS_XMM(name, value) Xmm name = { .q = { (value), 0 } }
    L_LANES_PP: { MMX_AS_XMM(d, c->mm[o->a]); const MMX_AS_XMM(s, c->mm[o->b]); lanes_op(o->imm, &d, &s, 8); c->mm[o->a] = d.q[0]; } NEXT;
    L_LANES_PM: { MMX_AS_XMM(d, c->mm[o->a]); const MMX_AS_XMM(s, *(u64u *)(mem + EA)); lanes_op(o->imm, &d, &s, 8); c->mm[o->a] = d.q[0]; } NEXT;
    L_SHIFT_P: { MMX_AS_XMM(d, c->mm[o->a]); shift_by_constant(o->to.target, o->b, o->imm, &d, 8); c->mm[o->a] = d.q[0]; } NEXT;
    L_MMX_MOVD_PR: c->mm[o->a] = *(mem32 *)PLACE(b); NEXT;
    L_MMX_LOAD: c->mm[o->a] = o->b == IN_MEMORY ? *(u64u *)(mem + EA) : c->mm[o->b]; NEXT;
    L_MMX_STORE: *(u64u *)(mem + EA) = c->mm[o->a]; NEXT;
    L_MMX_MOVD_RP: REG(32, o->a) = (uint32_t)c->mm[o->b]; NEXT;
    L_MMX_MOVD_MP: MEMORY(32, EA) = (uint32_t)c->mm[o->b]; NEXT;
    L_CVTPI2PS: {
        const uint64_t v = o->b == IN_MEMORY ? *(u64u *)(mem + EA) : c->mm[o->b];
        c->xmm[o->a].f[0] = (float)(int32_t)(uint32_t)v;
        c->xmm[o->a].f[1] = (float)(int32_t)(uint32_t)(v >> 32);
    } NEXT;
    L_CVTPS2PI: {  /* imm: 1 rounds to nearest, 0 cuts off */
        Xmm s = { .q = { 0, 0 } };
        if (o->b == IN_MEMORY) memcpy(&s, mem + EA, 8);
        else s = c->xmm[o->b];
        const float lo = o->imm ? nearbyintf(s.f[0]) : truncf(s.f[0]), hi = o->imm ? nearbyintf(s.f[1]) : truncf(s.f[1]);
        c->mm[o->a] = (uint32_t)cvt_f2i(lo) | (uint64_t)(uint32_t)cvt_f2i(hi) << 32;
    } NEXT;
    L_EMMS: c->top = 0; NEXT;
}
