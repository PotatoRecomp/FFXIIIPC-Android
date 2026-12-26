/* What generated functions need on top of x86.h. Included by the generated C files only. */
#pragma once

#include "rt_table.h"
#include "../graphics/widescreen.h"

/* Code nobody wrote by hand: labels without a goto, flags without a reader, conditions in double parentheses. */
#pragma clang diagnostic ignored "-Wunused-label"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wunused-but-set-variable"
#pragma clang diagnostic ignored "-Wparentheses-equality"

/* Calls a guest address through a cache at the call site. */
void rt_call_ic(CPU *c, uint32_t target, const FnEntry **cache);

/* Guest registers live in locals and move to and from CPU around calls. tools/recomp/lift_opt.py replaces most uses
 * with the registers that matter there, so keep each of these one do-while statement. */
#define GUEST_REGISTERS(X) X(0, eax) X(1, ecx) X(2, edx) X(3, ebx) X(4, esp) X(5, ebp) X(6, esi) X(7, edi)
#define STORE_REGISTER(k, name) c->r[k] = name;
#define LOAD_REGISTER(k, name) name = c->r[k];
#define SPILL() do { GUEST_REGISTERS(STORE_REGISTER) } while (0)
#define RELOAD() do { GUEST_REGISTERS(LOAD_REGISTER) } while (0)

/* rep movsd, upwards. When dst lies inside the source range the instruction repeats the first bytes, which some code
 * uses as a fill; memmove would not. */
static inline void x86_rep_movsd(uint32_t count, uint32_t dst, uint32_t src) {
    const uint64_t bytes = (uint64_t)count * 4;
    const int fills = dst > src && dst < src + (uint32_t)bytes;
    if (!fills) {
        memmove(MEM + dst, MEM + src, bytes);
        return;
    }
    for (const uint32_t end = dst + (uint32_t)bytes; dst != end; dst += 4, src += 4) M32(dst) = M32(src);
}
#define rt_movsd x86_rep_movsd

/* A local copy of MEM: the compiler cannot prove that a guest store leaves the global alone. */
#define RT_MEM_LOCAL uint8_t *const rt_mem_ = MEM; (void)rt_mem_;
#ifdef FF13_USE_LOCAL_MEM
#undef GUEST_WINDOW
#define GUEST_WINDOW rt_mem_
#endif

/* Base register + displacement without the 32-bit wrap (tools/recomp/lift_opt.py), so the compiler can
 * use one load/store with an immediate offset. */
#define RT_EA(b, d) (GUEST_WINDOW + (uint64_t)(b) + (int64_t)(d))
#define M8_D(b, d)   (*(uint8_t *)RT_EA(b, d))
#define M16_D(b, d)  (*(u16u *)RT_EA(b, d))
#define M32_D(b, d)  (*(u32u *)RT_EA(b, d))
#define M64_D(b, d)  (*(u64u *)RT_EA(b, d))
#define MF32_D(b, d) (*(f32u *)RT_EA(b, d))
#define MF64_D(b, d) (*(f64u *)RT_EA(b, d))

/* Read-only data of the image, bit for bit (lift_opt.py, fold_constants). */
static inline float RT_F32(uint32_t v) { float f; memcpy(&f, &v, sizeof f); return f; }
static inline double RT_F64(uint64_t v) { double d; memcpy(&d, &v, sizeof d); return d; }
#define RT_X128(a, b, c_, d) ((Xmm){.u = {(a), (b), (c_), (d)}})

#ifdef FF13_ABI_CHECK
/* Check build: does the running game agree with what tools/recomp/abi_plan.py proved? */
void rt_abi_violation(CPU *c, uint32_t fn, uint32_t site, int reg, uint32_t want, uint32_t got);
static inline void rt_abi_post(CPU *c, const uint32_t *pre, uint32_t fn, uint32_t site, int n, uint32_t kept) {
    if (n >= 0 && c->r[4] != pre[4] + 4u + (uint32_t)n) rt_abi_violation(c, fn, site, 4, pre[4] + 4u + (uint32_t)n, c->r[4]);
    for (int k = 3; k < 8; k++)
        if (kept >> k & 1u && c->r[k] != pre[k]) rt_abi_violation(c, fn, site, k, pre[k], c->r[k]);
}
static inline void rt_abi_poison(Xmm *x) { x->u[0] = x->u[1] = x->u[2] = x->u[3] = 0x7FBADBADu; }
#define RT_ABI_PRE(c) memcpy(chk_, (c)->r, sizeof chk_)
#define RT_ABI_POST(c, fn, site, n, kept) rt_abi_post(c, chk_, fn, site, n, kept)
#define RT_ABI_SAME(c, fn, k, local) \
    do { if ((c)->r[k] != (uint32_t)(local)) rt_abi_violation(c, fn, 0, k, (uint32_t)(local), (c)->r[k]); } while (0)
#endif

#if defined(__aarch64__)
#define RT_PAUSE() __asm__ volatile("yield" ::: "memory")
#elif defined(_MSC_VER)
#include <intrin.h>
#define RT_PAUSE() do { _mm_pause(); _ReadWriteBarrier(); } while (0)
#else
#define RT_PAUSE() __asm__ volatile("pause" ::: "memory")
#endif

/* sfence, lfence, mfence. x86 needs them only for non-temporal stores, ARM64 for any order between threads. */
#if defined(__aarch64__)
#define ST_FENCE()   __asm__ volatile("dmb ishst" ::: "memory")
#define LD_FENCE()   __asm__ volatile("dmb ishld" ::: "memory")
#define FULL_FENCE() __asm__ volatile("dmb ish" ::: "memory")
#else
#define ST_FENCE()   ((void)0)
#define LD_FENCE()   ((void)0)
#define FULL_FENCE() ((void)0)
#endif

/* Memory another thread may see (TL load, TS store), as opposed to the stack (M8 ... M64). Both are plain accesses:
 * LOCK instructions emit sequentially consistent atomics and x86 pause emits RT_PAUSE(), which is what the game's own
 * synchronisation relies on. The names stay apart so that a stricter mapping remains possible. */
#define TL8(a)          M8(a)
#define TL16(a)         M16(a)
#define TL32(a)         M32(a)
#define TS8(a, v)       (M8(a) = (v))
#define TS16(a, v)      (M16(a) = (v))
#define TS32(a, v)      (M32(a) = (v))
#define TL8_D(b, d)     M8_D(b, d)
#define TL16_D(b, d)    M16_D(b, d)
#define TL32_D(b, d)    M32_D(b, d)
#define TS8_D(b, d, v)  (M8_D(b, d) = (v))
#define TS16_D(b, d, v) (M16_D(b, d) = (v))
#define TS32_D(b, d, v) (M32_D(b, d) = (v))
