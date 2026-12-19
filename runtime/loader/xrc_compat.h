/* Thin C11 compatibility layer adapting ps4star/XRC (Public Domain / Unlicense)
 * portable hot-path overrides (ovr_bvh.c, ovr_simd.c lines 1..2071) onto
 * ff13-recomp's CPU* runtime, guest memory base (MEM), and inline-cached dispatch.
 *
 * ARM64 builds compile packed float4 ops with Clang generic vectors (NEON) while
 * preserving exact x86 NaN semantics for minps/maxps/cmpps.
 */
#ifndef FF13_XRC_COMPAT_H
#define FF13_XRC_COMPAT_H

#include "rt.h"
#include "rt_table.h"
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern void rt_call_ic(CPU *c, uint32_t target, const FnEntry **cache);

typedef uint8_t  u8;
typedef int8_t   s8;
typedef uint16_t u16;
typedef int16_t  s16;
typedef uint32_t u32;
typedef int32_t  s32;
typedef uint64_t u64;
typedef int64_t  s64;

#define XRC_CC
#define XRC_INLINE static inline

#if defined(__GNUC__) && defined(__SSE2__) && !defined(__aarch64__)
#include <emmintrin.h>
#define XRC_VEC 1
#elif defined(__clang__) && defined(__aarch64__)
#define XRC_GVEC 1
typedef float        xg_f4 __attribute__((vector_size(16)));
typedef unsigned int xg_u4 __attribute__((vector_size(16)));
typedef int          xg_s4 __attribute__((vector_size(16)));
#endif

typedef union X128 {
#ifdef XRC_VEC
    __m128  v;
    __m128i vi;
#endif
    float  f[4];
    u32    u[4];
    s32    s[4];
    double d[2];
    u64    q[2];
    u16    w[8];
    s16    sw[8];
    u8     b[16];
#ifdef XRC_GVEC
    xg_f4  gf;
    xg_u4  gu;
    xg_s4  gs;
#endif
} X128;

typedef struct XCtx {
    u32    eax, ecx, edx, ebx, esp, ebp, esi, edi;
    u32    eip;
    X128   x[8];
    CPU   *cpu;
    void (*orig_fn)(CPU *);
} XCtx;

typedef void (*XFn)(XCtx *);
typedef struct XIc {
    const FnEntry *entry;
} XIc;

#define XM (MEM)
#define xrc_mem (MEM)
static inline const char *xrc_getenv(const char *k)   { return getenv(k); }
static inline const char *xrc_tool_env(const char *k) { (void)k; return NULL; }

XRC_INLINE float  f32_of(u32 u)   { union { u32 u; float f; } x; x.u = u; return x.f; }
XRC_INLINE u32    u32_of(float f) { union { u32 u; float f; } x; x.f = f; return x.u; }
XRC_INLINE double f64_of(u64 u)   { union { u64 u; double d; } x; x.u = u; return x.d; }
XRC_INLINE u64    u64_of(double d){ union { u64 u; double d; } x; x.d = d; return x.u; }

XRC_INLINE int xrc_isnanf(float f) {
    return (u32_of(f) & 0x7FFFFFFFu) > 0x7F800000u;
}
XRC_INLINE u32 cvt_trunc(double d) {
    return (d > -2147483649.0 && d < 2147483648.0) ? (u32)(s32)d : 0x80000000u;
}
XRC_INLINE float xsqrtf(float x)  { return sqrtf(x); }
XRC_INLINE float xrcpf(float x)   { return 1.0f / x; }
XRC_INLINE float xrsqrtf(float x) { return 1.0f / sqrtf(x); }

#if defined(XRC_VEC)
#define XLD(x_, a_) ((x_).vi = _mm_loadu_si128((const __m128i *)(XM + (u32)(a_))))
#define XST(a_, x_) _mm_storeu_si128((__m128i *)(XM + (u32)(a_)), (x_).vi)
#define XV_FN static inline __attribute__((always_inline)) X128
#define XV_F(name_, e_) XV_FN name_(X128 a, X128 b) { X128 r; (void)a; (void)b; r.v = (e_); return r; }
#define XV_I(name_, e_) XV_FN name_(X128 a, X128 b) { X128 r; (void)a; (void)b; r.vi = (e_); return r; }
XV_F(xv_addps,   _mm_add_ps(a.v, b.v))
XV_F(xv_subps,   _mm_sub_ps(a.v, b.v))
XV_F(xv_mulps,   _mm_mul_ps(a.v, b.v))
XV_F(xv_divps,   _mm_div_ps(a.v, b.v))
XV_F(xv_minps,   _mm_min_ps(a.v, b.v))
XV_F(xv_maxps,   _mm_max_ps(a.v, b.v))
XV_F(xv_sqrtps,  _mm_sqrt_ps(b.v))
XV_F(xv_rcpps,   _mm_div_ps(_mm_set1_ps(1.0f), b.v))
XV_F(xv_rsqrtps, _mm_div_ps(_mm_set1_ps(1.0f), _mm_sqrt_ps(b.v)))
XV_F(xv_andps,   _mm_and_ps(a.v, b.v))
XV_F(xv_andnps,  _mm_andnot_ps(a.v, b.v))
XV_F(xv_orps,    _mm_or_ps(a.v, b.v))
XV_F(xv_xorps,   _mm_xor_ps(a.v, b.v))
XV_F(xv_cmpps0,  _mm_cmpeq_ps(a.v, b.v))
XV_F(xv_cmpps1,  _mm_cmplt_ps(a.v, b.v))
XV_F(xv_unpcklps,_mm_unpacklo_ps(a.v, b.v))
XV_F(xv_unpckhps,_mm_unpackhi_ps(a.v, b.v))
#define XV_SHUFPS(a_, b_, k_) __extension__({ X128 r_; r_.v = _mm_shuffle_ps((a_).v, (b_).v, (k_)); r_; })
#elif defined(XRC_GVEC)
#define XLD(x_, a_) __builtin_memcpy(&(x_), XM + (u32)(a_), 16)
#define XST(a_, x_) __builtin_memcpy(XM + (u32)(a_), &(x_), 16)
#define XV_FN static inline __attribute__((always_inline)) X128
#define XV_G(name_, body_) XV_FN name_(X128 a, X128 b) { X128 r; (void)a; (void)b; body_; return r; }
static inline __attribute__((always_inline)) xg_u4 xg_nan_(X128 a, X128 b) {
    const xg_u4 abs_ = {0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu};
    const xg_u4 inf_ = {0x7F800000u, 0x7F800000u, 0x7F800000u, 0x7F800000u};
    return (xg_u4)((a.gu & abs_) > inf_) | (xg_u4)((b.gu & abs_) > inf_);
}
XV_G(xv_addps,   r.gf = a.gf + b.gf)
XV_G(xv_subps,   r.gf = a.gf - b.gf)
XV_G(xv_mulps,   r.gf = a.gf * b.gf)
XV_G(xv_divps,   r.gf = a.gf / b.gf)
XV_G(xv_minps,   xg_u4 m_ = (xg_u4)(a.gf < b.gf); r.gu = (a.gu & m_) | (b.gu & ~m_))
XV_G(xv_maxps,   xg_u4 m_ = (xg_u4)(a.gf > b.gf); r.gu = (a.gu & m_) | (b.gu & ~m_))
XV_G(xv_sqrtps,  r.gf = __builtin_elementwise_sqrt(b.gf))
XV_G(xv_rcpps,   r.gf = 1.0f / b.gf)
XV_G(xv_rsqrtps, r.gf = 1.0f / __builtin_elementwise_sqrt(b.gf))
XV_G(xv_andps,   r.gu = a.gu & b.gu)
XV_G(xv_andnps,  r.gu = ~a.gu & b.gu)
XV_G(xv_orps,    r.gu = a.gu | b.gu)
XV_G(xv_xorps,   r.gu = a.gu ^ b.gu)
XV_G(xv_cmpps0,  r.gu = (xg_u4)(a.gf == b.gf) & ~xg_nan_(a, b))
XV_G(xv_cmpps1,  r.gu = (xg_u4)(a.gf <  b.gf) & ~xg_nan_(a, b))
XV_G(xv_unpcklps,r.gu = __builtin_shufflevector(a.gu, b.gu, 0, 4, 1, 5))
XV_G(xv_unpckhps,r.gu = __builtin_shufflevector(a.gu, b.gu, 2, 6, 3, 7))
#define XV_SHUFPS(a_, b_, k_) __extension__({ X128 r_; r_.gu = __builtin_shufflevector((a_).gu, (b_).gu, (k_) & 3, ((k_) >> 2) & 3, 4 + (((k_) >> 4) & 3), 4 + (((k_) >> 6) & 3)); r_; })
#else
#define XLD(x_, a_) memcpy(&(x_), XM + (u32)(a_), 16)
#define XST(a_, x_) memcpy(XM + (u32)(a_), &(x_), 16)
#define XV_FN static inline X128
#define XV_L(name_, fld_, expr_) XV_FN name_(X128 a, X128 b) { X128 r; int i; (void)a; (void)b; for (i = 0; i < 4; i++) r.fld_[i] = (expr_); return r; }
XV_L(xv_addps,   f, a.f[i] + b.f[i])
XV_L(xv_subps,   f, a.f[i] - b.f[i])
XV_L(xv_mulps,   f, a.f[i] * b.f[i])
XV_L(xv_divps,   f, a.f[i] / b.f[i])
XV_L(xv_minps,   f, a.f[i] < b.f[i] ? a.f[i] : b.f[i])
XV_L(xv_maxps,   f, a.f[i] > b.f[i] ? a.f[i] : b.f[i])
XV_L(xv_sqrtps,  f, xsqrtf(b.f[i]))
XV_L(xv_rcpps,   f, xrcpf(b.f[i]))
XV_L(xv_rsqrtps, f, xrsqrtf(b.f[i]))
XV_L(xv_andps,   u, a.u[i] & b.u[i])
XV_L(xv_andnps,  u, ~a.u[i] & b.u[i])
XV_L(xv_orps,    u, a.u[i] | b.u[i])
XV_L(xv_xorps,   u, a.u[i] ^ b.u[i])
XV_L(xv_cmpps0,  u, (!xrc_isnanf(a.f[i]) && !xrc_isnanf(b.f[i]) && a.f[i] == b.f[i]) ? 0xFFFFFFFFu : 0u)
XV_L(xv_cmpps1,  u, (!xrc_isnanf(a.f[i]) && !xrc_isnanf(b.f[i]) && a.f[i] <  b.f[i]) ? 0xFFFFFFFFu : 0u)
XV_FN xv_unpcklps(X128 a, X128 b) { X128 r; r.u[0] = a.u[0]; r.u[1] = b.u[0]; r.u[2] = a.u[1]; r.u[3] = b.u[1]; return r; }
XV_FN xv_unpckhps(X128 a, X128 b) { X128 r; r.u[0] = a.u[2]; r.u[1] = b.u[2]; r.u[2] = a.u[3]; r.u[3] = b.u[3]; return r; }
XV_FN xv_shufps_(X128 a, X128 b, int k) { X128 r; r.u[0] = a.u[k & 3]; r.u[1] = a.u[(k >> 2) & 3]; r.u[2] = b.u[(k >> 4) & 3]; r.u[3] = b.u[(k >> 6) & 3]; return r; }
#define XV_SHUFPS(a_, b_, k_) xv_shufps_((a_), (b_), (k_))
#endif

#define ex_mulps xv_mulps
#define ex_addps xv_addps
#define ex_subps xv_subps
#define ex_minps xv_minps
#define ex_maxps xv_maxps

/* ---- CPU <-> XCtx register bridge ---- */
static inline void xrc_sync_to_cpu(const XCtx *xc) {
    CPU *c = xc->cpu;
    c->r[0] = xc->eax; c->r[1] = xc->ecx; c->r[2] = xc->edx; c->r[3] = xc->ebx;
    c->r[4] = xc->esp; c->r[5] = xc->ebp; c->r[6] = xc->esi; c->r[7] = xc->edi;
}

static inline void xrc_sync_from_cpu(XCtx *xc) {
    const CPU *c = xc->cpu;
    xc->eax = c->r[0]; xc->ecx = c->r[1]; xc->edx = c->r[2]; xc->ebx = c->r[3];
    xc->esp = c->r[4]; xc->ebp = c->r[5]; xc->esi = c->r[6]; xc->edi = c->r[7];
}

static inline void xrc_stdcall_ret(XCtx *c, int nargs) {
    c->eip = M32(c->esp);
    c->esp += 4u + 4u * (u32)nargs;
}

static inline void xrc_cdecl_ret(XCtx *c) {
    c->eip = M32(c->esp);
    c->esp += 4u;
}

/* Inline-cached guest call where caller has already pushed return address at M32(c->esp). */
static inline void px_call(XCtx *xc, u32 target, XIc *ic, u32 ra) {
    (void)ra;
    xrc_sync_to_cpu(xc);
    const FnEntry *e = __atomic_load_n(&ic->entry, __ATOMIC_RELAXED);
    if (e && e->addr == target) {
        e->fn(xc->cpu);
    } else {
        rt_call_ic(xc->cpu, target, &ic->entry);
    }
    xrc_sync_from_cpu(xc);
}

static inline void g_call(XCtx *xc, XFn fn, u32 target, u32 ra) {
    (void)ra;
    if (fn) {
        fn(xc);
        return;
    }
    xrc_sync_to_cpu(xc);
    rt_call(xc->cpu, target);
    xrc_sync_from_cpu(xc);
}

static inline void w_call(XCtx *xc, u32 at, u32 target, XIc *ic, u32 ra) {
    M32(at) = ra;
    xc->esp = at;
    px_call(xc, target, ic, ra);
}

static inline u32 xrc_call_fn(XCtx *xc, XFn unused_fn, u32 target, int nargs, const u32 *args) {
    (void)unused_fn;
    xrc_sync_to_cpu(xc);
    u32 r = rt_invoke(xc->cpu, target, nargs, args);
    xrc_sync_from_cpu(xc);
    return r;
}

static inline void xrc_call_orig(XCtx *xc) {
    if (xc->orig_fn) {
        xrc_sync_to_cpu(xc);
        xc->orig_fn(xc->cpu);
        xrc_sync_from_cpu(xc);
    }
}

#define XRC_DEFINE_HOST(VA_HEX, XO_FN)                                     \
void f_##VA_HEX(CPU *c) {                                                  \
    XCtx xc;                                                               \
    xc.cpu = c; xc.orig_fn = NULL;                                         \
    xrc_sync_from_cpu(&xc);                                                \
    XO_FN(&xc);                                                            \
    xrc_sync_to_cpu(&xc);                                                  \
}

#define XRC_DEFINE_HOST_XMM(VA_HEX, XO_FN)                                 \
void f_##VA_HEX(CPU *c) {                                                  \
    XCtx xc;                                                               \
    xc.cpu = c; xc.orig_fn = NULL;                                         \
    xrc_sync_from_cpu(&xc);                                                \
    memcpy(xc.x, c->xmm, 4 * sizeof(X128));                                \
    XO_FN(&xc);                                                            \
    memcpy(c->xmm, xc.x, 4 * sizeof(X128));                                \
    xrc_sync_to_cpu(&xc);                                                  \
}

#define XRC_DEFINE_WRAP(VA_HEX, XO_FN)                                     \
void rt_wrap_##VA_HEX(CPU *c, void (*orig)(CPU *)) {                       \
    XCtx xc;                                                               \
    xc.cpu = c; xc.orig_fn = orig;                                         \
    xrc_sync_from_cpu(&xc);                                                \
    XO_FN(&xc);                                                            \
    xrc_sync_to_cpu(&xc);                                                  \
}

#endif /* FF13_XRC_COMPAT_H */
