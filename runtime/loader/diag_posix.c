/* POSIX / Android signal crash handler & watchdog thread for ff13-recomp.
 *
 * Translates host fault addresses inside [MEM, MEM + 4 GiB) back to exact
 * 32-bit guest virtual addresses and dumps per-thread GPRs + 64-entry ICALL ring.
 */
#include "rt.h"

#ifndef _WIN32
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <android/log.h>
#endif

static volatile int g_in_crash = 0;

static void crash_signal_handler(int sig, siginfo_t *si, void *ucontext) {
    (void)ucontext;
    if (__atomic_exchange_n(&g_in_crash, 1, __ATOMIC_SEQ_CST)) {
        _exit(128 + sig);
    }

    uintptr_t addr = si ? (uintptr_t)si->si_addr : 0u;
    uintptr_t base = (uintptr_t)MEM;
    int in_guest = (MEM && addr >= base && addr < base + (uintptr_t)0x100000000ULL);
    uint32_t fault_va = in_guest ? (uint32_t)(addr - base) : 0u;

    const char *sig_name = "SIGNAL";
    switch (sig) {
    case SIGSEGV: sig_name = "SIGSEGV"; break;
    case SIGBUS:  sig_name = "SIGBUS";  break;
    case SIGILL:  sig_name = "SIGILL";  break;
    case SIGABRT: sig_name = "SIGABRT"; break;
    case SIGFPE:  sig_name = "SIGFPE";  break;
    default: break;
    }

    char reason[256];
    if (in_guest) {
        snprintf(reason, sizeof(reason), "%s (guest VA 0x%08X, host %p)", sig_name, fault_va, (void *)addr);
    } else {
        snprintf(reason, sizeof(reason), "%s (host %p)", sig_name, (void *)addr);
    }

#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_ERROR, "ff13", "[DIAG] CRASH: %s", reason);
#endif

    GuestThread *gt = rt_current_thread();
    rt_diag_dump_state(gt, reason, fault_va, in_guest);
    rt_diag_flush();
    rt_log_sync_to_master(1);
    _exit(128 + sig);
}

/* Removed from the history: rt_diag_install_crash_handler(). Taken over from another project, rewritten later. */

typedef struct {
    GuestThread *gt;
    int sec;
} WatchdogArgs;

static void *watchdog_proc(void *p) {
    WatchdogArgs *wa = (WatchdogArgs *)p;
    GuestThread *gt = wa->gt;
    int sec = wa->sec;
    free(wa);
    if (sec > 0) sleep((unsigned)sec);
    rt_log("[watchdog] timeout (%d s) reached; dumping main thread state and exiting.", sec);
    rt_diag_dump_state(gt, "TIMEOUT_WATCHDOG", 0u, 0);
    rt_diag_flush();
    _exit(2);
    return NULL;
}

void rt_start_watchdog_posix(GuestThread *gt, int sec) {
    WatchdogArgs *wa = (WatchdogArgs *)malloc(sizeof(WatchdogArgs));
    if (!wa) return;
    wa->gt = gt;
    wa->sec = sec;
    pthread_t th;
    if (pthread_create(&th, NULL, watchdog_proc, wa) == 0) {
        pthread_detach(th);
    } else {
        free(wa);
    }
}

#endif /* !_WIN32 */
