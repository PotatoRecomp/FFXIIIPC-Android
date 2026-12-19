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
#include <errno.h>
#include <fcntl.h>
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
static int g_handlers_installed = 0;
static struct sigaction g_prev_sa[NSIG];
static unsigned char g_has_prev_sa[NSIG];
static int g_probe_pipe[2] = { -1, -1 };

/* Async-signal-safe readable memory probe using kernel copy_from_user via a
 * pre-created non-blocking pipe. Returns 1 if [addr, addr + len) is readable. */
static int safe_read_mem(uintptr_t addr, void *dst, size_t len) {
    if (!addr || !dst || len == 0 || len > 64) return 0;
    if (g_probe_pipe[0] < 0 || g_probe_pipe[1] < 0) return 0;

    /* Drain any stale bytes before probing. */
    unsigned char drain[64];
    while (read(g_probe_pipe[0], drain, sizeof(drain)) > 0) {}

    ssize_t w = write(g_probe_pipe[1], (const void *)addr, len);
    if (w != (ssize_t)len) {
        if (w > 0) {
            while (read(g_probe_pipe[0], drain, sizeof(drain)) > 0) {}
        }
        return 0;
    }

    size_t got = 0;
    unsigned char *out = (unsigned char *)dst;
    while (got < len) {
        ssize_t r = read(g_probe_pipe[0], out + got, len - got);
        if (r <= 0) return 0;
        got += (size_t)r;
    }
    return 1;
}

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

static void crash_signal_handler(int sig, siginfo_t *si, void *ucontext);

static void restore_prev_handler(int sig, int force_default) {
    if (!force_default && sig > 0 && sig < NSIG && g_has_prev_sa[sig]) {
        int is_ours = ((g_prev_sa[sig].sa_flags & SA_SIGINFO) &&
                       g_prev_sa[sig].sa_sigaction == crash_signal_handler);
        int is_ign  = (!(g_prev_sa[sig].sa_flags & SA_SIGINFO) &&
                       g_prev_sa[sig].sa_handler == SIG_IGN);
        if (!is_ours && !is_ign) {
            sigaction(sig, &g_prev_sa[sig], NULL);
            return;
        }
    }
    signal(sig, SIG_DFL);
}

static void reraise_fatal_signal(int sig, long tid, int force_default) {
    restore_prev_handler(sig, force_default);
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

#if defined(__aarch64__)
static uintptr_t strip_arm64_pac(uintptr_t ptr) {
    /* Strip upper pointer-authentication tag bits if non-canonical user VA. */
    if ((ptr >> 48) != 0) {
        uintptr_t stripped = ptr & (uintptr_t)0x0000FFFFFFFFFFFFULL;
        if (stripped >= 0x10000u) return stripped;
    }
    return ptr;
}

static void log_arm64_fp_backtrace(uintptr_t pc, uintptr_t lr, uintptr_t sp, uintptr_t fp) {
    uintptr_t frames[28];
    int count = 0;

    if (pc) frames[count++] = strip_arm64_pac(pc);
    uintptr_t clean_lr = strip_arm64_pac(lr);
    if (clean_lr && clean_lr != pc && count < 28) {
        frames[count++] = clean_lr;
    }

    uintptr_t cur_fp = fp;
    uintptr_t stack_lo = (sp > 0x10000u) ? (sp - 0x10000u) : 0u;
    uintptr_t stack_hi = sp + ((uintptr_t)8u << 20);
    for (int step = 0; step < 32 && count < 28; ++step) {
        if (cur_fp < 0x10000u || (cur_fp & 0x7u) != 0) break;
        if (cur_fp < stack_lo || cur_fp >= stack_hi) break;

        uint64_t pair[2] = { 0, 0 };
        if (!safe_read_mem(cur_fp, pair, sizeof(pair))) break;

        uintptr_t next_fp  = (uintptr_t)pair[0];
        uintptr_t saved_lr = strip_arm64_pac((uintptr_t)pair[1]);
        if (saved_lr >= 0x10000u) {
            /* Avoid duplicating immediate LR if prologue already saved it. */
            if (count == 0 || frames[count - 1] != saved_lr) {
                frames[count++] = saved_lr;
            }
        }
        if (next_fp <= cur_fp || (next_fp - cur_fp) > ((uintptr_t)1u << 20)) break;
        cur_fp = next_fp;
    }

    if (count > 0) {
        rt_log("[DIAG] ARM64 FP backtrace (%d frames):", count);
        for (int i = 0; i < count; ++i) {
            char fdesc[256];
            format_host_pc(frames[i], fdesc, sizeof(fdesc));
            rt_log("[DIAG]   #%02d %s", i, fdesc);
        }
    }
}
#endif

static void crash_signal_handler(int sig, siginfo_t *si, void *ucontext) {
    long tid =
#ifdef SYS_gettid
        (long)syscall(SYS_gettid);
#else
        (long)getpid();
#endif
    int depth = __atomic_fetch_add(&g_in_crash, 1, __ATOMIC_SEQ_CST);
    if (depth > 0) {
        reraise_fatal_signal(sig, tid, depth >= 2);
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

#if defined(__aarch64__)
    if (ucontext) {
        const ucontext_t *uc = (const ucontext_t *)ucontext;
        log_arm64_fp_backtrace((uintptr_t)uc->uc_mcontext.pc,
                               (uintptr_t)uc->uc_mcontext.regs[30],
                               (uintptr_t)uc->uc_mcontext.sp,
                               (uintptr_t)uc->uc_mcontext.regs[29]);
        rt_diag_flush();
        rt_log_sync_to_master(1);
    }
#endif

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

    /* Chain to the previous signal handler (Android debuggerd_signal_handler)
     * so tombstoned records REASON_CRASH_NATIVE + last_crash_tombstone.pb.
     * For synchronous hardware faults (si_code > 0), restoring the previous
     * handler and returning re-executes the faulting instruction with the
     * exact original PC/LR/registers intact. */
    int is_sync_fault = (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE)
                        && (si != NULL && si->si_code > 0);
    if (is_sync_fault) {
        restore_prev_handler(sig, 0);
        return;
    }
    reraise_fatal_signal(sig, tid, 0);
}

static void install_one_signal(int sig, const struct sigaction *sa) {
    if (sig <= 0 || sig >= NSIG) return;
    if (sigaction(sig, sa, &g_prev_sa[sig]) == 0) {
        g_has_prev_sa[sig] = 1;
    }
}

void rt_diag_install_crash_handler(void) {
    if (g_handlers_installed) return;
    g_handlers_installed = 1;

    if (g_probe_pipe[0] < 0 && pipe(g_probe_pipe) == 0) {
        for (int i = 0; i < 2; ++i) {
            int fl = fcntl(g_probe_pipe[i], F_GETFL, 0);
            if (fl >= 0) fcntl(g_probe_pipe[i], F_SETFL, fl | O_NONBLOCK);
            int fdfl = fcntl(g_probe_pipe[i], F_GETFD, 0);
            if (fdfl >= 0) fcntl(g_probe_pipe[i], F_SETFD, fdfl | FD_CLOEXEC);
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crash_signal_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    install_one_signal(SIGSEGV, &sa);
    install_one_signal(SIGBUS,  &sa);
    install_one_signal(SIGILL,  &sa);
    install_one_signal(SIGABRT, &sa);
    install_one_signal(SIGFPE,  &sa);
}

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
