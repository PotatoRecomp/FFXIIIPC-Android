/* bink2w32.dll clean 1-frame skip shims covering all 22 stdcall imports (Decision D4: M2-M4).
 *
 * Exact stdcall argument counts are verified from the @N byte suffixes in ffxiiiimg.exe's IAT.
 * BINK and BINKFRAMEBUFFERS field offsets are verified from ffxiiiimg.exe:
 *   - 0x010081FE: BinkOpen() caller
 *   - 0x01009180: BinkGetFrameBuffersInfo() consumer (+0x00 TotalFrames, +0x04/+0x08 YA W/H, +0x0C/+0x10 cRcB W/H, +0x14 FrameNum)
 *   - 0x0100A1CC: BinkGetRealtime() consumer (checks ReadBufferSize == ReadBufferUsed)
 *   - 0x0100A4B4: completion check (bink->Frames [+0x08] == bink->FrameNum [+0x0C])
 *
 * Returning a valid 1-frame dummy BINK struct lets Crystal Tools's movie player transition
 * cleanly through Opened -> Ready -> Playing -> Finished for both attract movies ("LMV")
 * and story FMVs ("OPN", etc.), avoiding deadlocks in story event sequencers.
 */
#include "rt.h"
#include <string.h>

#ifdef _WIN32
#include <mmsystem.h>
#else
#include <time.h>
#endif

SHIM(BinkOpenXAudio2)            { LOG("[bink2] BinkOpenXAudio2 (stub)"); RET(1, 1); }
SHIM(BinkSetSoundSystem)         { LOG("[bink2] BinkSetSoundSystem (stub)"); RET(1, 2); }
SHIM(BinkSetSoundTrack)          { RET(0, 2); }
SHIM(BinkStartAsyncThread)       { RET(1, 2); }
SHIM(BinkRequestStopAsyncThread) { RET(1, 1); }
SHIM(BinkWaitStopAsyncThread)    { RET(1, 1); }
SHIM(BinkSetIO)                  { RET(0, 1); }
SHIM(BinkSetIOSize)              { RET(0, 1); }
SHIM(BinkSetMemory)              { RET(0, 2); }
SHIM(BinkSetSpeakerVolumes)      { RET(0, 5); }

SHIM(RADTimerRead) {
#ifdef _WIN32
    RET((uint32_t)timeGetTime(), 0);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    RET((uint32_t)((uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull), 0);
#endif
}

SHIM(BinkOpen) {
    const char *name = GSTR(ARG(0));
    uint32_t bink = gmalloc(256u);
    if (bink) {
        memset(MEM + bink, 0, 256u);
        M32(bink + 0x00u) = 16u; /* Width */
        M32(bink + 0x04u) = 16u; /* Height */
        M32(bink + 0x08u) = 2u;  /* Frames (2 so initial prepare advances FrameNum 1 -> 2 = done) */
        M32(bink + 0x0Cu) = 1u;  /* FrameNum */
        M32(bink + 0x10u) = 1u;  /* LastFrameNum */
        M32(bink + 0x14u) = 30u; /* FrameRate */
        M32(bink + 0x18u) = 1u;  /* FrameRateDiv */
    }
    LOG("[bink2] BinkOpen(\"%s\", flags=0x%X) -> dummy 1-frame skip handle 0x%08X (D4)",
        name ? name : "<ptr>", ARG(1), bink);
    RET(bink, 2);
}

SHIM(BinkClose) {
    uint32_t bink = ARG(0);
    LOG("[bink2] BinkClose(0x%08X)", bink);
    if (bink) gfree(bink);
    RET(0, 1);
}

SHIM(BinkNextFrame) {
    uint32_t bink = ARG(0);
    if (rt_mem_is_valid_ptr(bink, 16u)) {
        uint32_t frames = M32(bink + 0x08u);
        uint32_t cur    = M32(bink + 0x0Cu);
        if (cur < frames) M32(bink + 0x0Cu) = cur + 1u;
        static uint32_t s_nf = 0;
        if (++s_nf <= 10u) {
            LOG("[bink2] BinkNextFrame(0x%08X) %u -> %u / %u", bink, cur, M32(bink + 0x0Cu), frames);
        }
    }
    RET(0, 1);
}

SHIM(BinkPause) {
    static uint32_t s_p = 0;
    if (++s_p <= 10u) LOG("[bink2] BinkPause(0x%08X, pause=%u)", ARG(0), ARG(1));
    RET(0, 2);
}
SHIM(BinkWait)                 { RET(0, 1); }
SHIM(BinkShouldSkip)           { RET(0, 1); }

SHIM(BinkGetRealtime) {
    uint32_t rt_va = ARG(1);
    if (rt_mem_is_valid_ptr(rt_va, 52u)) {
        memset(MEM + rt_va, 0, 52u); /* ReadBufferSize == ReadBufferUsed -> ready immediately */
    }
    RET(0, 3);
}

SHIM(BinkGetFrameBuffersInfo) {
    uint32_t info = ARG(1);
    if (rt_mem_is_valid_ptr(info, 24u)) {
        M32(info + 0x00u) = 2u;  /* TotalFrames (double-buffered; verified at 0x01009D2D) */
        M32(info + 0x04u) = 16u; /* YABufferWidth */
        M32(info + 0x08u) = 16u; /* YABufferHeight */
        M32(info + 0x0Cu) = 8u;  /* cRcBBufferWidth */
        M32(info + 0x10u) = 8u;  /* cRcBBufferHeight */
        M32(info + 0x14u) = 0u;  /* FrameNum */
    }
    RET(0, 2);
}

SHIM(BinkRegisterFrameBuffers) {
    /* Fill locked Y/cB/cR planes with neutral black (Y=0x10, Cb=0x80, Cr=0x80)
     * using exact offsets verified at 0x01009E01..0x01009E44 in ffxiiiimg.exe. */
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
SHIM(BinkDoFrameAsync)         { RET(1, 3); }
SHIM(BinkDoFrameAsyncWait)     { RET(1, 2); }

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
