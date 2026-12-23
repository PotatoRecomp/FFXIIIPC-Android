/* The x87 instructions that are too large to inline. Formats follow the Intel SDM volume 1, chapter 8. */
#include "x86.h"

/* An 80-bit value in memory: 64-bit significand with an explicit integer bit, then sign and 15-bit exponent. */
#define EXT_BIAS 16383
#define EXT_EXP_MAX 0x7FFF
#define INTEGER_BIT (1ull << 63)
#define DBL_BIAS 1023

static uint64_t double_bits(double v) {
    uint64_t q;
    memcpy(&q, &v, sizeof q);
    return q;
}

double f80_load(uint32_t addr) {
    const uint64_t significand = M64(addr);
    const uint16_t head = M16(addr + 8);
    const int exponent = head & EXT_EXP_MAX;
    double magnitude;
    if (exponent == EXT_EXP_MAX)
        magnitude = significand & ~INTEGER_BIT ? NAN : INFINITY;
    else /* the conversion rounds to 53 bits, ldexp only moves the binary point */
        magnitude = ldexp((double)significand, exponent - EXT_BIAS - 63);
    return head >> 15 ? -magnitude : magnitude;
}

void f80_store(uint32_t addr, double v) {
    const uint64_t bits = double_bits(v);
    const uint16_t sign = (uint16_t)(bits >> 63 << 15);
    const uint64_t fraction = bits << 12 >> 1;  /* below the integer bit */
    int exponent = (int)(bits >> 52 & 0x7FF);
    uint64_t significand = 0;
    if (exponent == 0x7FF) {
        exponent = EXT_EXP_MAX;
        significand = INTEGER_BIT | (fraction ? INTEGER_BIT >> 1 : 0);  /* every NaN becomes the default one */
    } else if (exponent) {
        exponent += EXT_BIAS - DBL_BIAS;
        significand = INTEGER_BIT | fraction;
    } else if (fraction) {  /* the 80-bit format has room to normalise a subnormal double */
        const int shift = __builtin_clzll(fraction);
        exponent = EXT_BIAS - DBL_BIAS + 1 - shift;
        significand = fraction << shift;
    }
    M64(addr) = significand;
    M16(addr + 8) = (uint16_t)(sign | exponent);
}

/* FXAM classes as C3 C2 C0: NaN 001, normal 010, infinity 011, zero 100, subnormal 110. C1 is the sign. */
void fxam(CPU *c) {
    const uint64_t bits = double_bits(ST(0));
    const uint64_t exponent = bits >> 52 & 0x7FF, fraction = bits << 12;
    const int special = exponent == 0x7FF, small = exponent == 0;
    c->c0 = special;
    c->c1 = (uint32_t)(bits >> 63);
    c->c2 = special ? fraction == 0 : !small || fraction != 0;
    c->c3 = small;
}

/* The three low quotient bits go to C0 (bit 2), C3 (bit 1) and C1 (bit 0). C2 = 0: the reduction is complete. */
void fprem(CPU *c, int ieee) {
    const double x = ST(0), y = ST(1), ratio = x / y;
    const uint64_t quotient = (uint64_t)fabs(ieee ? nearbyint(ratio) : trunc(ratio));
    ST(0) = ieee ? remainder(x, y) : fmod(x, y);
    c->c0 = quotient >> 2 & 1;
    c->c1 = quotient & 1;
    c->c2 = 0;
    c->c3 = quotient >> 1 & 1;
}

/* The 32-bit protected-mode environment is seven dwords: control word, status word, tag word, and the addresses of the
 * last instruction and operand, which nothing here keeps. FNSAVE appends the eight registers. */
enum { ENV_CONTROL = 0, ENV_STATUS = 4, ENV_TAGS = 8, ENV_SIZE = 28, EXT_SIZE = 10 };

static void store_environment(CPU *c, uint32_t addr) {
    memset(MEM + addr, 0, ENV_SIZE);
    M16(addr + ENV_CONTROL) = c->fpu_cw;
    M16(addr + ENV_STATUS) = fstatus(c);
    M16(addr + ENV_TAGS) = 0xFFFF;  /* all empty */
}

static void load_environment(CPU *c, uint32_t addr) {
    const uint32_t status = M16(addr + ENV_STATUS);
    c->fpu_cw = M16(addr + ENV_CONTROL);
    c->top = status >> 11 & 7;
    c->c0 = status >> 8 & 1;
    c->c1 = status >> 9 & 1;
    c->c2 = status >> 10 & 1;
    c->c3 = status >> 14 & 1;
}

void fpu_env(CPU *c, uint32_t addr, int op) {
    const int whole_state = op >= 2, load = op & 1;
    if (load) load_environment(c, addr);
    else store_environment(c, addr);
    if (!whole_state) return;
    for (uint32_t i = 0; i < 8; i++) {
        const uint32_t slot = addr + ENV_SIZE + EXT_SIZE * i;
        if (load) ST(i) = f80_load(slot);
        else f80_store(slot, ST(i));
    }
    if (!load) {  /* FNSAVE leaves the unit as FNINIT does */
        c->fpu_cw = 0x37F;
        c->top = c->c0 = c->c1 = c->c2 = c->c3 = 0;
    }
}
