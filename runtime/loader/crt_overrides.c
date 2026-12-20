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
#include <math.h>
#include <string.h>
#ifndef _WIN32
#include <time.h>
#endif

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

/* ---- Verified MSVC 9.0 static CRT qsort (0x01011D90) with O(N) presorted check + 0x00EC4440 fast-path ---- */
static inline uint32_t qsort_u32_key(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static int cmp_u32_key_ec4440(const void *a, const void *b) {
    uint32_t va, vb;
    memcpy(&va, a, 4);
    memcpy(&vb, b, 4);
    return (va < vb) ? -1 : (va > vb ? 1 : 0);
}

/* Presorted O(N) early-exit + libc Bentley-McIlroy 3-way qsort (handles duplicate draw keys in O(N)). */
static void qsort_u32_ec4440_fast(uint8_t *base, size_t num, size_t w) {
    if (num < 2u) return;
    uint32_t prev = qsort_u32_key(base);
    int sorted = 1;
    for (size_t i = 1u; i < num; ++i) {
        uint32_t cur = qsort_u32_key(base + i * w);
        if (cur < prev) { sorted = 0; break; }
        prev = cur;
    }
    if (sorted) return;
    qsort(base, num, w, cmp_u32_key_ec4440);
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
            qsort_u32_ec4440_fast(MEM + base, (size_t)num, (size_t)width);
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

/* ---- Verified M6.4 hotspot override: zlib 1.1.4 inflate_fast (0x00C77820, 2.47% simpleperf) ----
 * Exact cdecl match verified from disassembly of ffxiiiimg.exe @ 0x00C77820..0x00C77F78:
 *   int inflate_fast(uInt bl, uInt bd, inflate_huft *tl, inflate_huft *td,
 *                    inflate_blocks_statef *s, z_streamp z)
 */
void f_C77820(CPU *c) {
    static const uint32_t k_mask[17] = {
        0x0000u, 0x0001u, 0x0003u, 0x0007u, 0x000Fu, 0x001Fu, 0x003Fu, 0x007Fu,
        0x00FFu, 0x01FFu, 0x03FFu, 0x07FFu, 0x0FFFu, 0x1FFFu, 0x3FFFu, 0x7FFFu, 0xFFFFu
    };
    uint32_t bl = ARG(0);
    uint32_t bd = ARG(1);
    uint32_t tl = ARG(2);
    uint32_t td = ARG(3);
    uint32_t s  = ARG(4);
    uint32_t z  = ARG(5);

    uint8_t *mem = MEM;
    uint32_t p   = M32(z + 0x00u);
    uint32_t n   = M32(z + 0x04u);
    uint32_t b   = M32(s + 0x20u);
    uint32_t k   = M32(s + 0x1Cu);
    uint32_t q   = M32(s + 0x34u);
    uint32_t s_read = M32(s + 0x30u);
    uint32_t s_end  = M32(s + 0x2Cu);
    uint32_t s_win  = M32(s + 0x28u);
    uint32_t m   = (q < s_read) ? (s_read - q - 1u) : (s_end - q);
    uint32_t ml  = (bl <= 16u) ? k_mask[bl] : M32(0x026DF450u + bl * 4u);
    uint32_t md  = (bd <= 16u) ? k_mask[bd] : M32(0x026DF450u + bd * 4u);
    uint32_t ret = 0u;

    do {
        while (k < 20u) {
            n--;
            b |= (uint32_t)mem[p++] << k;
            k += 8u;
        }
        uint32_t t = tl + ((b & ml) << 3);
        uint32_t e = mem[t];
        if (e == 0u) {
            uint32_t bits = mem[t + 1u];
            b >>= bits;
            k -= bits;
            mem[q++] = mem[t + 4u];
            m--;
            continue;
        }
        for (;;) {
            uint32_t bits = mem[t + 1u];
            b >>= bits;
            k -= bits;
            if (e & 16u) {
                e &= 15u;
                uint32_t len = M32(t + 4u) + (b & k_mask[e]);
                b >>= e;
                k -= e;
                while (k < 15u) {
                    n--;
                    b |= (uint32_t)mem[p++] << k;
                    k += 8u;
                }
                t = td + ((b & md) << 3);
                e = mem[t];
                for (;;) {
                    uint32_t dbits = mem[t + 1u];
                    b >>= dbits;
                    k -= dbits;
                    if (e & 16u) {
                        e &= 15u;
                        while (k < e) {
                            n--;
                            b |= (uint32_t)mem[p++] << k;
                            k += 8u;
                        }
                        uint32_t dist = M32(t + 4u) + (b & k_mask[e]);
                        b >>= e;
                        k -= e;
                        m -= len;
                        uint32_t r = q - dist;
                        if (r < s_win) {
                            do { r += s_end - s_win; } while (r < s_win);
                            uint32_t rem = s_end - r;
                            if (len > rem) {
                                len -= rem;
                                do { mem[q++] = mem[r++]; } while (--rem);
                                r = s_win;
                                do { mem[q++] = mem[r++]; } while (--len);
                            } else {
                                do { mem[q++] = mem[r++]; } while (--len);
                            }
                        } else if (dist >= len) {
                            memcpy(mem + q, mem + r, len);
                            q += len;
                        } else {
                            do { mem[q++] = mem[r++]; } while (--len);
                        }
                        break;
                    } else if ((e & 64u) == 0u) {
                        uint32_t mask_e = (e <= 16u) ? k_mask[e] : M32(0x026DF450u + e * 4u);
                        t += (M32(t + 4u) + (b & mask_e)) << 3;
                        e = mem[t];
                    } else {
                        M32(z + 0x18u) = 0x025E3E78u; /* "invalid distance code" */
                        ret = 0xFFFFFFFDu; /* Z_DATA_ERROR */
                        goto done;
                    }
                }
                break;
            } else if ((e & 64u) == 0u) {
                uint32_t mask_e = (e <= 16u) ? k_mask[e] : M32(0x026DF450u + e * 4u);
                t += (M32(t + 4u) + (b & mask_e)) << 3;
                e = mem[t];
                if (e == 0u) {
                    uint32_t bits2 = mem[t + 1u];
                    b >>= bits2;
                    k -= bits2;
                    mem[q++] = mem[t + 4u];
                    m--;
                    break;
                }
            } else if (e & 32u) {
                ret = 1u; /* Z_STREAM_END */
                goto done;
            } else {
                M32(z + 0x18u) = 0x025E3E90u; /* "invalid literal/length code" */
                ret = 0xFFFFFFFDu; /* Z_DATA_ERROR */
                goto done;
            }
        }
    } while (m >= 258u && n >= 10u);

done:
    {
        uint32_t consumed = M32(z + 0x04u) - n;
        uint32_t back = (k >> 3) < consumed ? (k >> 3) : consumed;
        n += back;
        p -= back;
        k -= back << 3;
        M32(s + 0x20u) = b;
        M32(s + 0x1Cu) = k;
        M32(z + 0x04u) = n;
        M32(z + 0x08u) += p - M32(z + 0x00u);
        M32(z + 0x00u) = p;
        M32(s + 0x34u) = q;
    }
    RETC(ret);
}

/* ---- Verified M7.1 simpleperf 540p+Turnip NEON/C math overrides ---- */

/* 0x00455840: __thiscall Vec4 *Vec4_Assign(this=ecx, src=[esp+4], ret 4)
 * Verified from L_455840..L_45587F: copies 4 floats from [ebp+8] into [ecx], returns ecx.
 */
void f_455840(CPU *c) {
    uint32_t self_va = c->r[1];
    uint32_t src_va  = ARG(0);
    memmove(MEM + self_va, MEM + src_va, 16u);
    RET(self_va, 1);
}

/* 0x00455D80: __thiscall Mat4 *Mat4_Copy(this=ecx, out=[esp+4], ret 4) */
void f_455D80(CPU *c) {
    uint32_t self_va = c->r[1];
    uint32_t out_va  = ARG(0);
    memmove(MEM + out_va, MEM + self_va, 64u);
    RET(out_va, 1);
}

/* 0x00458460: __thiscall Vec4 *Vec4_Add(this=ecx, out=[esp+4], rhs=[esp+8], ret 8) */
void f_458460(CPU *c) {
    uint32_t self_va = c->r[1];
    uint32_t out_va  = ARG(0);
    uint32_t rhs_va  = ARG(1);
#if defined(__aarch64__) || defined(_M_ARM64)
    float32x4_t a = vld1q_f32((const float *)(MEM + self_va));
    float32x4_t b = vld1q_f32((const float *)(MEM + rhs_va));
    vst1q_f32((float *)(MEM + out_va), vaddq_f32(a, b));
#else
    float a[4], b[4], r[4];
    memcpy(a, MEM + self_va, 16);
    memcpy(b, MEM + rhs_va, 16);
    for (int k = 0; k < 4; ++k) r[k] = a[k] + b[k];
    memcpy(MEM + out_va, r, 16);
#endif
    RET(out_va, 2);
}

/* 0x00457E50: __thiscall AABB *AABB_TransformMat4(this=ecx, out=[esp+4], mat=[esp+8], ret 8)
 * Verified exact 8-corner expansion order from lifted f_457E50 (1.60% simpleperf hotspot).
 */
void f_457E50(CPU *c) {
    uint32_t self_va = c->r[1];
    uint32_t out_va  = ARG(0);
    uint32_t mat_va  = ARG(1);
#if defined(__aarch64__) || defined(_M_ARM64)
    float32x4_t bmin = vld1q_f32((const float *)(MEM + self_va));
    float32x4_t bmax = vld1q_f32((const float *)(MEM + self_va + 16u));
    float32x4_t r0   = vld1q_f32((const float *)(MEM + mat_va +  0u));
    float32x4_t r1   = vld1q_f32((const float *)(MEM + mat_va + 16u));
    float32x4_t r2   = vld1q_f32((const float *)(MEM + mat_va + 32u));
    float32x4_t r3   = vld1q_f32((const float *)(MEM + mat_va + 48u));

    float32x4_t diff = vsubq_f32(bmax, bmin);
    float32x4_t dx   = vmulq_laneq_f32(r0, diff, 0);
    float32x4_t dy   = vmulq_laneq_f32(r1, diff, 1);
    float32x4_t dz   = vmulq_laneq_f32(r2, diff, 2);

    /* Exact f_4584C0 point transform: (((r0*min.x + r1*min.y) + r2*min.z) + r3) */
    float32x4_t p0 = vaddq_f32(
        vaddq_f32(
            vaddq_f32(vmulq_laneq_f32(r0, bmin, 0), vmulq_laneq_f32(r1, bmin, 1)),
            vmulq_laneq_f32(r2, bmin, 2)),
        r3);

    float32x4_t p_x   = vaddq_f32(p0, dx);
    float32x4_t p_y   = vaddq_f32(p0, dy);
    float32x4_t p_z   = vaddq_f32(p0, dz);
    float32x4_t p_xy  = vaddq_f32(p_x, dy);
    float32x4_t p_xz  = vaddq_f32(p_x, dz);
    float32x4_t p_yz  = vaddq_f32(p_y, dz);
    float32x4_t p_xyz = vaddq_f32(p_xy, dz);

    float32x4_t rmin = p0;
    float32x4_t rmax = p0;
    const float32x4_t corners[7] = { p_x, p_y, p_z, p_xy, p_xz, p_yz, p_xyz };
    for (int i = 0; i < 7; ++i) {
        rmin = vbslq_f32(vcltq_f32(rmin, corners[i]), rmin, corners[i]);
        rmax = vbslq_f32(vcgtq_f32(rmax, corners[i]), rmax, corners[i]);
    }
    vst1q_f32((float *)(MEM + out_va), rmin);
    vst1q_f32((float *)(MEM + out_va + 16u), rmax);
#else
    float bmin[4], bmax[4], r0[4], r1[4], r2[4], r3[4];
    memcpy(bmin, MEM + self_va, 16);
    memcpy(bmax, MEM + self_va + 16u, 16);
    memcpy(r0, MEM + mat_va +  0u, 16);
    memcpy(r1, MEM + mat_va + 16u, 16);
    memcpy(r2, MEM + mat_va + 32u, 16);
    memcpy(r3, MEM + mat_va + 48u, 16);

    float diff[4], dx[4], dy[4], dz[4], p0[4];
    for (int k = 0; k < 4; ++k) diff[k] = bmax[k] - bmin[k];
    for (int k = 0; k < 4; ++k) {
        dx[k] = r0[k] * diff[0];
        dy[k] = r1[k] * diff[1];
        dz[k] = r2[k] * diff[2];
        p0[k] = (((r0[k] * bmin[0]) + (r1[k] * bmin[1])) + (r2[k] * bmin[2])) + r3[k];
    }
    float corners[7][4];
    for (int k = 0; k < 4; ++k) {
        corners[0][k] = p0[k] + dx[k];
        corners[1][k] = p0[k] + dy[k];
        corners[2][k] = p0[k] + dz[k];
        corners[3][k] = corners[0][k] + dy[k];
        corners[4][k] = corners[0][k] + dz[k];
        corners[5][k] = corners[1][k] + dz[k];
        corners[6][k] = corners[3][k] + dz[k];
    }
    float rmin[4], rmax[4];
    memcpy(rmin, p0, 16);
    memcpy(rmax, p0, 16);
    for (int i = 0; i < 7; ++i) {
        for (int k = 0; k < 4; ++k) {
            rmin[k] = (rmin[k] < corners[i][k]) ? rmin[k] : corners[i][k];
            rmax[k] = (rmax[k] > corners[i][k]) ? rmax[k] : corners[i][k];
        }
    }
    memcpy(MEM + out_va, rmin, 16);
    memcpy(MEM + out_va + 16u, rmax, 16);
#endif
    RET(out_va, 2);
}

/* ---- Verified M7.5 spinlock backoff override (0x00FFFFB0: 0.89% post-M7 / 1.74% pre-M7 CPU) ---- */
#ifndef _WIN32
#include <sched.h>
#endif

static inline void rt_spin_pause(int iters) {
#if defined(__aarch64__) || defined(_M_ARM64)
    if (iters < 16) {
        __asm__ __volatile__("yield" ::: "memory");
    } else {
        sched_yield();
    }
#elif defined(_WIN32)
    if (iters < 16) {
        _mm_pause();
    } else {
        SwitchToThread();
    }
#else
    (void)iters;
#endif
}

/* 0x00FFFFB0: __thiscall uint32_t SpinlockListTransfer(this=ecx, arg0=[esp+4], arg1=[esp+8], ret 8)
 * Verified exact disassembly 0x00FFFFB0..0x010000C5: acquires spinlock [this+4], unlinks head node
 * from list [this+0x10] + arg1*8 + 8 and inserts after [this+0x0c] + ((stride+1)*arg0 + arg1 + 1)*8.
 */
void f_FFFFB0(CPU *c) {
    uint32_t self_va = c->r[1];
    uint32_t arg0    = ARG(0);
    uint32_t arg1    = ARG(1);
    uint32_t *lock_p = (uint32_t *)(MEM + self_va + 4u);

    int spins = 0;
    while (__atomic_exchange_n(lock_p, 1u, __ATOMIC_ACQ_REL) != 0u) {
        rt_spin_pause(spins++);
    }

    uint32_t src_base  = M32(self_va + 0x10u);
    uint32_t list_head = src_base + arg1 * 8u + 8u;
    uint32_t node      = M32(list_head + 4u);
    if (node == list_head) {
        __atomic_store_n(lock_p, 0u, __ATOMIC_RELEASE);
        RET(0u, 2);
    }

    if ((M32(0x026E80E4u) & 1u) == 0u) {
        M32(0x026E80E4u) |= 1u;
        uint32_t val = rt_invoke(c, 0x00FFF8F0u, 0, NULL);
        M32(0x026E80E0u) = val;
    }

    uint32_t stride   = M32(0x026E80E0u) + 1u;
    uint32_t dst_idx  = stride * arg0 + arg1 + 1u;
    uint32_t dst_head = M32(self_va + 0x0Cu) + dst_idx * 8u;

    uint32_t prev = M32(node + 0u);
    uint32_t next = M32(node + 4u);
    M32(prev + 4u) = next;
    M32(next + 0u) = prev;

    uint32_t dst_next = M32(dst_head + 4u);
    M32(dst_next + 0u) = node;
    M32(node + 4u)     = dst_next;
    M32(node + 0u)     = dst_head;
    M32(dst_head + 4u) = node;

    __atomic_store_n(lock_p, 0u, __ATOMIC_RELEASE);
    RET(node, 2);
}

/* ---- Engine-level live graphics / raw-performance toggles (M7 Track 5) ---- */
volatile RtGfxOpts g_rt_gfx = {
    1, /* shadows */
    1, /* bloom */
    1, /* dof */
    1, /* blur */
    1, /* volumetric_light */
    1, /* postfx */
    0, /* lighting_mode (0=Full, 1=No Dynamic Point Lights, 2=Simple) */
    1, /* particles */
    1, /* fog */
    0, /* tex_filter (0=Game default, 1=Fast Bilinear, 2=Point Mip) */
    0, /* mip_lod_bias (0=Default, 1=+1.0, 2=+2.0) */
    0  /* draw_distance (0=Full, 1=High, 2=Medium, 3=Low, 4=Ultra Low) */
};

static int gfx_env_int(const char *name, int def_val, int lo, int hi) {
    const char *v = getenv(name);
    if (!v || !v[0]) return def_val;
    int x = atoi(v);
    if (x < lo) x = lo;
    if (x > hi) x = hi;
    return x;
}

void rt_gfx_init_from_env(void) {
    rt_gfx_set_opts(
        gfx_env_int("FF13_GFX_SHADOWS",   1, 0, 2),
        gfx_env_int("FF13_GFX_BLOOM",     1, 0, 1),
        gfx_env_int("FF13_GFX_DOF",       1, 0, 1),
        gfx_env_int("FF13_GFX_BLUR",      1, 0, 1),
        gfx_env_int("FF13_GFX_VOLLIGHT",  1, 0, 1),
        gfx_env_int("FF13_GFX_POSTFX",    1, 0, 1),
        gfx_env_int("FF13_GFX_LIGHTING",  0, 0, 2),
        gfx_env_int("FF13_GFX_PARTICLES", 1, 0, 1),
        gfx_env_int("FF13_GFX_FOG",       1, 0, 1),
        gfx_env_int("FF13_GFX_TEXFILTER", 0, 0, 2),
        gfx_env_int("FF13_GFX_MIPLOD",    0, 0, 2),
        gfx_env_int("FF13_GFX_DRAWDIST",  0, 0, 4));
    rt_set_frame_pacer_unlock(gfx_env_int("FF13_UNLOCK_PACER", 1, 0, 1));
}

static RtGfxOpts g_rt_gfx_pending = {
    1, 1, 1, 1, 1, 1, 0, 1, 1, 0, 0, 0
};
static volatile int g_rt_gfx_dirty = 0;
static volatile int g_rt_gfx_latched_once = 0;

void rt_gfx_latch_frame(void) {
    if (!__atomic_load_n(&g_rt_gfx_dirty, __ATOMIC_ACQUIRE)) {
        g_rt_gfx_latched_once = 1;
        return;
    }
    RtGfxOpts snap;
    snap.shadows          = __atomic_load_n(&g_rt_gfx_pending.shadows, __ATOMIC_RELAXED);
    snap.bloom            = __atomic_load_n(&g_rt_gfx_pending.bloom, __ATOMIC_RELAXED);
    snap.dof              = __atomic_load_n(&g_rt_gfx_pending.dof, __ATOMIC_RELAXED);
    snap.blur             = __atomic_load_n(&g_rt_gfx_pending.blur, __ATOMIC_RELAXED);
    snap.volumetric_light = __atomic_load_n(&g_rt_gfx_pending.volumetric_light, __ATOMIC_RELAXED);
    snap.postfx           = __atomic_load_n(&g_rt_gfx_pending.postfx, __ATOMIC_RELAXED);
    snap.lighting_mode    = __atomic_load_n(&g_rt_gfx_pending.lighting_mode, __ATOMIC_RELAXED);
    snap.particles        = __atomic_load_n(&g_rt_gfx_pending.particles, __ATOMIC_RELAXED);
    snap.fog              = __atomic_load_n(&g_rt_gfx_pending.fog, __ATOMIC_RELAXED);
    snap.tex_filter       = __atomic_load_n(&g_rt_gfx_pending.tex_filter, __ATOMIC_RELAXED);
    snap.mip_lod_bias     = __atomic_load_n(&g_rt_gfx_pending.mip_lod_bias, __ATOMIC_RELAXED);
    snap.draw_distance    = __atomic_load_n(&g_rt_gfx_pending.draw_distance, __ATOMIC_RELAXED);
    g_rt_gfx.shadows          = snap.shadows;
    g_rt_gfx.bloom            = snap.bloom;
    g_rt_gfx.dof              = snap.dof;
    g_rt_gfx.blur             = snap.blur;
    g_rt_gfx.volumetric_light = snap.volumetric_light;
    g_rt_gfx.postfx           = snap.postfx;
    g_rt_gfx.lighting_mode    = snap.lighting_mode;
    g_rt_gfx.particles        = snap.particles;
    g_rt_gfx.fog              = snap.fog;
    g_rt_gfx.tex_filter       = snap.tex_filter;
    g_rt_gfx.mip_lod_bias     = snap.mip_lod_bias;
    g_rt_gfx.draw_distance    = snap.draw_distance;
    __atomic_store_n(&g_rt_gfx_dirty, 0, __ATOMIC_RELEASE);
    g_rt_gfx_latched_once = 1;
}

void rt_gfx_set_opts(int shadows, int bloom, int dof, int blur, int vol_light,
                     int postfx, int lighting_mode, int particles, int fog,
                     int tex_filter, int mip_lod_bias, int draw_distance) {
    RtGfxOpts next;
    next.shadows          = (shadows < 0) ? 0 : (shadows > 2 ? 2 : shadows);
    next.bloom            = bloom ? 1 : 0;
    next.dof              = dof ? 1 : 0;
    next.blur             = blur ? 1 : 0;
    next.volumetric_light = vol_light ? 1 : 0;
    next.postfx           = postfx ? 1 : 0;
    next.lighting_mode    = (lighting_mode < 0) ? 0 : (lighting_mode > 2 ? 2 : lighting_mode);
    next.particles        = particles ? 1 : 0;
    next.fog              = fog ? 1 : 0;
    next.tex_filter       = (tex_filter < 0) ? 0 : (tex_filter > 2 ? 2 : tex_filter);
    next.mip_lod_bias     = (mip_lod_bias < 0) ? 0 : (mip_lod_bias > 2 ? 2 : mip_lod_bias);
    next.draw_distance    = (draw_distance < 0) ? 0 : (draw_distance > 4 ? 4 : draw_distance);

    static int s_logged_once = 0;
    static RtGfxOpts s_last_logged;
    int changed = !s_logged_once || (memcmp(&s_last_logged, &next, sizeof(next)) != 0);

    __atomic_store_n(&g_rt_gfx_pending.shadows, next.shadows, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt_gfx_pending.bloom, next.bloom, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt_gfx_pending.dof, next.dof, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt_gfx_pending.blur, next.blur, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt_gfx_pending.volumetric_light, next.volumetric_light, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt_gfx_pending.postfx, next.postfx, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt_gfx_pending.lighting_mode, next.lighting_mode, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt_gfx_pending.particles, next.particles, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt_gfx_pending.fog, next.fog, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt_gfx_pending.tex_filter, next.tex_filter, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt_gfx_pending.mip_lod_bias, next.mip_lod_bias, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt_gfx_pending.draw_distance, next.draw_distance, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt_gfx_dirty, 1, __ATOMIC_RELEASE);

    /* Before the first Present(), apply immediately so boot-time init sees env values.
     * During live gameplay, T1 latches atomically at frame boundaries (rt_gfx_latch_frame)
     * so PostEffectManager / RadialBlur / Shadow state can never tear mid-frame. */
    if (!g_rt_gfx_latched_once) {
        rt_gfx_latch_frame();
    }

    if (changed) {
        s_last_logged = next;
        s_logged_once = 1;
        LOG("[gfx] opts: shadows=%d bloom=%d dof=%d blur=%d vol=%d postfx=%d light=%d particles=%d fog=%d filter=%d lod=%d dd=%d",
            next.shadows, next.bloom, next.dof, next.blur,
            next.volumetric_light, next.postfx, next.lighting_mode,
            next.particles, next.fog, next.tex_filter, next.mip_lod_bias,
            next.draw_distance);
    }
}

/* 0x00E51460: PostEffectManager::Draw (thiscall, ret 0).
 * Saves and temporarily masks PostEffectImpl enable bytes [inner + 0x24..0x2D] around orig(c).
 */
void rt_wrap_E51460(CPU *c, void (*orig)(CPU *)) {
    int postfx = g_rt_gfx.postfx;
    int bloom  = g_rt_gfx.bloom;
    int dof    = g_rt_gfx.dof;
    int blur   = g_rt_gfx.blur;
    int vol    = g_rt_gfx.volumetric_light && (g_rt_gfx.lighting_mode < 2);
    if (postfx && bloom && dof && blur && vol) {
        orig(c);
        return;
    }
    uint32_t self_va = c->r[1];
    uint32_t inner   = rt_mem_is_valid_ptr(self_va, 12u) ? M32(self_va + 8u) : 0u;
    if (!inner || !rt_mem_is_valid_ptr(inner + 0x24u, 10u)) {
        orig(c);
        return;
    }
    uint8_t saved[10];
    memcpy(saved, MEM + inner + 0x24u, 10u);
    if (!postfx) {
        memset(MEM + inner + 0x24u, 0, 10u);
    } else {
        if (!vol)   M8(inner + 0x24u) = 0; /* VolumetricLightFilter */
        if (!bloom) M8(inner + 0x25u) = 0; /* Glare / Bloom */
        if (!dof)   M8(inner + 0x26u) = 0; /* Depth of Field */
        if (!blur) {
            M8(inner + 0x28u) = 0;
            M8(inner + 0x2Au) = 0;
            M8(inner + 0x2Bu) = 0;
            M8(inner + 0x2Cu) = 0; /* Motion / Screen Blur */
            M8(inner + 0x2Du) = 0;
        }
    }
    orig(c);
    memcpy(MEM + inner + 0x24u, saved, 10u);
}

/* 0x00CC37A0: RadialBlur::IsActive (cdecl, ret 0 -> eax=0/1).
 * Also validates the RadialBlur singleton & its bound stream/shader pointers before letting
 * PostEffectManager::Draw invoke RadialBlur::Draw (guards against stale/uninitialized pointers
 * when Blur is re-enabled live after running disabled). */
void rt_wrap_CC37A0(CPU *c, void (*orig)(CPU *)) {
    if (!g_rt_gfx.postfx || !g_rt_gfx.blur) {
        RETC(0u);
    }
    uint32_t rb_va = M32(0x02835408u);
    if (!rt_mem_is_valid_ptr(rb_va, 0xF4u)) {
        RETC(0u);
    }
    uint32_t vb_va = M32(rb_va + 0xF0u);
    if (vb_va != 0u && ((vb_va & 3u) != 0u || !rt_mem_is_valid_ptr(vb_va, 0x14u))) {
        RETC(0u);
    }
    uint32_t stream0_va = M32(0x0283E424u);
    if (stream0_va != 0u) {
        if ((stream0_va & 3u) != 0u || !rt_mem_is_valid_ptr(stream0_va, 0x14u)) {
            RETC(0u);
        }
        uint32_t d3d_vb = M32(stream0_va + 0x10u);
        if (d3d_vb != 0u && ((d3d_vb & 3u) != 0u || !rt_mem_is_valid_ptr(d3d_vb, 0x80u))) {
            RETC(0u);
        }
    }
    orig(c);
}

static volatile int g_camera_cut_shadow_refresh = 0;

void rt_gfx_notify_camera_cut(void) {
    __atomic_store_n(&g_camera_cut_shadow_refresh, 2, __ATOMIC_RELEASE);
}

/* 0x00ECC280: DrawManager::DrawShadow (thiscall, ret 0).
 * Uses Square Enix's own [this + 0x870] shadow-enable gate so clean epilogue state always runs.
 * Mode 0=Off (clears [this+0x874] so main pass skips shadow sampling),
 * Mode 1=Full (every frame),
 * Mode 2=Half-Rate (re-renders shadow maps on even frames; skips render on odd frames while
 *                   preserving [this+0x874]=1 so the previous shadow map renders flicker-free;
 *                   forces immediate refresh after a cutscene camera hard cut).
 */
void rt_wrap_ECC280(CPU *c, void (*orig)(CPU *)) {
    int mode = g_rt_gfx.shadows;
    if (mode == 1) {
        orig(c);
        return;
    }
    uint32_t self_va = c->r[1];
    if (!rt_mem_is_valid_ptr(self_va + 0x870u, 8u)) {
        orig(c);
        return;
    }
    if (mode == 2) {
        static uint32_t s_shadow_tick = 0u;
        uint32_t tick = s_shadow_tick++;
        int cut_refresh = __atomic_load_n(&g_camera_cut_shadow_refresh, __ATOMIC_ACQUIRE);
        if (cut_refresh > 0) {
            __atomic_store_n(&g_camera_cut_shadow_refresh, cut_refresh - 1, __ATOMIC_RELEASE);
            orig(c);
            return;
        }
        /* Always render if shadow map was not yet populated ([this+0x874] == 0) or on even ticks. */
        if ((tick & 1u) == 0u || M8(self_va + 0x874u) == 0u) {
            orig(c);
            return;
        }
        uint8_t orig_en = M8(self_va + 0x870u);
        M8(self_va + 0x870u) = 0;
        orig(c);
        M8(self_va + 0x870u) = orig_en;
        return;
    }
    uint8_t orig_en = M8(self_va + 0x870u);
    M8(self_va + 0x870u) = 0;
    M8(self_va + 0x874u) = 0;
    orig(c);
    M8(self_va + 0x870u) = orig_en;
}

/* 0x00ECD120: DrawManager::DrawProjectionShadow (thiscall, ret 4). */
void rt_wrap_ECD120(CPU *c, void (*orig)(CPU *)) {
    if (!g_rt_gfx.shadows) {
        RET(0u, 1);
    }
    orig(c);
}

/* 0x00ED73A0: LightEnv::DrawLights (thiscall, ret 4). */
void rt_wrap_ED73A0(CPU *c, void (*orig)(CPU *)) {
    if (g_rt_gfx.lighting_mode >= 1) {
        RET(0u, 1);
    }
    orig(c);
}

/* 0x00F82DB0: VertexLightShaderDriver::ApplyParam (thiscall, ret 8).
 * DrawContext = ARG(0); setting [ctx + 0x8FC] = 1 zeroes vertex point light count [ctx + 0x900].
 */
void rt_wrap_F82DB0(CPU *c, void (*orig)(CPU *)) {
    if (g_rt_gfx.lighting_mode == 0) {
        orig(c);
        return;
    }
    uint32_t ctx_va = ARG(0);
    if (!rt_mem_is_valid_ptr(ctx_va + 0x8FCu, 12u)) {
        orig(c);
        return;
    }
    uint8_t  orig_flag = M8(ctx_va + 0x8FCu);
    uint32_t orig_cnt  = M32(ctx_va + 0x900u);
    M8(ctx_va + 0x8FCu) = 1;
    orig(c);
    M8(ctx_va + 0x8FCu)  = orig_flag;
    M32(ctx_va + 0x900u) = orig_cnt;
}

/* 0x00F85B20: PixelLightShaderDriver::ApplyParam (thiscall, ret 8).
 * DrawContext = ARG(0); setting [ctx + 0x8FC] = 1 zeroes pixel point light count [ctx + 0x904].
 */
void rt_wrap_F85B20(CPU *c, void (*orig)(CPU *)) {
    if (g_rt_gfx.lighting_mode == 0) {
        orig(c);
        return;
    }
    uint32_t ctx_va = ARG(0);
    if (!rt_mem_is_valid_ptr(ctx_va + 0x8FCu, 12u)) {
        orig(c);
        return;
    }
    uint8_t  orig_flag = M8(ctx_va + 0x8FCu);
    uint32_t orig_cnt  = M32(ctx_va + 0x904u);
    M8(ctx_va + 0x8FCu) = 1;
    orig(c);
    M8(ctx_va + 0x8FCu)  = orig_flag;
    M32(ctx_va + 0x904u) = orig_cnt;
}

/* 0x00C5CEC0: VfxParticleSubmit (cdecl, void ret). */
void rt_wrap_C5CEC0(CPU *c, void (*orig)(CPU *)) {
    if (!g_rt_gfx.particles) {
        RETC(0u);
    }
    orig(c);
}

/* 0x00F82610: FogShaderDriver::ApplyParam (thiscall, ret 8).
 * Temporarily pushes fog start/end far out with 0 density when Fog is disabled.
 */
void rt_wrap_F82610(CPU *c, void (*orig)(CPU *)) {
    if (g_rt_gfx.fog) {
        orig(c);
        return;
    }
    uint32_t ctx_va = ARG(0);
    if (!rt_mem_is_valid_ptr(ctx_va + 0x1C8u, 16u)) {
        orig(c);
        return;
    }
    float saved[4];
    memcpy(saved, MEM + ctx_va + 0x1C8u, 16u);
    const float no_fog[4] = { 1.0e6f, 1.0e6f, 1.0e6f, 0.0f };
    memcpy(MEM + ctx_va + 0x1C8u, no_fog, 16u);
    orig(c);
    memcpy(MEM + ctx_va + 0x1C8u, saved, 16u);
}

/* M7 Track 6: Verified Hot Function Native C / ARM64 NEON / x64 SSE2 Overrides.
 * Every function below was surfaced by the 3,400-frame PC llvm-profdata census & M5/M7 simpleperf
 * and verified bit-exact (0 bit mismatches across 10,000 randomized inputs each) against the
 * original lifted x86 C implementation.
 */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

/* ---- Portable 128-bit IEEE-754 exact SIMD helpers (ARM64 NEON / x64 SSE2 / scalar) ---- */
static inline Xmm v4_zero(void) {
    Xmm r = { .u = { 0u, 0u, 0u, 0u } };
    return r;
}

static inline Xmm v4_unit_w(void) {
    Xmm r = { .f = { 0.0f, 0.0f, 0.0f, 1.0f } };
    return r;
}

static inline Xmm v4_scalar_u(uint32_t u0) {
    Xmm r = { .u = { u0, 0u, 0u, 0u } };
    return r;
}

static inline Xmm v4_shuf_u(uint32_t u0, uint32_t u1, uint32_t u2, uint32_t u3) {
    Xmm r = { .u = { u0, u1, u2, u3 } };
    return r;
}

static inline Xmm v4_movss(Xmm d, Xmm s) {
    d.u[0] = s.u[0];
    return d;
}

static inline Xmm v4_clear_w(Xmm v) {
    v.u[3] = 0u;
    return v;
}

static inline Xmm v4_load(uint32_t va) {
    Xmm r;
    memcpy(&r, MEM + va, 16u);
    return r;
}

static inline void v4_store(uint32_t va, Xmm v) {
    memcpy(MEM + va, &v, 16u);
}

static inline Xmm v4_add(Xmm a, Xmm b) {
    Xmm r;
#if defined(__aarch64__)
    vst1q_f32(r.f, vaddq_f32(vld1q_f32(a.f), vld1q_f32(b.f)));
#elif defined(__SSE2__) || defined(_M_X64)
    _mm_storeu_ps(r.f, _mm_add_ps(_mm_loadu_ps(a.f), _mm_loadu_ps(b.f)));
#else
    for (int k = 0; k < 4; ++k) r.f[k] = a.f[k] + b.f[k];
#endif
    return r;
}

static inline Xmm v4_sub(Xmm a, Xmm b) {
    Xmm r;
#if defined(__aarch64__)
    vst1q_f32(r.f, vsubq_f32(vld1q_f32(a.f), vld1q_f32(b.f)));
#elif defined(__SSE2__) || defined(_M_X64)
    _mm_storeu_ps(r.f, _mm_sub_ps(_mm_loadu_ps(a.f), _mm_loadu_ps(b.f)));
#else
    for (int k = 0; k < 4; ++k) r.f[k] = a.f[k] - b.f[k];
#endif
    return r;
}

static inline Xmm v4_mul(Xmm a, Xmm b) {
    Xmm r;
#if defined(__aarch64__)
    vst1q_f32(r.f, vmulq_f32(vld1q_f32(a.f), vld1q_f32(b.f)));
#elif defined(__SSE2__) || defined(_M_X64)
    _mm_storeu_ps(r.f, _mm_mul_ps(_mm_loadu_ps(a.f), _mm_loadu_ps(b.f)));
#else
    for (int k = 0; k < 4; ++k) r.f[k] = a.f[k] * b.f[k];
#endif
    return r;
}

static inline Xmm v4_div(Xmm a, Xmm b) {
    Xmm r;
#if defined(__aarch64__)
    vst1q_f32(r.f, vdivq_f32(vld1q_f32(a.f), vld1q_f32(b.f)));
#elif defined(__SSE2__) || defined(_M_X64)
    _mm_storeu_ps(r.f, _mm_div_ps(_mm_loadu_ps(a.f), _mm_loadu_ps(b.f)));
#else
    for (int k = 0; k < 4; ++k) r.f[k] = a.f[k] / b.f[k];
#endif
    return r;
}

static inline Xmm v4_and(Xmm a, Xmm b) {
    Xmm r;
    r.q[0] = a.q[0] & b.q[0];
    r.q[1] = a.q[1] & b.q[1];
    return r;
}

static inline Xmm v4_or(Xmm a, Xmm b) {
    Xmm r;
    r.q[0] = a.q[0] | b.q[0];
    r.q[1] = a.q[1] | b.q[1];
    return r;
}

static inline Xmm v4_xor(Xmm a, Xmm b) {
    Xmm r;
    r.q[0] = a.q[0] ^ b.q[0];
    r.q[1] = a.q[1] ^ b.q[1];
    return r;
}

static inline Xmm v4_andnot(Xmm a, Xmm b) {
    Xmm r;
    r.q[0] = ~a.q[0] & b.q[0];
    r.q[1] = ~a.q[1] & b.q[1];
    return r;
}

static inline Xmm v4_cmplt(Xmm a, Xmm b) {
    Xmm r;
#if defined(__aarch64__)
    vst1q_u32(r.u, vcltq_f32(vld1q_f32(a.f), vld1q_f32(b.f)));
#elif defined(__SSE2__) || defined(_M_X64)
    _mm_storeu_ps(r.f, _mm_cmplt_ps(_mm_loadu_ps(a.f), _mm_loadu_ps(b.f)));
#else
    for (int k = 0; k < 4; ++k) r.u[k] = (a.f[k] < b.f[k]) ? ~0u : 0u;
#endif
    return r;
}

static inline Xmm v4_cmpnlt(Xmm a, Xmm b) {
    Xmm r;
#if defined(__SSE2__) || defined(_M_X64)
    _mm_storeu_ps(r.f, _mm_cmpnlt_ps(_mm_loadu_ps(a.f), _mm_loadu_ps(b.f)));
#else
    for (int k = 0; k < 4; ++k) r.u[k] = !(a.f[k] < b.f[k]) ? ~0u : 0u;
#endif
    return r;
}

static inline Xmm v4_rsqrt_nr(Xmm x) {
    Xmm r;
#if defined(__aarch64__)
    float32x4_t vx   = vld1q_f32(x.f);
    float32x4_t vone = vdupq_n_f32(1.0f);
    float32x4_t vhlf = vdupq_n_f32(0.5f);
    float32x4_t vy   = vdivq_f32(vone, vsqrtq_f32(vx));
    float32x4_t t1   = vmulq_f32(vy, vx);
    float32x4_t t2   = vmulq_f32(vy, vhlf);
    float32x4_t t3   = vmulq_f32(vy, t1);
    float32x4_t t4   = vsubq_f32(vone, t3);
    float32x4_t t5   = vmulq_f32(t4, t2);
    vst1q_f32(r.f, vaddq_f32(t5, vy));
#elif defined(__SSE2__) || defined(_M_X64)
    __m128 vx   = _mm_loadu_ps(x.f);
    __m128 vone = _mm_set1_ps(1.0f);
    __m128 vhlf = _mm_set1_ps(0.5f);
    __m128 vy   = _mm_div_ps(vone, _mm_sqrt_ps(vx));
    __m128 t1   = _mm_mul_ps(vy, vx);
    __m128 t2   = _mm_mul_ps(vy, vhlf);
    __m128 t3   = _mm_mul_ps(vy, t1);
    __m128 t4   = _mm_sub_ps(vone, t3);
    __m128 t5   = _mm_mul_ps(t4, t2);
    _mm_storeu_ps(r.f, _mm_add_ps(t5, vy));
#else
    for (int k = 0; k < 4; ++k) {
        float y = 1.0f / sqrtf(x.f[k]);
        r.f[k] = ((1.0f - ((y * x.f[k]) * y)) * (y * 0.5f)) + y;
    }
#endif
    return r;
}

static inline Xmm v4_rcp_nr(Xmm x) {
    Xmm r;
#if defined(__aarch64__)
    float32x4_t vx   = vld1q_f32(x.f);
    float32x4_t vone = vdupq_n_f32(1.0f);
    float32x4_t vy   = vdivq_f32(vone, vx);
    float32x4_t t1   = vmulq_f32(vx, vy);
    float32x4_t t2   = vsubq_f32(vone, t1);
    float32x4_t t3   = vmulq_f32(t2, vy);
    vst1q_f32(r.f, vaddq_f32(t3, vy));
#elif defined(__SSE2__) || defined(_M_X64)
    __m128 vx   = _mm_loadu_ps(x.f);
    __m128 vone = _mm_set1_ps(1.0f);
    __m128 vy   = _mm_div_ps(vone, vx);
    __m128 t1   = _mm_mul_ps(vx, vy);
    __m128 t2   = _mm_sub_ps(vone, t1);
    __m128 t3   = _mm_mul_ps(t2, vy);
    _mm_storeu_ps(r.f, _mm_add_ps(t3, vy));
#else
    for (int k = 0; k < 4; ++k) {
        float y = 1.0f / x.f[k];
        r.f[k] = ((1.0f - (x.f[k] * y)) * y) + y;
    }
#endif
    return r;
}

/* 0x0100DD36: MSVC 9.0 __security_check_cookie (fastcall: ecx=cookie, ret 0).
 * #1 most called function in FF13 (45.90M calls in 3,400 frames across 7,686 call sites).
 * Preserves all GPRs/XMMs; under ThinLTO inlines directly into callers to collapse SPILL/RELOAD.
 */
void f_100DD36(CPU *c) {
    if (__builtin_expect(c->r[1] != M32(0x026E5A84u), 0)) {
        abort();
    }
    c->r[4] += 4u;
}

/* 0x00EC1FF0: RenderResourceTable_Remove (thiscall: ecx=ptr, ret 0).
 * #1 total block execution hotspot in FF13 (1,024,763,931 blocks / 341.6M scalar volatile loop iters).
 * Scans 32,768-slot table [0x02846A88..0x02866A84] backwards from 0x7FFF to 0 using 128-bit SIMD.
 */
void f_EC1FF0(CPU *c) {
    const uint32_t target = c->r[1];
    uint32_t *const tbl   = (uint32_t *)(MEM + 0x02846A88u);
    c->r[2] = 1u; /* edx = 1 */

#if defined(__aarch64__)
    const uint32x4_t vtarget = vdupq_n_u32(target);
    for (int idx = 0x7FFC; idx >= 0; idx -= 4) {
        uint32x4_t v = vld1q_u32(tbl + idx);
        uint32x4_t m = vceqq_u32(v, vtarget);
        if (__builtin_expect(vmaxvq_u32(m) != 0u, 0)) {
            for (int k = 3; k >= 0; --k) {
                if (tbl[idx + k] == target) {
                    uint32_t found = (uint32_t)(idx + k);
                    M32(0x02866A88u) -= 1u;
                    tbl[found] = 0u;
                    M8(0x02866A8Cu) = 1u;
                    c->r[0] = found;
                    c->r[4] += 4u;
                    return;
                }
            }
        }
    }
#elif defined(__SSE2__) || defined(_M_X64)
    const __m128i vtarget = _mm_set1_epi32((int)target);
    for (int idx = 0x7FFC; idx >= 0; idx -= 4) {
        __m128i v = _mm_loadu_si128((const __m128i *)(tbl + idx));
        if (__builtin_expect(_mm_movemask_epi8(_mm_cmpeq_epi32(v, vtarget)) != 0, 0)) {
            for (int k = 3; k >= 0; --k) {
                if (tbl[idx + k] == target) {
                    uint32_t found = (uint32_t)(idx + k);
                    M32(0x02866A88u) -= 1u;
                    tbl[found] = 0u;
                    M8(0x02866A8Cu) = 1u;
                    c->r[0] = found;
                    c->r[4] += 4u;
                    return;
                }
            }
        }
    }
#else
    for (int idx = 0x7FFF; idx >= 0; --idx) {
        if (tbl[idx] == target) {
            M32(0x02866A88u) -= 1u;
            tbl[idx] = 0u;
            M8(0x02866A8Cu) = 1u;
            c->r[0] = (uint32_t)idx;
            c->r[4] += 4u;
            return;
        }
    }
#endif
    c->r[0] = 0xFFFFFFFFu;
    c->r[4] += 4u;
}

/* Helper for 0x00BED460: compare 0xAB-XOR-obfuscated static string (max 0x7F chars) against plain NUL string. */
static inline int xor_ab_eq_str(const uint8_t *enc, const uint8_t *plain) {
    for (uint32_t k = 0; k < 0x7Fu; ++k) {
        uint8_t e = enc[k];
        if (e == 0u) return plain[k] == 0u;
        if ((uint8_t)(e ^ 0xABu) != plain[k]) return 0;
    }
    return plain[0x7Fu] == 0u;
}

/* 0x00BED460: ScriptSymbol_LookupXorTable (cdecl: ctx_va, req_va, ret 0).
 * #2 total block execution hotspot in FF13 (856,494,249 blocks + ~7M f_41E450 strcmp calls).
 * Compares 0xAB-obfuscated symbol table @ 0x026CBF20 in-place on first byte instead of stack-decrypting
 * 2 strings per row; delegates rare error-logging edge cases to orig(c).
 */
void rt_wrap_BED460(CPU *c, void (*orig)(CPU *)) {
    const uint32_t ctx_va = ARG(0);
    const uint32_t req_va = ARG(1);
    const uint32_t path_va = M32(ctx_va + 0x20u);

    uint32_t slash_off = 0u;
    for (uint32_t i = 0u; ; ++i) {
        uint8_t ch = M8(path_va + i);
        if (ch == 0u) break;
        if (ch == 0x2Fu) slash_off = i + 1u;
    }
    if (__builtin_expect(slash_off >= 0x200u, 0)) {
        orig(c);
        return;
    }

    uint8_t basename[0x200];
    uint32_t bi = 0u;
    for (; bi < 0x1FFu; ++bi) {
        uint8_t ch = M8(path_va + slash_off + bi);
        if (ch == 0u) break;
        basename[bi] = ch;
    }
    basename[bi] = 0u;

    /* Inline f_BEBAF0(ctx_va, M16(req_va + 2)) */
    const uint32_t sym_id  = M16(req_va + 2u);
    const uint32_t sym_cnt = M16(ctx_va + 8u);
    uint32_t sym_va = 0x01099D70u;
    if ((int32_t)sym_id < (int32_t)sym_cnt) {
        uint32_t entry_va = M32(ctx_va + 0x18u) + (sym_id << 4);
        if (M8(entry_va) == 1u) {
            sym_va = M32(entry_va + 0xCu);
        }
    }
    const uint8_t *sym_str = MEM + sym_va;

    for (uint32_t idx = 0u; ; ++idx) {
        const uint32_t row_va  = 0x026CBF20u + idx * 12u;
        const uint32_t enc1_va = M32(row_va);
        if (M8(enc1_va) == 0u) {
            M32(req_va + 0xCu) = 0u;
            RETC(1u);
        }
        if (!xor_ab_eq_str(MEM + enc1_va, basename)) continue;
        const uint32_t enc2_va = M32(row_va + 4u);
        if (!xor_ab_eq_str(MEM + enc2_va, sym_str)) continue;

        if (__builtin_expect((M16(req_va) & 0x100u) == 0u, 0)) {
            orig(c);
            return;
        }
        M32(req_va + 0xCu) = M32(row_va + 8u);
        RETC(1u);
    }
}

/* 0x004633A0: Buffer5000_Zero (thiscall: ecx=dst, ret 0) — 111.3M blocks (#8 in PC PGO). */
void f_4633A0(CPU *c) {
    memset(MEM + c->r[1], 0, 0x1388u * 4u);
    RETC(0x1388u);
}

/* 0x0041E450: StrCmp_Signed (cdecl: s1, s2, ret 0) — 7.26M calls / 79.0M blocks (#4 call count). */
void f_41E450(CPU *c) {
    const int8_t *p1 = (const int8_t *)(MEM + ARG(0));
    const int8_t *p2 = (const int8_t *)(MEM + ARG(1));
    int32_t c1, c2;
    do {
        c1 = (int32_t)(*p1++);
        c2 = (int32_t)(*p2++);
    } while (c1 != 0 && c2 != 0 && c1 == c2);
    RETC((uint32_t)(c1 - c2));
}

/* 0x00EA58D0: RbTreeU32_EqualRange (thiscall: ecx=tree, [esp+4]=out_pair, [esp+8]=key_ptr, ret 8).
 * 3.58M calls / 71.5M blocks (MSVC 9.0 std::_Tree<uint32_t> shader-constant lookup).
 */
void f_EA58D0(CPU *c) {
    const uint32_t self_va     = c->r[1];
    const uint32_t out_pair_va = ARG(0);
    const uint32_t key         = M32(ARG(1));
    const uint32_t head        = M32(self_va + 4u);
    uint32_t hi                = head;
    uint32_t lo                = head;
    uint32_t cur               = M32(head + 4u);

    while (M8(cur + 0x15u) == 0u) {
        uint32_t k = M32(cur + 0xCu);
        if (k < key) {
            cur = M32(cur + 8u);
        } else {
            if (M8(hi + 0x15u) != 0u && key < k) {
                hi = cur;
            }
            lo  = cur;
            cur = M32(cur);
        }
    }

    cur = (M8(hi + 0x15u) != 0u) ? M32(head + 4u) : M32(hi);
    while (M8(cur + 0x15u) == 0u) {
        if (key < M32(cur + 0xCu)) {
            hi  = cur;
            cur = M32(cur);
        } else {
            cur = M32(cur + 8u);
        }
    }

    M32(out_pair_va)      = lo;
    M32(out_pair_va + 4u) = hi;
    RET(out_pair_va, 2);
}

/* 0x005148B0: Vec4_RsqrtNR (xmm0 -> xmm0, ret 0) — 866k calls / 25.8M blocks. */
void f_5148B0(CPU *c) {
    c->xmm[0] = v4_rsqrt_nr(c->xmm[0]);
    c->r[4] += 4u;
}

/* 0x00536830: Vec4_RcpNR (xmm0 -> xmm0, ret 0). */
void f_536830(CPU *c) {
    c->xmm[0] = v4_rcp_nr(c->xmm[0]);
    c->r[4] += 4u;
}

/* 0x00517C80: Vec4_Negate (thiscall: ecx=src, [esp+4]=dst, ret 4). */
void f_517C80(CPU *c) {
    const uint32_t src_va = c->r[1];
    const uint32_t dst_va = ARG(0);
    v4_store(dst_va, v4_sub(v4_zero(), v4_load(src_va)));
    RET(dst_va, 1);
}

/* 0x00727710: Vec4_Scale (thiscall: ecx=src, [esp+4]=dst, [esp+8]=scale_f32, ret 8). */
void f_727710(CPU *c) {
    const uint32_t src_va = c->r[1];
    const uint32_t dst_va = ARG(0);
    const uint32_t s_bits = ARG(1);
    const Xmm vs = v4_shuf_u(s_bits, s_bits, s_bits, s_bits);
    v4_store(dst_va, v4_mul(v4_load(src_va), vs));
    RET(dst_va, 2);
}

/* 0x00637D40: Vec4_ClearW (thiscall: ecx=vec, ret 0) — 2.58M calls in PC PGO. */
void f_637D40(CPU *c) {
    const uint32_t self_va = c->r[1];
    M32(self_va + 12u) = 0u;
    RETC(self_va);
}

/* 0x00455880: Vec4_LoadCopy (thiscall: ecx=src, [esp+4]=dst, ret 4) — 6.92M calls / 8,551 static sites. */
void f_455880(CPU *c) {
    const uint32_t src_va = c->r[1];
    const uint32_t dst_va = ARG(0);
    memmove(MEM + dst_va, MEM + src_va, 16u);
    RET(dst_va, 1);
}

/* 0x00515BB0: Vec4_Ctor4 (thiscall: ecx=dst, x, y, z, w, ret 16) — 1.86M calls / 2,216 static sites. */
void f_515BB0(CPU *c) {
    const uint32_t self_va = c->r[1];
    const uint32_t x = ARG(0), y = ARG(1), z = ARG(2), w = ARG(3);
    M32(self_va +  0u) = x;
    M32(self_va +  4u) = y;
    M32(self_va +  8u) = z;
    M32(self_va + 12u) = w;
    RET(self_va, 4);
}

/* 0x00456F30: Vec3_Dot3Vec (thiscall: ecx=a, [esp+4]=out, [esp+8]=b, ret 8) — 2,782 static sites. */
void f_456F30(CPU *c) {
    const uint32_t a_va   = c->r[1];
    const uint32_t out_va = ARG(0);
    const uint32_t b_va   = ARG(1);
    const Xmm p  = v4_mul(v4_load(a_va), v4_load(b_va));
    const Xmm s2 = v4_shuf_u(p.u[2], p.u[2], p.u[2], p.u[2]);
    const Xmm s1 = v4_shuf_u(p.u[1], p.u[1], p.u[1], p.u[1]);
    v4_store(out_va, v4_add(v4_add(p, s2), s1));
    RET(out_va, 2);
}

/* 0x00534B70: Mat4_Assign (thiscall: ecx=dst, [esp+4]=src, ret 4) — 5.35M calls (#6 call count). */
void f_534B70(CPU *c) {
    const uint32_t dst_va = c->r[1];
    const uint32_t src_va = ARG(0);
    memmove(MEM + dst_va, MEM + src_va, 64u);
    RET(dst_va, 1);
}

/* 0x00456970: Mat4_Mul (thiscall: ecx=matA, [esp+4]=out, [esp+8]=matB, ret 8) — 4.41M calls (#7 call count).
 * Eliminates 17.66M nested f_4559B0 calls + 0x53C stack frames; alias-safe (out == matA or matB).
 */
void f_456970(CPU *c) {
    const uint32_t a_va   = c->r[1];
    const uint32_t out_va = ARG(0);
    const uint32_t b_va   = ARG(1);
#if defined(__aarch64__)
    const float *a = (const float *)(MEM + a_va);
    const float *b = (const float *)(MEM + b_va);
    const float32x4_t a0 = vld1q_f32(a +  0);
    const float32x4_t a1 = vld1q_f32(a +  4);
    const float32x4_t a2 = vld1q_f32(a +  8);
    const float32x4_t a3 = vld1q_f32(a + 12);
    float32x4_t out_rows[4];
    for (int r = 0; r < 4; ++r) {
        float32x4_t bv = vld1q_f32(b + r * 4);
        float32x4_t p0 = vmulq_laneq_f32(a0, bv, 0);
        float32x4_t p1 = vmulq_laneq_f32(a1, bv, 1);
        float32x4_t p2 = vmulq_laneq_f32(a2, bv, 2);
        float32x4_t p3 = vmulq_laneq_f32(a3, bv, 3);
        out_rows[r] = vaddq_f32(vaddq_f32(vaddq_f32(p0, p1), p2), p3);
    }
    float *dst = (float *)(MEM + out_va);
    for (int r = 0; r < 4; ++r) vst1q_f32(dst + r * 4, out_rows[r]);
#else
    const Xmm a0 = v4_load(a_va +  0u);
    const Xmm a1 = v4_load(a_va + 16u);
    const Xmm a2 = v4_load(a_va + 32u);
    const Xmm a3 = v4_load(a_va + 48u);
    Xmm out_rows[4];
    for (uint32_t r = 0; r < 4u; ++r) {
        Xmm bv = v4_load(b_va + r * 16u);
        Xmm b0 = v4_shuf_u(bv.u[0], bv.u[0], bv.u[0], bv.u[0]);
        Xmm b1 = v4_shuf_u(bv.u[1], bv.u[1], bv.u[1], bv.u[1]);
        Xmm b2 = v4_shuf_u(bv.u[2], bv.u[2], bv.u[2], bv.u[2]);
        Xmm b3 = v4_shuf_u(bv.u[3], bv.u[3], bv.u[3], bv.u[3]);
        out_rows[r] = v4_add(v4_add(v4_add(v4_mul(a0, b0), v4_mul(a1, b1)), v4_mul(a2, b2)), v4_mul(a3, b3));
    }
    for (uint32_t r = 0; r < 4u; ++r) v4_store(out_va + r * 16u, out_rows[r]);
#endif
    RET(out_va, 2);
}

/* 0x00743C70: Quat_Mul (thiscall: ecx=q1, [esp+4]=out, [esp+8]=q2, ret 8) — 1.72M calls / 92.6M blocks in PC PGO */
void f_743C70(CPU *c) {
    const uint32_t self_va = c->r[1];
    const uint32_t arg0 = ARG(0);
    const uint32_t arg1 = ARG(1);
    const Xmm v7 = v4_load(self_va);
    const Xmm v14 = v4_load(arg1);
    const Xmm v15 = v4_shuf_u(v7.u[1], v7.u[2], v7.u[0], v7.u[3]);
    const Xmm v16 = v4_shuf_u(v14.u[2], v14.u[0], v14.u[1], v14.u[3]);
    const Xmm v17 = v4_shuf_u(v7.u[2], v7.u[0], v7.u[1], v7.u[3]);
    const Xmm v18 = v4_shuf_u(v14.u[1], v14.u[2], v14.u[0], v14.u[3]);
    const Xmm v19 = v4_shuf_u(v7.u[3], v7.u[3], v7.u[3], v7.u[3]);
    const Xmm v20 = v4_shuf_u(v14.u[3], v14.u[3], v14.u[3], v14.u[3]);
    const Xmm v21 = v4_mul(v19, v14);
    const Xmm v22 = v4_mul(v20, v7);
    const Xmm v23 = v4_add(v22, v21);
    const Xmm v24 = v4_mul(v15, v16);
    const Xmm v25 = v4_add(v24, v23);
    const Xmm v26 = v4_mul(v17, v18);
    const Xmm v27 = v4_sub(v25, v26);
    const Xmm v28 = v4_mul(v7, v14);
    const Xmm v29 = v4_shuf_u(v7.u[3], v7.u[0], v7.u[1], v7.u[2]);
    const Xmm v30 = v4_shuf_u(v14.u[3], v14.u[0], v14.u[1], v14.u[2]);
    const Xmm v31 = v4_mul(v29, v30);
    const Xmm v32 = v4_sub(v28, v31);
    const Xmm v33 = v4_mul(v29, v30);
    const Xmm v34 = v4_add(v33, v28);
    const Xmm v35 = v4_shuf_u(v34.u[2], v34.u[3], v34.u[0], v34.u[1]);
    const Xmm v36 = v4_sub(v32, v35);
    const Xmm v37 = v4_shuf_u(v27.u[2], v36.u[2], v27.u[3], v36.u[3]);
    const Xmm v38 = v4_shuf_u(v27.u[0], v27.u[1], v37.u[0], v37.u[3]);
    const Xmm v39 = v4_scalar_u(v38.u[0]);
    const Xmm v40 = v4_scalar_u(v38.u[1]);
    const Xmm v41 = v4_scalar_u(v38.u[2]);
    const Xmm v42 = v4_scalar_u(v38.u[3]);
    M32(arg0 + 0x0u) = v39.u[0];
    M32(arg0 + 0x4u) = v40.u[0];
    M32(arg0 + 0x8u) = v41.u[0];
    M32(arg0 + 0xcu) = v42.u[0];
    RET(arg0, 2);
}

/* 0x00744160: Mat4_FromQuat (cdecl: [esp+4]=out_mat, [esp+8]=quat, ret 0) — 861k calls / 39.5M blocks in PC PGO */
void f_744160(CPU *c) {
    const uint32_t arg0 = ARG(0);
    const uint32_t arg1 = ARG(1);
    const Xmm v1 = v4_load(arg1);
    const Xmm v2 = v4_load(arg1);
    const Xmm v3 = v4_add(v2, v1);
    const Xmm v4 = v4_load(arg1);
    const Xmm v5 = v4_shuf_u(v4.u[3], v4.u[3], v4.u[3], v4.u[3]);
    const Xmm v6 = v4_load(arg1);
    const Xmm v7 = v4_load(arg1);
    const Xmm v8 = v4_shuf_u(v7.u[1], v7.u[2], v6.u[0], v6.u[3]);
    const Xmm v9 = v4_load(arg1);
    const Xmm v10 = v4_load(arg1);
    const Xmm v11 = v4_shuf_u(v10.u[2], v10.u[0], v9.u[1], v9.u[3]);
    const Xmm v12 = v4_shuf_u(v3.u[1], v3.u[2], v3.u[0], v3.u[3]);
    const Xmm v13 = v4_shuf_u(v3.u[2], v3.u[0], v3.u[1], v3.u[3]);
    const Xmm v14 = v4_mul(v12, v5);
    const Xmm v15 = v4_mul(v8, v12);
    const Xmm v16 = v4_scalar_u(0x3F800000u);
    const Xmm v17 = v4_shuf_u(v16.u[0], v16.u[0], v16.u[0], v16.u[0]);
    const Xmm v18 = v4_sub(v17, v15);
    const Xmm v19 = v4_mul(v8, v3);
    const Xmm v20 = v4_mul(v11, v3);
    const Xmm v21 = v4_add(v20, v14);
    const Xmm v22 = v4_mul(v11, v13);
    const Xmm v23 = v4_sub(v18, v22);
    const Xmm v24 = v4_mul(v13, v5);
    const Xmm v25 = v4_sub(v19, v24);
    const Xmm v26 = v4_movss(v21, v23);
    const Xmm v27 = v4_movss(v23, v25);
    const Xmm v28 = v4_movss(v25, v21);
    const Xmm v29 = v4_shuf_u(v28.u[2], v23.u[2], v28.u[3], v23.u[3]);
    const Xmm v30 = v4_shuf_u(v28.u[0], v28.u[1], v29.u[1], v29.u[2]);
    const Xmm v31 = v4_shuf_u(v27.u[2], v21.u[2], v27.u[3], v21.u[3]);
    const Xmm v32 = v4_shuf_u(v27.u[0], v27.u[1], v31.u[1], v31.u[2]);
    const Xmm v33 = v4_shuf_u(v26.u[2], v25.u[2], v26.u[3], v25.u[3]);
    const Xmm v34 = v4_shuf_u(v26.u[0], v26.u[1], v33.u[1], v33.u[2]);
    const Xmm v35 = v4_unit_w();
    const Xmm v36 = v4_clear_w(v30);
    const Xmm v37 = v4_clear_w(v32);
    const Xmm v38 = v4_clear_w(v34);
    v4_store(arg0, v38);
    v4_store((arg0 + 0x10u), v37);
    v4_store((arg0 + 0x20u), v36);
    v4_store((arg0 + 0x30u), v35);
    RETC(arg0);
}

/* 0x00517130: Mat4_FromQuat2 (cdecl: [esp+4]=out_mat, [esp+8]=quat, ret 0) — 898k calls / 41.1M blocks in PC PGO */
void f_517130(CPU *c) {
    const uint32_t arg0 = ARG(0);
    const uint32_t arg1 = ARG(1);
    const Xmm v7 = v4_load(arg1);
    const Xmm v14 = v4_load(arg1);
    const Xmm v15 = v4_add(v14, v7);
    const Xmm v22 = v4_load(arg1);
    const Xmm v23 = v4_shuf_u(v22.u[3], v22.u[3], v22.u[3], v22.u[3]);
    const Xmm v30 = v4_load(arg1);
    const Xmm v37 = v4_load(arg1);
    const Xmm v38 = v4_shuf_u(v37.u[1], v37.u[2], v30.u[0], v30.u[3]);
    const Xmm v45 = v4_load(arg1);
    const Xmm v52 = v4_load(arg1);
    const Xmm v53 = v4_shuf_u(v52.u[2], v52.u[0], v45.u[1], v45.u[3]);
    const Xmm v54 = v4_shuf_u(v15.u[1], v15.u[2], v15.u[0], v15.u[3]);
    const Xmm v55 = v4_shuf_u(v15.u[2], v15.u[0], v15.u[1], v15.u[3]);
    const Xmm v56 = v4_mul(v54, v23);
    const Xmm v57 = v4_mul(v38, v54);
    const Xmm v58 = v4_scalar_u(0x3F800000u);
    const Xmm v59 = v4_shuf_u(v58.u[0], v58.u[0], v58.u[0], v58.u[0]);
    const Xmm v60 = v4_sub(v59, v57);
    const Xmm v61 = v4_mul(v38, v15);
    const Xmm v62 = v4_mul(v53, v15);
    const Xmm v63 = v4_add(v62, v56);
    const Xmm v64 = v4_mul(v53, v55);
    const Xmm v65 = v4_sub(v60, v64);
    const Xmm v66 = v4_mul(v55, v23);
    const Xmm v67 = v4_sub(v61, v66);
    const Xmm v68 = v4_movss(v63, v65);
    const Xmm v69 = v4_movss(v65, v67);
    const Xmm v70 = v4_movss(v67, v63);
    const Xmm v71 = v4_shuf_u(v70.u[2], v65.u[2], v70.u[3], v65.u[3]);
    const Xmm v72 = v4_shuf_u(v70.u[0], v70.u[1], v71.u[1], v71.u[2]);
    const Xmm v73 = v4_shuf_u(v69.u[2], v63.u[2], v69.u[3], v63.u[3]);
    const Xmm v74 = v4_shuf_u(v69.u[0], v69.u[1], v73.u[1], v73.u[2]);
    const Xmm v75 = v4_shuf_u(v68.u[2], v67.u[2], v68.u[3], v67.u[3]);
    const Xmm v76 = v4_shuf_u(v68.u[0], v68.u[1], v75.u[1], v75.u[2]);
    const Xmm v77 = v4_unit_w();
    const Xmm v78 = v4_scalar_u(v72.u[0]);
    const Xmm v79 = v4_scalar_u(v72.u[1]);
    const Xmm v80 = v4_scalar_u(v72.u[2]);
    const Xmm v82 = v4_scalar_u(0x00000000u);
    const Xmm v83 = v4_scalar_u(v74.u[0]);
    const Xmm v84 = v4_scalar_u(v74.u[1]);
    const Xmm v85 = v4_scalar_u(v74.u[2]);
    const Xmm v87 = v4_scalar_u(0x00000000u);
    const Xmm v88 = v4_scalar_u(v76.u[0]);
    const Xmm v89 = v4_scalar_u(v76.u[1]);
    const Xmm v90 = v4_scalar_u(v76.u[2]);
    const Xmm v92 = v4_scalar_u(0x00000000u);
    M32(arg0 + 0x0u) = v88.u[0];
    M32(arg0 + 0x4u) = v89.u[0];
    M32(arg0 + 0x8u) = v90.u[0];
    M32(arg0 + 0xcu) = v92.u[0];
    M32((arg0 + 0x10u) + 0x0u) = v83.u[0];
    M32((arg0 + 0x10u) + 0x4u) = v84.u[0];
    M32((arg0 + 0x10u) + 0x8u) = v85.u[0];
    M32((arg0 + 0x10u) + 0xcu) = v87.u[0];
    M32((arg0 + 0x20u) + 0x0u) = v78.u[0];
    M32((arg0 + 0x20u) + 0x4u) = v79.u[0];
    M32((arg0 + 0x20u) + 0x8u) = v80.u[0];
    M32((arg0 + 0x20u) + 0xcu) = v82.u[0];
    v4_store((arg0 + 0x30u), v77);
    RETC(arg0);
}

/* 0x00515C00: Mat3x4_ToQuat (thiscall: ecx=out_quat, [esp+4]=mat, ret 4) — 867k calls / 65.0M blocks in PC PGO */
void f_515C00(CPU *c) {
    const uint32_t self_va = c->r[1];
    const uint32_t arg0 = ARG(0);
    const Xmm v7 = v4_load(arg0);
    const Xmm v14 = v4_load((arg0 + 0x10u));
    const Xmm v21 = v4_load((arg0 + 0x20u));
    const Xmm v22 = v4_shuf_u(v7.u[0], v14.u[0], v7.u[1], v14.u[1]);
    const Xmm v23 = v4_shuf_u(v22.u[0], v22.u[3], v7.u[2], v7.u[3]);
    const Xmm v24 = v4_shuf_u(v23.u[0], v23.u[1], v21.u[2], v21.u[3]);
    const Xmm v25 = v4_shuf_u(v24.u[0], v24.u[1], v24.u[2], v24.u[0]);
    const Xmm v26 = v4_shuf_u(v25.u[1], v25.u[2], v25.u[0], v25.u[1]);
    const Xmm v27 = v4_shuf_u(v25.u[2], v25.u[0], v25.u[1], v25.u[2]);
    const Xmm v28 = v4_add(v25, v26);
    const Xmm v29 = v4_add(v28, v27);
    const Xmm v30 = v4_sub(v25, v26);
    const Xmm v31 = v4_sub(v30, v27);
    const Xmm v32 = v4_scalar_u(0x3F800000u);
    const Xmm v33 = v4_shuf_u(v32.u[0], v32.u[0], v32.u[0], v32.u[0]);
    const Xmm v34 = v4_shuf_u(v31.u[2], v29.u[2], v31.u[3], v29.u[3]);
    const Xmm v35 = v4_shuf_u(v31.u[0], v31.u[1], v34.u[0], v34.u[3]);
    const Xmm v36 = v4_add(v35, v33);
    const Xmm v37 = v4_rsqrt_nr(v36);
    const Xmm v38 = v4_shuf_u(v7.u[2], v14.u[2], v7.u[3], v14.u[3]);
    const Xmm v39 = v4_shuf_u(v7.u[0], v7.u[1], v38.u[1], v38.u[2]);
    const Xmm v40 = v4_shuf_u(v39.u[2], v39.u[1], v21.u[0], v21.u[3]);
    const Xmm v41 = v4_shuf_u(v40.u[0], v40.u[2], v40.u[1], v40.u[3]);
    const Xmm v42 = v4_movss(v7, v14);
    const Xmm v43 = v4_shuf_u(v42.u[2], v42.u[0], v21.u[1], v21.u[3]);
    const Xmm v44 = v4_shuf_u(v43.u[2], v43.u[0], v43.u[1], v43.u[3]);
    const Xmm v45 = v4_add(v41, v44);
    const Xmm v46 = v4_sub(v41, v44);
    const Xmm v47 = v4_scalar_u(0x3F000000u);
    const Xmm v48 = v4_shuf_u(v47.u[0], v47.u[0], v47.u[0], v47.u[0]);
    const Xmm v49 = v4_mul(v37, v48);
    const Xmm v50 = v4_shuf_u(v45.u[2], v45.u[1], v46.u[0], v46.u[3]);
    const Xmm v51 = v4_shuf_u(v50.u[3], v50.u[0], v50.u[1], v50.u[2]);
    const Xmm v52 = v4_shuf_u(v45.u[2], v45.u[0], v46.u[1], v46.u[3]);
    const Xmm v53 = v4_shuf_u(v52.u[0], v52.u[3], v52.u[1], v52.u[2]);
    const Xmm v54 = v4_shuf_u(v45.u[1], v45.u[0], v46.u[3], v46.u[2]);
    const Xmm v55 = v4_movss(v51, v36);
    const Xmm v56 = v4_shuf_u(v53.u[0], v36.u[0], v53.u[1], v36.u[1]);
    const Xmm v57 = v4_shuf_u(v56.u[0], v56.u[3], v53.u[2], v53.u[3]);
    const Xmm v58 = v4_shuf_u(v54.u[2], v36.u[2], v54.u[3], v36.u[3]);
    const Xmm v59 = v4_shuf_u(v54.u[0], v54.u[1], v58.u[1], v58.u[2]);
    const Xmm v60 = v4_shuf_u(v46.u[2], v36.u[2], v46.u[3], v36.u[3]);
    const Xmm v61 = v4_shuf_u(v46.u[0], v46.u[1], v60.u[0], v60.u[3]);
    const Xmm v62 = v4_shuf_u(v49.u[0], v49.u[0], v49.u[0], v49.u[0]);
    const Xmm v63 = v4_mul(v55, v62);
    const Xmm v64 = v4_shuf_u(v49.u[1], v49.u[1], v49.u[1], v49.u[1]);
    const Xmm v65 = v4_mul(v57, v64);
    const Xmm v66 = v4_shuf_u(v49.u[2], v49.u[2], v49.u[2], v49.u[2]);
    const Xmm v67 = v4_mul(v59, v66);
    const Xmm v68 = v4_shuf_u(v49.u[3], v49.u[3], v49.u[3], v49.u[3]);
    const Xmm v69 = v4_mul(v61, v68);
    const Xmm v70 = v4_shuf_u(v7.u[0], v7.u[0], v7.u[0], v7.u[0]);
    const Xmm v71 = v4_shuf_u(v14.u[1], v14.u[1], v14.u[1], v14.u[1]);
    const Xmm v72 = v4_shuf_u(v21.u[2], v21.u[2], v21.u[2], v21.u[2]);
    const Xmm v73 = v4_cmplt(v70, v71);
    const Xmm v74 = v4_and(v73, v65);
    const Xmm v75 = v4_andnot(v73, v63);
    const Xmm v76 = v4_or(v75, v74);
    const Xmm v77 = v4_cmplt(v71, v72);
    const Xmm v78 = v4_cmplt(v70, v72);
    const Xmm v79 = v4_and(v78, v77);
    const Xmm v80 = v4_and(v79, v67);
    const Xmm v81 = v4_andnot(v79, v76);
    const Xmm v82 = v4_or(v81, v80);
    const Xmm v83 = v4_zero();
    const Xmm v84 = v4_shuf_u(v29.u[0], v29.u[0], v29.u[0], v29.u[0]);
    const Xmm v85 = v4_cmplt(v83, v84);
    const Xmm v86 = v4_and(v85, v69);
    const Xmm v87 = v4_andnot(v85, v82);
    const Xmm v88 = v4_or(v87, v86);
    const Xmm v89 = v4_scalar_u(v88.u[0]);
    const Xmm v90 = v4_scalar_u(v88.u[1]);
    const Xmm v91 = v4_scalar_u(v88.u[2]);
    const Xmm v92 = v4_scalar_u(v88.u[3]);
    M32(self_va + 0x0u) = v89.u[0];
    M32(self_va + 0x4u) = v90.u[0];
    M32(self_va + 0x8u) = v91.u[0];
    M32(self_va + 0xcu) = v92.u[0];
    RET(self_va, 1);
}

/* 0x00536990: Mat4_Inverse (thiscall: ecx=src_mat, [esp+4]=out_mat, ret 4) — 618k calls / 149.6M blocks (#5 in PC PGO) */
void f_536990(CPU *c) {
    const uint32_t self_va = c->r[1];
    const uint32_t arg0 = ARG(0);
    const Xmm v1 = v4_zero();
    const Xmm v8 = v4_load(self_va);
    const Xmm v15 = v4_load((self_va + 0x10u));
    const Xmm v22 = v4_load((self_va + 0x20u));
    const Xmm v29 = v4_load((self_va + 0x30u));
    const Xmm v30 = v4_shuf_u(v8.u[0], v8.u[2], v8.u[1], v8.u[3]);
    const Xmm v31 = v4_shuf_u(v15.u[0], v15.u[2], v15.u[1], v15.u[3]);
    const Xmm v32 = v4_shuf_u(v22.u[0], v22.u[2], v22.u[1], v22.u[3]);
    const Xmm v33 = v4_shuf_u(v29.u[0], v29.u[2], v29.u[1], v29.u[3]);
    const Xmm v34 = v4_shuf_u(v30.u[0], v31.u[0], v30.u[1], v31.u[1]);
    const Xmm v35 = v4_shuf_u(v32.u[0], v33.u[0], v32.u[1], v33.u[1]);
    const Xmm v36 = v4_shuf_u(v30.u[2], v31.u[2], v30.u[3], v31.u[3]);
    const Xmm v37 = v4_shuf_u(v32.u[2], v33.u[2], v32.u[3], v33.u[3]);
    const Xmm v38 = v4_shuf_u(v34.u[0], v34.u[1], v35.u[0], v35.u[1]);
    const Xmm v39 = v4_shuf_u(v37.u[0], v37.u[1], v36.u[0], v36.u[1]);
    const Xmm v40 = v4_shuf_u(v34.u[2], v34.u[3], v35.u[2], v35.u[3]);
    const Xmm v41 = v4_shuf_u(v37.u[2], v37.u[3], v36.u[2], v36.u[3]);
    const Xmm v42 = v4_mul(v40, v41);
    const Xmm v43 = v4_shuf_u(v42.u[1], v42.u[0], v42.u[3], v42.u[2]);
    const Xmm v44 = v4_mul(v39, v43);
    const Xmm v45 = v4_sub(v1, v44);
    const Xmm v46 = v4_mul(v38, v43);
    const Xmm v47 = v4_sub(v1, v46);
    const Xmm v48 = v4_shuf_u(v43.u[2], v43.u[3], v43.u[0], v43.u[1]);
    const Xmm v49 = v4_mul(v39, v48);
    const Xmm v50 = v4_add(v49, v45);
    const Xmm v51 = v4_mul(v38, v48);
    const Xmm v52 = v4_add(v51, v47);
    const Xmm v53 = v4_shuf_u(v52.u[2], v52.u[3], v52.u[0], v52.u[1]);
    const Xmm v54 = v4_mul(v39, v40);
    const Xmm v55 = v4_shuf_u(v54.u[1], v54.u[0], v54.u[3], v54.u[2]);
    const Xmm v56 = v4_mul(v41, v55);
    const Xmm v57 = v4_add(v56, v50);
    const Xmm v58 = v4_mul(v38, v55);
    const Xmm v59 = v4_shuf_u(v55.u[2], v55.u[3], v55.u[0], v55.u[1]);
    const Xmm v60 = v4_mul(v41, v59);
    const Xmm v61 = v4_sub(v57, v60);
    const Xmm v62 = v4_mul(v38, v59);
    const Xmm v63 = v4_sub(v58, v62);
    const Xmm v64 = v4_shuf_u(v63.u[2], v63.u[3], v63.u[0], v63.u[1]);
    const Xmm v65 = v4_shuf_u(v39.u[2], v39.u[3], v39.u[0], v39.u[1]);
    const Xmm v66 = v4_shuf_u(v40.u[2], v40.u[3], v40.u[0], v40.u[1]);
    const Xmm v67 = v4_mul(v65, v41);
    const Xmm v68 = v4_shuf_u(v67.u[1], v67.u[0], v67.u[3], v67.u[2]);
    const Xmm v69 = v4_mul(v66, v68);
    const Xmm v70 = v4_add(v69, v61);
    const Xmm v71 = v4_mul(v38, v68);
    const Xmm v72 = v4_shuf_u(v68.u[2], v68.u[3], v68.u[0], v68.u[1]);
    const Xmm v73 = v4_mul(v66, v72);
    const Xmm v74 = v4_sub(v70, v73);
    const Xmm v75 = v4_mul(v38, v72);
    const Xmm v76 = v4_sub(v71, v75);
    const Xmm v77 = v4_shuf_u(v76.u[2], v76.u[3], v76.u[0], v76.u[1]);
    const Xmm v78 = v4_mul(v38, v39);
    const Xmm v79 = v4_shuf_u(v78.u[1], v78.u[0], v78.u[3], v78.u[2]);
    const Xmm v80 = v4_mul(v41, v79);
    const Xmm v81 = v4_sub(v77, v80);
    const Xmm v82 = v4_mul(v66, v79);
    const Xmm v83 = v4_add(v82, v64);
    const Xmm v84 = v4_shuf_u(v79.u[2], v79.u[3], v79.u[0], v79.u[1]);
    const Xmm v85 = v4_mul(v41, v84);
    const Xmm v86 = v4_add(v85, v81);
    const Xmm v87 = v4_mul(v66, v84);
    const Xmm v88 = v4_sub(v83, v87);
    const Xmm v89 = v4_mul(v38, v41);
    const Xmm v90 = v4_shuf_u(v89.u[1], v89.u[0], v89.u[3], v89.u[2]);
    const Xmm v91 = v4_mul(v66, v90);
    const Xmm v92 = v4_sub(v53, v91);
    const Xmm v93 = v4_mul(v39, v90);
    const Xmm v94 = v4_add(v93, v86);
    const Xmm v95 = v4_shuf_u(v90.u[2], v90.u[3], v90.u[0], v90.u[1]);
    const Xmm v96 = v4_mul(v66, v95);
    const Xmm v97 = v4_add(v96, v92);
    const Xmm v98 = v4_mul(v39, v95);
    const Xmm v99 = v4_sub(v94, v98);
    const Xmm v100 = v4_mul(v38, v66);
    const Xmm v101 = v4_shuf_u(v100.u[1], v100.u[0], v100.u[3], v100.u[2]);
    const Xmm v102 = v4_mul(v41, v101);
    const Xmm v103 = v4_add(v102, v97);
    const Xmm v104 = v4_mul(v39, v101);
    const Xmm v105 = v4_sub(v88, v104);
    const Xmm v106 = v4_shuf_u(v101.u[2], v101.u[3], v101.u[0], v101.u[1]);
    const Xmm v107 = v4_mul(v41, v106);
    const Xmm v108 = v4_sub(v103, v107);
    const Xmm v109 = v4_mul(v39, v106);
    const Xmm v110 = v4_add(v109, v105);
    const Xmm v111 = v4_mul(v38, v74);
    const Xmm v112 = v4_shuf_u(v111.u[0], v111.u[0], v111.u[0], v111.u[0]);
    const Xmm v113 = v4_shuf_u(v111.u[1], v111.u[1], v111.u[1], v111.u[1]);
    const Xmm v114 = v4_shuf_u(v111.u[2], v111.u[2], v111.u[2], v111.u[2]);
    const Xmm v115 = v4_shuf_u(v111.u[3], v111.u[3], v111.u[3], v111.u[3]);
    const Xmm v116 = v4_add(v112, v113);
    const Xmm v117 = v4_add(v114, v115);
    const Xmm v118 = v4_add(v116, v117);
    const Xmm v119 = v4_rcp_nr(v118);
    const Xmm v120 = v4_mul(v110, v119);
    const Xmm v121 = v4_mul(v99, v119);
    const Xmm v122 = v4_mul(v108, v119);
    const Xmm v123 = v4_mul(v74, v119);
    const Xmm v124 = v4_scalar_u(v120.u[0]);
    const Xmm v125 = v4_scalar_u(v120.u[1]);
    const Xmm v126 = v4_scalar_u(v120.u[2]);
    const Xmm v127 = v4_scalar_u(v120.u[3]);
    const Xmm v128 = v4_scalar_u(v121.u[0]);
    const Xmm v129 = v4_scalar_u(v121.u[1]);
    const Xmm v130 = v4_scalar_u(v121.u[2]);
    const Xmm v131 = v4_scalar_u(v121.u[3]);
    const Xmm v132 = v4_scalar_u(v122.u[0]);
    const Xmm v133 = v4_scalar_u(v122.u[1]);
    const Xmm v134 = v4_scalar_u(v122.u[2]);
    const Xmm v135 = v4_scalar_u(v122.u[3]);
    const Xmm v136 = v4_scalar_u(v123.u[0]);
    const Xmm v137 = v4_scalar_u(v123.u[1]);
    const Xmm v138 = v4_scalar_u(v123.u[2]);
    const Xmm v139 = v4_scalar_u(v123.u[3]);
    M32(arg0 + 0x0u) = v136.u[0];
    M32(arg0 + 0x4u) = v137.u[0];
    M32(arg0 + 0x8u) = v138.u[0];
    M32(arg0 + 0xcu) = v139.u[0];
    M32((arg0 + 0x10u) + 0x0u) = v132.u[0];
    M32((arg0 + 0x10u) + 0x4u) = v133.u[0];
    M32((arg0 + 0x10u) + 0x8u) = v134.u[0];
    M32((arg0 + 0x10u) + 0xcu) = v135.u[0];
    M32((arg0 + 0x20u) + 0x0u) = v128.u[0];
    M32((arg0 + 0x20u) + 0x4u) = v129.u[0];
    M32((arg0 + 0x20u) + 0x8u) = v130.u[0];
    M32((arg0 + 0x20u) + 0xcu) = v131.u[0];
    M32((arg0 + 0x30u) + 0x0u) = v124.u[0];
    M32((arg0 + 0x30u) + 0x4u) = v125.u[0];
    M32((arg0 + 0x30u) + 0x8u) = v126.u[0];
    M32((arg0 + 0x30u) + 0xcu) = v127.u[0];
    RET(arg0, 1);
}

/* ---- Engine Frame-Pacer Unlock & 1s DirectInput Rescan Fix (M7 Track 6) ---- */
extern void f_EAD090(CPU *c);
extern void f_EAC170(CPU *c);
extern void f_43D500(CPU *c);

static volatile int g_frame_pacer_unlock = 1;

void rt_set_frame_pacer_unlock(int unlock) {
    int v = unlock ? 1 : 0;
    __atomic_store_n(&g_frame_pacer_unlock, v, __ATOMIC_RELEASE);
    LOG("[pacer] frame_pacer_unlock = %d", v);
}

int rt_get_frame_pacer_unlock(void) {
    return __atomic_load_n(&g_frame_pacer_unlock, __ATOMIC_ACQUIRE);
}

extern uint64_t rt_guest_qpc_now(void);

static inline uint64_t crt_qpc_raw(void) {
    return rt_guest_qpc_now();
}

static inline uint64_t crt_mono_us(void) {
#ifdef _WIN32
    static LARGE_INTEGER s_freq = {0};
    if (s_freq.QuadPart == 0) QueryPerformanceFrequency(&s_freq);
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    return (uint64_t)((double)q.QuadPart * 1000000.0 / (double)s_freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
#endif
}

static void crt_sleep_target_us(uint64_t wait_us) {
    if (wait_us == 0ull) return;
    uint64_t t0 = crt_mono_us();
#ifdef _WIN32
    if (wait_us > 1800ull) {
        DWORD ms = (DWORD)((wait_us - 1200ull) / 1000ull);
        if (ms > 0u) Sleep(ms);
    }
    while ((crt_mono_us() - t0) < wait_us) {
        _mm_pause();
    }
#else
    if (wait_us > 400ull) {
        uint64_t slp = wait_us - 250ull;
        struct timespec req;
        req.tv_sec  = (time_t)(slp / 1000000ull);
        req.tv_nsec = (long)((slp % 1000000ull) * 1000ull);
        nanosleep(&req, NULL);
    }
    while ((crt_mono_us() - t0) < wait_us) {
#if defined(__aarch64__)
        __asm__ __volatile__("yield" ::: "memory");
#endif
    }
#endif
    uint64_t dt = crt_mono_us() - t0;
    rt_perf_add_t1_wait_us(dt);
}

static inline uint64_t crt_guest_clock_us(CPU *c) {
    uint32_t saved_eax = c->r[0], saved_ecx = c->r[1], saved_edx = c->r[2];
    c->r[4] -= 4u;
    M32(c->r[4]) = 0x00E8D3E2u;
    f_43D500(c);
    uint64_t us = ((uint64_t)c->r[2] << 32) | (uint64_t)c->r[0];
    c->r[0] = saved_eax;
    c->r[1] = saved_ecx;
    c->r[2] = saved_edx;
    return us;
}

static volatile uint64_t g_pacer_deadline_us = 0ull;

/* 0x00E8D220: FramePacer::On1msTimerTick (thiscall, ret 0).
 * When unlocked: sets displayRefreshHz [this+0x00] = 250000.0f so GetQuantizedDelta (0x00E8D490)
 * computes vblank_step = (int)(300000.0f / 250000.0f) = 1 tick (3.33 us, zero 16.68ms step lock),
 * signals [this+0x34] = 1 when T1's job-pump deadline arrives, and skips T10 x87 loop.
 */
void rt_wrap_E8D220(CPU *c, void (*orig)(CPU *)) {
    uint32_t self_va = c->r[1];
    if (!rt_mem_is_valid_ptr(self_va, 0x50u)) {
        orig(c);
        return;
    }
    if (!rt_get_frame_pacer_unlock()) {
        if (M32(self_va + 0x00u) == 0x48742400u) {
            M32(self_va + 0x00u) = M32(0x0109AD50u); /* restore 59.94006f */
            M64(self_va + 0x48u) = crt_qpc_raw();
        }
        orig(c);
        return;
    }
    /* If T1 was already waiting on the vblank event prior to live toggle, wake it once cleanly. */
    if (__atomic_load_n((uint32_t *)(MEM + self_va + 0x40u), __ATOMIC_ACQUIRE) == 0xFFFFFFFFu) {
        orig(c);
        return;
    }
    M32(self_va + 0x00u) = 0x48742400u; /* 250000.0f */
    M64(self_va + 0x48u) = crt_qpc_raw();
    uint64_t dl = __atomic_load_n(&g_pacer_deadline_us, __ATOMIC_ACQUIRE);
    if (dl != 0ull && crt_mono_us() >= dl) {
        __atomic_store_n((uint32_t *)(MEM + self_va + 0x34u), 1u, __ATOMIC_RELEASE);
    }
    c->r[4] += 4u;
}

/* 0x00E8D460: FramePacer::FlipAndWait (thiscall, ret 0).
 * Runs Present (0x00EAD090) + PostPresent (0x00EAC170), invokes Crystal Tools' pre-wait job-queue
 * worker pump [this+0x38] (0x0040E880) up to the targetFps deadline (or 1 job immediately if frame
 * already exceeded period), sleeps 0.00 ms when behind targetFps, and eliminates WaitForSingleObject(INFINITE).
 */
void rt_wrap_E8D460(CPU *c, void (*orig)(CPU *)) {
    uint32_t self_va = c->r[1];
    if (!rt_get_frame_pacer_unlock() || !rt_mem_is_valid_ptr(self_va, 0x50u)) {
        if (rt_mem_is_valid_ptr(self_va, 0x50u) && M32(self_va + 0x00u) == 0x48742400u) {
            M32(self_va + 0x00u) = M32(0x0109AD50u);
            M64(self_va + 0x48u) = crt_qpc_raw();
        }
        orig(c);
        return;
    }

    const uint32_t orig_esp = c->r[4];
    M32(self_va + 0x00u) = 0x48742400u; /* 250000.0f */

    /* 1. Present & PostPresent (exact calls at 0x00E8D467 & 0x00E8D46C). */
    c->r[4] -= 4u;
    M32(c->r[4]) = 0x00E8D46Cu;
    f_EAD090(c);

    c->r[4] -= 4u;
    M32(c->r[4]) = 0x00E8D471u;
    f_EAC170(c);

    /* 2. Compute targetFps deadline and run Crystal Tools job-queue pump [this+0x38] (0x0040E880).
     * Give active streaming/UI bursts up to 4 ms/frame to drain queued micro-jobs even when behind 60 FPS
     * (prevents post-attack battle cutscene/tutorial starvation); when both queues are empty (normal steady
     * gameplay frames), 0x0040E880 exits on iteration 1 in <2 us with zero sleep overhead.
     */
    static uint64_t s_last_flip_mono_us = 0ull;
    float tfps = MF32(self_va + 0x04u);
    uint64_t period_us  = (tfps >= 5.0f && tfps <= 240.0f) ? (uint64_t)(1000000.0 / (double)tfps) : 0ull;
    uint64_t now_mono   = crt_mono_us();
    uint64_t deadline   = (s_last_flip_mono_us != 0ull && period_us > 0ull)
                          ? (s_last_flip_mono_us + period_us)
                          : now_mono;
    uint64_t min_job_dl = now_mono + 4000ull;
    uint64_t job_dl     = (deadline > min_job_dl) ? deadline : min_job_dl;

    __atomic_store_n(&g_pacer_deadline_us, job_dl, __ATOMIC_RELEASE);
    __atomic_store_n((uint32_t *)(MEM + self_va + 0x34u), 0u, __ATOMIC_RELEASE);

    uint32_t cb_va = M32(self_va + 0x38u);
    if (cb_va != 0u) {
        rt_invoke(c, cb_va, 0, NULL);
    }

    /* 3. Sleep ONLY if job queue finished early before targetFps deadline; 0.00 ms sleep if frame >= period! */
    now_mono = crt_mono_us();
    if (now_mono < deadline) {
        crt_sleep_target_us(deadline - now_mono);
    }
    __atomic_store_n(&g_pacer_deadline_us, 0ull, __ATOMIC_RELEASE);
    s_last_flip_mono_us = crt_mono_us();

    /* 4. Record exact guest microsecond timestamp into [this+0x08..0x28] ring under [this+0x2C] spinlock. */
    uint64_t guest_us = crt_guest_clock_us(c);
    uint32_t *lock_p  = (uint32_t *)(MEM + self_va + 0x2Cu);
    int spins = 0;
    while (__atomic_exchange_n(lock_p, 1u, __ATOMIC_ACQ_REL) != 0u) {
        rt_spin_pause(spins++);
    }
    uint32_t idx = M32(self_va + 0x28u) & 3u;
    M32(self_va + idx * 8u + 0x08u) = (uint32_t)(guest_us & 0xFFFFFFFFull);
    M32(self_va + idx * 8u + 0x0Cu) = (uint32_t)(guest_us >> 32);
    M32(self_va + 0x28u) = (idx + 1u) & 3u;
    __atomic_store_n(lock_p, 0u, __ATOMIC_RELEASE);

    __atomic_store_n((uint32_t *)(MEM + self_va + 0x34u), 0u, __ATOMIC_RELEASE);
    __atomic_store_n((uint32_t *)(MEM + self_va + 0x40u), 0u, __ATOMIC_RELEASE);

    c->r[1] = self_va;
    c->r[4] = orig_esp + 4u;
}

/* 0x00822690: DInput::ContinuousControllerRescan (thiscall, ret 0 -> al=0).
 * Eliminates the 1,000 ms periodic DirectInput EnumDevices hitch when pacer unlock is active.
 */
void rt_wrap_822690(CPU *c, void (*orig)(CPU *)) {
    if (rt_get_frame_pacer_unlock()) {
        RETC(c->r[0] & 0xFFFFFF00u);
    }
    orig(c);
}

/* =========================================================================
 * M7.11 720p simpleperf Culling Cluster Overrides (bit-exact NEON/C)
 *   - 0x0075E920: AABB_GetCenter      (thiscall ret 4 -> eax=out)
 *   - 0x00F13F50: Frustum_TestAABB    (cdecl ret 0 -> eax=0|1)
 *   - 0x00F04630: Octree_FindFirstLeaf(thiscall ret 4 -> eax=idx|0xFFFFFFFF)
 *   - 0x00F0EE60: Octree_CullNode     (thiscall ret 8)
 *   - 0x00F0F340: Octree_CullList     (thiscall ret 12)
 * ========================================================================= */
extern void f_F14110(CPU *c);
extern void f_100EA7C(CPU *c);

static inline void aabb_transform_mat4_raw(const uint8_t *aabb_p, const uint8_t *mat_p,
                                           float out_min[4], float out_max[4]) {
#if defined(__aarch64__) || defined(_M_ARM64)
    float32x4_t bmin = vld1q_f32((const float *)aabb_p);
    float32x4_t bmax = vld1q_f32((const float *)(aabb_p + 16u));
    float32x4_t r0   = vld1q_f32((const float *)(mat_p +  0u));
    float32x4_t r1   = vld1q_f32((const float *)(mat_p + 16u));
    float32x4_t r2   = vld1q_f32((const float *)(mat_p + 32u));
    float32x4_t r3   = vld1q_f32((const float *)(mat_p + 48u));

    float32x4_t diff = vsubq_f32(bmax, bmin);
    float32x4_t dx   = vmulq_laneq_f32(r0, diff, 0);
    float32x4_t dy   = vmulq_laneq_f32(r1, diff, 1);
    float32x4_t dz   = vmulq_laneq_f32(r2, diff, 2);

    float32x4_t p0 = vaddq_f32(
        vaddq_f32(
            vaddq_f32(vmulq_laneq_f32(r0, bmin, 0), vmulq_laneq_f32(r1, bmin, 1)),
            vmulq_laneq_f32(r2, bmin, 2)),
        r3);

    float32x4_t p_x   = vaddq_f32(p0, dx);
    float32x4_t p_y   = vaddq_f32(p0, dy);
    float32x4_t p_z   = vaddq_f32(p0, dz);
    float32x4_t p_xy  = vaddq_f32(p_x, dy);
    float32x4_t p_xz  = vaddq_f32(p_x, dz);
    float32x4_t p_yz  = vaddq_f32(p_y, dz);
    float32x4_t p_xyz = vaddq_f32(p_xy, dz);

    float32x4_t rmin = p0;
    float32x4_t rmax = p0;
    const float32x4_t corners[7] = { p_x, p_y, p_z, p_xy, p_xz, p_yz, p_xyz };
    for (int i = 0; i < 7; ++i) {
        rmin = vbslq_f32(vcltq_f32(rmin, corners[i]), rmin, corners[i]);
        rmax = vbslq_f32(vcgtq_f32(rmax, corners[i]), rmax, corners[i]);
    }
    vst1q_f32(out_min, rmin);
    vst1q_f32(out_max, rmax);
#else
    float bmin[4], bmax[4], r0[4], r1[4], r2[4], r3[4];
    memcpy(bmin, aabb_p, 16);
    memcpy(bmax, aabb_p + 16u, 16);
    memcpy(r0, mat_p +  0u, 16);
    memcpy(r1, mat_p + 16u, 16);
    memcpy(r2, mat_p + 32u, 16);
    memcpy(r3, mat_p + 48u, 16);

    float diff[4], dx[4], dy[4], dz[4], p0[4];
    for (int k = 0; k < 4; ++k) diff[k] = bmax[k] - bmin[k];
    for (int k = 0; k < 4; ++k) {
        dx[k] = r0[k] * diff[0];
        dy[k] = r1[k] * diff[1];
        dz[k] = r2[k] * diff[2];
        p0[k] = (((r0[k] * bmin[0]) + (r1[k] * bmin[1])) + (r2[k] * bmin[2])) + r3[k];
    }
    for (int k = 0; k < 4; ++k) {
        float c0 = p0[k];
        float cs[7] = {
            c0 + dx[k], c0 + dy[k], c0 + dz[k],
            (c0 + dx[k]) + dy[k], (c0 + dx[k]) + dz[k],
            (c0 + dy[k]) + dz[k], ((c0 + dx[k]) + dy[k]) + dz[k]
        };
        float mn = c0, mx = c0;
        for (int i = 0; i < 7; ++i) {
            if (cs[i] < mn) mn = cs[i];
            if (cs[i] > mx) mx = cs[i];
        }
        out_min[k] = mn;
        out_max[k] = mx;
    }
#endif
}

static inline uint32_t frustum_test_aabb_raw(const uint8_t *frustum_p,
                                             const float center[4], const float half[4]) {
#if defined(__aarch64__) || defined(_M_ARM64)
    const float *m0 = (const float *)(frustum_p + 0x00u);
    const float *m1 = (const float *)(frustum_p + 0x40u);
    const float *m2 = (const float *)(frustum_p + 0x80u);
    const float *m3 = (const float *)(frustum_p + 0xC0u);
    float32x4_t vc = vld1q_f32(center);
    float32x4_t vh = vld1q_f32(half);

    float32x4_t a = vaddq_f32(
        vaddq_f32(vaddq_f32(vmulq_laneq_f32(vld1q_f32(m0 + 0), vc, 0),
                            vmulq_laneq_f32(vld1q_f32(m0 + 4), vc, 1)),
                  vmulq_laneq_f32(vld1q_f32(m0 + 8), vc, 2)),
        vld1q_f32(m0 + 12));
    float32x4_t b = vaddq_f32(
        vaddq_f32(vaddq_f32(vmulq_laneq_f32(vld1q_f32(m1 + 0), vc, 0),
                            vmulq_laneq_f32(vld1q_f32(m1 + 4), vc, 1)),
                  vmulq_laneq_f32(vld1q_f32(m1 + 8), vc, 2)),
        vld1q_f32(m1 + 12));
    float32x4_t cc = vaddq_f32(
        vaddq_f32(vmulq_laneq_f32(vld1q_f32(m2 + 0), vh, 0),
                  vmulq_laneq_f32(vld1q_f32(m2 + 4), vh, 1)),
        vmulq_laneq_f32(vld1q_f32(m2 + 8), vh, 2));
    float32x4_t d = vaddq_f32(
        vaddq_f32(vmulq_laneq_f32(vld1q_f32(m3 + 0), vh, 0),
                  vmulq_laneq_f32(vld1q_f32(m3 + 4), vh, 1)),
        vmulq_laneq_f32(vld1q_f32(m3 + 8), vh, 2));

    float32x4_t t0 = vaddq_f32(a, cc);
    float32x4_t t1 = vaddq_f32(b, d);
    /* Exact x86 minps(t0, t1): t0 < t1 ? t0 : t1 */
    float32x4_t mn = vbslq_f32(vcltq_f32(t0, t1), t0, t1);
    uint32x4_t bits = vshrq_n_u32(vreinterpretq_u32_f32(mn), 31);
    return (vaddvq_u32(bits) == 0u) ? 1u : 0u;
#else
    float m0[16], m1[16], m2[12], m3[12];
    memcpy(m0, frustum_p + 0x00u, 64);
    memcpy(m1, frustum_p + 0x40u, 64);
    memcpy(m2, frustum_p + 0x80u, 48);
    memcpy(m3, frustum_p + 0xC0u, 48);
    uint32_t neg_mask = 0u;
    for (int k = 0; k < 4; ++k) {
        float a  = (((m0[0 + k] * center[0]) + (m0[4 + k] * center[1])) + (m0[8 + k] * center[2])) + m0[12 + k];
        float b  = (((m1[0 + k] * center[0]) + (m1[4 + k] * center[1])) + (m1[8 + k] * center[2])) + m1[12 + k];
        float cc = ((m2[0 + k] * half[0]) + (m2[4 + k] * half[1])) + (m2[8 + k] * half[2]);
        float d  = ((m3[0 + k] * half[0]) + (m3[4 + k] * half[1])) + (m3[8 + k] * half[2]);
        float t0 = a + cc;
        float t1 = b + d;
        float mn = (t0 < t1) ? t0 : t1;
        uint32_t u;
        memcpy(&u, &mn, 4);
        neg_mask |= (u >> 31);
    }
    return (neg_mask == 0u) ? 1u : 0u;
#endif
}

void f_75E920(CPU *c) {
    uint32_t self_va = c->r[1];
    uint32_t out_va  = ARG(0);
#if defined(__aarch64__) || defined(_M_ARM64)
    float32x4_t bmin = vld1q_f32((const float *)(MEM + self_va));
    float32x4_t bmax = vld1q_f32((const float *)(MEM + self_va + 16u));
    float32x4_t mid  = vmulq_n_f32(vaddq_f32(bmin, bmax), 0.5f);
    vst1q_f32((float *)(MEM + out_va), mid);
#else
    float bmin[4], bmax[4], mid[4];
    memcpy(bmin, MEM + self_va, 16);
    memcpy(bmax, MEM + self_va + 16u, 16);
    for (int k = 0; k < 4; ++k) mid[k] = (bmin[k] + bmax[k]) * 0.5f;
    memcpy(MEM + out_va, mid, 16);
#endif
    RET(out_va, 1);
}

void f_F13F50(CPU *c) {
    uint32_t frustum_va = ARG(0);
    uint32_t center_va  = ARG(1);
    uint32_t half_va    = ARG(2);
    float center[4], half[4];
    memcpy(center, MEM + center_va, 16);
    memcpy(half, MEM + half_va, 16);
    uint32_t res = frustum_test_aabb_raw(MEM + frustum_va, center, half);
    RETC(res);
}

static inline uint32_t octree_find_first_leaf_raw(uint32_t tree_va, uint32_t leaf_id) {
    uint32_t entries = M32(tree_va + 0x108u);
    uint32_t count   = M32(tree_va + 0x118u);
    const uint8_t *p = MEM + entries + 4u;
    uint32_t i = 0u;
    do {
        uint32_t cur;
        memcpy(&cur, p, 4);
        if (cur == leaf_id) return i;
        i++;
        p += 12u;
    } while (i < count);
    return 0xFFFFFFFFu;
}

void f_F04630(CPU *c) {
    uint32_t tree_va = c->r[1];
    uint32_t leaf_id = ARG(0);
    RET(octree_find_first_leaf_raw(tree_va, leaf_id), 1);
}

/* True Draw Distance + small-prop screen-size culling for Crystal Tools octree objects.
 * Uses exact distance from camera eye to the CLOSEST point on the world AABB [wmin, wmax]:
 *   - Skybox & active bridge floor/walls around the player have near_dist == 0 (never culled).
 *   - Giant sky domes (rad >= 500m) and zero-size locators (rad == 0) are never culled.
 *   - Distant structures whose nearest AABB edge exceeds far_dist are culled (true draw distance).
 *   - Mid-range small props beyond min_dist with tiny projected angular size are also culled.
 */
typedef struct {
    float far_dist_sq;     /* cull any object whose nearest AABB point is farther than far_dist */
    float min_dist_sq;     /* small-prop cull starts beyond min_dist */
    float min_ang_sq;      /* small-prop cull if rad_sq < dist_sq * min_ang_sq */
    float max_prop_rad_sq; /* max radius for mid-range small-prop cull */
} RtDrawDistProfile;

static const RtDrawDistProfile g_dd_profiles[5] = {
    /* 0: Full (disabled) */ { 0.0f,            0.0f,           0.0f,             0.0f          },
    /* 1: High   (220m)   */ { 220.0f * 220.0f, 35.0f * 35.0f,  0.020f * 0.020f,  12.0f * 12.0f },
    /* 2: Medium (130m)   */ { 130.0f * 130.0f, 22.0f * 22.0f,  0.035f * 0.035f,  18.0f * 18.0f },
    /* 3: Low    (75m)    */ {  75.0f *  75.0f, 15.0f * 15.0f,  0.055f * 0.055f,  24.0f * 24.0f },
    /* 4: ULow   (42m)    */ {  42.0f *  42.0f, 10.0f * 10.0f,  0.080f * 0.080f,  32.0f * 32.0f },
};

static int g_cull_audit_init = 0;
static int g_cull_audit_on   = 0;
static uint64_t g_cull_audit_last_frame = 0;
static uint32_t g_cull_audit_vis = 0, g_cull_audit_culled = 0, g_cull_audit_far = 0, g_cull_audit_inside = 0;
static uint32_t g_cull_audit_db[5] = {0};

static inline int draw_distance_should_cull(int dd, const float eye[3],
                                            const float wmin[3], const float wmax[3],
                                            const float center[3], const float half[3],
                                            int audit) {
    float ex = eye[0], ey = eye[1], ez = eye[2];
    float eye_sq = ex * ex + ey * ey + ez * ez;
    if (!(eye_sq < 1e14f)) return 0;

    /* Exact squared distance from camera eye to nearest point on AABB [wmin, wmax]. */
    float cx = (ex < wmin[0]) ? wmin[0] : ((ex > wmax[0]) ? wmax[0] : ex);
    float cy = (ey < wmin[1]) ? wmin[1] : ((ey > wmax[1]) ? wmax[1] : ey);
    float cz = (ez < wmin[2]) ? wmin[2] : ((ez > wmax[2]) ? wmax[2] : ez);
    float ndx = cx - ex, ndy = cy - ey, ndz = cz - ez;
    float near_dist_sq = ndx * ndx + ndy * ndy + ndz * ndz;

    float dx = center[0] - ex, dy = center[1] - ey, dz = center[2] - ez;
    float dist_sq = dx * dx + dy * dy + dz * dz;
    float rad_sq  = half[0] * half[0] + half[1] * half[1] + half[2] * half[2];

    int culled = 0;
    int by_far = 0;
    /* Protect zero-size locators, skybox/active floor (near_dist_sq == 0), and giant sky domes (rad >= 500m). */
    if (dd >= 1 && dd <= 4 && (rad_sq > 0.0f) && (rad_sq < 500.0f * 500.0f) && (near_dist_sq > 0.0f)) {
        const RtDrawDistProfile *p = &g_dd_profiles[dd];
        if (near_dist_sq > p->far_dist_sq) {
            culled = 1;
            by_far = 1;
        } else if ((rad_sq < p->max_prop_rad_sq) &&
                   (near_dist_sq > p->min_dist_sq) &&
                   (rad_sq < dist_sq * p->min_ang_sq)) {
            culled = 1;
        }
    }

    if (audit) {
        g_cull_audit_vis++;
        if (culled) g_cull_audit_culled++;
        if (by_far) g_cull_audit_far++;
        if (near_dist_sq <= 1.0f) g_cull_audit_inside++;
        if (near_dist_sq < 400.0f)        g_cull_audit_db[0]++; /* <20m */
        else if (near_dist_sq < 2500.0f)  g_cull_audit_db[1]++; /* 20..50m */
        else if (near_dist_sq < 10000.0f) g_cull_audit_db[2]++; /* 50..100m */
        else if (near_dist_sq < 40000.0f) g_cull_audit_db[3]++; /* 100..200m */
        else                              g_cull_audit_db[4]++; /* >200m */
        uint64_t fr = rt_d3d9_get_present_count();
        if (fr >= g_cull_audit_last_frame + 120u) {
            LOG("[cull_audit] f=%llu dd=%d vis=%u culled=%u(far=%u) inside=%u eye=(%.1f,%.1f,%.1f) "
                "near(<20:%u 20-50:%u 50-100:%u 100-200:%u >200:%u)",
                (unsigned long long)fr, dd, g_cull_audit_vis, g_cull_audit_culled, g_cull_audit_far,
                g_cull_audit_inside, ex, ey, ez,
                g_cull_audit_db[0], g_cull_audit_db[1], g_cull_audit_db[2], g_cull_audit_db[3], g_cull_audit_db[4]);
            g_cull_audit_last_frame = fr;
            g_cull_audit_vis = g_cull_audit_culled = g_cull_audit_far = g_cull_audit_inside = 0;
            memset(g_cull_audit_db, 0, sizeof(g_cull_audit_db));
        }
    }
    return culled;
}

static void octree_cull_object_inline(CPU *c, uint32_t self_va, uint32_t ctx_va,
                                      uint32_t obj_va, uint32_t mask) {
    uint32_t obj_flags = M32(obj_va + 0xA0u);
    if ((obj_flags & mask) != mask) return;

    float wmin[4], wmax[4], center[4], half[4];
    aabb_transform_mat4_raw(MEM + obj_va + 0x70u, MEM + obj_va + 0x30u, wmin, wmax);
#if defined(__aarch64__) || defined(_M_ARM64)
    float32x4_t vmin = vld1q_f32(wmin);
    float32x4_t vmax = vld1q_f32(wmax);
    float32x4_t vcen = vmulq_n_f32(vaddq_f32(vmin, vmax), 0.5f);
    float32x4_t vhlf = vsubq_f32(vmax, vcen);
    vst1q_f32(center, vcen);
    vst1q_f32(half, vhlf);
#else
    for (int k = 0; k < 4; ++k) {
        center[k] = (wmin[k] + wmax[k]) * 0.5f;
        half[k]   = wmax[k] - center[k];
    }
#endif
    if (!frustum_test_aabb_raw(MEM + ctx_va + 0x40u, center, half)) return;

    if (!g_cull_audit_init) {
        const char *e = getenv("FF13_CULL_AUDIT");
        g_cull_audit_on = (e && e[0] == '1') ? 1 : 0;
        g_cull_audit_init = 1;
    }
    int dd = g_rt_gfx.draw_distance;
    if (dd > 0 || g_cull_audit_on) {
        float eye[3];
        memcpy(eye, MEM + ctx_va + 0x140u, 12u);
        if (draw_distance_should_cull(dd, eye, wmin, wmax, center, half, g_cull_audit_on)) {
            return;
        }
    }

    uint8_t occluded = 0u;
    if (M8(ctx_va + 0x184u) != 0u) {
        /* Delegate exact occlusion check to f_F14110 (cdecl 4 args). */
        uint32_t saved_esp = c->r[4];
        uint32_t aabb_va = (saved_esp - 32u) & ~15u;
        memcpy(MEM + aabb_va, wmin, 16);
        memcpy(MEM + aabb_va + 16u, wmax, 16);
        c->r[4] = aabb_va;
        uint32_t f_args[4] = { aabb_va, M32(self_va + 0x2Cu), M32(ctx_va + 0x160u), ctx_va + 0x140u };
        c->r[4] -= 16u;
        M32(c->r[4] + 0u)  = f_args[0];
        M32(c->r[4] + 4u)  = f_args[1];
        M32(c->r[4] + 8u)  = f_args[2];
        M32(c->r[4] + 12u) = f_args[3];
        c->r[4] -= 4u;
        M32(c->r[4]) = 0x00F0F215u;
        f_F14110(c);
        occluded = (uint8_t)c->r[0];
        c->r[4] = saved_esp;
    }

    if (M32(ctx_va + 0x160u) == 0u || occluded == 0u) {
        uint32_t cnt = M32(ctx_va + 0x168u);
        uint32_t cap = M32(ctx_va + 0x16Cu);
        if (cnt < cap) {
            uint32_t arr = M32(ctx_va + 0x164u);
            M32(arr + cnt * 4u) = obj_va;
            M32(ctx_va + 0x168u) = cnt + 1u;
        } else {
            uint32_t saved_esp = c->r[4];
            uint32_t buf_va = (saved_esp - 0x410u) & ~15u;
            c->r[4] = buf_va;
            c->r[4] -= 16u;
            M32(c->r[4] + 0u)  = buf_va;
            M32(c->r[4] + 4u)  = 0x400u;
            M32(c->r[4] + 8u)  = 0x3FFu;
            M32(c->r[4] + 12u) = 0x0263373Cu;
            c->r[4] -= 4u;
            M32(c->r[4]) = 0x00F0F2D4u;
            f_100EA7C(c);
            c->r[4] += 16u;
            uint32_t log_fn = M32(0x026E4F20u);
            if (log_fn) {
                uint32_t largs[2] = { buf_va, 2u };
                rt_invoke(c, log_fn, 2, largs);
            }
            c->r[4] = saved_esp;
        }
    }
    if (occluded == 1u) {
        M32(self_va + 0x44u) = M32(self_va + 0x44u) + 1u;
    }
}

static void octree_cull_node_rec(CPU *c, uint32_t self_va, uint32_t ctx_va,
                                 uint32_t node_va, uint32_t mask) {
    if ((M32(node_va + 0x70u) & mask) != mask) return;

    float center[4], half[4];
#if defined(__aarch64__) || defined(_M_ARM64)
    float32x4_t bmin = vld1q_f32((const float *)(MEM + node_va));
    float32x4_t bmax = vld1q_f32((const float *)(MEM + node_va + 16u));
    vst1q_f32(half,   vmulq_n_f32(vsubq_f32(bmax, bmin), 0.5f));
    vst1q_f32(center, vmulq_n_f32(vaddq_f32(bmin, bmax), 0.5f));
#else
    float bmin[4], bmax[4];
    memcpy(bmin, MEM + node_va, 16);
    memcpy(bmax, MEM + node_va + 16u, 16);
    for (int k = 0; k < 4; ++k) {
        half[k]   = (bmax[k] - bmin[k]) * 0.5f;
        center[k] = (bmin[k] + bmax[k]) * 0.5f;
    }
#endif
    if (!frustum_test_aabb_raw(MEM + ctx_va + 0x40u, center, half)) return;

    for (uint32_t i = 0u; i < 8u; ++i) {
        uint32_t child = M32(node_va + 0x28u + i * 4u);
        if (child != 0u) {
            octree_cull_node_rec(c, self_va, ctx_va, child, mask);
        } else {
            uint32_t leaf_id = M32(node_va + 0x48u + i * 4u);
            if (leaf_id == 0xFFFFFFFFu) continue;
            uint32_t tree_va = M32(node_va + 0x20u);
            int32_t idx = (int32_t)octree_find_first_leaf_raw(tree_va, leaf_id);
            int32_t count = (int32_t)M32(tree_va + 0x118u);
            uint32_t entries = M32(tree_va + 0x108u);
            while (idx >= 0 && idx < count) {
                uint32_t ent = entries + (uint32_t)idx * 12u;
                if (M32(ent + 4u) != leaf_id) break;
                uint32_t obj_va = M32(ent);
                octree_cull_object_inline(c, self_va, ctx_va, obj_va, mask);
                idx++;
            }
        }
    }
}

void f_F0EE60(CPU *c) {
    uint32_t self_va = c->r[1];
    uint32_t node_va = ARG(0);
    uint32_t mask    = ARG(1);
    uint32_t ctx_va  = M32(self_va + 0x28u);
    octree_cull_node_rec(c, self_va, ctx_va, node_va, mask);
    RET(0u, 2);
}

void f_F0F340(CPU *c) {
    uint32_t self_va = c->r[1];
    uint32_t list_va = ARG(0);
    uint32_t count   = ARG(1);
    uint32_t mask    = ARG(2);
    uint32_t ctx_va  = M32(self_va + 0x28u);
    for (uint32_t i = 0u; i < count; ++i) {
        uint32_t obj_va = M32(list_va + i * 4u);
        octree_cull_object_inline(c, self_va, ctx_va, obj_va, mask);
    }
    RET(0u, 3);
}
