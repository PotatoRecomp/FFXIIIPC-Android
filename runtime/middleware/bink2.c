/* bink2w32.dll runtime dispatcher for ff13-recomp (M5.4).
 *
 * When bink2w32.dll is present next to ffxiiiimg.exe and verified (rt_bink2_is_loaded()),
 * all 22 stdcall imports dispatch straight into the statically recompiled bink2w32.dll
 * functions at 0x04000000 (decoding real KB2i .win32.wmp video + XAudio2 audio natively).
 *
 * If bink2w32.dll is absent OR if BinkOpen() returns NULL because the 20 GB white_data/movie/
 * files are not copied onto Android, this layer seamlessly falls back to a verified 1-frame
 * neutral-black dummy handle (tagged with DUMMY_MAGIC) so Crystal Tools transitions cleanly
 * without hanging or crashing.
 */
#include "rt.h"
#include "bink2_iat.h"
#include <string.h>

#ifdef _WIN32
#include <mmsystem.h>
#else
#include <time.h>
#endif

#define DUMMY_BINK_MAGIC 0xB14ED00Du
#define DUMMY_MAGIC_OFF  0xF0u

#ifdef __ANDROID__
extern void ff13_lsfg_set_fmv_active(int active);
#endif

static volatile int      g_real_bink_active = 0;
static volatile int      g_dummy_bink_active = 0;
static volatile uint64_t g_bink_last_close_frame = 0;

int rt_bink2_is_playing(void) {
    return __atomic_load_n(&g_real_bink_active, __ATOMIC_ACQUIRE) > 0 ? 1 : 0;
}

int rt_bink2_is_dummy_active(void) {
    return __atomic_load_n(&g_dummy_bink_active, __ATOMIC_ACQUIRE) > 0 ? 1 : 0;
}

uint64_t rt_bink2_last_close_frame(void) {
    return __atomic_load_n(&g_bink_last_close_frame, __ATOMIC_ACQUIRE);
}

static int is_dummy_handle(uint32_t bink) {
    return bink && rt_mem_is_valid_ptr(bink, 256u) && M32(bink + DUMMY_MAGIC_OFF) == DUMMY_BINK_MAGIC;
}

static uint32_t make_dummy_handle(void) {
    uint32_t bink = gmalloc(256u);
    if (bink) {
        memset(MEM + bink, 0, 256u);
        M32(bink + 0x00u) = 16u; /* Width */
        M32(bink + 0x04u) = 16u; /* Height */
        M32(bink + 0x08u) = 2u;  /* Frames */
        M32(bink + 0x0Cu) = 1u;  /* FrameNum */
        M32(bink + 0x10u) = 1u;  /* LastFrameNum */
        M32(bink + 0x14u) = 30u; /* FrameRate */
        M32(bink + 0x18u) = 1u;  /* FrameRateDiv */
        M32(bink + DUMMY_MAGIC_OFF) = DUMMY_BINK_MAGIC;
    }
    return bink;
}

static uint32_t find_bink2_export(const char *name) {
    for (unsigned i = 0; i < g_bink2_export_count; ++i) {
        if (strcmp(g_bink2_exports[i].name, name) == 0) return g_bink2_exports[i].va;
    }
    return 0u;
}

/* Forward a guest stdcall directly to lifted bink2w32.dll (caller's return address & args are already on guest stack!). */
static inline int fwd_real_bink(CPU *c, const char *export_name) {
    if (!rt_bink2_is_loaded()) return 0;
    uint32_t va = find_bink2_export(export_name);
    if (!va) return 0;
    rt_call(c, va);
    return 1;
}

SHIM(BinkOpenXAudio2) {
    if (fwd_real_bink(c, "_BinkOpenXAudio2@4")) return;
    LOG("[bink2] BinkOpenXAudio2 (fallback stub)");
    RET(1, 1);
}
SHIM(BinkSetSoundSystem) {
    if (fwd_real_bink(c, "_BinkSetSoundSystem@8")) return;
    LOG("[bink2] BinkSetSoundSystem (fallback stub)");
    RET(1, 2);
}
SHIM(BinkSetSoundTrack)          { if (fwd_real_bink(c, "_BinkSetSoundTrack@8")) return; RET(0, 2); }
SHIM(BinkStartAsyncThread)       { if (fwd_real_bink(c, "_BinkStartAsyncThread@8")) return; RET(1, 2); }
SHIM(BinkRequestStopAsyncThread) { if (fwd_real_bink(c, "_BinkRequestStopAsyncThread@4")) return; RET(1, 1); }
SHIM(BinkWaitStopAsyncThread)    { if (fwd_real_bink(c, "_BinkWaitStopAsyncThread@4")) return; RET(1, 1); }
SHIM(BinkSetIO)                  { if (fwd_real_bink(c, "_BinkSetIO@4")) return; RET(0, 1); }
SHIM(BinkSetIOSize)              { if (fwd_real_bink(c, "_BinkSetIOSize@4")) return; RET(0, 1); }
SHIM(BinkSetMemory)              { if (fwd_real_bink(c, "_BinkSetMemory@8")) return; RET(0, 2); }

SHIM(BinkSetSpeakerVolumes) {
    if (!is_dummy_handle(ARG(0)) && fwd_real_bink(c, "_BinkSetSpeakerVolumes@20")) return;
    RET(0, 5);
}

SHIM(RADTimerRead) {
    if (fwd_real_bink(c, "_RADTimerRead@0")) return;
#ifdef _WIN32
    RET((uint32_t)timeGetTime(), 0);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    RET((uint32_t)((uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull), 0);
#endif
}

SHIM(BinkOpen) {
    uint32_t arg0 = ARG(0), arg1 = ARG(1);
    const char *name = GSTR(arg0);
    if (rt_bink2_is_loaded()) {
        uint32_t va = find_bink2_export("_BinkOpen@8");
        if (va) {
            uint32_t args[2] = { arg0, arg1 };
            uint32_t h = rt_invoke(c, va, 2, args);
            if (h) {
                __atomic_add_fetch(&g_real_bink_active, 1, __ATOMIC_ACQ_REL);
#ifdef __ANDROID__
                ff13_lsfg_set_fmv_active(1);
#endif
                LOG("[bink2] REAL BinkOpen(\"%s\", flags=0x%X) -> 0x%08X (%ux%u, %u frames)",
                    name ? name : "<ptr>", arg1, h, M32(h + 0u), M32(h + 4u), M32(h + 8u));
                RET(h, 2);
            }
            LOG("[bink2] REAL BinkOpen(\"%s\", flags=0x%X) returned NULL (movie absent?); falling back to 1-frame skip",
                name ? name : "<ptr>", arg1);
        }
    }
    uint32_t bink = make_dummy_handle();
    if (bink) {
        __atomic_add_fetch(&g_dummy_bink_active, 1, __ATOMIC_ACQ_REL);
    }
    LOG("[bink2] BinkOpen(\"%s\", flags=0x%X) -> dummy 1-frame skip handle 0x%08X",
        name ? name : "<ptr>", arg1, bink);
    RET(bink, 2);
}

SHIM(BinkClose) {
    uint32_t bink = ARG(0);
    if (!is_dummy_handle(bink) && fwd_real_bink(c, "_BinkClose@4")) {
        int left = __atomic_sub_fetch(&g_real_bink_active, 1, __ATOMIC_ACQ_REL);
        if (left < 0) {
            __atomic_store_n(&g_real_bink_active, 0, __ATOMIC_RELEASE);
            left = 0;
        }
        uint64_t close_fr = rt_d3d9_get_present_count();
        __atomic_store_n(&g_bink_last_close_frame, close_fr ? close_fr : 1ull, __ATOMIC_RELEASE);
#ifdef __ANDROID__
        if (left == 0) ff13_lsfg_set_fmv_active(0);
#endif
        LOG("[bink2] REAL BinkClose(0x%08X) (active=%d, frame=%llu)", bink, left, (unsigned long long)close_fr);
        return;
    }
    if (is_dummy_handle(bink)) {
        int left = __atomic_sub_fetch(&g_dummy_bink_active, 1, __ATOMIC_ACQ_REL);
        if (left < 0) __atomic_store_n(&g_dummy_bink_active, 0, __ATOMIC_RELEASE);
    }
    LOG("[bink2] BinkClose(0x%08X) (dummy)", bink);
    if (bink) gfree(bink);
    RET(0, 1);
}

SHIM(BinkNextFrame) {
    uint32_t bink = ARG(0);
    if (!is_dummy_handle(bink) && fwd_real_bink(c, "_BinkNextFrame@4")) return;
    if (rt_mem_is_valid_ptr(bink, 16u)) {
        uint32_t frames = M32(bink + 0x08u);
        uint32_t cur    = M32(bink + 0x0Cu);
        if (cur < frames) M32(bink + 0x0Cu) = cur + 1u;
    }
    RET(0, 1);
}

SHIM(BinkPause) {
    if (!is_dummy_handle(ARG(0)) && fwd_real_bink(c, "_BinkPause@8")) return;
    RET(0, 2);
}
SHIM(BinkWait) {
    if (!is_dummy_handle(ARG(0)) && fwd_real_bink(c, "_BinkWait@4")) return;
    RET(0, 1);
}
SHIM(BinkShouldSkip) {
    if (!is_dummy_handle(ARG(0)) && fwd_real_bink(c, "_BinkShouldSkip@4")) return;
    RET(0, 1);
}

SHIM(BinkGetRealtime) {
    if (!is_dummy_handle(ARG(0)) && fwd_real_bink(c, "_BinkGetRealtime@12")) return;
    uint32_t rt_va = ARG(1);
    if (rt_mem_is_valid_ptr(rt_va, 52u)) memset(MEM + rt_va, 0, 52u);
    RET(0, 3);
}

SHIM(BinkGetFrameBuffersInfo) {
    if (!is_dummy_handle(ARG(0)) && fwd_real_bink(c, "_BinkGetFrameBuffersInfo@8")) return;
    uint32_t info = ARG(1);
    if (rt_mem_is_valid_ptr(info, 24u)) {
        M32(info + 0x00u) = 2u;
        M32(info + 0x04u) = 16u;
        M32(info + 0x08u) = 16u;
        M32(info + 0x0Cu) = 8u;
        M32(info + 0x10u) = 8u;
        M32(info + 0x14u) = 0u;
    }
    RET(0, 2);
}

SHIM(BinkRegisterFrameBuffers) {
    if (!is_dummy_handle(ARG(0)) && fwd_real_bink(c, "_BinkRegisterFrameBuffers@8")) return;
    uint32_t info = ARG(1);
    if (rt_mem_is_valid_ptr(info, 0x18u + 2u * 0x30u)) {
        uint32_t n = M32(info + 0x00u);
        uint32_t yw = M32(info + 0x04u), yh = M32(info + 0x08u);
        uint32_t cw = M32(info + 0x0Cu), ch = M32(info + 0x10u);
        if (n > 2u) n = 2u;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t fr = info + 0x18u + i * 0x30u;
            uint32_t y_buf = M32(fr + 0x04u), y_pitch = M32(fr + 0x08u);
            uint32_t b_buf = M32(fr + 0x10u), b_pitch = M32(fr + 0x14u);
            uint32_t r_buf = M32(fr + 0x1Cu), r_pitch = M32(fr + 0x20u);
            if (y_buf && y_pitch >= yw && rt_mem_is_valid_ptr(y_buf, y_pitch * yh)) {
                for (uint32_t y = 0; y < yh; ++y) memset(MEM + y_buf + y * y_pitch, 0x10, yw);
            }
            if (b_buf && b_pitch >= cw && rt_mem_is_valid_ptr(b_buf, b_pitch * ch)) {
                for (uint32_t y = 0; y < ch; ++y) memset(MEM + b_buf + y * b_pitch, 0x80, cw);
            }
            if (r_buf && r_pitch >= cw && rt_mem_is_valid_ptr(r_buf, r_pitch * ch)) {
                for (uint32_t y = 0; y < ch; ++y) memset(MEM + r_buf + y * r_pitch, 0x80, cw);
            }
        }
    }
    RET(0, 2);
}

SHIM(BinkDoFrameAsync) {
    if (!is_dummy_handle(ARG(0)) && fwd_real_bink(c, "_BinkDoFrameAsync@12")) return;
    RET(1, 3);
}
SHIM(BinkDoFrameAsyncWait) {
    if (!is_dummy_handle(ARG(0)) && fwd_real_bink(c, "_BinkDoFrameAsyncWait@8")) return;
    RET(1, 2);
}

static const ShimDef g_bink2_shims[] = {
    { "bink2w32.dll", "_BinkOpenXAudio2@4",            shim_BinkOpenXAudio2 },
    { "bink2w32.dll", "_BinkSetSoundSystem@8",         shim_BinkSetSoundSystem },
    { "bink2w32.dll", "_BinkSetSoundTrack@8",          shim_BinkSetSoundTrack },
    { "bink2w32.dll", "_BinkStartAsyncThread@8",       shim_BinkStartAsyncThread },
    { "bink2w32.dll", "_RADTimerRead@0",               shim_RADTimerRead },
    { "bink2w32.dll", "_BinkGetRealtime@12",           shim_BinkGetRealtime },
    { "bink2w32.dll", "_BinkGetFrameBuffersInfo@8",    shim_BinkGetFrameBuffersInfo },
    { "bink2w32.dll", "_BinkNextFrame@4",              shim_BinkNextFrame },
    { "bink2w32.dll", "_BinkPause@8",                  shim_BinkPause },
    { "bink2w32.dll", "_BinkRegisterFrameBuffers@8",   shim_BinkRegisterFrameBuffers },
    { "bink2w32.dll", "_BinkDoFrameAsync@12",          shim_BinkDoFrameAsync },
    { "bink2w32.dll", "_BinkWait@4",                   shim_BinkWait },
    { "bink2w32.dll", "_BinkShouldSkip@4",             shim_BinkShouldSkip },
    { "bink2w32.dll", "_BinkDoFrameAsyncWait@8",       shim_BinkDoFrameAsyncWait },
    { "bink2w32.dll", "_BinkClose@4",                  shim_BinkClose },
    { "bink2w32.dll", "_BinkSetIO@4",                  shim_BinkSetIO },
    { "bink2w32.dll", "_BinkSetIOSize@4",              shim_BinkSetIOSize },
    { "bink2w32.dll", "_BinkWaitStopAsyncThread@4",    shim_BinkWaitStopAsyncThread },
    { "bink2w32.dll", "_BinkOpen@8",                   shim_BinkOpen },
    { "bink2w32.dll", "_BinkSetSpeakerVolumes@20",     shim_BinkSetSpeakerVolumes },
    { "bink2w32.dll", "_BinkRequestStopAsyncThread@4", shim_BinkRequestStopAsyncThread },
    { "bink2w32.dll", "_BinkSetMemory@8",              shim_BinkSetMemory },
    { NULL, NULL, NULL }
};

void rt_register_bink2(void) {
    rt_register_shims(g_bink2_shims);
}
