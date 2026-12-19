/* Native host overrides for MSVC 9.0 CRT math, __VEC_memzero, and zlib 1.1.4.
 *
 * Adapted from ps4star/XRC (Public Domain / Unlicense, refs/XRC/overrides/Final Fantasy XIII/)
 * for ff13-recomp's CPU* / ARM64 NEON + Android libz runtime.
 *
 * Verified against Steam ffxiiiimg.exe (SHA-256 0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75):
 *   - 19 CRT math entry points (ovr_crt_math.c) + floor/ceil/__libm_sse2_atan2/__VEC_memzero
 *   - 6 zlib 1.1.4 entry points (wrap_overrides: native Android libz in-place on guest z_stream;
 *     non-Android builds delegate cleanly to the lifted translation).
 */
#include "rt.h"
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __ANDROID__
#include <pthread.h>
#include <zlib.h>
#endif

/* ============================================================================
 * 1. Native CRT Math + __VEC_memzero (23 host_overrides)
 * ============================================================================ */

/* SSE2 double helpers: xmm0 -> xmm0 (cdecl) */
void f_100EED4(CPU *c) { /* __libm_sse2_sin */
    c->xmm[0].d[0] = sin(c->xmm[0].d[0]);
    c->r[4] += 4u;
}

void f_100F5A2(CPU *c) { /* __libm_sse2_cos */
    c->xmm[0].d[0] = cos(c->xmm[0].d[0]);
    c->r[4] += 4u;
}

void f_100F08C(CPU *c) { /* __libm_sse2_atan2(y=xmm0, x=xmm1) -> xmm0 */
    double r = atan2(c->xmm[0].d[0], c->xmm[1].d[0]);
    c->xmm[0].d[0] = r;
    c->xmm[0].q[1] = 0ull;
    c->r[4] += 4u;
}

/* cdecl double on stack [esp+4], result pushed onto x87 ST(0) */
#define FF13_CRT_STACK1(va_, fn_)               \
void f_##va_(CPU *c) {                          \
    double x = MF64(c->r[4] + 4u);              \
    fpush(c, fn_(x));                           \
    c->r[4] += 4u;                              \
}

FF13_CRT_STACK1(100F770, cos)
FF13_CRT_STACK1(100F8A0, sin)
FF13_CRT_STACK1(101F110, tan)
FF13_CRT_STACK1(1010960, floor)
FF13_CRT_STACK1(1011050, ceil)

/* MSVC __CI* 1-arg x87 intrinsics: input in ST(0), result replaces ST(0), cdecl ret */
#define FF13_CRT_CI1(va_, fn_)                  \
void f_##va_(CPU *c) {                          \
    ST(0) = fn_(ST(0));                         \
    c->r[4] += 4u;                              \
}

FF13_CRT_CI1(100F7B0, cos)   /* __CIcos  */
FF13_CRT_CI1(100F8E0, sin)   /* __CIsin  */
FF13_CRT_CI1(101F150, tan)   /* __CItan  */
FF13_CRT_CI1(10108A0, sqrt)  /* __CIsqrt */
FF13_CRT_CI1(1013B90, acos)  /* __CIacos */
FF13_CRT_CI1(10153B0, log)   /* __CIlog  */
FF13_CRT_CI1(10154FC, exp)   /* __CIexp  */
FF13_CRT_CI1(1015590, atan)  /* __CIatan */

/* MSVC __CI* 2-arg x87 intrinsics: inputs in ST(1)=x, ST(0)=y; pop 1, result in new ST(0), cdecl ret */
#define FF13_CRT_CI2(va_, fn_)                  \
void f_##va_(CPU *c) {                          \
    double x = ST(1);                           \
    double y = ST(0);                           \
    fpop(c);                                    \
    ST(0) = fn_(x, y);                          \
    c->r[4] += 4u;                              \
}

FF13_CRT_CI2(1013DF0, pow)   /* __CIpow   */
FF13_CRT_CI2(100F75A, atan2) /* __CIatan2 */
FF13_CRT_CI2(1012F2A, fmod)  /* __CIfmod  */

/* _ftol2_sse: pops ST(0), truncates to signed 32-bit int in eax (x86 cvttsd2si) */
void f_100FD40(CPU *c) {
    double v = ST(0);
    fpop(c);
    c->r[0] = (uint32_t)cvt_d2i(trunc(v));
    c->r[4] += 4u;
}

/* _ftol2: pops ST(0), truncates to signed 64-bit int in edx:eax (0x8000000000000000 on NaN/overflow) */
void f_100FD76(CPU *c) {
    double v = ST(0);
    fpop(c);
    double tv = trunc(v);
    int64_t iv;
    if (tv >= -9223372036854775808.0 && tv < 9223372036854775808.0) {
        iv = (int64_t)tv;
    } else {
        iv = (int64_t)0x8000000000000000ull;
    }
    uint64_t uv = (uint64_t)iv;
    c->r[0] = (uint32_t)uv;
    c->r[2] = (uint32_t)(uv >> 32);
    c->r[4] += 4u;
}

/* __set_statfp_raise: guest FP status exception flags are not modelled */
void f_1026FAC(CPU *c) {
    c->r[4] += 4u;
}

/* __VEC_memzero(void *dst, int val, size_t size): SSE2 zero-fill fast-path */
void f_101A95D(CPU *c) {
    uint32_t d = ARG(0);
    uint32_t n = ARG(2);
    if (n && d) {
        memset(MEM + d, 0, n);
    }
    uint32_t r = (uint32_t)((int32_t)d % 16);
    uint32_t m = (r && n >= (16u - r)) ? (n - (16u - r)) : n;
    c->r[0] = d;
    c->r[1] = 0u;
    c->r[2] = m & 0x7Fu;
    c->r[4] += 4u;
}

/* ============================================================================
 * 2. Native Android libz overrides for guest zlib 1.1.4 (6 wrap_overrides)
 * ============================================================================ */

#ifdef __ANDROID__

#define FF13_ZTAG 0x7A000000u
#define FF13_ZMAX 256u

typedef struct {
    z_stream zs;
    int      used;
    int      deflating;
} Ff13ZSlot;

static Ff13ZSlot       g_zslots[FF13_ZMAX];
static pthread_mutex_t g_zlock = PTHREAD_MUTEX_INITIALIZER;

static void zlock_acquire(void) {
    pthread_mutex_lock(&g_zlock);
}

static Ff13ZSlot *zslot_from_guest(uint32_t strm_va, int expect_deflate) {
    if (!strm_va) return NULL;
    uint32_t tag = M32(strm_va + 0x1Cu);
    if ((tag & 0xFF000000u) != FF13_ZTAG) return NULL;
    uint32_t idx = tag & 0x00FFFFFFu;
    if (idx >= FF13_ZMAX) return NULL;
    Ff13ZSlot *slot = &g_zslots[idx];
    if (!slot->used || slot->deflating != expect_deflate) return NULL;
    return slot;
}

static int zslot_alloc(int deflating, uint32_t *out_tag) {
    zlock_acquire();
    for (uint32_t i = 0; i < FF13_ZMAX; ++i) {
        if (!g_zslots[i].used) {
            memset(&g_zslots[i], 0, sizeof(g_zslots[i]));
            g_zslots[i].used = 1;
            g_zslots[i].deflating = deflating;
            *out_tag = FF13_ZTAG | i;
            pthread_mutex_unlock(&g_zlock);
            return (int)i;
        }
    }
    pthread_mutex_unlock(&g_zlock);
    return -1;
}

static void zslot_free(uint32_t idx) {
    zlock_acquire();
    if (idx < FF13_ZMAX) {
        g_zslots[idx].used = 0;
    }
    pthread_mutex_unlock(&g_zlock);
}

/* Guest z_stream (32-bit, 0x38 bytes):
 *   +0x00 next_in   +0x04 avail_in   +0x08 total_in
 *   +0x0C next_out  +0x10 avail_out  +0x14 total_out
 *   +0x18 msg       +0x1C state      +0x20 zalloc
 *   +0x24 zfree     +0x28 opaque     +0x2C data_type
 *   +0x30 adler     +0x34 reserved
 */
void rt_wrap_C70810(CPU *c, void (*orig)(CPU *)) { /* inflateInit2_(strm, windowBits, version, stream_size) */
    uint32_t strm_va = ARG(0);
    int      wbits   = (int)ARG(1);
    uint32_t tag     = 0u;
    if (!strm_va) { RETC((uint32_t)Z_STREAM_ERROR); }

    int idx = zslot_alloc(0, &tag);
    if (idx < 0) {
        orig(c);
        return;
    }

    Ff13ZSlot *slot = &g_zslots[idx];
    int rc = inflateInit2(&slot->zs, wbits);
    if (rc != Z_OK) {
        zslot_free((uint32_t)idx);
        M32(strm_va + 0x1Cu) = 0u;
        RETC((uint32_t)rc);
    }

    M32(strm_va + 0x08u) = 0u;    /* total_in */
    M32(strm_va + 0x14u) = 0u;    /* total_out */
    M32(strm_va + 0x18u) = 0u;    /* msg */
    M32(strm_va + 0x1Cu) = tag;   /* state */
    M32(strm_va + 0x2Cu) = 0u;    /* data_type */
    M32(strm_va + 0x30u) = 1u;    /* adler */
    RETC((uint32_t)Z_OK);
}

void rt_wrap_C709A0(CPU *c, void (*orig)(CPU *)) { /* inflate(strm, flush) */
    uint32_t strm_va = ARG(0);
    int      flush   = (int)ARG(1);
    Ff13ZSlot *slot = zslot_from_guest(strm_va, 0);
    if (!slot) {
        orig(c);
        return;
    }

    uint32_t in_va   = M32(strm_va + 0x00u);
    uint32_t in_av   = M32(strm_va + 0x04u);
    uint32_t out_va  = M32(strm_va + 0x0Cu);
    uint32_t out_av  = M32(strm_va + 0x10u);

    slot->zs.next_in   = in_va  ? (Bytef *)(MEM + in_va)  : Z_NULL;
    slot->zs.avail_in  = in_av;
    slot->zs.next_out  = out_va ? (Bytef *)(MEM + out_va) : Z_NULL;
    slot->zs.avail_out = out_av;

    int rc = inflate(&slot->zs, flush);

    uint32_t in_used  = in_av  - (uint32_t)slot->zs.avail_in;
    uint32_t out_used = out_av - (uint32_t)slot->zs.avail_out;
    M32(strm_va + 0x00u) = in_va + in_used;
    M32(strm_va + 0x04u) = (uint32_t)slot->zs.avail_in;
    M32(strm_va + 0x08u) = (uint32_t)slot->zs.total_in;
    M32(strm_va + 0x0Cu) = out_va + out_used;
    M32(strm_va + 0x10u) = (uint32_t)slot->zs.avail_out;
    M32(strm_va + 0x14u) = (uint32_t)slot->zs.total_out;
    M32(strm_va + 0x18u) = 0u;
    M32(strm_va + 0x2Cu) = (uint32_t)slot->zs.data_type;
    M32(strm_va + 0x30u) = (uint32_t)slot->zs.adler;
    RETC((uint32_t)rc);
}

void rt_wrap_C707A0(CPU *c, void (*orig)(CPU *)) { /* inflateEnd(strm) */
    uint32_t strm_va = ARG(0);
    Ff13ZSlot *slot = zslot_from_guest(strm_va, 0);
    if (!slot) {
        orig(c);
        return;
    }
    uint32_t idx = M32(strm_va + 0x1Cu) & 0x00FFFFFFu;
    int rc = inflateEnd(&slot->zs);
    M32(strm_va + 0x1Cu) = 0u;
    zslot_free(idx);
    RETC((uint32_t)rc);
}

void rt_wrap_C6E360(CPU *c, void (*orig)(CPU *)) { /* deflateInit2_(strm, level, method, wbits, memLevel, strategy, ver, sz) */
    uint32_t strm_va  = ARG(0);
    int      level    = (int)ARG(1);
    int      method   = (int)ARG(2);
    int      wbits    = (int)ARG(3);
    int      memlevel = (int)ARG(4);
    int      strategy = (int)ARG(5);
    uint32_t tag      = 0u;
    if (!strm_va) { RETC((uint32_t)Z_STREAM_ERROR); }

    int idx = zslot_alloc(1, &tag);
    if (idx < 0) {
        orig(c);
        return;
    }

    Ff13ZSlot *slot = &g_zslots[idx];
    int rc = deflateInit2(&slot->zs, level, method, wbits, memlevel, strategy);
    if (rc != Z_OK) {
        zslot_free((uint32_t)idx);
        M32(strm_va + 0x1Cu) = 0u;
        RETC((uint32_t)rc);
    }

    M32(strm_va + 0x08u) = 0u;
    M32(strm_va + 0x14u) = 0u;
    M32(strm_va + 0x18u) = 0u;
    M32(strm_va + 0x1Cu) = tag;
    M32(strm_va + 0x2Cu) = 0u;
    M32(strm_va + 0x30u) = 1u;
    RETC((uint32_t)Z_OK);
}

void rt_wrap_C6EA00(CPU *c, void (*orig)(CPU *)) { /* deflate(strm, flush) */
    uint32_t strm_va = ARG(0);
    int      flush   = (int)ARG(1);
    Ff13ZSlot *slot = zslot_from_guest(strm_va, 1);
    if (!slot) {
        orig(c);
        return;
    }

    uint32_t in_va   = M32(strm_va + 0x00u);
    uint32_t in_av   = M32(strm_va + 0x04u);
    uint32_t out_va  = M32(strm_va + 0x0Cu);
    uint32_t out_av  = M32(strm_va + 0x10u);

    slot->zs.next_in   = in_va  ? (Bytef *)(MEM + in_va)  : Z_NULL;
    slot->zs.avail_in  = in_av;
    slot->zs.next_out  = out_va ? (Bytef *)(MEM + out_va) : Z_NULL;
    slot->zs.avail_out = out_av;

    int rc = deflate(&slot->zs, flush);

    uint32_t in_used  = in_av  - (uint32_t)slot->zs.avail_in;
    uint32_t out_used = out_av - (uint32_t)slot->zs.avail_out;
    M32(strm_va + 0x00u) = in_va + in_used;
    M32(strm_va + 0x04u) = (uint32_t)slot->zs.avail_in;
    M32(strm_va + 0x08u) = (uint32_t)slot->zs.total_in;
    M32(strm_va + 0x0Cu) = out_va + out_used;
    M32(strm_va + 0x10u) = (uint32_t)slot->zs.avail_out;
    M32(strm_va + 0x14u) = (uint32_t)slot->zs.total_out;
    M32(strm_va + 0x18u) = 0u;
    M32(strm_va + 0x2Cu) = (uint32_t)slot->zs.data_type;
    M32(strm_va + 0x30u) = (uint32_t)slot->zs.adler;
    RETC((uint32_t)rc);
}

void rt_wrap_C6EEB0(CPU *c, void (*orig)(CPU *)) { /* deflateEnd(strm) */
    uint32_t strm_va = ARG(0);
    Ff13ZSlot *slot = zslot_from_guest(strm_va, 1);
    if (!slot) {
        orig(c);
        return;
    }
    uint32_t idx = M32(strm_va + 0x1Cu) & 0x00FFFFFFu;
    int rc = deflateEnd(&slot->zs);
    M32(strm_va + 0x1Cu) = 0u;
    zslot_free(idx);
    RETC((uint32_t)rc);
}

#else

void rt_wrap_C70810(CPU *c, void (*orig)(CPU *)) { orig(c); }
void rt_wrap_C709A0(CPU *c, void (*orig)(CPU *)) { orig(c); }
void rt_wrap_C707A0(CPU *c, void (*orig)(CPU *)) { orig(c); }
void rt_wrap_C6E360(CPU *c, void (*orig)(CPU *)) { orig(c); }
void rt_wrap_C6EA00(CPU *c, void (*orig)(CPU *)) { orig(c); }
void rt_wrap_C6EEB0(CPU *c, void (*orig)(CPU *)) { orig(c); }

#endif
