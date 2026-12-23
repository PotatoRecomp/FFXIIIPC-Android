/* Guest CPU state and x86 instruction helpers for the recompiled code.
 *
 * Generated functions (tools/recomp/lift_core.py) keep guest registers and flags in C locals and call the helpers
 * below, one per instruction family. Results and flags follow the Intel SDM, volumes 1 and 2. The compiler inlines
 * them and drops every flag nobody reads, so a helper computes each flag with the plainest expression it can fold.
 *
 * Guest memory is one 4 GiB window at MEM. A guest pointer is a 32-bit offset into it.
 * Builds with clang for Windows x64 (clang-cl) and Android ARM64 (NDK).
 */
#pragma once

#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

/* Strict C modes hide these. */
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef M_LN2
#define M_LN2 0.69314718055994530942
#endif
#ifndef M_LN10
#define M_LN10 2.30258509299404568402
#endif
#ifndef M_LOG2E
#define M_LOG2E 1.44269504088896340736
#endif
#ifndef M_LOG10E
#define M_LOG10E 0.43429448190325182765
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ==== State ==================================================================================================== */

/* One SSE register under every lane type. */
typedef union {
    float f[4];
    double d[2];
    int32_t i[4];
    uint32_t u[4];
    uint16_t w[8];
    uint8_t b[16];
    uint64_t q[2];
} Xmm;

/* What survives between generated functions. One per guest thread. */
typedef struct CPU {
    uint32_t r[8];             /* eax ecx edx ebx esp ebp esi edi, the order of the instruction encoding */
    uint32_t fs_base;          /* guest address of the thread block that fs:[0] reaches */
    uint32_t df;               /* direction flag: 1 = string instructions run downwards */
    uint32_t eflags_hi;        /* EFLAGS bits without a field of their own, kept for pushfd and popfd */
    double st[8];              /* x87 registers by physical number. ST(i) is relative to top */
    uint32_t top;
    uint32_t c0, c1, c2, c3;   /* x87 condition codes */
    uint16_t fpu_cw, fpu_tag;
    Xmm xmm[8];
    uint32_t mxcsr;
    uint64_t mm[8];            /* MMX. Not aliased with st[]: compilers separate the two with emms */
    void *thread;              /* host data of the thread */
} CPU;

/* Arithmetic flags of the running function, each 0 or 1. */
typedef struct {
    uint32_t cf, zf, sf, of, pf;
} Flags;

/* ==== Guest memory ============================================================================================= */

extern uint8_t *MEM;

/* x86 allows any alignment, and the game reads the same bytes under different types. */
#define GUEST_TYPE __attribute__((aligned(1), may_alias))
typedef uint16_t GUEST_TYPE u16u;
typedef uint32_t GUEST_TYPE u32u;
typedef uint64_t GUEST_TYPE u64u;
typedef float GUEST_TYPE f32u;
typedef double GUEST_TYPE f64u;

/* lift_prelude.h points this at a local copy of MEM. */
#define GUEST_WINDOW MEM
#define GUEST_AT(type, a) (*(type *)(GUEST_WINDOW + (uint32_t)(a)))
#define M8(a)   GUEST_AT(uint8_t, a)
#define M16(a)  GUEST_AT(u16u, a)
#define M32(a)  GUEST_AT(u32u, a)
#define M64(a)  GUEST_AT(u64u, a)
#define MF32(a) GUEST_AT(f32u, a)
#define MF64(a) GUEST_AT(f64u, a)

/* ==== Integer arithmetic =======================================================================================
 *
 * clang matches PGO data to a function by its name and a hash of its branches and comparisons, and the Android build
 * stops when a hash changed. The helpers that got a new body since the profile was recorded are therefore called
 * x86_<name> and reach the generated code through a #define. */

/* PF: 1 when the low byte of the result has an even number of set bits. */
static inline uint32_t par8(uint32_t r) { return (uint32_t)!__builtin_parity(r & 0xFFu); }

#define TOP_BIT(N, x) (((x) >> (N - 1)) & 1)
/* ZF, SF and PF describe the result, whatever the operation was. */
#define RESULT_FLAGS(N, r) f->zf = (r) == 0; f->sf = (int##N##_t)(r) < 0; f->pf = par8(r)

/* `result`, `carry` and `overflow` may use the operands a and b, the carry flag `in` from before, and the result r. */
#define ALU_TWO(N, name, result, carry, overflow)                                                      \
    static inline uint##N##_t name##N(uint##N##_t a, uint##N##_t b, Flags *f) {                        \
        const uint##N##_t in = (uint##N##_t)f->cf, r = (uint##N##_t)(result);                          \
        (void)in; f->cf = carry; RESULT_FLAGS(N, r); f->of = TOP_BIT(N, overflow); return r; }
/* inc and dec leave CF alone. Overflow means crossing the most negative value. */
#define ALU_ONE(N, name, result, carry, crossed)                                                       \
    static inline uint##N##_t name##N(uint##N##_t a, Flags *f) {                                       \
        const uint##N##_t r = (uint##N##_t)(result), lowest = (uint##N##_t)((uint##N##_t)1 << (N - 1)); \
        carry; RESULT_FLAGS(N, r); f->of = (crossed) == lowest; return r; }

/* The count is taken modulo 32 for every operand size, and a count of 0 changes nothing. `wide` is evaluated in 64
 * bits, where no count can exceed the type; r is its low part. */
#define SHIFT_OP(N, name, wide, out, overflow)                                                         \
    static inline uint##N##_t x86_##name##N(uint##N##_t a, uint32_t count, Flags *f) {                 \
        const uint32_t n = count & 31;                                                                 \
        if (n == 0) return a;                                                                          \
        const int64_t sx = (int##N##_t)a; const uint64_t zx = a; (void)sx; (void)zx;                   \
        const uint64_t w = (uint64_t)(wide); const uint##N##_t r = (uint##N##_t)w;                     \
        f->cf = (uint32_t)(out) & 1; RESULT_FLAGS(N, r); f->of = (uint32_t)(overflow); return r; }
/* Rotates change only CF and OF. */
#define ROTATE_OP(N, name, turn, out, overflow)                                                        \
    static inline uint##N##_t x86_##name##N(uint##N##_t a, uint32_t count, Flags *f) {                 \
        const uint32_t n = count & 31;                                                                 \
        if (n == 0) return a;                                                                          \
        const uint##N##_t r = turn##N(a, (uint##N##_t)n);                                              \
        f->cf = out; f->of = overflow; return r; }
/* Through the carry: a rotation of the N + 1 bits CF:a. */
#define ROTATE_CARRY_OP(N, name, left, overflow)                                                       \
    static inline uint##N##_t x86_##name##N(uint##N##_t a, uint32_t count, Flags *f) {                 \
        const uint32_t turn = (count & 31) % (N + 1);                                                  \
        if (turn == 0) return a;                                                                       \
        const uint32_t n = left ? turn : N + 1 - turn;                                                 \
        const uint64_t ring = (uint64_t)f->cf << N | a, w = ring << n | ring >> (N + 1 - n);           \
        const uint##N##_t r = (uint##N##_t)w;                                                          \
        f->cf = (uint32_t)(w >> N) & 1; f->of = overflow; return r; }

#define INTEGER_OPS(N)                                                                                 \
    ALU_TWO(N, add, a + b, r < a, ~(a ^ b) & (a ^ r))                                                  \
    ALU_TWO(N, adc, a + b + in, in ? r <= a : r < a, ~(a ^ b) & (a ^ r))                               \
    ALU_TWO(N, sub, a - b, a < b, (a ^ b) & (a ^ r))                                                   \
    ALU_TWO(N, sbb, a - b - in, in ? a <= b : a < b, (a ^ b) & (a ^ r))                                \
    ALU_ONE(N, inc, a + 1, (void)0, r)                                                                 \
    ALU_ONE(N, dec, a - 1, (void)0, a)                                                                 \
    ALU_ONE(N, neg, 0 - a, f->cf = a != 0, a)                                                          \
    static inline uint##N##_t logic##N(uint##N##_t r, Flags *f) {                                      \
        f->cf = f->of = 0; RESULT_FLAGS(N, r); return r; }                                             \
    SHIFT_OP(N, shl, zx << n, w >> N, TOP_BIT(N, r) ^ f->cf)                                           \
    SHIFT_OP(N, shr, zx >> n, zx >> (n - 1), TOP_BIT(N, a))                                            \
    SHIFT_OP(N, sar, sx >> n, sx >> (n - 1), 0)                                                        \
    ROTATE_OP(N, rol, __builtin_rotateleft, r & 1, TOP_BIT(N, r) ^ f->cf)                              \
    ROTATE_OP(N, ror, __builtin_rotateright, TOP_BIT(N, r), TOP_BIT(N, r) ^ TOP_BIT(N - 1, r))         \
    ROTATE_CARRY_OP(N, rcl, 1, TOP_BIT(N, r) ^ f->cf)                                                  \
    ROTATE_CARRY_OP(N, rcr, 0, TOP_BIT(N, r) ^ TOP_BIT(N - 1, r))

INTEGER_OPS(8)
INTEGER_OPS(16)
INTEGER_OPS(32)

/* Double shifts move bits of b into a. The pair is one 64-bit number, so no count needs special care. */
#define DOUBLE_SHIFT(name, moved, out)                                                                 \
    static inline uint32_t x86_##name(uint32_t a, uint32_t b, uint32_t count, Flags *f) {              \
        const uint32_t n = count & 31;                                                                 \
        if (n == 0) return a;                                                                          \
        const uint32_t r = (uint32_t)(moved);                                                          \
        f->cf = (out) & 1; RESULT_FLAGS(32, r); f->of = TOP_BIT(32, r ^ a); return r; }
DOUBLE_SHIFT(shld32, (((uint64_t)a << 32 | b) << n) >> 32, a >> (32 - n))
DOUBLE_SHIFT(shrd32, ((uint64_t)b << 32 | a) >> n, a >> (n - 1))

#define shl8   x86_shl8
#define shl16  x86_shl16
#define shl32  x86_shl32
#define shr8   x86_shr8
#define shr16  x86_shr16
#define shr32  x86_shr32
#define sar8   x86_sar8
#define sar16  x86_sar16
#define sar32  x86_sar32
#define rol8   x86_rol8
#define rol16  x86_rol16
#define rol32  x86_rol32
#define ror8   x86_ror8
#define ror16  x86_ror16
#define ror32  x86_ror32
#define rcl8   x86_rcl8
#define rcl16  x86_rcl16
#define rcl32  x86_rcl32
#define rcr8   x86_rcr8
#define rcr16  x86_rcr16
#define rcr32  x86_rcr32
#define shld32 x86_shld32
#define shrd32 x86_shrd32

/* ==== x87 ======================================================================================================
 *
 * Registers hold doubles, which is what the game asks for: the CRT sets 53-bit precision. */
#define ST(i) (c->st[(c->top + (i)) & 7])

static inline void fpush(CPU *c, double v) {
    c->top = (c->top + 7) & 7;
    c->st[c->top] = v;
}
static inline void fpop(CPU *c) { c->top = (c->top + 1) & 7; }

/* FCOM: C3 C2 C0 = 000 above, 001 below, 100 equal, 111 when either operand is a NaN. */
static inline void x86_fcompare(CPU *c, double a, double b) {
    const uint32_t nan = __builtin_isunordered(a, b) ? 1 : 0;
    c->c0 = nan | (uint32_t)(a < b);
    c->c2 = nan;
    c->c3 = nan | (uint32_t)(a == b);
}

/* Status word: C0 is bit 8, C1 bit 9, C2 bit 10, TOP bits 11 to 13, C3 bit 14. */
static inline uint16_t fstatus(CPU *c) {
    return (uint16_t)(c->c0 << 8 | c->c1 << 9 | c->c2 << 10 | (c->top & 7) << 11 | c->c3 << 14);
}

/* Rounding control is bits 10 and 11 of the control word: nearest, down, up, toward zero. */
static inline double x86_fround(CPU *c, double v) {
    const unsigned rc = c->fpu_cw >> 10 & 3;
    return rc == 0 ? nearbyint(v) : rc == 1 ? floor(v) : rc == 2 ? ceil(v) : trunc(v);
}

/* Integer conversions give the most negative number ("integer indefinite") for NaN and for values out of range.
 * `v` is already a whole number. `end` is the first value above the range. */
#define TO_INT(N, v, end) ((v) >= -(end) && (v) < (end) ? (int##N##_t)(v) : INT##N##_MIN)
static inline int16_t x86_fistt16(double v) { v = trunc(v); return TO_INT(16, v, 0x1p15); }
static inline int32_t x86_fistt32(double v) { v = trunc(v); return TO_INT(32, v, 0x1p31); }
static inline int64_t x86_fistt64(double v) { v = trunc(v); return TO_INT(64, v, 0x1p63); }
static inline int16_t x86_fist16(CPU *c, double v) { v = x86_fround(c, v); return TO_INT(16, v, 0x1p15); }
static inline int32_t x86_fist32(CPU *c, double v) { v = x86_fround(c, v); return TO_INT(32, v, 0x1p31); }
static inline int64_t x86_fist64(CPU *c, double v) { v = x86_fround(c, v); return TO_INT(64, v, 0x1p63); }
static inline int32_t x86_cvt_f2i(float v) { return TO_INT(32, v, 0x1p31f); }
static inline int32_t x86_cvt_d2i(double v) { return TO_INT(32, v, 0x1p31); }
#define fcompare x86_fcompare
#define fround   x86_fround
#define fistt16  x86_fistt16
#define fistt32  x86_fistt32
#define fistt64  x86_fistt64
#define fist16   x86_fist16
#define fist32   x86_fist32
#define fist64   x86_fist64
#define cvt_f2i  x86_cvt_f2i
#define cvt_d2i  x86_cvt_d2i

/* fpu.c */
double f80_load(uint32_t addr);
void f80_store(uint32_t addr, double v);
void fxam(CPU *c);
void fprem(CPU *c, int ieee);             /* ieee: fprem1, the quotient is rounded to nearest */
void fpu_env(CPU *c, uint32_t addr, int op); /* 0 fnstenv, 1 fldenv, 2 fnsave, 3 frstor */

/* ==== MMX ======================================================================================================
 *
 * Generated code calls x86_<mnemonic>. An MMX register is a uint64_t. The helpers view it as a clang vector, which becomes one SSE or NEON register. */
#define MMX_TYPE(T, n, name) typedef T name __attribute__((vector_size(n * sizeof(T))))
MMX_TYPE(uint8_t, 8, V8u);
MMX_TYPE(int8_t, 8, V8s);
MMX_TYPE(uint16_t, 4, V4u);
MMX_TYPE(int16_t, 4, V4s);
MMX_TYPE(uint32_t, 2, V2u);
MMX_TYPE(int32_t, 2, V2s);
MMX_TYPE(int32_t, 4, W4s);   /* room for a product or a sum of two 16-bit lanes */
MMX_TYPE(int16_t, 8, W8s);

#define MMX_OP(name, V, result)                                                                        \
    static inline uint64_t x86_##name(uint64_t x, uint64_t y) {                                        \
        V a, b; memcpy(&a, &x, 8); memcpy(&b, &y, 8);                                                  \
        const V r = (V)(result); uint64_t out; memcpy(&out, &r, 8); return out; }
#define WIDE4(v) __builtin_convertvector(v, W4s)
#define JOIN4(v, w) __builtin_shufflevector(v, w, 0, 1, 2, 3, 4, 5, 6, 7)
#define CLAMP(v, lo, hi) __builtin_elementwise_min(__builtin_elementwise_max(v, (__typeof__(v))((v) * 0 + (lo))), \
                                                   (__typeof__(v))((v) * 0 + (hi)))

MMX_OP(paddb, V8u, a + b)
MMX_OP(paddw, V4u, a + b)
MMX_OP(paddd, V2u, a + b)
MMX_OP(psubb, V8u, a - b)
MMX_OP(psubw, V4u, a - b)
MMX_OP(psubd, V2u, a - b)
MMX_OP(paddsw, V4s, __builtin_elementwise_add_sat(a, b))
MMX_OP(psubsw, V4s, __builtin_elementwise_sub_sat(a, b))
MMX_OP(paddusb, V8u, __builtin_elementwise_add_sat(a, b))
MMX_OP(paddusw, V4u, __builtin_elementwise_add_sat(a, b))
MMX_OP(psubusb, V8u, __builtin_elementwise_sub_sat(a, b))
MMX_OP(psubusw, V4u, __builtin_elementwise_sub_sat(a, b))
MMX_OP(pmullw, V4u, a * b)
MMX_OP(pmulhw, V4s, __builtin_convertvector((WIDE4(a) * WIDE4(b)) >> 16, V4s))
MMX_OP(pavgb, V8u, (a | b) - ((a ^ b) >> 1))
MMX_OP(pcmpeqb, V8u, a == b)
MMX_OP(pcmpeqw, V4u, a == b)
MMX_OP(pcmpgtw, V4s, a > b)

/* pmaddwd: the products of lanes 0 and 1, and of lanes 2 and 3, summed. */
static inline uint64_t x86_pmaddwd(uint64_t x, uint64_t y) {
    V4s a, b;
    memcpy(&a, &x, 8);
    memcpy(&b, &y, 8);
    const W4s p = WIDE4(a) * WIDE4(b);
    const uint32_t lo = (uint32_t)p[0] + (uint32_t)p[1], hi = (uint32_t)p[2] + (uint32_t)p[3];
    return (uint64_t)hi << 32 | lo;
}

/* Packs narrow the lanes of a, then those of b, with saturation. */
#define MMX_PACK(name, From, Joined, joined, To, lo, hi)                                               \
    static inline uint64_t x86_##name(uint64_t x, uint64_t y) {                                        \
        From a, b; memcpy(&a, &x, 8); memcpy(&b, &y, 8);                                               \
        const Joined both = joined; const To r = __builtin_convertvector(CLAMP(both, lo, hi), To);     \
        uint64_t out; memcpy(&out, &r, 8); return out; }
MMX_PACK(packsswb, V4s, W8s, JOIN4(a, b), V8s, -128, 127)
MMX_PACK(packuswb, V4s, W8s, JOIN4(a, b), V8u, 0, 255)
MMX_PACK(packssdw, V2s, W4s, __builtin_shufflevector(a, b, 0, 1, 2, 3), V4s, -32768, 32767)

/* Unpacks interleave the low or the high halves of a and b. */
MMX_OP(punpcklbw, V8u, __builtin_shufflevector(a, b, 0, 8, 1, 9, 2, 10, 3, 11))
MMX_OP(punpckhbw, V8u, __builtin_shufflevector(a, b, 4, 12, 5, 13, 6, 14, 7, 15))
MMX_OP(punpcklwd, V4u, __builtin_shufflevector(a, b, 0, 4, 1, 5))
MMX_OP(punpckhwd, V4u, __builtin_shufflevector(a, b, 2, 6, 3, 7))
MMX_OP(punpckldq, V2u, __builtin_shufflevector(a, b, 0, 2))
MMX_OP(punpckhdq, V2u, __builtin_shufflevector(a, b, 1, 3))

/* Shifts take the count from all 64 bits of the second operand. A count of a lane's width or more clears the lane,
 * or fills it with the sign for psra. */
#define MMX_SHIFT_OP(name, V, lane, bits, shift, counts_past_width)                                    \
    static inline uint64_t x86_##name(uint64_t x, uint64_t count) {                                    \
        V a; memcpy(&a, &x, 8);                                                                        \
        if (count >= bits) counts_past_width;                                                          \
        const V r = a shift (V)(a * 0 + (lane)count);                                                  \
        uint64_t out; memcpy(&out, &r, 8); return out; }
MMX_SHIFT_OP(psllw, V4u, uint16_t, 16, <<, return 0)
MMX_SHIFT_OP(pslld, V2u, uint32_t, 32, <<, return 0)
MMX_SHIFT_OP(psrlw, V4u, uint16_t, 16, >>, return 0)
MMX_SHIFT_OP(psrld, V2u, uint32_t, 32, >>, return 0)
MMX_SHIFT_OP(psraw, V4s, int16_t, 16, >>, count = 15)
MMX_SHIFT_OP(psrad, V2s, int32_t, 32, >>, count = 31)
static inline uint64_t x86_psllq(uint64_t x, uint64_t count) { return count > 63 ? 0 : x << count; }
static inline uint64_t x86_psrlq(uint64_t x, uint64_t count) { return count > 63 ? 0 : x >> count; }

/* ==== Runtime services called by generated code (runtime/loader/dispatch.c) ==================================== */
typedef void (*GuestFn)(CPU *c);
void rt_call(CPU *c, uint32_t target);
void rt_unimpl(CPU *c, uint32_t addr, const char *what) __attribute__((noreturn));
void rt_int3(CPU *c, uint32_t addr) __attribute__((noreturn));
void rt_cpuid(CPU *c, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx);
uint64_t rt_rdtsc(void);

#ifdef __cplusplus
}
#endif
