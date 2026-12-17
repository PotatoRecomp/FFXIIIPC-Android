/* bink2w32.dll clean skip stubs covering all 22 stdcall imports (Decision D4: M2-M4).
 *
 * Exact stdcall argument counts are verified directly from the @N byte suffixes in
 * ffxiiiimg.exe's import table.
 */
#include "rt.h"

#ifdef _WIN32
#include <mmsystem.h>
#endif

SHIM(BinkOpenXAudio2)         { LOG("[bink2] BinkOpenXAudio2 (stub)"); RET(1, 1); }
SHIM(BinkSetSoundSystem)      { LOG("[bink2] BinkSetSoundSystem (stub)"); RET(1, 2); }
SHIM(BinkSetSoundTrack)       { RET(0, 2); }
SHIM(BinkStartAsyncThread)    { RET(1, 2); }
SHIM(BinkRequestStopAsyncThread) { RET(1, 1); }
SHIM(BinkWaitStopAsyncThread) { RET(1, 1); }
SHIM(BinkSetIO)               { RET(0, 1); }
SHIM(BinkSetIOSize)           { RET(0, 1); }
SHIM(BinkSetMemory)           { RET(0, 2); }
SHIM(BinkSetSpeakerVolumes)   { RET(0, 5); }

SHIM(RADTimerRead) {
#ifdef _WIN32
    RET((uint32_t)timeGetTime(), 0);
#else
    RET(0, 0);
#endif
}

SHIM(BinkOpen) {
    const char *name = GSTR(ARG(0));
    LOG("[bink2] BinkOpen(\"%s\", flags=0x%X) -> NULL (D4 M2-M4 video skip stub)",
        name ? name : "<ptr>", ARG(1));
    RET(0, 2);
}

SHIM(BinkClose)                { RET(0, 1); }
SHIM(BinkNextFrame)            { RET(0, 1); }
SHIM(BinkPause)                { RET(0, 2); }
SHIM(BinkWait)                 { RET(0, 1); }
SHIM(BinkShouldSkip)           { RET(0, 1); }
SHIM(BinkGetRealtime)          { RET(0, 3); }
SHIM(BinkGetFrameBuffersInfo)  { RET(0, 2); }
SHIM(BinkRegisterFrameBuffers) { RET(0, 2); }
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
