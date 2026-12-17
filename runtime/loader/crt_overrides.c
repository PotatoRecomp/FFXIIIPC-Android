/* Host-native & ARM64 NEON overrides for verified MSVC 9.0 CRT and Crystal Tools hot functions.
 *
 * Provenance recorded in config/ff13/overrides.json:
 *   - 0x0100DF80: memset   (cdecl: dst, val, count -> eax = dst)
 *   - 0x0100F9D0: memcpy   (cdecl: dst, src, count -> eax = dst; overlap-safe in MSVC 9.0)
 *   - 0x01010CE0: memmove  (cdecl: dst, src, count -> eax = dst; negative-index jump table)
 *   - 0x01011D90: qsort    (cdecl: base, num, width, comp -> void; fast-path for 0x00EC4440)
 *   - 0x004559B0: Mat4*Vec4 unaligned (thiscall: ecx=m, [esp+4]=out, [esp+8]=v -> eax=out, ret 8)
 *   - 0x00455F00: Mat4*Vec4 aligned   (thiscall: ecx=m, [esp+4]=out, [esp+8]=v -> eax=out, ret 8)
 *   - 0x004586C0: AABB::Expand        (thiscall: ecx=aabb, [esp+4]=out, [esp+8]=pt -> eax=out, ret 8)
 */
#include "rt.h"
#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

void f_100DF80(CPU *c) {
    uint32_t dst = ARG(0);
    uint32_t val = ARG(1) & 0xFFu;
    uint32_t n   = ARG(2);
    if (n && dst) {
        memset(MEM + dst, (int)val, n);
    }
    RETC(dst);
}

void f_100F9D0(CPU *c) {
    uint32_t dst = ARG(0);
    uint32_t src = ARG(1);
    uint32_t n   = ARG(2);
    if (n && dst && src) {
        memmove(MEM + dst, MEM + src, n);
    }
    RETC(dst);
}

void f_1010CE0(CPU *c) {
    uint32_t dst = ARG(0);
    uint32_t src = ARG(1);
    uint32_t n   = ARG(2);
    if (n && dst && src) {
        memmove(MEM + dst, MEM + src, n);
    }
    RETC(dst);
}

/* ---- Verified M5 hot math NEON overrides (7.97% + 1.29% + 0.79% = ~10% CPU) ---- */
static inline void mat4_mul_vec4_impl(CPU *c) {
    uint32_t m_va   = c->r[1];
    uint32_t out_va = ARG(0);
    uint32_t v_va   = ARG(1);
#if defined(__aarch64__)
    const float *m = (const float *)(MEM + m_va);
    const float *v = (const float *)(MEM + v_va);
    float32x4_t vv = vld1q_f32(v);
    float32x4_t r0 = vmulq_laneq_f32(vld1q_f32(m + 0),  vv, 0);
    float32x4_t r1 = vmulq_laneq_f32(vld1q_f32(m + 4),  vv, 1);
    float32x4_t r2 = vmulq_laneq_f32(vld1q_f32(m + 8),  vv, 2);
    float32x4_t r3 = vmulq_laneq_f32(vld1q_f32(m + 12), vv, 3);
    /* Exact left-to-right addition order matching lifted SSE1 code: ((r0 + r1) + r2) + r3 */
    float32x4_t acc = vaddq_f32(vaddq_f32(vaddq_f32(r0, r1), r2), r3);
    vst1q_f32((float *)(MEM + out_va), acc);
#else
    float m[16], v[4], out[4];
    memcpy(m, MEM + m_va, 64);
    memcpy(v, MEM + v_va, 16);
    for (int k = 0; k < 4; ++k) {
        float t0 = m[0 + k] * v[0];
        float t1 = m[4 + k] * v[1];
        float t2 = m[8 + k] * v[2];
        float t3 = m[12 + k] * v[3];
        out[k] = ((t0 + t1) + t2) + t3;
    }
    memcpy(MEM + out_va, out, 16);
#endif
    RET(out_va, 2);
}

void f_4559B0(CPU *c) { mat4_mul_vec4_impl(c); }
void f_455F00(CPU *c) { mat4_mul_vec4_impl(c); }

/* 0x004584C0: (((row0 * v.x) + (row1 * v.y)) + (row2 * v.z)) + row3 */
void f_4584C0(CPU *c) {
    uint32_t m_va   = c->r[1];
    uint32_t out_va = ARG(0);
    uint32_t v_va   = ARG(1);
#if defined(__aarch64__)
    const float *m = (const float *)(MEM + m_va);
    const float *v = (const float *)(MEM + v_va);
    float32x4_t vv = vld1q_f32(v);
    float32x4_t r0 = vmulq_laneq_f32(vld1q_f32(m + 0), vv, 0);
    float32x4_t r1 = vmulq_laneq_f32(vld1q_f32(m + 4), vv, 1);
    float32x4_t r2 = vmulq_laneq_f32(vld1q_f32(m + 8), vv, 2);
    float32x4_t r3 = vld1q_f32(m + 12);
    float32x4_t acc = vaddq_f32(vaddq_f32(vaddq_f32(r0, r1), r2), r3);
    vst1q_f32((float *)(MEM + out_va), acc);
#else
    float m[16], v[4], out[4];
    memcpy(m, MEM + m_va, 64);
    memcpy(v, MEM + v_va, 16);
    for (int k = 0; k < 4; ++k) {
        out[k] = (((m[0 + k] * v[0]) + (m[4 + k] * v[1])) + (m[8 + k] * v[2])) + m[12 + k];
    }
    memcpy(MEM + out_va, out, 16);
#endif
    RET(out_va, 2);
}

/* 0x00711F40: ((row0 * v.x) + (row1 * v.y)) + (row2 * v.z) */
void f_711F40(CPU *c) {
    uint32_t m_va   = c->r[1];
    uint32_t out_va = ARG(0);
    uint32_t v_va   = ARG(1);
#if defined(__aarch64__)
    const float *m = (const float *)(MEM + m_va);
    const float *v = (const float *)(MEM + v_va);
    float32x4_t vv = vld1q_f32(v);
    float32x4_t r0 = vmulq_laneq_f32(vld1q_f32(m + 0), vv, 0);
    float32x4_t r1 = vmulq_laneq_f32(vld1q_f32(m + 4), vv, 1);
    float32x4_t r2 = vmulq_laneq_f32(vld1q_f32(m + 8), vv, 2);
    float32x4_t acc = vaddq_f32(vaddq_f32(r0, r1), r2);
    vst1q_f32((float *)(MEM + out_va), acc);
#else
    float m[12], v[4], out[4];
    memcpy(m, MEM + m_va, 48);
    memcpy(v, MEM + v_va, 16);
    for (int k = 0; k < 4; ++k) {
        out[k] = ((m[0 + k] * v[0]) + (m[4 + k] * v[1])) + (m[8 + k] * v[2]);
    }
    memcpy(MEM + out_va, out, 16);
#endif
    RET(out_va, 2);
}

/* 0x00710860: p = a * b; out[k] = ((p[k] + p[1]) + p[2]) + p[3] */
void f_710860(CPU *c) {
    uint32_t a_va   = c->r[1];
    uint32_t out_va = ARG(0);
    uint32_t b_va   = ARG(1);
#if defined(__aarch64__)
    float32x4_t p  = vmulq_f32(vld1q_f32((const float *)(MEM + a_va)),
                               vld1q_f32((const float *)(MEM + b_va)));
    float32x4_t t1 = vaddq_f32(p,  vdupq_laneq_f32(p, 1));
    float32x4_t t2 = vaddq_f32(t1, vdupq_laneq_f32(p, 2));
    float32x4_t r  = vaddq_f32(t2, vdupq_laneq_f32(p, 3));
    vst1q_f32((float *)(MEM + out_va), r);
#else
    float a[4], b[4], p[4], out[4];
    memcpy(a, MEM + a_va, 16);
    memcpy(b, MEM + b_va, 16);
    for (int k = 0; k < 4; ++k) p[k] = a[k] * b[k];
    for (int k = 0; k < 4; ++k) out[k] = ((p[k] + p[1]) + p[2]) + p[3];
    memcpy(MEM + out_va, out, 16);
#endif
    RET(out_va, 2);
}

void f_4586C0(CPU *c) {
    uint32_t self_va = c->r[1];
    uint32_t out_va  = ARG(0);
    uint32_t pt_va   = ARG(1);
#if defined(__aarch64__)
    float32x4_t bmin = vld1q_f32((const float *)(MEM + self_va));
    float32x4_t bmax = vld1q_f32((const float *)(MEM + self_va + 16u));
    float32x4_t pt   = vld1q_f32((const float *)(MEM + pt_va));
    /* Match SSE1 minps/maxps: (bmin < pt) ? bmin : pt, (bmax > pt) ? bmax : pt */
    float32x4_t rmin = vbslq_f32(vcltq_f32(bmin, pt), bmin, pt);
    float32x4_t rmax = vbslq_f32(vcgtq_f32(bmax, pt), bmax, pt);
    vst1q_f32((float *)(MEM + out_va), rmin);
    vst1q_f32((float *)(MEM + out_va + 16u), rmax);
#else
    float bmin[4], bmax[4], pt[4], rmin[4], rmax[4];
    memcpy(bmin, MEM + self_va, 16);
    memcpy(bmax, MEM + self_va + 16u, 16);
    memcpy(pt, MEM + pt_va, 16);
    for (int k = 0; k < 4; ++k) {
        rmin[k] = (bmin[k] < pt[k]) ? bmin[k] : pt[k];
        rmax[k] = (bmax[k] > pt[k]) ? bmax[k] : pt[k];
    }
    memcpy(MEM + out_va, rmin, 16);
    memcpy(MEM + out_va + 16u, rmax, 16);
#endif
    RET(out_va, 2);
}

/* ---- Verified MSVC 9.0 static CRT qsort (0x01011D90) with native fast-path for 0x00EC4440 ---- */
static int cmp_u32_key_ec4440(const void *a, const void *b) {
    uint32_t va, vb;
    memcpy(&va, a, 4);
    memcpy(&vb, b, 4);
    return (va < vb) ? -1 : (va > vb ? 1 : 0);
}

static _Thread_local CPU     *t_qsort_cpu  = NULL;
static _Thread_local uint32_t t_qsort_comp = 0;

static int cmp_guest_bridge(const void *a, const void *b) {
    uint32_t args[2] = {
        (uint32_t)((const uint8_t *)a - MEM),
        (uint32_t)((const uint8_t *)b - MEM)
    };
    return (int32_t)rt_invoke(t_qsort_cpu, t_qsort_comp, 2, args);
}

void f_1011D90(CPU *c) {
    uint32_t base  = ARG(0);
    uint32_t num   = ARG(1);
    uint32_t width = ARG(2);
    uint32_t comp  = ARG(3);
    if (base && num >= 2u && width > 0u && comp) {
        if (comp == 0x00EC4440u) {
            qsort(MEM + base, (size_t)num, (size_t)width, cmp_u32_key_ec4440);
        } else {
            CPU *prev_c = t_qsort_cpu;
            uint32_t prev_comp = t_qsort_comp;
            t_qsort_cpu = c;
            t_qsort_comp = comp;
            qsort(MEM + base, (size_t)num, (size_t)width, cmp_guest_bridge);
            t_qsort_cpu = prev_c;
            t_qsort_comp = prev_comp;
        }
    }
    RETC(0u);
}
