/* WINMM.dll HLE implementation covering all 6 static imports of ffxiiiimg.exe.
 *
 * Implements reusable multimedia timer threads for timeSetEvent / timeKillEvent
 * (observed in FF13 boot: timeSetEvent(delay=1, cb=0x01001360, flags=TIME_PERIODIC))
 * on both Windows x64 (high-res waitable timer) and POSIX/Android ARM64 (pthread + nanosleep).
 */
#include "rt.h"
#include <string.h>

#ifdef _WIN32
#include <mmsystem.h>
#include <process.h>
#else
#include <pthread.h>
#include <time.h>
#endif

static uint32_t host_time_ms(void) {
#ifdef _WIN32
    return (uint32_t)timeGetTime();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull);
#endif
}

SHIM(timeGetTime) {
    RET(host_time_ms(), 0);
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

#define MAX_MM_TIMERS 16

typedef struct {
    volatile int active;
    uint32_t id;
    uint32_t delay_ms;
    uint32_t cb;
    uint32_t user;
    uint32_t flags;
#ifdef _WIN32
    HANDLE thread;
#else
    pthread_t thread;
    int has_thread;
#endif
} MmTimer;

static MmTimer g_timers[MAX_MM_TIMERS];
static rt_mutex_t g_timer_lock;
static int g_timer_lock_ready = 0;
static uint32_t g_next_timer_id = 1u;

static void ensure_timer_lock(void) {
    if (!g_timer_lock_ready) {
        rt_mutex_init(&g_timer_lock);
        g_timer_lock_ready = 1;
    }
}

#ifdef _WIN32
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002u
#endif

static unsigned __stdcall mm_timer_proc(void *param) {
    MmTimer *tm = (MmTimer *)param;
    GuestThread *gt = rt_thread_alloc(0x8000u + tm->id);
    if (!gt) return 0;
    rt_set_current_thread(gt);

    timeBeginPeriod(1);
    HANDLE htimer = CreateWaitableTimerExW(
        NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);

    uint32_t delay = tm->delay_ms ? tm->delay_ms : 1u;
    int periodic = (tm->flags & 1u /* TIME_PERIODIC */) != 0u;
    uint32_t cb_type = tm->flags & 0x30u;

    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)delay * 10000LL;

    while (tm->active) {
        if (htimer) {
            SetWaitableTimer(htimer, &due, 0, NULL, NULL, FALSE);
            WaitForSingleObject(htimer, INFINITE);
        } else {
            Sleep(delay);
        }
        if (!tm->active) break;
        if (cb_type == 0u /* TIME_CALLBACK_FUNCTION */ && tm->cb) {
            uint32_t args[5] = { tm->id, 0u, tm->user, 0u, 0u };
            rt_invoke(&gt->cpu, tm->cb, 5, args);
        } else if ((cb_type == 0x10u || cb_type == 0x20u) && tm->cb) {
            HANDLE *ev = (HANDLE *)h_get(tm->cb, H_EVENT);
            if (ev && *ev) SetEvent(*ev);
        }
        if (!periodic) break;
    }

    if (htimer) CloseHandle(htimer);
    timeEndPeriod(1);
    tm->active = 0;
    rt_set_current_thread(NULL);
    rt_thread_free(gt);
    return 0;
}
#else
static void *mm_timer_proc_posix(void *param) {
    MmTimer *tm = (MmTimer *)param;
    GuestThread *gt = rt_thread_alloc(0x8000u + tm->id);
    if (!gt) return NULL;
    rt_set_current_thread(gt);

    uint32_t delay = tm->delay_ms ? tm->delay_ms : 1u;
    int periodic = (tm->flags & 1u /* TIME_PERIODIC */) != 0u;
    uint32_t cb_type = tm->flags & 0x30u;

    uint64_t period_ns = (uint64_t)delay * 1000000ull;
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);

    while (tm->active) {
        next.tv_nsec += (long)(period_ns % 1000000000ull);
        next.tv_sec  += (time_t)(period_ns / 1000000000ull);
        if (next.tv_nsec >= 1000000000L) {
            next.tv_nsec -= 1000000000L;
            next.tv_sec  += 1;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        if (!tm->active) break;
        if (cb_type == 0u /* TIME_CALLBACK_FUNCTION */ && tm->cb) {
            uint32_t args[5] = { tm->id, 0u, tm->user, 0u, 0u };
            rt_invoke(&gt->cpu, tm->cb, 5, args);
        }
        if (!periodic) break;
    }

    tm->active = 0;
    rt_set_current_thread(NULL);
    rt_thread_free(gt);
    return NULL;
}
#endif

SHIM(timeSetEvent) {
    uint32_t delay = ARG(0), res = ARG(1), cb = ARG(2), user = ARG(3), fu = ARG(4);
    ensure_timer_lock();
    rt_mutex_lock(&g_timer_lock);
    MmTimer *slot = NULL;
    for (int i = 0; i < MAX_MM_TIMERS; ++i) {
        if (!g_timers[i].active) {
            slot = &g_timers[i];
            break;
        }
    }
    if (!slot) {
        rt_mutex_unlock(&g_timer_lock);
        LOG("[winmm] timeSetEvent failed: no free timer slots");
        RET(0u, 5);
    }
#ifdef _WIN32
    if (slot->thread) {
        CloseHandle(slot->thread);
        slot->thread = NULL;
    }
#endif
    uint32_t id = g_next_timer_id++;
    slot->id = id;
    slot->delay_ms = delay ? delay : 1u;
    slot->cb = cb;
    slot->user = user;
    slot->flags = fu;
    slot->active = 1;
#ifdef _WIN32
    slot->thread = (HANDLE)_beginthreadex(NULL, 0, mm_timer_proc, slot, 0, NULL);
    if (!slot->thread) {
        slot->active = 0;
        rt_mutex_unlock(&g_timer_lock);
        RET(0u, 5);
    }
#else
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 4u * 1024u * 1024u);
    int rc = pthread_create(&slot->thread, &attr, mm_timer_proc_posix, slot);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        slot->active = 0;
        rt_mutex_unlock(&g_timer_lock);
        RET(0u, 5);
    }
    pthread_detach(slot->thread);
    slot->has_thread = 1;
#endif
    rt_mutex_unlock(&g_timer_lock);
    LOG("[winmm] timeSetEvent(delay=%u res=%u cb=0x%08X user=0x%08X flags=0x%X) -> id=%u",
        delay, res, cb, user, fu, id);
    RET(id, 5);
}

SHIM(timeKillEvent) {
    uint32_t id = ARG(0);
    ensure_timer_lock();
    rt_mutex_lock(&g_timer_lock);
    for (int i = 0; i < MAX_MM_TIMERS; ++i) {
        if (g_timers[i].id == id && g_timers[i].active) {
            g_timers[i].active = 0;
            break;
        }
    }
    rt_mutex_unlock(&g_timer_lock);
    RET(0u /* TIMERR_NOERROR */, 1);
}

static const ShimDef g_winmm_shims[] = {
    { "WINMM.dll", "timeGetTime",     shim_timeGetTime },
    { "WINMM.dll", "timeBeginPeriod", shim_timeBeginPeriod },
    { "WINMM.dll", "timeEndPeriod",   shim_timeEndPeriod },
    { "WINMM.dll", "timeGetDevCaps",  shim_timeGetDevCaps },
    { "WINMM.dll", "timeSetEvent",    shim_timeSetEvent },
    { "WINMM.dll", "timeKillEvent",   shim_timeKillEvent },
    { NULL, NULL, NULL }
};

void rt_register_winmm(void) {
    rt_register_shims(g_winmm_shims);
}
