/* Indirect call/jump dispatch, thunk registry, thread/TIB management,
 * and bring-up diagnostics (64-entry ICALL ring buffer, --firsthit, --calltrace).
 */
#include "rt.h"
#include "rt_mods_code.h"
#include "rt_table.h"
#include "bink2_iat.h"
#include <ctype.h>
#include <stdarg.h>
#include <string.h>

#ifdef _WIN32
#define strcasecmp _stricmp
#else
#include <errno.h>
#include <fcntl.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <android/log.h>
#endif

int rt_cond_wait_ms(rt_cond_t *cv, rt_mutex_t *m, uint32_t ms) {
    if (ms == 0xFFFFFFFFu) {
        return pthread_cond_wait(cv, m) == 0 ? 1 : 0;
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)(ms / 1000u);
    ts.tv_nsec += (long)(ms % 1000u) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    int r = pthread_cond_timedwait(cv, m, &ts);
    return (r == 0 || r == ETIMEDOUT) ? 1 : 0;
}
#endif

/* ---- Logging ---- */
RtConfig g_rt_cfg;
FILE *g_log_file = NULL;
static rt_mutex_t g_log_lock;
static int g_log_lock_ready = 0;
static char g_master_log_path[1024];
static char g_session_marker[128];
static char g_session_end_marker[128];

static void ensure_log_lock(void) {
    if (!g_log_lock_ready) {
        rt_mutex_init(&g_log_lock);
        g_log_lock_ready = 1;
    }
}

void rt_log_set_master_path(const char *master_path, const char *session_label) {
    ensure_log_lock();
    rt_mutex_lock(&g_log_lock);
    if (master_path && master_path[0]) {
        snprintf(g_master_log_path, sizeof(g_master_log_path), "%s", master_path);
    } else {
        g_master_log_path[0] = '\0';
    }
#ifndef _WIN32
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm_now;
    localtime_r(&ts.tv_sec, &tm_now);
    char stamp[32];
    strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm_now);
    unsigned pid = (unsigned)getpid();
    const char *lbl = (session_label && session_label[0]) ? session_label : "GAME";
    snprintf(g_session_marker, sizeof(g_session_marker),
             "==== [%s] SESSION #%u-%lld — %s ====",
             stamp, pid, (long long)ts.tv_sec, lbl);
    snprintf(g_session_end_marker, sizeof(g_session_end_marker),
             "==== END SESSION #%u-%lld ====",
             pid, (long long)ts.tv_sec);
#else
    (void)session_label;
    g_session_marker[0] = '\0';
    g_session_end_marker[0] = '\0';
#endif
    rt_mutex_unlock(&g_log_lock);
}

#ifndef _WIN32
/* Prepend current session log to the TOP of master log (newest-first, capped at 2 MiB).
 * Replaces any prior live snapshot of the same session marker to prevent duplication. */
static void sync_session_to_master_unlocked(int finalize_session) {
    if (!g_master_log_path[0] || !g_rt_cfg.log_path[0]) return;
    if (g_log_file) fflush(g_log_file);

    FILE *sf = fopen(g_rt_cfg.log_path, "rb");
    if (!sf) return;
    fseek(sf, 0, SEEK_END);
    long ssz = ftell(sf);
    if (ssz <= 0) {
        fclose(sf);
        if (finalize_session) remove(g_rt_cfg.log_path);
        return;
    }
    if (ssz > 1024L * 1024L) ssz = 1024L * 1024L;
    fseek(sf, 0, SEEK_SET);
    char *sbuf = (char *)malloc((size_t)ssz + 1u);
    if (!sbuf) { fclose(sf); return; }
    size_t sread = fread(sbuf, 1, (size_t)ssz, sf);
    fclose(sf);
    sbuf[sread] = '\0';

    /* Read existing master log (up to 2 MiB) and strip previous snapshot of this same session. */
    const size_t kMaxMaster = 2u * 1024u * 1024u;
    char *old_buf = NULL;
    size_t old_len = 0;
    size_t old_skip = 0;
    FILE *mf = fopen(g_master_log_path, "rb");
    if (mf) {
        fseek(mf, 0, SEEK_END);
        long msz = ftell(mf);
        if (msz > 0) {
            size_t to_read = (size_t)msz > kMaxMaster ? kMaxMaster : (size_t)msz;
            fseek(mf, 0, SEEK_SET);
            old_buf = (char *)malloc(to_read + 1u);
            if (old_buf) {
                old_len = fread(old_buf, 1, to_read, mf);
                old_buf[old_len] = '\0';
                if (g_session_marker[0] && g_session_end_marker[0] &&
                    strncmp(old_buf, g_session_marker, strlen(g_session_marker)) == 0) {
                    char *endp = strstr(old_buf, g_session_end_marker);
                    if (endp) {
                        endp += strlen(g_session_end_marker);
                        while (*endp == '\r' || *endp == '\n') ++endp;
                        old_skip = (size_t)(endp - old_buf);
                    }
                }
            }
        }
        fclose(mf);
    }

    char tmp_path[1100];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", g_master_log_path);
    FILE *out = fopen(tmp_path, "wb");
    if (out) {
        size_t written = 0;
        if (g_session_marker[0]) {
            written += (size_t)fprintf(out, "%s\n", g_session_marker);
        }
        written += fwrite(sbuf, 1, sread, out);
        if (sread > 0 && sbuf[sread - 1] != '\n') {
            fputc('\n', out);
            written++;
        }
        if (g_session_end_marker[0]) {
            written += (size_t)fprintf(out, "%s\n\n", g_session_end_marker);
        }
        if (old_buf && old_len > old_skip && written < kMaxMaster) {
            size_t rem = old_len - old_skip;
            if (written + rem > kMaxMaster) rem = kMaxMaster - written;
            fwrite(old_buf + old_skip, 1, rem, out);
        }
        fflush(out);
        fclose(out);
        rename(tmp_path, g_master_log_path);
    }

    free(old_buf);
    free(sbuf);
    if (finalize_session) {
        if (g_log_file) {
            fclose(g_log_file);
            g_log_file = NULL;
        }
        remove(g_rt_cfg.log_path);
    }
}
#endif

void rt_log_sync_to_master(int finalize_session) {
#ifndef _WIN32
    ensure_log_lock();
    rt_mutex_lock(&g_log_lock);
    sync_session_to_master_unlocked(finalize_session);
    rt_mutex_unlock(&g_log_lock);
#else
    (void)finalize_session;
#endif
}

void rt_log(const char *fmt, ...) {
    ensure_log_lock();
    rt_mutex_lock(&g_log_lock);
    va_list ap;
#ifdef __ANDROID__
    va_start(ap, fmt);
    __android_log_vprint(ANDROID_LOG_INFO, "ff13", fmt, ap);
    va_end(ap);
#endif
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);

    if (g_log_file) {
#ifdef __ANDROID__
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        struct tm tm_now;
        localtime_r(&ts.tv_sec, &tm_now);
        fprintf(g_log_file, "[%04d-%02d-%02d %02d:%02d:%02d.%03ld] ",
                tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
                tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec, ts.tv_nsec / 1000000L);
#endif
        va_start(ap, fmt);
        vfprintf(g_log_file, fmt, ap);
        fputc('\n', g_log_file);
        va_end(ap);
    }
    rt_mutex_unlock(&g_log_lock);
}

void rt_log_flush(void) {
    fflush(stderr);
    if (g_log_file) fflush(g_log_file);
}

/* ---- Diagnostics: --calltrace and --firsthit ---- */
static FILE *g_calltrace_file = NULL;
static char *g_calltrace_buf = NULL;
static uint8_t *g_firsthit_bits = NULL;
static uint32_t g_firsthit_lo = 0;
static uint32_t g_firsthit_hi = 0;

void rt_diag_init(void) {
    ensure_log_lock();
    if (g_rt_cfg.log_path[0]) {
        g_log_file = fopen(g_rt_cfg.log_path, "wb");
        if (!g_log_file) {
            fprintf(stderr, "[diag] warning: could not open log file %s\n", g_rt_cfg.log_path);
        }
    }
    if (g_rt_cfg.calltrace_path[0]) {
        g_calltrace_file = fopen(g_rt_cfg.calltrace_path, "wb");
        if (g_calltrace_file) {
            g_calltrace_buf = (char *)malloc(4u * 1024u * 1024u);
            if (g_calltrace_buf) {
                setvbuf(g_calltrace_file, g_calltrace_buf, _IOFBF, 4u * 1024u * 1024u);
            }
            LOG("[diag] --calltrace active -> %s (4 MiB buffered)", g_rt_cfg.calltrace_path);
        } else {
            LOG("[diag] warning: failed to open --calltrace file %s", g_rt_cfg.calltrace_path);
        }
    }
    if (g_rt_cfg.firsthit_hi > g_rt_cfg.firsthit_lo) {
        g_firsthit_lo = g_rt_cfg.firsthit_lo;
        g_firsthit_hi = g_rt_cfg.firsthit_hi;
        uint32_t span = g_firsthit_hi - g_firsthit_lo;
        uint32_t bytes = (span + 7u) / 8u;
        g_firsthit_bits = (uint8_t *)calloc(1, bytes);
        LOG("[diag] --firsthit active for [0x%08X, 0x%08X)", g_firsthit_lo, g_firsthit_hi);
    }
}

void rt_diag_flush(void) {
    rt_log_flush();
    if (g_calltrace_file) fflush(g_calltrace_file);
}

static inline void diag_note_call(GuestThread *gt, uint32_t target, uint32_t caller_ret, const char *thunk_name) {
    if (gt) {
        uint32_t idx = gt->icall_head & (ICALL_RING_SIZE - 1u);
        gt->icall_ring[idx].target = target;
        gt->icall_ring[idx].caller_ret = caller_ret;
        gt->icall_ring[idx].seq = ++gt->icall_seq;
        gt->icall_ring[idx].thunk_name = thunk_name;
        gt->icall_head++;
        if (thunk_name) {
            gt->last_import = thunk_name;
            gt->last_import_ret = caller_ret;
        }
    }
    if (g_calltrace_file) {
        uint32_t tid = gt ? gt->guest_tid : 0u;
        if (thunk_name) {
            fprintf(g_calltrace_file, "T%u %08X -> %08X (%s)\n", tid, caller_ret, target, thunk_name);
        } else {
            fprintf(g_calltrace_file, "T%u %08X -> %08X\n", tid, caller_ret, target);
        }
    }
    if (g_firsthit_bits && target >= g_firsthit_lo && target < g_firsthit_hi) {
        uint32_t off = target - g_firsthit_lo;
        uint8_t mask = (uint8_t)(1u << (off & 7u));
        if (!(g_firsthit_bits[off >> 3] & mask)) {
            g_firsthit_bits[off >> 3] |= mask;
            LOG("[firsthit] T%u 0x%08X (from 0x%08X)", gt ? gt->guest_tid : 0u, target, caller_ret);
        }
    }
}

/* ---- Thread & TEB management ---- */
static rt_mutex_t g_thread_lock;
static int g_thread_lock_ready = 0;
static GuestThread g_threads[GUEST_MAX_THREADS];
static _Thread_local GuestThread *t_current_thread = NULL;

GuestThread *rt_current_thread(void) {
    return t_current_thread;
}

void rt_set_current_thread(GuestThread *gt) {
    t_current_thread = gt;
}

GuestThread *rt_thread_alloc(uint32_t guest_tid) {
    if (!g_thread_lock_ready) {
        rt_mutex_init(&g_thread_lock);
        g_thread_lock_ready = 1;
    }
    rt_mutex_lock(&g_thread_lock);
    int slot = -1;
    for (uint32_t i = 0; i < GUEST_MAX_THREADS; ++i) {
        if (!g_threads[i].active) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        rt_mutex_unlock(&g_thread_lock);
        rt_fatal("exceeded maximum guest thread slots (%u)", GUEST_MAX_THREADS);
    }

    GuestThread *gt = &g_threads[slot];
    memset(gt, 0, sizeof(*gt));
    gt->active = 1;
    gt->slot = (uint32_t)slot;
    gt->guest_tid = guest_tid;

    /* Commit stack (leave bottom GUEST_STACK_GUARD uncommitted as overflow trap). */
    uint32_t sbase = GUEST_STACK_BASE + (uint32_t)slot * GUEST_STACK_SIZE;
    uint32_t usable_base = sbase + GUEST_STACK_GUARD;
    uint32_t usable_size = GUEST_STACK_SIZE - GUEST_STACK_GUARD;
    if (!rt_mem_commit(usable_base, usable_size)) {
        rt_mutex_unlock(&g_thread_lock);
        rt_fatal("failed to commit guest stack for thread slot %d", slot);
    }
    gt->stack_base = usable_base;
    gt->stack_top = sbase + GUEST_STACK_SIZE - 0x100u;

    /* Commit 16 KiB per-thread TEB + static TLS block. */
    uint32_t teb = GUEST_TEB_BASE + (uint32_t)slot * GUEST_TEB_STRIDE;
    if (!rt_mem_commit(teb, GUEST_TEB_STRIDE)) {
        rt_mutex_unlock(&g_thread_lock);
        rt_fatal("failed to commit guest TEB for thread slot %d", slot);
    }
    memset(MEM + teb, 0, GUEST_TEB_STRIDE);
    gt->teb_va = teb;

    /* Populate Windows x86-32 TIB/TEB fields. */
    M32(teb + 0x00u) = 0xFFFFFFFFu;       /* NtTib.ExceptionList (end of SEH chain) */
    M32(teb + 0x04u) = gt->stack_top;     /* NtTib.StackBase (high address) */
    M32(teb + 0x08u) = gt->stack_base;    /* NtTib.StackLimit (low address) */
    M32(teb + 0x18u) = teb;               /* NtTib.Self */
    M32(teb + 0x20u) = 0x1000u;           /* ClientId.UniqueProcess */
    M32(teb + 0x24u) = guest_tid;         /* ClientId.UniqueThread */
    M32(teb + 0x30u) = g_guest_peb_va;    /* ProcessEnvironmentBlock */
    M32(teb + 0x34u) = 0u;                /* LastErrorValue */

    /* Initialize static .tls template copy at teb + 0x2000, pointer table at teb + 0x1F00. */
    uint32_t tls_ptr_array = teb + 0x1F00u;
    uint32_t tls_data_va = teb + 0x2000u;
    gt->tls_block_va = tls_data_va;
    if (g_tls_raw_end > g_tls_raw_start) {
        uint32_t raw_len = g_tls_raw_end - g_tls_raw_start;
        if (raw_len + g_tls_zero_size <= 0x2000u) {
            memcpy(MEM + tls_data_va, MEM + g_tls_raw_start, raw_len);
            if (g_tls_zero_size) {
                memset(MEM + tls_data_va + raw_len, 0, g_tls_zero_size);
            }
        } else {
            LOG("[tls] warning: static TLS template (%u bytes) exceeds TEB inline budget", raw_len + g_tls_zero_size);
        }
    }
    M32(tls_ptr_array + 0u) = tls_data_va; /* _tls_index == 0 */
    M32(teb + 0x2Cu) = tls_ptr_array;      /* ThreadLocalStoragePointer (FS:[0x2C]) */

    /* Initialize guest CPU state. */
    gt->cpu.r[4] = gt->stack_top;          /* ESP */
    gt->cpu.fs_base = teb;
    gt->cpu.fpu_cw = 0x027Fu;
    gt->cpu.mxcsr = 0x1F80u;
    gt->cpu.thread = gt;

    rt_mutex_unlock(&g_thread_lock);
    return gt;
}

void rt_thread_free(GuestThread *gt) {
    if (!gt) return;
    rt_mutex_lock(&g_thread_lock);
    gt->active = 0;
    rt_mutex_unlock(&g_thread_lock);
}

void rt_set_last_error(CPU *c, uint32_t err) {
    GuestThread *gt = c ? (GuestThread *)c->thread : rt_current_thread();
    if (gt) gt->last_error = err;
    if (c && c->fs_base >= GUEST_TEB_BASE) {
        M32(c->fs_base + 0x34u) = err;
    }
}

uint32_t rt_get_last_error(CPU *c) {
    if (c && c->fs_base >= GUEST_TEB_BASE) {
        return M32(c->fs_base + 0x34u);
    }
    GuestThread *gt = c ? (GuestThread *)c->thread : rt_current_thread();
    return gt ? gt->last_error : 0u;
}

/* ---- State dump for crashes / fatal / unresolved ICALL ---- */
void rt_diag_dump_state(GuestThread *gt, const char *reason, uint32_t fault_va, int has_fault_va) {
    rt_log("================================================================");
    rt_log("[DIAG] %s", reason ? reason : "fatal");
    if (has_fault_va) {
        rt_log("[DIAG] Guest Fault VA: 0x%08X", fault_va);
    }
    if (gt) {
        CPU *c = &gt->cpu;
        rt_log("[DIAG] Thread: slot=%u guest_tid=%u last_import=%s (ret=0x%08X)",
               gt->slot, gt->guest_tid,
               gt->last_import ? gt->last_import : "(none)", gt->last_import_ret);
        rt_log("[DIAG] GPRs: EAX=%08X ECX=%08X EDX=%08X EBX=%08X",
               c->r[0], c->r[1], c->r[2], c->r[3]);
        rt_log("[DIAG]       ESP=%08X EBP=%08X ESI=%08X EDI=%08X FS=%08X DF=%u",
               c->r[4], c->r[5], c->r[6], c->r[7], c->fs_base, c->df);

        /* Dump guest stack dwords if ESP is committed. */
        uint32_t esp = c->r[4];
        if (rt_mem_is_valid_ptr(esp, 64u)) {
            rt_log("[DIAG] Guest stack [ESP..ESP+0x3C]:");
            for (uint32_t off = 0; off < 64u; off += 16u) {
                rt_log("       +%02X: %08X %08X %08X %08X",
                       off, M32(esp + off), M32(esp + off + 4u),
                       M32(esp + off + 8u), M32(esp + off + 12u));
            }
        }

        /* Dump last ICALL ring buffer entries in chronological order. */
        uint32_t count = gt->icall_head < ICALL_RING_SIZE ? gt->icall_head : ICALL_RING_SIZE;
        uint32_t start = gt->icall_head - count;
        rt_log("[DIAG] Last %u indirect/import calls (oldest -> newest):", count);
        for (uint32_t k = 0; k < count; ++k) {
            const ICallRecord *rec = &gt->icall_ring[(start + k) & (ICALL_RING_SIZE - 1u)];
            if (rec->thunk_name) {
                rt_log("       #%u ret=%08X -> %08X [IMPORT %s]",
                       rec->seq, rec->caller_ret, rec->target, rec->thunk_name);
            } else {
                rt_log("       #%u ret=%08X -> %08X",
                       rec->seq, rec->caller_ret, rec->target);
            }
        }
    }
    rt_log("================================================================");
    rt_diag_flush();
}

void rt_fatal(const char *fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    rt_log("FATAL: %s", msg);
    rt_diag_dump_state(rt_current_thread(), msg, 0, 0);
    rt_diag_flush();
    rt_log_sync_to_master(1);
    exit(2);
}

/* ---- Shim & thunk registry ---- */
typedef struct {
    ShimFn fn;
    const char *name;
} ThunkEntry;

static ThunkEntry g_thunks[GUEST_MAX_THUNKS];
static uint32_t g_nthunks = 0;
static rt_mutex_t g_thunk_lock;
static int g_thunk_lock_ready = 0;

typedef struct {
    const char *dll;
    const char *name;
    ShimFn fn;
} RegShim;

#define MAX_REG_SHIMS 2048
static RegShim g_reg_shims[MAX_REG_SHIMS];
static uint32_t g_nreg_shims = 0;

static void ensure_thunk_lock(void) {
    if (!g_thunk_lock_ready) {
        rt_mutex_init(&g_thunk_lock);
        g_thunk_lock_ready = 1;
    }
}

static FnEntry g_thunk_fn_entries[GUEST_MAX_THUNKS];

uint32_t rt_thunk(ShimFn fn, const char *name) {
    ensure_thunk_lock();
    rt_mutex_lock(&g_thunk_lock);
    if (g_nthunks >= GUEST_MAX_THUNKS) {
        rt_mutex_unlock(&g_thunk_lock);
        rt_fatal("out of thunk slots (max %u)", GUEST_MAX_THUNKS);
    }
    uint32_t idx = g_nthunks;
    uint32_t va = GUEST_THUNK_BASE + idx * 4u;
    g_thunks[idx].fn = fn;
    g_thunks[idx].name = name;
    g_thunk_fn_entries[idx].addr = va;
    g_thunk_fn_entries[idx].fn   = fn;
    __atomic_store_n(&g_nthunks, idx + 1u, __ATOMIC_RELEASE);
    rt_mutex_unlock(&g_thunk_lock);
    return va;
}

const char *rt_thunk_name(uint32_t va) {
    if (va < GUEST_THUNK_BASE) return NULL;
    uint32_t idx = (va - GUEST_THUNK_BASE) / 4u;
    if (idx >= __atomic_load_n(&g_nthunks, __ATOMIC_ACQUIRE)) return NULL;
    return g_thunks[idx].name;
}

void rt_register_shims(const ShimDef *defs) {
    ensure_thunk_lock();
    rt_mutex_lock(&g_thunk_lock);
    for (const ShimDef *d = defs; d && d->name; ++d) {
        if (g_nreg_shims >= MAX_REG_SHIMS) {
            rt_mutex_unlock(&g_thunk_lock);
            rt_fatal("exceeded MAX_REG_SHIMS");
        }
        g_reg_shims[g_nreg_shims].dll = d->dll;
        g_reg_shims[g_nreg_shims].name = d->name;
        g_reg_shims[g_nreg_shims].fn = d->fn;
        g_nreg_shims++;
    }
    rt_mutex_unlock(&g_thunk_lock);
}

static ShimFn find_registered_shim(const char *dll, const char *name) {
    for (uint32_t i = 0; i < g_nreg_shims; ++i) {
        if (strcasecmp(g_reg_shims[i].dll, dll) == 0 &&
            strcmp(g_reg_shims[i].name, name) == 0) {
            return g_reg_shims[i].fn;
        }
    }
    return NULL;
}

uint32_t rt_import_opt(const char *dll, const char *name) {
    ShimFn fn = find_registered_shim(dll, name);
    if (!fn) return 0u;
    size_t len = strlen(dll) + strlen(name) + 2u;
    char stack_label[256];
    char *probe = (len <= sizeof(stack_label)) ? stack_label : (char *)malloc(len);
    snprintf(probe, len, "%s!%s", dll, name);

    ensure_thunk_lock();
    rt_mutex_lock(&g_thunk_lock);
    uint32_t existing = 0u;
    for (uint32_t i = 0; i < g_nthunks; ++i) {
        if (g_thunks[i].name && strcmp(g_thunks[i].name, probe) == 0) {
            existing = GUEST_THUNK_BASE + i * 4u;
            break;
        }
    }
    rt_mutex_unlock(&g_thunk_lock);
    if (existing) {
        if (probe != stack_label) free(probe);
        return existing;
    }

#ifdef _WIN32
    char *label = (probe == stack_label) ? _strdup(probe) : probe;
#else
    char *label = (probe == stack_label) ? strdup(probe) : probe;
#endif
    return rt_thunk(fn, label);
}

uint32_t rt_import(const char *dll, const char *name) {
    ShimFn fn = find_registered_shim(dll, name);
    size_t len = strlen(dll) + strlen(name) + 2u;
    char *label = (char *)malloc(len);
    snprintf(label, len, "%s!%s", dll, name);
    if (!fn) {
        LOG("[iat] WARNING: unimplemented import bound as trap: %s", label);
    }
    return rt_thunk(fn, label);
}

/* ---- 2-way set-associative relaxed cache (64K entries) + binary search over immutable g_fn_table_* ---- */
#define CACHE_BITS 15
#define CACHE_MASK ((1u << CACHE_BITS) - 1u)
static const FnEntry *g_fn_cache[1u << CACHE_BITS][2];

static inline const FnEntry *lookup_entry(uint32_t addr) {
    uint32_t h = ((addr * 0x9E3779B1u) >> (32 - CACHE_BITS)) & CACHE_MASK;
    const FnEntry *e0 = __atomic_load_n(&g_fn_cache[h][0], __ATOMIC_RELAXED);
    if (__builtin_expect(e0 && e0->addr == addr, 1)) return e0;
    const FnEntry *e1 = __atomic_load_n(&g_fn_cache[h][1], __ATOMIC_RELAXED);
    if (__builtin_expect(e1 && e1->addr == addr, 1)) return e1;

    const FnEntry *t = g_fn_table_ff13;
    unsigned n = g_fn_count_ff13;
    if (__builtin_expect(addr >= BINK2_IMAGE_BASE && addr < BINK2_IMAGE_BASE + BINK2_IMAGE_SIZE, 0)) {
        t = g_fn_table_bink2;
        n = g_fn_count_bink2;
    }
    if (!n || addr < t[0].addr || addr > t[n - 1u].addr) return NULL;

    unsigned lo = 0, hi = n;
    while (lo < hi) {
        unsigned mid = lo + ((hi - lo) >> 1);
        if (t[mid].addr < addr) lo = mid + 1u;
        else hi = mid;
    }
    if (lo < n && t[lo].addr == addr) {
        const FnEntry *found = &t[lo];
        __atomic_store_n(&g_fn_cache[h][1], e0, __ATOMIC_RELAXED);
        __atomic_store_n(&g_fn_cache[h][0], found, __ATOMIC_RELAXED);
        return found;
    }
    return NULL;
}

void rt_call(CPU *c, uint32_t target) {
    int diag = (g_calltrace_file != NULL || g_firsthit_bits != NULL ||
                g_rt_cfg.log_level >= 2 || g_rt_cfg.trace_imports);
    GuestThread *gt = diag ? (GuestThread *)c->thread : NULL;
    uint32_t caller_ret = (diag && rt_mem_is_valid_ptr(c->r[4], 4u)) ? M32(c->r[4]) : 0u;

    if (target >= GUEST_THUNK_BASE) {
        uint32_t idx = (target - GUEST_THUNK_BASE) / 4u;
        if (idx < __atomic_load_n(&g_nthunks, __ATOMIC_ACQUIRE)) {
            if (diag) {
                const char *name = g_thunks[idx].name;
                diag_note_call(gt, target, caller_ret, name);
                TRACE("[imp] T%u %s (ret=0x%08X esp=0x%08X)",
                      gt ? gt->guest_tid : 0u, name, caller_ret, c->r[4]);
            }
            if (!g_thunks[idx].fn) {
                uint32_t ret_va = rt_mem_is_valid_ptr(c->r[4], 4u) ? M32(c->r[4]) : 0u;
                rt_fatal("unimplemented import %s called from 0x%08X", g_thunks[idx].name, ret_va);
            }
            g_thunks[idx].fn(c);
            return;
        }
    }

    const FnEntry *e = lookup_entry(target);
    if (!e) {
        if (rt_mods_code_call(c, target)) return; /* new code of a trainer */
        uint32_t esp = c->r[4];
        uint32_t ret_va = rt_mem_is_valid_ptr(esp, 4u) ? M32(esp) : 0u;
        rt_log("[ICALL UNRESOLVED] target=0x%08X caller_ret=0x%08X esp=0x%08X ecx=0x%08X",
               target, ret_va, esp, c->r[1]);
        if (rt_mem_is_valid_ptr(c->r[1], 16u)) {
            uint32_t vt = M32(c->r[1]);
            rt_log("  [ecx] = %08X %08X %08X %08X",
                   vt, M32(c->r[1] + 4u), M32(c->r[1] + 8u), M32(c->r[1] + 12u));
            if (rt_mem_is_valid_ptr(vt, 32u)) {
                rt_log("  vtbl@%08X = %08X %08X %08X %08X",
                       vt, M32(vt), M32(vt + 4u), M32(vt + 8u), M32(vt + 12u));
            }
        }
        rt_fatal("unresolved indirect call target 0x%08X (return address 0x%08X)", target, ret_va);
    }

    if (diag) diag_note_call(gt, target, caller_ret, NULL);
    e->fn(c);
}

void rt_call_ic(CPU *c, uint32_t target, const FnEntry **cache) {
    const int no_diag = (!g_calltrace_file && !g_firsthit_bits &&
                         g_rt_cfg.log_level < 2 && !g_rt_cfg.trace_imports);
    if (target < GUEST_THUNK_BASE) {
        const FnEntry *e = lookup_entry(target);
        if (__builtin_expect(e != NULL, 1)) {
            if (__builtin_expect(no_diag, 1)) {
                __atomic_store_n(cache, e, __ATOMIC_RELAXED);
            } else if (g_calltrace_file || g_firsthit_bits) {
                GuestThread *gt = (GuestThread *)c->thread;
                uint32_t caller_ret = rt_mem_is_valid_ptr(c->r[4], 4u) ? M32(c->r[4]) : 0u;
                diag_note_call(gt, target, caller_ret, NULL);
            }
            e->fn(c);
            return;
        }
    } else if (__builtin_expect(no_diag, 1)) {
        uint32_t idx = (target - GUEST_THUNK_BASE) >> 2;
        if (__builtin_expect(idx < __atomic_load_n(&g_nthunks, __ATOMIC_ACQUIRE), 1)) {
            const FnEntry *te = &g_thunk_fn_entries[idx];
            if (__builtin_expect(te->fn != NULL, 1)) {
                __atomic_store_n(cache, te, __ATOMIC_RELAXED);
                te->fn(c);
                return;
            }
        }
    }
    rt_call(c, target);
}

/* Return address of calls from host code. Nothing is mapped there, so a guest that uses it is easy to spot in a log. */
#define HOST_CALLER 0xFEEDF00Du

/* Calls a guest function from host code. Restoring esp ourselves works for __stdcall and __cdecl. */
uint32_t rt_invoke(CPU *c, uint32_t fn, int nargs, const uint32_t *args) {
    const uint32_t esp = c->r[4], arg_bytes = 4u * (uint32_t)nargs, frame = esp - arg_bytes - 4u;
    M32(frame) = HOST_CALLER;
    if (nargs) memcpy(MEM + frame + 4u, args, arg_bytes);
    c->r[4] = frame;
    rt_call(c, fn);
    c->r[4] = esp;
    return c->r[0];
}

#ifdef FF13_ABI_CHECK
/* A register claim of tools/recomp/abi_plan.py that this run disproved; each (function, register) is logged once. */
void rt_abi_violation(CPU *c, uint32_t fn, uint32_t site, int reg, uint32_t want, uint32_t got) {
    static uint64_t seen[4096];
    static uint32_t total;
    (void)c;
    uint64_t key = ((uint64_t)fn << 8) | (uint32_t)reg | 0x80u;
    uint32_t n = __atomic_add_fetch(&total, 1u, __ATOMIC_RELAXED);
    for (uint32_t k = 0, h = (fn >> 4) * 2654435761u >> 20; k < 4096u; k++) {
        uint64_t old = 0;
        if (__atomic_compare_exchange_n(&seen[(h + k) & 4095u], &old, key, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) break;
        if (old == key) return;
    }
    rt_log("[abi] VIOLATION #%u fn=0x%08X site=0x%08X reg=%d want=0x%08X got=0x%08X", n, fn, site, reg, want, got);
}
#endif

/* ---- CPU traps & special instructions ---- */
void rt_unimpl(CPU *c, uint32_t addr, const char *what) {
    (void)c;
    rt_fatal("unimplemented x86 instruction '%s' at guest VA 0x%08X", what, addr);
}

void rt_int3(CPU *c, uint32_t addr) {
    (void)c;
    rt_fatal("guest int3 trap at guest VA 0x%08X", addr);
}

/* A Pentium 4 with SSE3 and four logical CPUs. Leaves that are not listed read as zero. */
void rt_cpuid(CPU *c, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx) {
    enum { FPU = 1 << 0, TSC = 1 << 4, CX8 = 1 << 8, CMOV = 1 << 15, MMX = 1 << 23, FXSR = 1 << 24, SSE = 1 << 25, SSE2 = 1 << 26 };
    static const struct { uint32_t leaf, a, b, c, d; } k_leaves[] = {
        { 0u, 1u, 0x756E6547u, 0x6C65746Eu, 0x49656E69u },  /* "GenuineIntel", in the order ebx, edx, ecx */
        { 1u, 0x00000F29u, 0x00040800u /* 4 CPUs, 64-byte cache lines */, 0x00000001u /* SSE3 */,
          FPU | TSC | CX8 | CMOV | MMX | FXSR | SSE | SSE2 },
        { 0x80000000u, 0x80000001u, 0u, 0u, 0u },
    };
    (void)c;
    const uint32_t leaf = *eax;
    *eax = *ebx = *ecx = *edx = 0u;
    for (size_t i = 0; i < sizeof(k_leaves) / sizeof(k_leaves[0]); ++i) {
        if (k_leaves[i].leaf != leaf) continue;
        *eax = k_leaves[i].a;
        *ebx = k_leaves[i].b;
        *ecx = k_leaves[i].c;
        *edx = k_leaves[i].d;
    }
}

uint64_t rt_rdtsc(void) {
#ifdef _WIN32
    LARGE_INTEGER li;
    QueryPerformanceCounter(&li);
    return (uint64_t)li.QuadPart * 100ull;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}
