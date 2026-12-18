#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/* POSIX / Android signal crash handler & watchdog thread for ff13-recomp.
 *
 * Translates host fault addresses inside [MEM, MEM + 4 GiB) back to exact
 * 32-bit guest virtual addresses, dumps native host CPU context (thread name,
 * PC/LR/SP/GPRs, dladdr module+offset, and _Unwind_Backtrace frames) plus
 * per-thread guest GPRs & 64-entry ICALL ring, then re-raises the fatal signal
 * so Android debuggerd/tombstoned records REASON_CRASH_NATIVE & tombstones.
 */
#include "rt.h"

#ifndef _WIN32
#include <dlfcn.h>
#include <inttypes.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>
#include <unwind.h>

#ifdef __ANDROID__
#include <android/log.h>
#endif

static volatile int g_in_crash = 0;

static const char *path_basename(const char *p) {
    if (!p || !p[0]) return "(unknown)";
    const char *slash = strrchr(p, '/');
    return (slash && slash[1]) ? (slash + 1) : p;
}

static const char *sig_code_name(int sig, int code) {
    if (sig == SIGSEGV) {
        if (code == SEGV_MAPERR) return "SEGV_MAPERR";
        if (code == SEGV_ACCERR) return "SEGV_ACCERR";
    } else if (sig == SIGBUS) {
        if (code == BUS_ADRALN) return "BUS_ADRALN";
        if (code == BUS_ADRERR) return "BUS_ADRERR";
        if (code == BUS_OBJERR) return "BUS_OBJERR";
    } else if (sig == SIGILL) {
        if (code == ILL_ILLOPC) return "ILL_ILLOPC";
        if (code == ILL_ILLOPN) return "ILL_ILLOPN";
        if (code == ILL_ILLADR) return "ILL_ILLADR";
        if (code == ILL_PRVOPC) return "ILL_PRVOPC";
    } else if (sig == SIGFPE) {
        if (code == FPE_INTDIV) return "FPE_INTDIV";
        if (code == FPE_FLTDIV) return "FPE_FLTDIV";
    }
    return "UNKNOWN";
}

static void format_host_pc(uintptr_t pc, char *out, size_t out_sz) {
    if (!pc) {
        snprintf(out, out_sz, "0x0");
        return;
    }
    Dl_info dli;
    memset(&dli, 0, sizeof(dli));
    if (dladdr((void *)pc, &dli) != 0 && dli.dli_fname) {
        const char *mod = path_basename(dli.dli_fname);
        uintptr_t mod_off = pc - (uintptr_t)dli.dli_fbase;
        if (dli.dli_sname) {
            uintptr_t sym_off = pc - (uintptr_t)dli.dli_saddr;
            snprintf(out, out_sz, "0x%" PRIxPTR " (%s+0x%" PRIxPTR " | %s+0x%" PRIxPTR ")",
                     pc, mod, mod_off, dli.dli_sname, sym_off);
        } else {
            snprintf(out, out_sz, "0x%" PRIxPTR " (%s+0x%" PRIxPTR ")", pc, mod, mod_off);
        }
    } else {
        snprintf(out, out_sz, "0x%" PRIxPTR " (unmapped)", pc);
    }
}

typedef struct {
    uintptr_t frames[24];
    int count;
    int max_frames;
} UnwindState;

static _Unwind_Reason_Code unwind_cb(struct _Unwind_Context *ctx, void *arg) {
    UnwindState *st = (UnwindState *)arg;
    uintptr_t ip = _Unwind_GetIP(ctx);
    if (!ip) return _URC_END_OF_STACK;
    if (st->count < st->max_frames) {
        st->frames[st->count++] = ip;
        return _URC_NO_REASON;
    }
    return _URC_END_OF_STACK;
}

static void reraise_fatal_signal(int sig, long tid) {
    signal(sig, SIG_DFL);
    sigset_t unblock;
    sigemptyset(&unblock);
    sigaddset(&unblock, sig);
    sigprocmask(SIG_UNBLOCK, &unblock, NULL);
#ifdef SYS_tgkill
    syscall(SYS_tgkill, (long)getpid(), tid, sig);
#else
    (void)tid;
    raise(sig);
#endif
    _exit(128 + sig);
}

static void crash_signal_handler(int sig, siginfo_t *si, void *ucontext) {
    long tid =
#ifdef SYS_gettid
        (long)syscall(SYS_gettid);
#else
        (long)getpid();
#endif
    if (__atomic_exchange_n(&g_in_crash, 1, __ATOMIC_SEQ_CST)) {
        reraise_fatal_signal(sig, tid);
    }

    uintptr_t addr = si ? (uintptr_t)si->si_addr : 0u;
    int si_code = si ? si->si_code : 0;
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

    char tname[32];
    memset(tname, 0, sizeof(tname));
#ifdef PR_GET_NAME
    if (prctl(PR_GET_NAME, tname, 0, 0, 0) != 0 || !tname[0]) {
        snprintf(tname, sizeof(tname), "unknown");
    }
#else
    snprintf(tname, sizeof(tname), "unknown");
#endif

    char reason[256];
    if (in_guest) {
        snprintf(reason, sizeof(reason), "%s/%s (guest VA 0x%08X, host %p)",
                 sig_name, sig_code_name(sig, si_code), fault_va, (void *)addr);
    } else {
        snprintf(reason, sizeof(reason), "%s/%s (host %p)",
                 sig_name, sig_code_name(sig, si_code), (void *)addr);
    }

#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_ERROR, "ff13",
                        "[DIAG] CRASH: %s | pid=%d tid=%ld thread=%s",
                        reason, (int)getpid(), tid, tname);
#endif

    GuestThread *gt = rt_current_thread();
    rt_diag_dump_state(gt, reason, fault_va, in_guest);

    rt_log("[DIAG] Native thread: pid=%d tid=%ld name=\"%s\" guest_ctx=%s",
           (int)getpid(), tid, tname, gt ? "yes" : "no");

    if (ucontext) {
        const ucontext_t *uc = (const ucontext_t *)ucontext;
#if defined(__aarch64__)
        uintptr_t pc = (uintptr_t)uc->uc_mcontext.pc;
        uintptr_t lr = (uintptr_t)uc->uc_mcontext.regs[30];
        uintptr_t sp = (uintptr_t)uc->uc_mcontext.sp;
        uintptr_t fp = (uintptr_t)uc->uc_mcontext.regs[29];
        uint64_t pstate = (uint64_t)uc->uc_mcontext.pstate;
        char pc_desc[256], lr_desc[256];
        format_host_pc(pc, pc_desc, sizeof(pc_desc));
        format_host_pc(lr, lr_desc, sizeof(lr_desc));
        rt_log("[DIAG] ARM64 PC: %s", pc_desc);
        rt_log("[DIAG] ARM64 LR: %s", lr_desc);
        rt_log("[DIAG] ARM64 SP=0x%" PRIxPTR " FP=0x%" PRIxPTR " PSTATE=0x%" PRIx64,
               sp, fp, pstate);
        for (int r = 0; r < 28; r += 4) {
            rt_log("[DIAG]   X%02d=%016" PRIx64 " X%02d=%016" PRIx64 " X%02d=%016" PRIx64 " X%02d=%016" PRIx64,
                   r,     (uint64_t)uc->uc_mcontext.regs[r],
                   r + 1, (uint64_t)uc->uc_mcontext.regs[r + 1],
                   r + 2, (uint64_t)uc->uc_mcontext.regs[r + 2],
                   r + 3, (uint64_t)uc->uc_mcontext.regs[r + 3]);
        }
        rt_log("[DIAG]   X28=%016" PRIx64 " X29=%016" PRIx64 " X30=%016" PRIx64,
               (uint64_t)uc->uc_mcontext.regs[28],
               (uint64_t)uc->uc_mcontext.regs[29],
               (uint64_t)uc->uc_mcontext.regs[30]);
#elif defined(__x86_64__)
        uintptr_t pc = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
        uintptr_t sp = (uintptr_t)uc->uc_mcontext.gregs[REG_RSP];
        uintptr_t bp = (uintptr_t)uc->uc_mcontext.gregs[REG_RBP];
        char pc_desc[256];
        format_host_pc(pc, pc_desc, sizeof(pc_desc));
        rt_log("[DIAG] x64 RIP: %s", pc_desc);
        rt_log("[DIAG] x64 RSP=0x%" PRIxPTR " RBP=0x%" PRIxPTR, sp, bp);
#endif
    }

    /* Persist fault PC/LR/registers before unwinding in case the stack is corrupted. */
    rt_diag_flush();
    rt_log_sync_to_master(0);

    UnwindState uw;
    memset(&uw, 0, sizeof(uw));
    uw.max_frames = 24;
    _Unwind_Backtrace(unwind_cb, &uw);
    if (uw.count > 0) {
        rt_log("[DIAG] Native backtrace (%d frames):", uw.count);
        for (int i = 0; i < uw.count; ++i) {
            char fdesc[256];
            format_host_pc(uw.frames[i], fdesc, sizeof(fdesc));
            rt_log("[DIAG]   #%02d %s", i, fdesc);
        }
    }

    rt_diag_flush();
    rt_log_sync_to_master(1);

    /* Re-raise to default handler so Android debuggerd captures a real native tombstone. */
    reraise_fatal_signal(sig, tid);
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
