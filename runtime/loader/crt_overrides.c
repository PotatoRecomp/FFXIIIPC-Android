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
