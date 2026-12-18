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
    0  /* mip_lod_bias (0=Default, 1=+1.0, 2=+2.0) */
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
        gfx_env_int("FF13_GFX_SHADOWS",   1, 0, 1),
        gfx_env_int("FF13_GFX_BLOOM",     1, 0, 1),
        gfx_env_int("FF13_GFX_DOF",       1, 0, 1),
        gfx_env_int("FF13_GFX_BLUR",      1, 0, 1),
        gfx_env_int("FF13_GFX_VOLLIGHT",  1, 0, 1),
        gfx_env_int("FF13_GFX_POSTFX",    1, 0, 1),
        gfx_env_int("FF13_GFX_LIGHTING",  0, 0, 2),
        gfx_env_int("FF13_GFX_PARTICLES", 1, 0, 1),
        gfx_env_int("FF13_GFX_FOG",       1, 0, 1),
        gfx_env_int("FF13_GFX_TEXFILTER", 0, 0, 2),
        gfx_env_int("FF13_GFX_MIPLOD",    0, 0, 2));
}

void rt_gfx_set_opts(int shadows, int bloom, int dof, int blur, int vol_light,
                     int postfx, int lighting_mode, int particles, int fog,
                     int tex_filter, int mip_lod_bias) {
    g_rt_gfx.shadows          = shadows ? 1 : 0;
    g_rt_gfx.bloom            = bloom ? 1 : 0;
    g_rt_gfx.dof              = dof ? 1 : 0;
    g_rt_gfx.blur             = blur ? 1 : 0;
    g_rt_gfx.volumetric_light = vol_light ? 1 : 0;
    g_rt_gfx.postfx           = postfx ? 1 : 0;
    g_rt_gfx.lighting_mode    = (lighting_mode < 0) ? 0 : (lighting_mode > 2 ? 2 : lighting_mode);
    g_rt_gfx.particles        = particles ? 1 : 0;
    g_rt_gfx.fog              = fog ? 1 : 0;
    g_rt_gfx.tex_filter       = (tex_filter < 0) ? 0 : (tex_filter > 2 ? 2 : tex_filter);
    g_rt_gfx.mip_lod_bias     = (mip_lod_bias < 0) ? 0 : (mip_lod_bias > 2 ? 2 : mip_lod_bias);
    LOG("[gfx] opts: shadows=%d bloom=%d dof=%d blur=%d vol=%d postfx=%d light=%d particles=%d fog=%d filter=%d lod=%d",
        g_rt_gfx.shadows, g_rt_gfx.bloom, g_rt_gfx.dof, g_rt_gfx.blur,
        g_rt_gfx.volumetric_light, g_rt_gfx.postfx, g_rt_gfx.lighting_mode,
        g_rt_gfx.particles, g_rt_gfx.fog, g_rt_gfx.tex_filter, g_rt_gfx.mip_lod_bias);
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

/* 0x00CC37A0: RadialBlur::IsActive (cdecl, ret 0 -> eax=0/1). */
void rt_wrap_CC37A0(CPU *c, void (*orig)(CPU *)) {
    if (!g_rt_gfx.postfx || !g_rt_gfx.blur) {
        RETC(0u);
    }
    orig(c);
}

/* 0x00ECC280: DrawManager::DrawShadow (thiscall, ret 0).
 * Uses Square Enix's own [this + 0x870] shadow-enable gate so clean epilogue state always runs.
 */
void rt_wrap_ECC280(CPU *c, void (*orig)(CPU *)) {
    if (g_rt_gfx.shadows) {
        orig(c);
        return;
    }
    uint32_t self_va = c->r[1];
    if (!rt_mem_is_valid_ptr(self_va + 0x870u, 8u)) {
        orig(c);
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
