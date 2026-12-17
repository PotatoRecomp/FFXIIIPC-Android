/* WINMM.dll HLE implementation covering all 6 static imports of ffxiiiimg.exe. */
#include "rt.h"

#ifdef _WIN32
#include <mmsystem.h>
#endif

SHIM(timeGetTime) {
#ifdef _WIN32
    RET((uint32_t)timeGetTime(), 0);
#else
    RET(0, 0);
#endif
}

SHIM(timeBeginPeriod) {
#ifdef _WIN32
    RET((uint32_t)timeBeginPeriod(ARG(0)), 1);
#else
    RET(0, 1);
#endif
}

SHIM(timeEndPeriod) {
#ifdef _WIN32
    RET((uint32_t)timeEndPeriod(ARG(0)), 1);
#else
    RET(0, 1);
#endif
}

SHIM(timeGetDevCaps) {
    uint32_t ptc = ARG(0);
    if (ptc) {
        M32(ptc + 0u) = 1u;       /* wPeriodMin = 1 ms */
        M32(ptc + 4u) = 1000000u; /* wPeriodMax */
    }
    RET(0u /* TIMERR_NOERROR */, 2);
}

static uint32_t g_next_timer_id = 1u;

SHIM(timeSetEvent) {
    uint32_t delay = ARG(0), res = ARG(1), cb = ARG(2), user = ARG(3), fu = ARG(4);
    uint32_t id = g_next_timer_id++;
    LOG("[winmm] timeSetEvent(delay=%u res=%u cb=0x%08X user=0x%08X flags=0x%X) -> id=%u (M2 stub)",
        delay, res, cb, user, fu, id);
    RET(id, 5);
}

SHIM(timeKillEvent) {
    RET(0u /* TIMERR_NOERROR */, 1);
}

#define WMM(name) { "WINMM.dll", #name, shim_##name }

static const ShimDef g_winmm_shims[] = {
    WMM(timeEndPeriod),
    WMM(timeKillEvent),
    WMM(timeSetEvent),
    WMM(timeBeginPeriod),
    WMM(timeGetTime),
    WMM(timeGetDevCaps),
    { NULL, NULL, NULL }
};

void rt_register_winmm(void) {
    rt_register_shims(g_winmm_shims);
}
