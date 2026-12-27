/* KERNEL32.dll HLE implementation covering all 135 static imports of ffxiiiimg.exe.
 *
 * Strictly uses fixed-width guest types (uint32_t, int32_t, uint16_t) for LLP64/LP64 portability.
 * Unconditionally logs every failed CreateFileA / FindFirstFileA call per M2.3 diagnostics.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "rt.h"
#include "rt_mods_gate.h"
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <process.h>
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#else
#include <dirent.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <pthread.h>
#include <sched.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#endif

/* Win32 constants */
#define W32_INVALID_HANDLE_VALUE   0xFFFFFFFFu
#define W32_ERROR_SUCCESS          0u
#define W32_ERROR_FILE_NOT_FOUND   2u
#define W32_ERROR_PATH_NOT_FOUND   3u
#define W32_ERROR_ACCESS_DENIED    5u
#define W32_ERROR_INVALID_HANDLE   6u
#define W32_ERROR_NOT_ENOUGH_MEM   8u
#define W32_ERROR_NO_MORE_FILES    18u
#define W32_ERROR_INVALID_PARAM    87u
#define W32_ERROR_INSUFFICIENT_BUF 122u
#define W32_ERROR_ALREADY_EXISTS   183u
#define W32_WAIT_OBJECT_0          0u
#define W32_WAIT_TIMEOUT           0x00000102u
#define W32_WAIT_FAILED            0xFFFFFFFFu

#define W32_STD_INPUT_HANDLE       0xFFFFFFF6u
#define W32_STD_OUTPUT_HANDLE      0xFFFFFFF5u
#define W32_STD_ERROR_HANDLE       0xFFFFFFF4u
#define W32_CUR_PROCESS_HANDLE     0xFFFFFFFFu
#define W32_CUR_THREAD_HANDLE      0xFFFFFFFEu
#define W32_PROCESS_HEAP_HANDLE    0x10000001u

/* =========================================================================
 * Handle Table
 * ========================================================================= */
#define MAX_HANDLES 4096u
typedef struct {
    int type;
    void *obj;
} HandleSlot;

static HandleSlot g_handles[MAX_HANDLES];
static rt_mutex_t g_hlock;
static int g_hlock_init = 0;

static void ensure_hlock(void) {
    if (!g_hlock_init) {
        rt_mutex_init(&g_hlock);
        g_hlock_init = 1;
    }
}

#define HANDLE_BASE 0x1000u  /* the handle of slot n is HANDLE_BASE + 4n; slot 0 is never used */

uint32_t h_new(int type, void *obj) {
    uint32_t slot = 1u;
    ensure_hlock();
    rt_mutex_lock(&g_hlock);
    while (slot < MAX_HANDLES && g_handles[slot].type != H_FREE) ++slot;
    if (slot < MAX_HANDLES) {
        g_handles[slot].obj = obj;
        /* Last: h_lookup() reads the type without the lock. */
        __atomic_store_n(&g_handles[slot].type, type, __ATOMIC_RELEASE);
    }
    rt_mutex_unlock(&g_hlock);
    if (slot == MAX_HANDLES) rt_fatal("kernel32 handle table exhausted (max %u)", MAX_HANDLES);
    return HANDLE_BASE + 4u * slot;
}

static HandleSlot *h_lookup(uint32_t h) {
    const uint32_t offset = h - HANDLE_BASE;  /* huge for handles below the base */
    if (offset % 4u != 0u || offset < 4u || offset >= 4u * MAX_HANDLES) return NULL;
    HandleSlot *slot = &g_handles[offset / 4u];
    return __atomic_load_n(&slot->type, __ATOMIC_ACQUIRE) != H_FREE ? slot : NULL;
}

void *h_get(uint32_t h, int type) {
    HandleSlot *s = h_lookup(h);
    if (!s) return NULL;
    if (type >= 0 && s->type != type) return NULL;
    return s->obj;
}

int h_type(uint32_t h) {
    HandleSlot *s = h_lookup(h);
    return s ? s->type : H_FREE;
}

static volatile uint64_t g_t1_wait_us = 0;
#ifndef _WIN32
static _Thread_local uint32_t t_sleep0_streak = 0;
static _Thread_local uint64_t t_sleep0_last_us = 0;
#endif

/* T1-only per-120-frame wait breakdown (WaitForSingleObject vs Sleep + top guest caller VAs).
 * Only touched on guest T1 (tid == 1u) and read on T1 in on_present_completed(), so lock-free. */
#define T1_WAIT_SLOTS 16u
typedef struct {
    uint32_t caller_va;
    uint32_t kind; /* 1=ev, 2=mtx, 3=sem, 4=thr, 5=slp */
    uint64_t total_us;
    uint32_t count;
} T1WaitSlot;

static uint64_t   g_t1_wfso_us  = 0;
static uint32_t   g_t1_wfso_cnt = 0;
static uint64_t   g_t1_slp_us   = 0;
static uint32_t   g_t1_slp_cnt  = 0;
static T1WaitSlot g_t1_wait_slots[T1_WAIT_SLOTS];

static uint32_t handle_type_to_wait_kind(int htype) {
    switch (htype) {
        case H_EVENT:  return 1u;
        case H_MUTEX:  return 2u;
        case H_SEM:    return 3u;
        case H_THREAD: return 4u;
        default:       return 0u;
    }
}

static const char *wait_kind_name(uint32_t kind) {
    switch (kind) {
        case 1u: return "ev";
        case 2u: return "mtx";
        case 3u: return "sem";
        case 4u: return "thr";
        case 5u: return "slp";
        default: return "?";
    }
}

static void record_t1_wait(uint32_t kind, uint32_t caller_va, uint64_t wait_us) {
    rt_perf_add_t1_wait_us(wait_us);
    if (kind == 5u) {
        g_t1_slp_us += wait_us;
        g_t1_slp_cnt++;
    } else {
        g_t1_wfso_us += wait_us;
        g_t1_wfso_cnt++;
    }
    uint32_t min_idx = 0u;
    uint64_t min_us  = ~0ull;
    for (uint32_t i = 0u; i < T1_WAIT_SLOTS; ++i) {
        if (g_t1_wait_slots[i].caller_va == caller_va && g_t1_wait_slots[i].kind == kind) {
            g_t1_wait_slots[i].total_us += wait_us;
            g_t1_wait_slots[i].count++;
            return;
        }
        if (g_t1_wait_slots[i].count == 0u) {
            g_t1_wait_slots[i].caller_va = caller_va;
            g_t1_wait_slots[i].kind      = kind;
            g_t1_wait_slots[i].total_us  = wait_us;
            g_t1_wait_slots[i].count     = 1u;
            return;
        }
        if (g_t1_wait_slots[i].total_us < min_us) {
            min_us  = g_t1_wait_slots[i].total_us;
            min_idx = i;
        }
    }
    if (wait_us > min_us) {
        g_t1_wait_slots[min_idx].caller_va = caller_va;
        g_t1_wait_slots[min_idx].kind      = kind;
        g_t1_wait_slots[min_idx].total_us  = wait_us;
        g_t1_wait_slots[min_idx].count     = 1u;
    }
}

void rt_perf_format_t1_wait(char *buf, size_t bufsz, uint32_t frames) {
    if (!buf || bufsz == 0u) return;
    double nf = frames > 0u ? (double)frames : 1.0;
    double wfso_ms = (double)g_t1_wfso_us / (1000.0 * nf);
    double slp_ms  = (double)g_t1_slp_us  / (1000.0 * nf);
    double wfso_c  = (double)g_t1_wfso_cnt / nf;
    double slp_c   = (double)g_t1_slp_cnt  / nf;

    int best1 = -1, best2 = -1;
    for (int i = 0; i < (int)T1_WAIT_SLOTS; ++i) {
        if (g_t1_wait_slots[i].count == 0u) continue;
        if (best1 < 0 || g_t1_wait_slots[i].total_us > g_t1_wait_slots[best1].total_us) {
            best2 = best1;
            best1 = i;
        } else if (best2 < 0 || g_t1_wait_slots[i].total_us > g_t1_wait_slots[best2].total_us) {
            best2 = i;
        }
    }

    int off = snprintf(buf, bufsz, "wfso=%.2fms(%.1f/f) slp=%.2fms(%.1f/f)",
                       wfso_ms, wfso_c, slp_ms, slp_c);
    if (best1 >= 0 && off > 0 && (size_t)off < bufsz) {
        off += snprintf(buf + off, bufsz - (size_t)off, " top1=0x%08X(%.2fms,%s)",
                        g_t1_wait_slots[best1].caller_va,
                        (double)g_t1_wait_slots[best1].total_us / (1000.0 * nf),
                        wait_kind_name(g_t1_wait_slots[best1].kind));
    }
    if (best2 >= 0 && off > 0 && (size_t)off < bufsz) {
        snprintf(buf + off, bufsz - (size_t)off, " top2=0x%08X(%.2fms,%s)",
                 g_t1_wait_slots[best2].caller_va,
                 (double)g_t1_wait_slots[best2].total_us / (1000.0 * nf),
                 wait_kind_name(g_t1_wait_slots[best2].kind));
    }

    g_t1_wfso_us = 0;
    g_t1_wfso_cnt = 0;
    g_t1_slp_us = 0;
    g_t1_slp_cnt = 0;
    memset(g_t1_wait_slots, 0, sizeof(g_t1_wait_slots));
}

static uint64_t k32_mono_us(void) {
#ifdef _WIN32
    static LARGE_INTEGER s_freq = {0};
    if (s_freq.QuadPart == 0) QueryPerformanceFrequency(&s_freq);
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    return (uint64_t)((double)q.QuadPart * 1000000.0 / (double)s_freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
#endif
}

void rt_perf_add_t1_wait_us(uint64_t wait_us) {
    __atomic_fetch_add(&g_t1_wait_us, wait_us, __ATOMIC_RELAXED);
}

uint64_t rt_perf_take_t1_wait_us(void) {
    return __atomic_exchange_n(&g_t1_wait_us, 0ull, __ATOMIC_RELAXED);
}

/* =========================================================================
 * UTF-16 helpers (strictly uint16_t)
 * ========================================================================= */
static uint32_t w16_len(const uint16_t *s) {
    uint32_t n = 0;
    while (s && s[n]) n++;
    return n;
}

static void w16_to_ascii(const uint16_t *src, char *dst, size_t dstsz) {
    if (!dstsz) return;
    size_t i = 0;
    if (src) {
        while (src[i] && i + 1 < dstsz) {
            dst[i] = (src[i] < 128u) ? (char)src[i] : '?';
            i++;
        }
    }
    dst[i] = '\0';
}

/* =========================================================================
 * Path Mapping
 * ========================================================================= */
#ifndef _WIN32
static uint64_t posix_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static uint32_t errno_to_w32(int e) {
    switch (e) {
    case ENOENT:  return W32_ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return W32_ERROR_PATH_NOT_FOUND;
    case EACCES:  return W32_ERROR_ACCESS_DENIED;
    case EEXIST:  return W32_ERROR_ALREADY_EXISTS;
    case ENOMEM:  return W32_ERROR_NOT_ENOUGH_MEM;
    default:      return W32_ERROR_INVALID_PARAM;
    }
}

static uint32_t errno_to_w32_for_path(int err, const char *hpath) {
    if (err == ENOENT && hpath && hpath[0]) {
        char parent[1024];
        snprintf(parent, sizeof(parent), "%s", hpath);
        char *s1 = strrchr(parent, '/');
        char *s2 = strrchr(parent, '\\');
        char *sl = (s2 && (!s1 || s2 > s1)) ? s2 : s1;
        if (sl && sl != parent) {
            *sl = '\0';
            struct stat pst;
            if (stat(parent, &pst) != 0 || !S_ISDIR(pst.st_mode)) {
                return W32_ERROR_PATH_NOT_FOUND;
            }
        }
    }
    return errno_to_w32(err);
}

static int mkdir_recursive_host(const char *hpath, int *out_already_existed) {
    if (out_already_existed) *out_already_existed = 0;
    if (!hpath || !hpath[0]) return 0;

    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", hpath);
    size_t len = strlen(tmp);
    while (len > 1 && (tmp[len - 1] == '/' || tmp[len - 1] == '\\')) {
        if (len == 3 && isalpha((unsigned char)tmp[0]) && tmp[1] == ':') break;
        tmp[--len] = '\0';
    }

    struct stat st;
    if (stat(tmp, &st) == 0) {
        if (S_ISDIR(st.st_mode)) {
            if (out_already_existed) *out_already_existed = 1;
            return 1;
        }
        return 0;
    }

    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/' || *p == '\\') {
            if (p == tmp + 2 && isalpha((unsigned char)tmp[0]) && tmp[1] == ':') continue;
            char saved = *p;
            *p = '\0';
            if (stat(tmp, &st) != 0) {
                (void)mkdir(tmp, 0755);
            }
            *p = saved;
        }
    }
    if (mkdir(tmp, 0755) == 0) return 1;
    if (errno == EEXIST && stat(tmp, &st) == 0 && S_ISDIR(st.st_mode)) {
        if (out_already_existed) *out_already_existed = 1;
        return 1;
    }
    return 0;
}

static void ensure_parent_dirs_host(const char *hpath) {
    if (!hpath || !hpath[0]) return;
    char parent[1024];
    snprintf(parent, sizeof(parent), "%s", hpath);
    char *s1 = strrchr(parent, '/');
    char *s2 = strrchr(parent, '\\');
    char *sl = (s2 && (!s1 || s2 > s1)) ? s2 : s1;
    if (sl && sl != parent) {
        *sl = '\0';
        (void)mkdir_recursive_host(parent, NULL);
    }
}

/* Case-insensitive component-wise resolution on POSIX/Android filesystems. */
static void posix_resolve_icase(char *path, size_t cap) {
    struct stat st;
    if (stat(path, &st) == 0) return;

    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    char cur[1024];
    size_t pos = 0;
    const char *p = tmp;
    if (*p == '/') {
        cur[pos++] = '/';
        cur[pos] = '\0';
        while (*p == '/') p++;
    } else {
        cur[0] = '\0';
    }

    while (*p) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        char comp[256];
        if (len >= sizeof(comp)) len = sizeof(comp) - 1u;
        memcpy(comp, p, len);
        comp[len] = '\0';

        char cand[1024];
        if (pos == 0) snprintf(cand, sizeof(cand), "%s", comp);
        else if (cur[pos - 1] == '/') snprintf(cand, sizeof(cand), "%s%s", cur, comp);
        else snprintf(cand, sizeof(cand), "%s/%s", cur, comp);

        if (stat(cand, &st) == 0 || strcmp(comp, ".") == 0 || strcmp(comp, "..") == 0) {
            snprintf(cur, sizeof(cur), "%s", cand);
            pos = strlen(cur);
        } else {
            const char *dirp = pos ? cur : ".";
            DIR *d = opendir(dirp);
            int matched = 0;
            if (d) {
                struct dirent *de;
                while ((de = readdir(d)) != NULL) {
                    if (strcasecmp(de->d_name, comp) == 0) {
                        if (pos == 0) snprintf(cur, sizeof(cur), "%s", de->d_name);
                        else if (cur[pos - 1] == '/') snprintf(cur, sizeof(cur), "%s%s", cur, de->d_name);
                        else snprintf(cur, sizeof(cur), "%s/%s", cur, de->d_name);
                        pos = strlen(cur);
                        matched = 1;
                        break;
                    }
                }
                closedir(d);
            }
            if (!matched) {
                snprintf(cur, sizeof(cur), "%s", cand);
                pos = strlen(cur);
            }
        }
        if (!slash) break;
        p = slash + 1;
        while (*p == '/') p++;
    }
    snprintf(path, cap, "%s", cur);
}
#endif

int rt_host_path(const char *guest_path, char *out, size_t outsz) {
    if (!guest_path || !guest_path[0] || !outsz) return 0;

    /* Strip leading \\?\ if present. */
    if (strncmp(guest_path, "\\\\?\\", 4) == 0) guest_path += 4;

#ifdef _WIN32
    /* If already an absolute drive path (e.g. D:\...), pass through cleanly. */
    if (isalpha((unsigned char)guest_path[0]) && guest_path[1] == ':') {
        snprintf(out, outsz, "%s", guest_path);
        return 1;
    }
    /* Relative path: resolve against current working dir (starts in bin_dir). */
    snprintf(out, outsz, "%s", guest_path);
    return 1;
#else
    /* Strip optional Windows drive letter prefix (e.g. C:\ or Z:\) on POSIX/Android. */
    if (isalpha((unsigned char)guest_path[0]) && guest_path[1] == ':') {
        guest_path += 2;
    }
    size_t j = 0;
    for (size_t i = 0; guest_path[i] && j + 1u < outsz; ++i) {
        char ch = (guest_path[i] == '\\') ? '/' : guest_path[i];
        out[j++] = ch;
    }
    out[j] = '\0';
    posix_resolve_icase(out, outsz);
    return 1;
#endif
}

/* =========================================================================
 * Waitable Objects (Event, Mutex, Semaphore, Thread)
 * ========================================================================= */
typedef struct Waitable {
    int kind;       /* H_EVENT, H_MUTEX, H_SEM, H_THREAD */
    int signaled;
    int manual;
    int handoff;    /* Prevents barging when a waiter has already been woken */
    uint32_t barge_streak; /* Consecutive H_MUTEX bargains while waiters > 0 (bounded fairness) */
    int32_t count;
    int32_t max_count;
    uint32_t owner_tid;
    int32_t recursion;
    int32_t refs;
    uint32_t waiters;
    rt_mutex_t lock;
    rt_cond_t cond;
    char name[128];
} Waitable;

static void ensure_wlock(void) {}

static uint32_t cur_guest_tid(CPU *c) {
    GuestThread *gt = c ? (GuestThread *)c->thread : rt_current_thread();
    return gt ? gt->guest_tid : 1u;
}

static Waitable *waitable_new(int kind) {
    Waitable *w = (Waitable *)calloc(1, sizeof(Waitable));
    w->kind = kind;
    w->refs = 1;
    rt_mutex_init(&w->lock);
    rt_cond_init(&w->cond);
    return w;
}

static void waitable_release(Waitable *w) {
    if (!w) return;
    if (__atomic_sub_fetch(&w->refs, 1, __ATOMIC_ACQ_REL) <= 0) {
        rt_cond_destroy(&w->cond);
        rt_mutex_destroy(&w->lock);
        free(w);
    }
}

static int waitable_ready(Waitable *w, uint32_t tid) {
    switch (w->kind) {
    case H_MUTEX:  return w->owner_tid == 0 || w->owner_tid == tid;
    case H_SEM:    return w->count > 0;
    case H_EVENT:  return w->signaled != 0;
    case H_THREAD: return w->signaled != 0;
    default:       return 1;
    }
}

/* What a successful wait does to the object. Manual-reset events and threads stay signaled. */
static void waitable_acquire(Waitable *w, uint32_t tid) {
    if (w->kind == H_SEM) {
        w->count--;
    } else if (w->kind == H_MUTEX) {
        w->recursion++;
        w->owner_tid = tid;
        w->handoff = 0;
    } else if (w->kind == H_EVENT && !w->manual) {
        w->signaled = w->handoff = 0;
    }
}

/* =========================================================================
 * File / Find / Mapping Objects
 * ========================================================================= */
typedef struct {
#ifdef _WIN32
    HANDLE h;
#else
    int fd;
#endif
    char path[1024];
    const RtModsOverlay *mods; /* an archive in which mods replace files, else NULL */
} GuestFile;

typedef struct {
#ifdef _WIN32
    HANDLE h;
    WIN32_FIND_DATAA data;
    int have_first;
#else
    DIR *dir;
    char dir_path[1024];
    char pattern[256];
#endif
} GuestFind;

typedef struct {
    GuestFile *file;
    uint32_t max_size;
    uint32_t mapped_va;
    uint32_t mapped_size;
} GuestMapping;

typedef struct {
    char name[256];
    uint32_t base_handle;
} GuestModule;

int h_close(uint32_t h) {
    ensure_hlock();
    rt_mutex_lock(&g_hlock);
    HandleSlot *s = h_lookup(h);
    if (!s) {
        rt_mutex_unlock(&g_hlock);
        return 0;
    }
    int type = s->type;
    void *obj = s->obj;
    s->obj = NULL;
    __atomic_store_n(&s->type, H_FREE, __ATOMIC_RELEASE);
    rt_mutex_unlock(&g_hlock);

    switch (type) {
    case H_FILE: {
        GuestFile *gf = (GuestFile *)obj;
        if (gf) {
#ifdef _WIN32
            if (gf->h && gf->h != INVALID_HANDLE_VALUE) CloseHandle(gf->h);
#else
            if (gf->fd >= 0) close(gf->fd);
#endif
            free(gf);
        }
        break;
    }
    case H_FIND: {
        GuestFind *f = (GuestFind *)obj;
        if (f) {
#ifdef _WIN32
            if (f->h && f->h != INVALID_HANDLE_VALUE) FindClose(f->h);
#else
            if (f->dir) closedir(f->dir);
#endif
            free(f);
        }
        break;
    }
    case H_MAPPING: {
        GuestMapping *gm = (GuestMapping *)obj;
        if (gm) free(gm);
        break;
    }
    case H_EVENT:
    case H_MUTEX:
    case H_SEM:
    case H_THREAD:
        waitable_release((Waitable *)obj);
        break;
    case H_MODULE:
        free(obj);
        break;
    default:
        break;
    }
    return 1;
}

/* =========================================================================
 * Critical Sections (32-bit safe table mapping guest CS VA -> host rt_mutex_t)
 * ========================================================================= */
#define MAX_CS 4096u
#define CS_MAGIC_MASK 0xC5A00000u

static rt_mutex_t g_cs_table[MAX_CS];
static uint8_t    g_cs_used[MAX_CS];
static rt_mutex_t g_cs_alloc_lock;
static int        g_cs_alloc_init = 0;

static void ensure_cs_lock(void) {
    if (!g_cs_alloc_init) {
        rt_mutex_init(&g_cs_alloc_lock);
        g_cs_alloc_init = 1;
    }
}

static uint32_t cs_alloc_slot(uint32_t cs_va) {
    ensure_cs_lock();
    rt_mutex_lock(&g_cs_alloc_lock);
    uint32_t existing = M32(cs_va);
    if ((existing & 0xFFFF0000u) == CS_MAGIC_MASK) {
        uint32_t idx = existing & 0xFFFFu;
        if (idx < MAX_CS && g_cs_used[idx]) {
            rt_mutex_unlock(&g_cs_alloc_lock);
            return idx;
        }
    }
    for (uint32_t i = 1; i < MAX_CS; ++i) {
        if (!g_cs_used[i]) {
            g_cs_used[i] = 1;
            rt_mutex_init(&g_cs_table[i]);
            memset(MEM + cs_va, 0, 24);
            M32(cs_va) = CS_MAGIC_MASK | i;
            rt_mutex_unlock(&g_cs_alloc_lock);
            return i;
        }
    }
    rt_mutex_unlock(&g_cs_alloc_lock);
    rt_fatal("critical section table exhausted (max %u)", MAX_CS);
}

static rt_mutex_t *cs_get(uint32_t cs_va) {
    if (!cs_va) return NULL;
    uint32_t tag = M32(cs_va);
    if ((tag & 0xFFFF0000u) == CS_MAGIC_MASK) {
        uint32_t idx = tag & 0xFFFFu;
        if (idx < MAX_CS && g_cs_used[idx]) return &g_cs_table[idx];
    }
    /* Lazy init if guest used a statically zeroed CS. */
    uint32_t idx = cs_alloc_slot(cs_va);
    return &g_cs_table[idx];
}

SHIM(InitializeCriticalSection) {
    uint32_t cs = ARG(0);
    if (cs) cs_alloc_slot(cs);
    RET(0, 1);
}

SHIM(InitializeCriticalSectionAndSpinCount) {
    uint32_t cs = ARG(0);
    (void)ARG(1);
    if (cs) cs_alloc_slot(cs);
    RET(1, 2);
}

SHIM(EnterCriticalSection) {
    rt_mutex_t *m = cs_get(ARG(0));
    if (m) rt_mutex_lock(m);
    RET(0, 1);
}

SHIM(TryEnterCriticalSection) {
    rt_mutex_t *m = cs_get(ARG(0));
    int ok = m ? rt_mutex_trylock(m) : 0;
    RET(ok ? 1u : 0u, 1);
}

SHIM(LeaveCriticalSection) {
    rt_mutex_t *m = cs_get(ARG(0));
    if (m) rt_mutex_unlock(m);
    RET(0, 1);
}

SHIM(DeleteCriticalSection) {
    uint32_t cs = ARG(0);
    if (cs) {
        ensure_cs_lock();
        rt_mutex_lock(&g_cs_alloc_lock);
        uint32_t tag = M32(cs);
        if ((tag & 0xFFFF0000u) == CS_MAGIC_MASK) {
            uint32_t idx = tag & 0xFFFFu;
            if (idx < MAX_CS && g_cs_used[idx]) {
                rt_mutex_destroy(&g_cs_table[idx]);
                g_cs_used[idx] = 0;
            }
        }
        M32(cs) = 0;
        rt_mutex_unlock(&g_cs_alloc_lock);
    }
    RET(0, 1);
}

/* =========================================================================
 * Sync Primitives (Event, Mutex, Semaphore, WaitForSingleObject)
 * ========================================================================= */
SHIM(CreateEventA) {
    uint32_t manual = ARG(1);
    uint32_t init_state = ARG(2);
    const char *name = GSTR(ARG(3));
    ensure_wlock();
    Waitable *w = waitable_new(H_EVENT);
    w->manual = manual ? 1 : 0;
    w->signaled = init_state ? 1 : 0;
    if (name) snprintf(w->name, sizeof(w->name), "%s", name);
    rt_set_last_error(c, W32_ERROR_SUCCESS);
    RET(h_new(H_EVENT, w), 4);
}

SHIM(SetEvent) {
    Waitable *w = (Waitable *)h_get(ARG(0), H_EVENT);
    if (!w) {
        rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
        RET(0, 1);
    }
    rt_mutex_lock(&w->lock);
    w->signaled = 1;
    if (w->waiters > 0u) {
        if (w->manual) rt_cond_broadcast(&w->cond);
        else {
            w->handoff = 1;
            rt_cond_signal(&w->cond);
        }
    }
    rt_mutex_unlock(&w->lock);
    RET(1, 1);
}

SHIM(ResetEvent) {
    Waitable *w = (Waitable *)h_get(ARG(0), H_EVENT);
    if (!w) {
        rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
        RET(0, 1);
    }
    rt_mutex_lock(&w->lock);
    w->signaled = 0;
    w->handoff = 0;
    rt_mutex_unlock(&w->lock);
    RET(1, 1);
}

SHIM(CreateMutexA) {
    uint32_t init_owner = ARG(1);
    const char *name = GSTR(ARG(2));
    ensure_wlock();
    Waitable *w = waitable_new(H_MUTEX);
    if (init_owner) {
        w->owner_tid = cur_guest_tid(c);
        w->recursion = 1;
    }
    if (name) snprintf(w->name, sizeof(w->name), "%s", name);
    rt_set_last_error(c, W32_ERROR_SUCCESS);
    RET(h_new(H_MUTEX, w), 3);
}

static uint32_t mutex_barge_limit(void) {
    static int s_limit = -1;
    int v = __atomic_load_n(&s_limit, __ATOMIC_RELAXED);
    if (v < 0) {
        /* Default: only apply bounded barging on asymmetric Android big.LITTLE SoCs with
         * 1..3 big cores (e.g. Helio G99 2xA76 + 6xA55 where guest workers run on LITTLE cores
         * and suffer cross-cluster futex convoying on 0x0080939E). Flagship/Dimensity >= 4-big
         * SoCs (where workers stay on big cores) and Windows keep strict handoff (0). */
#ifdef __ANDROID__
        int nbig = rt_affinity_big_core_count();
        v = (nbig > 0 && nbig < 4) ? 4 : 0;
#else
        v = 0;
#endif
        const char *env = getenv("FF13_MUTEX_BARGE_LIMIT");
        if (env && env[0] >= '0' && env[0] <= '9') {
            long parsed = strtol(env, NULL, 10);
            if (parsed >= 0 && parsed <= 32) v = (int)parsed;
        }
        __atomic_store_n(&s_limit, v, __ATOMIC_RELAXED);
    }
    return (uint32_t)v;
}

SHIM(ReleaseMutex) {
    Waitable *w = (Waitable *)h_get(ARG(0), H_MUTEX);
    if (!w) {
        rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
        RET(0, 1);
    }
    rt_mutex_lock(&w->lock);
    if (w->owner_tid == cur_guest_tid(c) && w->recursion > 0) {
        w->recursion--;
        if (w->recursion == 0) {
            w->owner_tid = 0;
            if (w->waiters > 0u) {
                /* Bounded fairness: allow up to N consecutive fast re-acquires before forcing
                 * a strict cross-cluster handoff sleep, cutting 22-37 ms/frame mutex convoying
                 * on 2-big-core SoCs (e.g. Helio G99 0x0080939E) without starving LITTLE workers. */
                if (w->barge_streak >= mutex_barge_limit()) {
                    w->handoff = 1;
                }
                rt_cond_signal(&w->cond);
            } else {
                w->barge_streak = 0u;
            }
        }
        rt_mutex_unlock(&w->lock);
        RET(1, 1);
    }
    rt_mutex_unlock(&w->lock);
    RET(0, 1);
}

SHIM(CreateSemaphoreA) {
    int32_t init_cnt = (int32_t)ARG(1);
    int32_t max_cnt  = (int32_t)ARG(2);
    const char *name = GSTR(ARG(3));
    ensure_wlock();
    Waitable *w = waitable_new(H_SEM);
    w->count = init_cnt;
    w->max_count = max_cnt;
    if (name) snprintf(w->name, sizeof(w->name), "%s", name);
    rt_set_last_error(c, W32_ERROR_SUCCESS);
    RET(h_new(H_SEM, w), 4);
}

SHIM(ReleaseSemaphore) {
    Waitable *w = (Waitable *)h_get(ARG(0), H_SEM);
    int32_t release_cnt = (int32_t)ARG(1);
    uint32_t prev_ptr = ARG(2);
    if (!w || release_cnt <= 0) {
        rt_set_last_error(c, W32_ERROR_INVALID_PARAM);
        RET(0, 3);
    }
    rt_mutex_lock(&w->lock);
    int32_t prev = w->count;
    if (prev + release_cnt > w->max_count) {
        rt_mutex_unlock(&w->lock);
        RET(0, 3);
    }
    w->count = prev + release_cnt;
    if (prev_ptr) M32(prev_ptr) = (uint32_t)prev;
    if (w->waiters > 0u) {
        if (release_cnt == 1) rt_cond_signal(&w->cond);
        else rt_cond_broadcast(&w->cond);
    }
    rt_mutex_unlock(&w->lock);
    RET(1, 3);
}

SHIM(WaitForSingleObject) {
    uint32_t h = ARG(0);
    uint32_t ms = ARG(1);
    HandleSlot *s = h_lookup(h);
    if (!s || (s->type != H_EVENT && s->type != H_MUTEX && s->type != H_SEM && s->type != H_THREAD)) {
        rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
        RET(W32_WAIT_FAILED, 2);
    }
    Waitable *w = (Waitable *)s->obj;
    uint32_t tid = cur_guest_tid(c);

    rt_mutex_lock(&w->lock);
    /* Fast path: only barge if no woken waiter is pending handoff (recursive mutex owner always succeeds). */
    int recursive_own = (w->kind == H_MUTEX && w->owner_tid == tid);
    int must_wait = (w->handoff != 0 && !recursive_own);
    if (!must_wait && waitable_ready(w, tid)) {
        if (w->kind == H_MUTEX && !recursive_own) {
            if (w->waiters > 0u) w->barge_streak++;
            else                 w->barge_streak = 0u;
        }
        waitable_acquire(w, tid);
        rt_mutex_unlock(&w->lock);
        RET(W32_WAIT_OBJECT_0, 2);
    }
    if (ms == 0u) {
        rt_mutex_unlock(&w->lock);
        RET(W32_WAIT_TIMEOUT, 2);
    }

    w->waiters++;
    uint64_t t1_w0 = (tid == 1u) ? k32_mono_us() : 0ull;
    uint32_t t1_caller = (tid == 1u) ? M32(c->r[4]) : 0u;
    uint32_t t1_kind = (tid == 1u) ? handle_type_to_wait_kind(s->type) : 0u;
#ifdef _WIN32
    ULONGLONG t_start = GetTickCount64();
    ULONGLONG deadline = (ms == 0xFFFFFFFFu) ? 0 : (t_start + ms);
    while (must_wait || !waitable_ready(w, tid)) {
        must_wait = 0;
        uint32_t rem = 0xFFFFFFFFu;
        if (ms != 0xFFFFFFFFu) {
            ULONGLONG now = GetTickCount64();
            if (now >= deadline) {
                w->waiters--;
                if (w->waiters == 0u) w->barge_streak = 0u;
                if (w->handoff) {
                    if (w->waiters == 0u) w->handoff = 0;
                    else rt_cond_signal(&w->cond);
                }
                rt_mutex_unlock(&w->lock);
                if (tid == 1u) record_t1_wait(t1_kind, t1_caller, k32_mono_us() - t1_w0);
                if (ms >= 50u) {
                    TRACE("[k32] WaitForSingleObject TIMEOUT h=0x%X type=%d ms=%u caller=0x%08X tid=%u",
                          h, s->type, ms, M32(c->r[4]), tid);
                }
                RET(W32_WAIT_TIMEOUT, 2);
            }
            rem = (uint32_t)(deadline - now);
        }
        rt_cond_wait_ms(&w->cond, &w->lock, rem);
    }
    ULONGLONG elapsed = GetTickCount64() - t_start;
    if (elapsed >= 100u) {
        TRACE("[k32] WaitForSingleObject SLOW h=0x%X type=%d ms=%u elapsed=%llu caller=0x%08X tid=%u",
              h, s->type, ms, (unsigned long long)elapsed, M32(c->r[4]), tid);
    }
#else
    uint64_t t_start = posix_mono_ms();
    uint64_t deadline = (ms == 0xFFFFFFFFu) ? 0ull : (t_start + (uint64_t)ms);
    while (must_wait || !waitable_ready(w, tid)) {
        must_wait = 0;
        uint32_t rem = 0xFFFFFFFFu;
        if (ms != 0xFFFFFFFFu) {
            uint64_t now = posix_mono_ms();
            if (now >= deadline) {
                w->waiters--;
                if (w->waiters == 0u) w->barge_streak = 0u;
                if (w->handoff) {
                    if (w->waiters == 0u) w->handoff = 0;
                    else rt_cond_signal(&w->cond);
                }
                rt_mutex_unlock(&w->lock);
                if (tid == 1u) record_t1_wait(t1_kind, t1_caller, k32_mono_us() - t1_w0);
                RET(W32_WAIT_TIMEOUT, 2);
            }
            rem = (uint32_t)(deadline - now);
        }
        rt_cond_wait_ms(&w->cond, &w->lock, rem);
    }
#endif
    w->waiters--;
    if (w->kind == H_MUTEX) w->barge_streak = 0u;
    waitable_acquire(w, tid);
    rt_mutex_unlock(&w->lock);
#ifndef _WIN32
    t_sleep0_streak = 0;
#endif
    if (tid == 1u) record_t1_wait(t1_kind, t1_caller, k32_mono_us() - t1_w0);
    RET(W32_WAIT_OBJECT_0, 2);
}

SHIM(CloseHandle) {
    uint32_t h = ARG(0);
    if (h == 0 || h == W32_INVALID_HANDLE_VALUE) {
        rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
        RET(0, 1);
    }
    if (h == W32_CUR_PROCESS_HANDLE || h == W32_CUR_THREAD_HANDLE) {
        RET(1, 1);
    }
    int ok = h_close(h);
    if (!ok) rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
    RET(ok ? 1u : 0u, 1);
}

/* =========================================================================
 * Threads & Interlocked & TLS
 * ========================================================================= */
static volatile int32_t g_next_guest_tid = 2;

typedef struct {
    GuestThread *gt;
    uint32_t entry_va;
    uint32_t param;
    Waitable *waitable;
} ThreadStartArgs;

#ifdef _WIN32
static unsigned __stdcall guest_thread_trampoline(void *arg) {
    ThreadStartArgs *ta = (ThreadStartArgs *)arg;
    GuestThread *gt = ta->gt;
    uint32_t entry = ta->entry_va;
    uint32_t param = ta->param;
    Waitable *w = ta->waitable;
    free(ta);

    rt_set_current_thread(gt);
    LOG("[thread] T%u started entry=0x%08X param=0x%08X", gt->guest_tid, entry, param);
    uint32_t ret = rt_invoke(&gt->cpu, entry, 1, &param);
    LOG("[thread] T%u exited code=0x%08X", gt->guest_tid, ret);

    rt_mutex_lock(&w->lock);
    w->signaled = 1;
    if (w->waiters > 0u) rt_cond_broadcast(&w->cond);
    rt_mutex_unlock(&w->lock);
    waitable_release(w);

    rt_thread_free(gt);
    return (unsigned)ret;
}
#else
static void *guest_thread_trampoline_posix(void *arg) {
    ThreadStartArgs *ta = (ThreadStartArgs *)arg;
    GuestThread *gt = ta->gt;
    uint32_t entry = ta->entry_va;
    uint32_t param = ta->param;
    Waitable *w = ta->waitable;
    free(ta);

    /* On >= 4-big-core SoCs (e.g. Dimensity 7300 4x A78 + 4x A55), T1 and DxvkCsThread only use
     * 2 big cores; keeping guest worker threads on the big cluster at nice +1 prevents Android EAS
     * from migrating heavy battle simulation jobs onto 4x-slower LITTLE A55 cores while T1 (nice 0)
     * keeps scheduling priority. 2-big / 3-big SoCs (Helio G99, Unisoc, SD732G, SD870) and SoCs
     * whose LITTLE cores reach 50% of the fastest core (Dimensity 8500) stay on all cores.
     * FF13_WORKER_BIG_PIN=0/1 overrides for field A/B tests. */
    int pin_workers = rt_affinity_should_pin_workers();
    {
        const char *env = getenv("FF13_WORKER_BIG_PIN");
        if (env && (env[0] == '0' || env[0] == '1') && env[1] == '\0')
            pin_workers = (env[0] == '1');
    }
    if (pin_workers) {
        rt_affinity_pin_big_cores();
        setpriority(PRIO_PROCESS, 0, 1);
        static volatile int s_logged_wpin = 0;
        if (__atomic_exchange_n(&s_logged_wpin, 1, __ATOMIC_ACQ_REL) == 0) {
            LOG("[affinity] Guest worker threads pinned to %d big cores (nice +1)",
                rt_affinity_big_core_count());
        }
    } else {
        rt_affinity_allow_all_cores();
    }
    rt_set_current_thread(gt);
    LOG("[thread] T%u started entry=0x%08X param=0x%08X", gt->guest_tid, entry, param);
    uint32_t ret = rt_invoke(&gt->cpu, entry, 1, &param);
    LOG("[thread] T%u exited code=0x%08X", gt->guest_tid, ret);

    rt_mutex_lock(&w->lock);
    w->signaled = 1;
    if (w->waiters > 0u) rt_cond_broadcast(&w->cond);
    rt_mutex_unlock(&w->lock);
    waitable_release(w);

    rt_thread_free(gt);
    return (void *)(uintptr_t)ret;
}
#endif

SHIM(CreateThread) {
    uint32_t entry = ARG(2);
    uint32_t param = ARG(3);
    uint32_t flags = ARG(4);
    uint32_t tid_ptr = ARG(5);

    uint32_t tid = (uint32_t)__atomic_fetch_add(&g_next_guest_tid, 1, __ATOMIC_RELAXED);
    GuestThread *gt = rt_thread_alloc(tid);
    Waitable *w = waitable_new(H_THREAD);
    w->refs = 2; /* one for handle, one for worker thread */

    ThreadStartArgs *ta = (ThreadStartArgs *)malloc(sizeof(ThreadStartArgs));
    ta->gt = gt;
    ta->entry_va = entry;
    ta->param = param;
    ta->waitable = w;

    if (flags & 4u /* CREATE_SUSPENDED */) {
        LOG("[thread] warning: CREATE_SUSPENDED requested for entry=0x%08X (running immediately in M2)", entry);
    }

#ifdef _WIN32
    uintptr_t hth = _beginthreadex(NULL, 8u * 1024u * 1024u, guest_thread_trampoline, ta, 0, NULL);
    if (!hth) {
        free(ta);
        waitable_release(w);
        waitable_release(w);
        rt_thread_free(gt);
        RET(0, 6);
    }
    CloseHandle((HANDLE)hth);
#else
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 8u * 1024u * 1024u);
    int rc = pthread_create(&th, &attr, guest_thread_trampoline_posix, ta);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(ta);
        waitable_release(w);
        waitable_release(w);
        rt_thread_free(gt);
        RET(0, 6);
    }
    pthread_detach(th);
#endif
    if (tid_ptr) M32(tid_ptr) = tid;
    RET(h_new(H_THREAD, w), 6);
}

SHIM(ExitThread) {
    uint32_t code = ARG(0);
    LOG("[thread] T%u called ExitThread(%u)", cur_guest_tid(c), code);
#ifdef _WIN32
    _endthreadex(code);
#else
    pthread_exit((void *)(uintptr_t)code);
#endif
    RET(0, 1);
}

SHIM(OpenThread) {
    (void)ARG(0); (void)ARG(1); (void)ARG(2);
    Waitable *w = waitable_new(H_THREAD);
    RET(h_new(H_THREAD, w), 3);
}

SHIM(GetCurrentThread)        { RET(W32_CUR_THREAD_HANDLE, 0); }
SHIM(GetCurrentThreadId)      { RET(cur_guest_tid(c), 0); }
SHIM(SetThreadPriority)       { RET(1, 2); }
SHIM(GetThreadPriority)       { RET(0, 1); }
SHIM(SetThreadIdealProcessor) { RET(0, 2); }
SHIM(SetThreadAffinityMask)   { RET(1u, 2); }
SHIM(ResumeThread)            { RET(0u, 1); }
SHIM(DisableThreadLibraryCalls) { RET(1u, 1); }
SHIM(SetErrorMode) {
    static uint32_t s_err_mode = 0;
    uint32_t prev = s_err_mode;
    s_err_mode = ARG(0);
    RET(prev, 1);
}
SHIM(GetSystemInfo) {
    uint32_t p = ARG(0);
    if (p && rt_mem_is_valid_ptr(p, 36u)) {
        memset(MEM + p, 0, 36u);
        M16(p + 0u)  = 0u;      /* PROCESSOR_ARCHITECTURE_INTEL */
        M32(p + 4u)  = 4096u;   /* dwPageSize */
        M32(p + 8u)  = 0x00010000u;
        M32(p + 12u) = 0x7FFEFFFFu;
        M32(p + 16u) = 0x0Fu;   /* dwActiveProcessorMask */
        M32(p + 20u) = 4u;      /* dwNumberOfProcessors */
        M32(p + 24u) = 586u;    /* PROCESSOR_INTEL_PENTIUM */
        M32(p + 28u) = 65536u;  /* dwAllocationGranularity */
        M16(p + 32u) = 6u;      /* wProcessorLevel */
    }
    RET(0u, 1);
}

/* ---- Big-core / LITTLE-core CPU affinity for Android big.LITTLE SoCs ---- */
#ifdef __ANDROID__
#include "android_cpu_topology.h"

static int g_heat_tenths = 0, g_heat_status = -1; /* last report of rt_k32_set_thermal_level() */

static long cpu_mhz(int cpu, const char *file) {
    char path[96];
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/%s", cpu, file);
    return ff13_read_sysfs_long(path) / 1000;
}

/* Clock of the core the caller runs on, to tell a hot phone from a slow scene. Called by one thread, for every [perf]
 * line; every fifth time it also writes the [perf-cpu] line. */
void rt_perf_cpu_clock(int write_line) {
    static long s_lowest = 0, s_highest = 0;
    FF13CpuClock c = { .cpu = sched_getcpu() };
    if (c.cpu < 0) return;
    c.now = cpu_mhz(c.cpu, "scaling_cur_freq");
    if (c.now > 0) {
        if (s_lowest == 0 || c.now < s_lowest) s_lowest = c.now;
        if (c.now > s_highest) s_highest = c.now;
    }
    if (!write_line) return;
    c.lowest      = s_lowest;
    c.highest     = s_highest;
    c.limit       = cpu_mhz(c.cpu, "scaling_max_freq");
    c.max         = cpu_mhz(c.cpu, "cpuinfo_max_freq");
    c.temp_tenths = __atomic_load_n(&g_heat_tenths, __ATOMIC_RELAXED);
    c.heat_status = __atomic_load_n(&g_heat_status, __ATOMIC_RELAXED);
    s_lowest = s_highest = 0;
    char line[256];
    ff13_format_cpu_clock(line, sizeof(line), &c);
    LOG("[perf-cpu] %s", line);
}
static cpu_set_t g_big_cpus;
static cpu_set_t g_little_cpus;
static cpu_set_t g_all_cpus;
static int g_affinity_ready = 0;
static int g_big_core_count = 0;
static int g_little_cap_pct = 0;

void rt_affinity_init(void) {
    if (g_affinity_ready) return;
    int ncpu = (int)sysconf(_SC_NPROCESSORS_CONF);
    if (ncpu <= 0) ncpu = 1;
    if (ncpu > FF13_TOPO_MAX_CPUS) ncpu = FF13_TOPO_MAX_CPUS;

    CPU_ZERO(&g_all_cpus);
    for (int i = 0; i < ncpu; ++i) CPU_SET(i, &g_all_cpus);

    FF13CpuTopologyResult topo;
    ff13_detect_android_cpu_topology(&topo);
    if (!topo.has_split) {
        g_big_cpus = g_all_cpus;
        g_little_cpus = g_all_cpus;
        g_big_core_count = 0;
        g_affinity_ready = 1;
        LOG("[affinity] all %d CPUs uniform (no big-core split, max_cap=%ld max_khz=%ld)",
            ncpu, topo.max_cap, topo.max_khz);
    } else {
        ff13_mask_to_cpuset(topo.big_mask, ncpu, &g_big_cpus);
        ff13_mask_to_cpuset(topo.little_mask, ncpu, &g_little_cpus);
        g_big_core_count = topo.nbig;
        g_little_cap_pct = topo.little_cap_pct;
        g_affinity_ready = 2;
        LOG("[affinity] detected %d big cores + %d LITTLE cores out of %d total CPUs (method=%s max_cap=%ld max_khz=%ld little_cap=%d%% worker_big_pin=%d)",
            topo.nbig, topo.nlittle, ncpu, topo.method, topo.max_cap, topo.max_khz,
            topo.little_cap_pct, ff13_should_pin_workers_big(topo.nbig, topo.little_cap_pct));
    }
}

void rt_affinity_pin_big_cores(void) {
    if (g_affinity_ready == 2) {
        (void)sched_setaffinity(0, sizeof(g_big_cpus), &g_big_cpus);
    }
}

void rt_affinity_pin_little_cores(void) {
    if (g_affinity_ready == 2) {
        (void)sched_setaffinity(0, sizeof(g_little_cpus), &g_little_cpus);
    }
}

void rt_affinity_allow_all_cores(void) {
    if (g_affinity_ready == 2) {
        (void)sched_setaffinity(0, sizeof(g_all_cpus), &g_all_cpus);
    }
}

int rt_affinity_big_core_count(void) {
    return g_big_core_count;
}

int rt_affinity_should_pin_workers(void) {
    return ff13_should_pin_workers_big(g_big_core_count, g_little_cap_pct);
}
#else
void rt_affinity_init(void) {}
void rt_affinity_pin_big_cores(void) {}
void rt_affinity_pin_little_cores(void) {}
void rt_affinity_allow_all_cores(void) {}
int  rt_affinity_big_core_count(void) { return 0; }
int  rt_affinity_should_pin_workers(void) { return 0; }
#endif

static volatile int g_thermal_level = 0;
static volatile int g_thermal_ctrl  = 1;

void rt_k32_set_thermal_level(int level, int control_enabled, int temp_tenths, int os_status) {
    if (level < 0) level = 0;
    if (level > 4) level = 4;
    int ctrl = control_enabled ? 1 : 0;
    int prev_lvl  = __atomic_exchange_n(&g_thermal_level, level, __ATOMIC_ACQ_REL);
    int prev_ctrl = __atomic_exchange_n(&g_thermal_ctrl, ctrl, __ATOMIC_ACQ_REL);
#ifdef __ANDROID__
    __atomic_store_n(&g_heat_tenths, temp_tenths, __ATOMIC_RELAXED);
    __atomic_store_n(&g_heat_status, os_status, __ATOMIC_RELAXED);
#endif
    if (prev_lvl != level || prev_ctrl != ctrl) {
        LOG("[thermal] level=%d ctrl=%d temp=%.1fC os_status=%d",
            level, ctrl, (double)temp_tenths / 10.0, os_status);
    }
}

#ifndef _WIN32
static void sleep0_adaptive(CPU *c) {
    /* Keep main thread T1 low-latency at job barriers. */
    if (cur_guest_tid(c) == 1u) {
        sched_yield();
        return;
    }
    /* Reset streak whenever > 1 ms elapsed since the previous Sleep(0) (thread did real work
     * rather than spinning tightly), so backoff only throttles true idle spin-loops and never
     * stalls active Crystal Tools worker threads that T1 waits on via WaitForSingleObject. */
    uint64_t now_us = k32_mono_us();
    if (t_sleep0_last_us == 0ull || now_us - t_sleep0_last_us > 1000ull) {
        t_sleep0_streak = 0u;
    }
    t_sleep0_last_us = now_us;

    int ctrl = __atomic_load_n(&g_thermal_ctrl, __ATOMIC_ACQUIRE);
    int lvl  = ctrl ? __atomic_load_n(&g_thermal_level, __ATOMIC_ACQUIRE) : 0;
    uint32_t limit   = (lvl >= 3) ? 4u : (lvl == 2 ? 12u : (lvl == 1 ? 16u : 32u));
    long backoff_ns  = (lvl >= 3) ? 250000L : (lvl == 2 ? 100000L : (lvl == 1 ? 50000L : 20000L));
    if (++t_sleep0_streak <= limit) {
        sched_yield();
    } else {
        struct timespec req = { 0, backoff_ns };
        nanosleep(&req, NULL);
    }
}
#endif

SHIM(Sleep) {
    uint32_t ms = ARG(0);
    uint32_t tid = cur_guest_tid(c);
    uint64_t t1_w0 = (tid == 1u && ms > 0u) ? k32_mono_us() : 0ull;
    uint32_t t1_caller = (t1_w0 != 0ull) ? M32(c->r[4]) : 0u;
    if (ms >= 50u) {
        TRACE("[k32] Sleep(%u ms) caller=0x%08X tid=%u", ms, M32(c->r[4]), tid);
    }
#ifdef _WIN32
    Sleep(ms);
#else
    if (ms == 0u) {
        sleep0_adaptive(c);
    } else {
        t_sleep0_streak = 0;
        struct timespec req = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
        nanosleep(&req, NULL);
    }
#endif
    if (t1_w0 != 0ull) record_t1_wait(5u, t1_caller, k32_mono_us() - t1_w0);
    RET(0, 1);
}

SHIM(SleepEx) {
    uint32_t ms = ARG(0);
    uint32_t tid = cur_guest_tid(c);
    uint64_t t1_w0 = (tid == 1u && ms > 0u) ? k32_mono_us() : 0ull;
    uint32_t t1_caller = (t1_w0 != 0ull) ? M32(c->r[4]) : 0u;
#ifdef _WIN32
    Sleep(ms);
#else
    if (ms == 0u) {
        sleep0_adaptive(c);
    } else {
        t_sleep0_streak = 0;
        struct timespec req = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
        nanosleep(&req, NULL);
    }
#endif
    if (t1_w0 != 0ull) record_t1_wait(5u, t1_caller, k32_mono_us() - t1_w0);
    RET(0, 2);
}

SHIM(InterlockedIncrement) {
    uint32_t ptr = ARG(0);
    int32_t v = __atomic_add_fetch((volatile int32_t *)(MEM + ptr), 1, __ATOMIC_SEQ_CST);
    RET((uint32_t)v, 1);
}

SHIM(InterlockedDecrement) {
    uint32_t ptr = ARG(0);
    int32_t v = __atomic_sub_fetch((volatile int32_t *)(MEM + ptr), 1, __ATOMIC_SEQ_CST);
    RET((uint32_t)v, 1);
}

SHIM(InterlockedExchange) {
    uint32_t ptr = ARG(0);
    int32_t val = (int32_t)ARG(1);
    int32_t old = __atomic_exchange_n((volatile int32_t *)(MEM + ptr), val, __ATOMIC_SEQ_CST);
    RET((uint32_t)old, 2);
}

SHIM(InterlockedExchangeAdd) {
    uint32_t ptr = ARG(0);
    int32_t val = (int32_t)ARG(1);
    int32_t old = __atomic_fetch_add((volatile int32_t *)(MEM + ptr), val, __ATOMIC_SEQ_CST);
    RET((uint32_t)old, 2);
}

SHIM(InterlockedCompareExchange) {
    uint32_t ptr = ARG(0);
    int32_t exch = (int32_t)ARG(1);
    int32_t comp = (int32_t)ARG(2);
    __atomic_compare_exchange_n((volatile int32_t *)(MEM + ptr), &comp, exch, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    RET((uint32_t)comp, 3);
}

/* TLS (per-thread slots stored inside TEB expansion area + host shadow) */
#define MAX_TLS_SLOTS 1024u
static uint8_t g_tls_bitmap[MAX_TLS_SLOTS];
static uint32_t g_tls_values[GUEST_MAX_THREADS][MAX_TLS_SLOTS];
static rt_mutex_t g_tls_lock;
static int g_tls_lock_init = 0;

SHIM(TlsAlloc) {
    if (!g_tls_lock_init) { rt_mutex_init(&g_tls_lock); g_tls_lock_init = 1; }
    rt_mutex_lock(&g_tls_lock);
    for (uint32_t i = 0; i < MAX_TLS_SLOTS; ++i) {
        if (!g_tls_bitmap[i]) {
            g_tls_bitmap[i] = 1;
            for (uint32_t t = 0; t < GUEST_MAX_THREADS; ++t) g_tls_values[t][i] = 0u;
            rt_mutex_unlock(&g_tls_lock);
            RET(i, 0);
        }
    }
    rt_mutex_unlock(&g_tls_lock);
    RET(0xFFFFFFFFu, 0);
}

SHIM(TlsGetValue) {
    uint32_t idx = ARG(0);
    GuestThread *gt = (GuestThread *)c->thread;
    rt_set_last_error(c, W32_ERROR_SUCCESS);
    if (!gt || idx >= MAX_TLS_SLOTS) RET(0, 1);
    RET(g_tls_values[gt->slot][idx], 1);
}

SHIM(TlsSetValue) {
    uint32_t idx = ARG(0);
    uint32_t val = ARG(1);
    GuestThread *gt = (GuestThread *)c->thread;
    if (!gt || idx >= MAX_TLS_SLOTS) {
        rt_set_last_error(c, W32_ERROR_INVALID_PARAM);
        RET(0, 2);
    }
    g_tls_values[gt->slot][idx] = val;
    if (idx < 64u && gt->teb_va) {
        M32(gt->teb_va + 0x0E10u + idx * 4u) = val;
    }
    RET(1, 2);
}

SHIM(TlsFree) {
    uint32_t idx = ARG(0);
    if (idx < MAX_TLS_SLOTS && g_tls_lock_init) {
        rt_mutex_lock(&g_tls_lock);
        g_tls_bitmap[idx] = 0;
        rt_mutex_unlock(&g_tls_lock);
        RET(1, 1);
    }
    RET(0, 1);
}

/* =========================================================================
 * Memory & Heap
 * ========================================================================= */
SHIM(VirtualAlloc) {
    const uint32_t base = gvalloc(ARG(0), ARG(1), ARG(2));
    if (base == 0u) rt_set_last_error(c, W32_ERROR_NOT_ENOUGH_MEM);
    RET(base, 4);
}

SHIM(VirtualFree) {
    int ok = gvfree(ARG(0), ARG(1), ARG(2));
    RET(ok ? 1u : 0u, 3);
}

SHIM(HeapCreate)     { RET(W32_PROCESS_HEAP_HANDLE, 3); }
SHIM(GetProcessHeap) { RET(W32_PROCESS_HEAP_HANDLE, 0); }

SHIM(HeapAlloc) {
    uint32_t flags = ARG(1);
    uint32_t sz = ARG(2);
    uint32_t p = gmalloc(sz ? sz : 1u);
    if (p && (flags & 0x08u /* HEAP_ZERO_MEMORY */)) {
        memset(MEM + p, 0, sz);
    }
    RET(p, 3);
}

SHIM(HeapReAlloc) {
    uint32_t flags = ARG(1);
    uint32_t ptr = ARG(2);
    uint32_t sz = ARG(3);
    uint32_t old_sz = ptr ? gsize(ptr) : 0u;
    uint32_t np = grealloc(ptr, sz ? sz : 1u);
    if (np && (flags & 0x08u) && sz > old_sz) {
        memset(MEM + np + old_sz, 0, sz - old_sz);
    }
    RET(np, 4);
}

SHIM(HeapFree) {
    gfree(ARG(2));
    RET(1, 3);
}

SHIM(HeapSize) {
    uint32_t sz = gsize(ARG(2));
    RET(sz, 3);
}

SHIM(LocalAlloc) {
    uint32_t flags = ARG(0);
    uint32_t sz = ARG(1);
    uint32_t p = gmalloc(sz ? sz : 1u);
    if (p && (flags & 0x40u /* LMEM_ZEROINIT */)) {
        memset(MEM + p, 0, sz);
    }
    RET(p, 2);
}

SHIM(LocalFree) {
    gfree(ARG(0));
    RET(0, 1);
}

SHIM(GlobalLock)   { RET(ARG(0), 1); }
SHIM(GlobalUnlock) { RET(0, 1); }

SHIM(GlobalMemoryStatus) {
    uint32_t dst = ARG(0);
    if (dst) {
        M32(dst + 0u)  = 32u;                /* dwLength */
        M32(dst + 4u)  = 25u;                /* dwMemoryLoad */
        M32(dst + 8u)  = 0x7FFFFFFFu;        /* dwTotalPhys (2 GiB - 1) */
        M32(dst + 12u) = 0x60000000u;        /* dwAvailPhys (1.5 GiB) */
        M32(dst + 16u) = 0x7FFFFFFFu;        /* dwTotalPageFile */
        M32(dst + 20u) = 0x60000000u;        /* dwAvailPageFile */
        M32(dst + 24u) = 0x7FFFFFFFu;        /* dwTotalVirtual */
        M32(dst + 28u) = 0x60000000u;        /* dwAvailVirtual */
    }
    RET(0, 1);
}

SHIM(GlobalMemoryStatusEx) {
    uint32_t dst = ARG(0);
    if (!dst) RET(0, 1);
    M32(dst + 0u)  = 64u;
    M32(dst + 4u)  = 25u;
    M64(dst + 8u)  = 2ull * 1024ull * 1024ull * 1024ull;  /* ullTotalPhys */
    M64(dst + 16u) = 1536ull * 1024ull * 1024ull;         /* ullAvailPhys */
    M64(dst + 24u) = 4ull * 1024ull * 1024ull * 1024ull;  /* ullTotalPageFile */
    M64(dst + 32u) = 3ull * 1024ull * 1024ull * 1024ull;  /* ullAvailPageFile */
    M64(dst + 40u) = 2ull * 1024ull * 1024ull * 1024ull;  /* ullTotalVirtual */
    M64(dst + 48u) = 1536ull * 1024ull * 1024ull;         /* ullAvailVirtual */
    M64(dst + 56u) = 0ull;                                /* ullAvailExtendedVirtual */
    RET(1, 1);
}

SHIM(IsBadReadPtr) {
    uint32_t ptr = ARG(0);
    uint32_t len = ARG(1);
    if (!len) RET(0, 2);
    RET(rt_mem_is_valid_ptr(ptr, len) ? 0u : 1u, 2);
}

/* =========================================================================
 * File I/O & Find & File Mapping (with unconditional failure logging)
 * ========================================================================= */
SHIM(CreateFileA) {
    const char *gname = GSTR(ARG(0));
    uint32_t access = ARG(1);
    uint32_t share  = ARG(2);
    uint32_t disp   = ARG(4);
    uint32_t flags  = ARG(5);

    if (!gname) {
        rt_log("[file] CreateFileA FAILED: <NULL> (access=0x%X disp=%u)", access, disp);
        rt_set_last_error(c, W32_ERROR_INVALID_PARAM);
        RET(W32_INVALID_HANDLE_VALUE, 7);
    }

    char hpath[1024];
    rt_host_path(gname, hpath, sizeof(hpath));
    const RtModsOverlay *mods = NULL;
    if (g_rt_mods_files && !(access & 0x40000000u) && disp == 3u) mods = rt_mods_open(hpath, sizeof(hpath)); /* OPEN_EXISTING */

#ifdef _WIN32
    /* Strip overlapped flag if not needed? Keep exact flags except async issues for now. */
    DWORD safe_flags = flags & ~FILE_FLAG_OVERLAPPED;
    HANDLE h = CreateFileA(hpath, access, share ? share : FILE_SHARE_READ, NULL, disp, safe_flags, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        /* Unconditional log of failed CreateFileA per M2.3 diagnostics. */
        rt_log("[file] CreateFileA FAILED: guest=\"%s\" host=\"%s\" (access=0x%X disp=%u err=%lu)",
               gname, hpath, access, disp, (unsigned long)err);
        rt_set_last_error(c, (uint32_t)err);
        RET(W32_INVALID_HANDLE_VALUE, 7);
    }
    GuestFile *gf = (GuestFile *)calloc(1, sizeof(GuestFile));
    gf->h = h;
    gf->mods = mods;
    snprintf(gf->path, sizeof(gf->path), "%s", hpath);
    uint32_t gh = h_new(H_FILE, gf);
    LOG("[file] CreateFileA OK: \"%s\" -> handle=0x%X (access=0x%X disp=%u)", gname, gh, access, disp);
    rt_set_last_error(c, W32_ERROR_SUCCESS);
    RET(gh, 7);
#else
    (void)share; (void)flags;
    int oflags = 0;
    int want_read  = (access & 0x80000000u) != 0u;
    int want_write = (access & 0x40000000u) != 0u;
    if (want_read && want_write) oflags = O_RDWR;
    else if (want_write)         oflags = O_WRONLY;
    else                         oflags = O_RDONLY;
    switch (disp) {
    case 1u: oflags |= O_CREAT | O_EXCL;  break;
    case 2u: oflags |= O_CREAT | O_TRUNC; break;
    case 3u: break;
    case 4u: oflags |= O_CREAT;           break;
    case 5u: oflags |= O_TRUNC;           break;
    default: break;
    }
    int fd = open(hpath, oflags, 0644);
    if (fd < 0 && errno == ENOENT && (oflags & O_CREAT)) {
        /* Auto-create missing intermediate save/cache directories (e.g. SquareEnix/FinalFantasyXIII/save)
         * and retry open(), while also preserving Win32 ERROR_PATH_NOT_FOUND (3) if still unreachable. */
        ensure_parent_dirs_host(hpath);
        fd = open(hpath, oflags, 0644);
    }
    if (fd < 0) {
        int saved_err = errno;
        uint32_t werr = errno_to_w32_for_path(saved_err, hpath);
        rt_log("[file] CreateFileA FAILED: guest=\"%s\" host=\"%s\" (access=0x%X disp=%u errno=%d werr=%u)",
               gname, hpath, access, disp, saved_err, werr);
        rt_set_last_error(c, werr);
        RET(W32_INVALID_HANDLE_VALUE, 7);
    }
    GuestFile *gf = (GuestFile *)calloc(1, sizeof(GuestFile));
    gf->fd = fd;
    gf->mods = mods;
    snprintf(gf->path, sizeof(gf->path), "%s", hpath);
    uint32_t gh = h_new(H_FILE, gf);
    LOG("[file] CreateFileA OK: \"%s\" -> handle=0x%X (access=0x%X disp=%u)", gname, gh, access, disp);
    rt_set_last_error(c, W32_ERROR_SUCCESS);
    RET(gh, 7);
#endif
}

/* Files from mods have positions after the end of the archive. -1: the position is in the archive itself. */
static int64_t read_from_mods(GuestFile *gf, uint32_t buf, uint32_t nbytes) {
#ifdef _WIN32
    LARGE_INTEGER at, none = { .QuadPart = 0 };
    if (!SetFilePointerEx(gf->h, none, &at, FILE_CURRENT)) return -1;
    const int64_t got = rt_mods_files_read(gf->mods, (uint64_t)at.QuadPart, MEM + buf, nbytes);
    LARGE_INTEGER step = { .QuadPart = got };
    if (got > 0) SetFilePointerEx(gf->h, step, NULL, FILE_CURRENT);
#else
    const off_t at = lseek(gf->fd, 0, SEEK_CUR);
    if (at < 0) return -1;
    const int64_t got = rt_mods_files_read(gf->mods, (uint64_t)at, MEM + buf, nbytes);
    if (got > 0) lseek(gf->fd, (off_t)got, SEEK_CUR);
#endif
    return got;
}

SHIM(ReadFile) {
    uint32_t h = ARG(0);
    uint32_t buf = ARG(1);
    uint32_t nbytes = ARG(2);
    uint32_t nread_ptr = ARG(3);
    GuestFile *gf = (GuestFile *)h_get(h, H_FILE);
    if (!gf || (!buf && nbytes)) {
        rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
        RET(0, 5);
    }
    if (gf->mods) {
        const int64_t got = read_from_mods(gf, buf, nbytes);
        if (got >= 0) {
            if (nread_ptr) M32(nread_ptr) = (uint32_t)got;
            RET(1u, 5);
        }
    }
#ifdef _WIN32
    DWORD nr = 0;
    BOOL ok = ReadFile(gf->h, MEM + buf, nbytes, &nr, NULL);
    if (nread_ptr) M32(nread_ptr) = (uint32_t)nr;
    if (!ok) rt_set_last_error(c, (uint32_t)GetLastError());
    RET(ok ? 1u : 0u, 5);
#else
    ssize_t r = read(gf->fd, MEM + buf, nbytes);
    if (r < 0) {
        rt_set_last_error(c, errno_to_w32(errno));
        if (nread_ptr) M32(nread_ptr) = 0u;
        RET(0, 5);
    }
    if (nread_ptr) M32(nread_ptr) = (uint32_t)r;
    RET(1u, 5);
#endif
}

SHIM(WriteFile) {
    uint32_t h = ARG(0);
    uint32_t buf = ARG(1);
    uint32_t nbytes = ARG(2);
    uint32_t nwritten_ptr = ARG(3);

    if (h == W32_STD_OUTPUT_HANDLE || h == W32_STD_ERROR_HANDLE) {
        if (buf && nbytes) fwrite(MEM + buf, 1, nbytes, stderr);
        if (nwritten_ptr) M32(nwritten_ptr) = nbytes;
        RET(1, 5);
    }

    GuestFile *gf = (GuestFile *)h_get(h, H_FILE);
    if (!gf || (!buf && nbytes)) {
        rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
        RET(0, 5);
    }
#ifdef _WIN32
    DWORD nw = 0;
    BOOL ok = WriteFile(gf->h, MEM + buf, nbytes, &nw, NULL);
    if (nwritten_ptr) M32(nwritten_ptr) = (uint32_t)nw;
    if (!ok) rt_set_last_error(c, (uint32_t)GetLastError());
    RET(ok ? 1u : 0u, 5);
#else
    ssize_t w = write(gf->fd, MEM + buf, nbytes);
    if (w < 0) {
        rt_set_last_error(c, errno_to_w32(errno));
        if (nwritten_ptr) M32(nwritten_ptr) = 0u;
        RET(0, 5);
    }
    if (nwritten_ptr) M32(nwritten_ptr) = (uint32_t)w;
    RET(1u, 5);
#endif
}

SHIM(SetFilePointer) {
    uint32_t h = ARG(0);
    int32_t dist_lo = (int32_t)ARG(1);
    uint32_t dist_hi_ptr = ARG(2);
    uint32_t method = ARG(3);
    GuestFile *gf = (GuestFile *)h_get(h, H_FILE);
    if (!gf) {
        rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
        RET(0xFFFFFFFFu, 4);
    }
#ifdef _WIN32
    LONG hi = dist_hi_ptr ? (LONG)(int32_t)M32(dist_hi_ptr) : 0;
    DWORD res = SetFilePointer(gf->h, (LONG)dist_lo, dist_hi_ptr ? &hi : NULL, method);
    if (dist_hi_ptr) M32(dist_hi_ptr) = (uint32_t)(int32_t)hi;
    if (res == INVALID_SET_FILE_POINTER) rt_set_last_error(c, (uint32_t)GetLastError());
    RET((uint32_t)res, 4);
#else
    int whence = (method == 1u) ? SEEK_CUR : (method == 2u) ? SEEK_END : SEEK_SET;
    int64_t dist = dist_hi_ptr
        ? (((int64_t)(int32_t)M32(dist_hi_ptr) << 32) | (uint32_t)dist_lo)
        : (int64_t)dist_lo;
    off_t np = lseek(gf->fd, (off_t)dist, whence);
    if (np == (off_t)-1) {
        rt_set_last_error(c, errno_to_w32(errno));
        RET(0xFFFFFFFFu, 4);
    }
    if (dist_hi_ptr) M32(dist_hi_ptr) = (uint32_t)((uint64_t)np >> 32);
    RET((uint32_t)np, 4);
#endif
}

SHIM(SetFilePointerEx) {
    uint32_t h = ARG(0);
    uint32_t dist_lo = ARG(1);
    uint32_t dist_hi = ARG(2);
    uint32_t new_pos_ptr = ARG(3);
    uint32_t method = ARG(4);
    GuestFile *gf = (GuestFile *)h_get(h, H_FILE);
    if (!gf) {
        rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
        RET(0, 5);
    }
#ifdef _WIN32
    LARGE_INTEGER dist, newpos;
    dist.LowPart = dist_lo;
    dist.HighPart = (LONG)(int32_t)dist_hi;
    BOOL ok = SetFilePointerEx(gf->h, dist, &newpos, method);
    if (ok && new_pos_ptr) M64(new_pos_ptr) = (uint64_t)newpos.QuadPart;
    if (!ok) rt_set_last_error(c, (uint32_t)GetLastError());
    RET(ok ? 1u : 0u, 5);
#else
    int whence = (method == 1u) ? SEEK_CUR : (method == 2u) ? SEEK_END : SEEK_SET;
    int64_t dist = ((int64_t)(int32_t)dist_hi << 32) | (uint64_t)dist_lo;
    off_t np = lseek(gf->fd, (off_t)dist, whence);
    if (np == (off_t)-1) {
        rt_set_last_error(c, errno_to_w32(errno));
        RET(0, 5);
    }
    if (new_pos_ptr) M64(new_pos_ptr) = (uint64_t)np;
    RET(1u, 5);
#endif
}

SHIM(SetEndOfFile) {
    GuestFile *gf = (GuestFile *)h_get(ARG(0), H_FILE);
    if (!gf) RET(0, 1);
#ifdef _WIN32
    BOOL ok = SetEndOfFile(gf->h);
    if (!ok) rt_set_last_error(c, (uint32_t)GetLastError());
    RET(ok ? 1u : 0u, 1);
#else
    off_t cur = lseek(gf->fd, 0, SEEK_CUR);
    int ok = (cur != (off_t)-1 && ftruncate(gf->fd, cur) == 0);
    if (!ok) rt_set_last_error(c, errno_to_w32(errno));
    RET(ok ? 1u : 0u, 1);
#endif
}

SHIM(FlushFileBuffers) {
    uint32_t h = ARG(0);
    if (h == W32_STD_OUTPUT_HANDLE || h == W32_STD_ERROR_HANDLE) {
        fflush(stderr);
        RET(1, 1);
    }
    GuestFile *gf = (GuestFile *)h_get(h, H_FILE);
    if (!gf) RET(0, 1);
#ifdef _WIN32
    RET(FlushFileBuffers(gf->h) ? 1u : 0u, 1);
#else
    RET(1, 1);
#endif
}

SHIM(GetFileType) {
    uint32_t h = ARG(0);
    if (h == W32_STD_INPUT_HANDLE || h == W32_STD_OUTPUT_HANDLE || h == W32_STD_ERROR_HANDLE) {
        RET(2u /* FILE_TYPE_CHAR */, 1);
    }
    if (h_get(h, H_FILE)) RET(1u /* FILE_TYPE_DISK */, 1);
    RET(0u /* FILE_TYPE_UNKNOWN */, 1);
}

SHIM(GetFileTime) {
    GuestFile *gf = (GuestFile *)h_get(ARG(0), H_FILE);
    uint32_t p_create = ARG(1), p_access = ARG(2), p_write = ARG(3);
    if (!gf) RET(0, 4);
#ifdef _WIN32
    FILETIME ftc, fta, ftw;
    if (!GetFileTime(gf->h, &ftc, &fta, &ftw)) {
        rt_set_last_error(c, (uint32_t)GetLastError());
        RET(0, 4);
    }
    if (p_create) { M32(p_create) = ftc.dwLowDateTime; M32(p_create + 4u) = ftc.dwHighDateTime; }
    if (p_access) { M32(p_access) = fta.dwLowDateTime; M32(p_access + 4u) = fta.dwHighDateTime; }
    if (p_write)  { M32(p_write)  = ftw.dwLowDateTime; M32(p_write + 4u)  = ftw.dwHighDateTime; }
    RET(1, 4);
#else
    struct stat st;
    if (fstat(gf->fd, &st) != 0) {
        rt_set_last_error(c, errno_to_w32(errno));
        RET(0, 4);
    }
    uint64_t ft_m = (uint64_t)st.st_mtime * 10000000ull + 116444736000000000ull;
    uint64_t ft_a = (uint64_t)st.st_atime * 10000000ull + 116444736000000000ull;
    if (p_create) M64(p_create) = ft_m;
    if (p_access) M64(p_access) = ft_a;
    if (p_write)  M64(p_write)  = ft_m;
    RET(1, 4);
#endif
}

SHIM(FileTimeToLocalFileTime) {
    uint32_t src = ARG(0), dst = ARG(1);
    if (!src || !dst) RET(0, 2);
#ifdef _WIN32
    FILETIME in, out;
    in.dwLowDateTime = M32(src);
    in.dwHighDateTime = M32(src + 4u);
    BOOL ok = FileTimeToLocalFileTime(&in, &out);
    if (ok) { M32(dst) = out.dwLowDateTime; M32(dst + 4u) = out.dwHighDateTime; }
    RET(ok ? 1u : 0u, 2);
#else
    M64(dst) = M64(src);
    RET(1, 2);
#endif
}

SHIM(FileTimeToSystemTime) {
    uint32_t src = ARG(0), dst = ARG(1);
    if (!src || !dst) RET(0, 2);
#ifdef _WIN32
    FILETIME in;
    SYSTEMTIME st;
    in.dwLowDateTime = M32(src);
    in.dwHighDateTime = M32(src + 4u);
    BOOL ok = FileTimeToSystemTime(&in, &st);
    if (ok) {
        M16(dst + 0u)  = st.wYear;
        M16(dst + 2u)  = st.wMonth;
        M16(dst + 4u)  = st.wDayOfWeek;
        M16(dst + 6u)  = st.wDay;
        M16(dst + 8u)  = st.wHour;
        M16(dst + 10u) = st.wMinute;
        M16(dst + 12u) = st.wSecond;
        M16(dst + 14u) = st.wMilliseconds;
    }
    RET(ok ? 1u : 0u, 2);
#else
    uint64_t ft = M64(src);
    time_t sec = (ft >= 116444736000000000ull)
        ? (time_t)((ft - 116444736000000000ull) / 10000000ull) : 0;
    struct tm tm_val;
    gmtime_r(&sec, &tm_val);
    M16(dst + 0u)  = (uint16_t)(tm_val.tm_year + 1900);
    M16(dst + 2u)  = (uint16_t)(tm_val.tm_mon + 1);
    M16(dst + 4u)  = (uint16_t)tm_val.tm_wday;
    M16(dst + 6u)  = (uint16_t)tm_val.tm_mday;
    M16(dst + 8u)  = (uint16_t)tm_val.tm_hour;
    M16(dst + 10u) = (uint16_t)tm_val.tm_min;
    M16(dst + 12u) = (uint16_t)tm_val.tm_sec;
    M16(dst + 14u) = (uint16_t)((ft / 10000ull) % 1000ull);
    RET(1, 2);
#endif
}

SHIM(DeleteFileA) {
    const char *gname = GSTR(ARG(0));
    char hpath[1024];
    if (!gname || !rt_host_path(gname, hpath, sizeof(hpath))) RET(0, 1);
#ifdef _WIN32
    BOOL ok = DeleteFileA(hpath);
    if (!ok) rt_set_last_error(c, (uint32_t)GetLastError());
    RET(ok ? 1u : 0u, 1);
#else
    int ok = (unlink(hpath) == 0);
    if (!ok) rt_set_last_error(c, errno_to_w32(errno));
    RET(ok ? 1u : 0u, 1);
#endif
}

SHIM(CreateDirectoryA) {
    const char *gname = GSTR(ARG(0));
    char hpath[1024];
    if (!gname || !rt_host_path(gname, hpath, sizeof(hpath))) RET(0, 2);
#ifdef _WIN32
    BOOL ok = CreateDirectoryA(hpath, NULL);
    if (!ok) rt_set_last_error(c, (uint32_t)GetLastError());
    RET(ok ? 1u : 0u, 2);
#else
    int existed = 0;
    int ok = mkdir_recursive_host(hpath, &existed);
    if (!ok) {
        rt_set_last_error(c, errno_to_w32_for_path(errno, hpath));
        RET(0u, 2);
    }
    if (existed) {
        rt_set_last_error(c, W32_ERROR_ALREADY_EXISTS);
        RET(0u, 2);
    }
    rt_set_last_error(c, W32_ERROR_SUCCESS);
    RET(1u, 2);
#endif
}

SHIM(GetFileAttributesA) {
    const char *gname = GSTR(ARG(0));
    char hpath[1024];
    if (!gname || !rt_host_path(gname, hpath, sizeof(hpath))) RET(0xFFFFFFFFu, 1);
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(hpath);
    if (attr == INVALID_FILE_ATTRIBUTES) rt_set_last_error(c, (uint32_t)GetLastError());
    RET((uint32_t)attr, 1);
#else
    struct stat st;
    if (stat(hpath, &st) != 0) {
        rt_set_last_error(c, errno_to_w32_for_path(errno, hpath));
        RET(0xFFFFFFFFu, 1);
    }
    RET(S_ISDIR(st.st_mode) ? 0x10u : 0x80u, 1);
#endif
}

SHIM(GetFullPathNameA) {
    const char *gname = GSTR(ARG(0));
    uint32_t buflen = ARG(1);
    uint32_t buf_va = ARG(2);
    uint32_t filepart_va = ARG(3);
    if (!gname) RET(0, 4);
#ifdef _WIN32
    char tmp[1024];
    LPSTR fp = NULL;
    DWORD n = GetFullPathNameA(gname, sizeof(tmp), tmp, &fp);
    if (!n) {
        rt_set_last_error(c, (uint32_t)GetLastError());
        RET(0, 4);
    }
    if (buf_va && buflen > n) {
        memcpy(MEM + buf_va, tmp, n + 1u);
        if (filepart_va) {
            M32(filepart_va) = fp ? (buf_va + (uint32_t)(fp - tmp)) : 0u;
        }
        RET((uint32_t)n, 4);
    }
    RET((uint32_t)(n + 1u), 4);
#else
    char tmp[1024];
    char hpath[1024];
    rt_host_path(gname, hpath, sizeof(hpath));
    if (hpath[0] == '/') {
        snprintf(tmp, sizeof(tmp), "%s", hpath);
    } else {
        char cwd[512] = "";
        if (!getcwd(cwd, sizeof(cwd))) snprintf(cwd, sizeof(cwd), "%s", g_rt_cfg.bin_dir);
        snprintf(tmp, sizeof(tmp), "%s/%s", cwd, hpath);
    }
    uint32_t n = (uint32_t)strlen(tmp);
    if (buf_va && buflen > n) {
        memcpy(MEM + buf_va, tmp, n + 1u);
        if (filepart_va) {
            char *sl = strrchr(tmp, '/');
            M32(filepart_va) = sl ? (buf_va + (uint32_t)(sl - tmp + 1)) : buf_va;
        }
        RET(n, 4);
    }
    RET(n + 1u, 4);
#endif
}

SHIM(GetCurrentDirectoryA) {
    uint32_t buflen = ARG(0);
    uint32_t buf_va = ARG(1);
#ifdef _WIN32
    char tmp[1024];
    DWORD n = GetCurrentDirectoryA(sizeof(tmp), tmp);
    if (buf_va && buflen > n) {
        memcpy(MEM + buf_va, tmp, n + 1u);
        RET((uint32_t)n, 2);
    }
    RET((uint32_t)(n + 1u), 2);
#else
    char tmp[1024];
    if (!getcwd(tmp, sizeof(tmp))) snprintf(tmp, sizeof(tmp), "%s", g_rt_cfg.bin_dir);
    uint32_t n = (uint32_t)strlen(tmp);
    if (buf_va && buflen > n) {
        memcpy(MEM + buf_va, tmp, n + 1u);
        RET(n, 2);
    }
    RET(n + 1u, 2);
#endif
}

SHIM(SetCurrentDirectoryA) {
    const char *gname = GSTR(ARG(0));
    if (!gname) RET(0, 1);
#ifdef _WIN32
    BOOL ok = SetCurrentDirectoryA(gname);
    if (!ok) rt_set_last_error(c, (uint32_t)GetLastError());
    LOG("[file] SetCurrentDirectoryA(\"%s\") -> %d", gname, ok ? 1 : 0);
    RET(ok ? 1u : 0u, 1);
#else
    char hpath[1024];
    rt_host_path(gname, hpath, sizeof(hpath));
    int ok = (chdir(hpath) == 0);
    if (!ok) rt_set_last_error(c, errno_to_w32(errno));
    LOG("[file] SetCurrentDirectoryA(\"%s\" -> \"%s\") -> %d", gname, hpath, ok);
    RET(ok ? 1u : 0u, 1);
#endif
}

#ifdef _WIN32
static void write_find_data_a(uint32_t dst_va, const WIN32_FIND_DATAA *fd) {
    memset(MEM + dst_va, 0, 320);
    M32(dst_va + 0u)  = fd->dwFileAttributes;
    M32(dst_va + 4u)  = fd->ftCreationTime.dwLowDateTime;
    M32(dst_va + 8u)  = fd->ftCreationTime.dwHighDateTime;
    M32(dst_va + 12u) = fd->ftLastAccessTime.dwLowDateTime;
    M32(dst_va + 16u) = fd->ftLastAccessTime.dwHighDateTime;
    M32(dst_va + 20u) = fd->ftLastWriteTime.dwLowDateTime;
    M32(dst_va + 24u) = fd->ftLastWriteTime.dwHighDateTime;
    M32(dst_va + 28u) = fd->nFileSizeHigh;
    M32(dst_va + 32u) = fd->nFileSizeLow;
    M32(dst_va + 36u) = fd->dwReserved0;
    M32(dst_va + 40u) = fd->dwReserved1;
    memcpy(MEM + dst_va + 44u, fd->cFileName, 260);
    memcpy(MEM + dst_va + 304u, fd->cAlternateFileName, 14);
}
#else
static void write_find_data_posix(uint32_t dst_va, const char *dir_path, const char *name) {
    memset(MEM + dst_va, 0, 320);
    char full[1280];
    snprintf(full, sizeof(full), "%s/%s", dir_path, name);
    struct stat st;
    uint32_t attr = 0x80u;
    uint64_t sz = 0, ft = 116444736000000000ull;
    if (stat(full, &st) == 0) {
        if (S_ISDIR(st.st_mode)) attr = 0x10u;
        sz = (uint64_t)st.st_size;
        ft = (uint64_t)st.st_mtime * 10000000ull + 116444736000000000ull;
    }
    M32(dst_va + 0u)  = attr;
    M64(dst_va + 4u)  = ft;
    M64(dst_va + 12u) = ft;
    M64(dst_va + 20u) = ft;
    M32(dst_va + 28u) = (uint32_t)(sz >> 32);
    M32(dst_va + 32u) = (uint32_t)sz;
    snprintf((char *)(MEM + dst_va + 44u), 260, "%s", name);
}

static int posix_find_next(GuestFind *gf, uint32_t dst_va) {
    struct dirent *de;
    while ((de = readdir(gf->dir)) != NULL) {
        if (fnmatch(gf->pattern, de->d_name, FNM_CASEFOLD) == 0 ||
            strcmp(gf->pattern, "*.*") == 0) {
            write_find_data_posix(dst_va, gf->dir_path, de->d_name);
            return 1;
        }
    }
    return 0;
}
#endif

SHIM(FindFirstFileA) {
    const char *pat = GSTR(ARG(0));
    uint32_t dst = ARG(1);
    if (!pat || !dst) {
        rt_log("[file] FindFirstFileA FAILED: <NULL>");
        rt_set_last_error(c, W32_ERROR_INVALID_PARAM);
        RET(W32_INVALID_HANDLE_VALUE, 2);
    }
    char hpath[1024];
    rt_host_path(pat, hpath, sizeof(hpath));
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(hpath, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        /* Unconditional log of failed FindFirstFileA per M2.3 diagnostics. */
        rt_log("[file] FindFirstFileA FAILED: guest=\"%s\" host=\"%s\" (err=%lu)",
               pat, hpath, (unsigned long)err);
        rt_set_last_error(c, (uint32_t)err);
        RET(W32_INVALID_HANDLE_VALUE, 2);
    }
    write_find_data_a(dst, &fd);
    GuestFind *gf = (GuestFind *)calloc(1, sizeof(GuestFind));
    gf->h = h;
    RET(h_new(H_FIND, gf), 2);
#else
    char dirp[1024], mask[256];
    char *sl = strrchr(hpath, '/');
    if (sl) {
        size_t dl = (size_t)(sl - hpath);
        if (dl == 0) { dirp[0] = '/'; dirp[1] = '\0'; }
        else { if (dl >= sizeof(dirp)) dl = sizeof(dirp) - 1u; memcpy(dirp, hpath, dl); dirp[dl] = '\0'; }
        snprintf(mask, sizeof(mask), "%s", sl + 1);
    } else {
        snprintf(dirp, sizeof(dirp), ".");
        snprintf(mask, sizeof(mask), "%s", hpath);
    }
    DIR *d = opendir(dirp);
    if (!d) {
        rt_log("[file] FindFirstFileA FAILED: guest=\"%s\" host=\"%s\" (errno=%d)", pat, hpath, errno);
        rt_set_last_error(c, errno_to_w32(errno));
        RET(W32_INVALID_HANDLE_VALUE, 2);
    }
    GuestFind *gf = (GuestFind *)calloc(1, sizeof(GuestFind));
    gf->dir = d;
    snprintf(gf->dir_path, sizeof(gf->dir_path), "%s", dirp);
    snprintf(gf->pattern, sizeof(gf->pattern), "%s", mask);
    if (!posix_find_next(gf, dst)) {
        closedir(d);
        free(gf);
        rt_set_last_error(c, W32_ERROR_FILE_NOT_FOUND);
        RET(W32_INVALID_HANDLE_VALUE, 2);
    }
    RET(h_new(H_FIND, gf), 2);
#endif
}

SHIM(FindNextFileA) {
    GuestFind *gf = (GuestFind *)h_get(ARG(0), H_FIND);
    uint32_t dst = ARG(1);
    if (!gf || !dst) {
        rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
        RET(0, 2);
    }
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    if (!FindNextFileA(gf->h, &fd)) {
        rt_set_last_error(c, (uint32_t)GetLastError());
        RET(0, 2);
    }
    write_find_data_a(dst, &fd);
    RET(1, 2);
#else
    if (!posix_find_next(gf, dst)) {
        rt_set_last_error(c, W32_ERROR_NO_MORE_FILES);
        RET(0, 2);
    }
    RET(1, 2);
#endif
}

SHIM(FindClose) {
    int ok = h_close(ARG(0));
    RET(ok ? 1u : 0u, 1);
}

SHIM(GetDiskFreeSpaceExA) {
    uint32_t p_avail = ARG(1), p_total = ARG(2), p_free = ARG(3);
    uint64_t avail = 64ull * 1024ull * 1024ull * 1024ull;
    if (p_avail) M64(p_avail) = avail;
    if (p_total) M64(p_total) = avail * 2ull;
    if (p_free)  M64(p_free)  = avail;
    RET(1, 4);
}

SHIM(GetDriveTypeA) {
    RET(3u /* DRIVE_FIXED */, 1);
}

SHIM(CreateFileMappingA) {
    uint32_t hfile = ARG(0);
    uint32_t max_lo = ARG(4);
    GuestMapping *gm = (GuestMapping *)calloc(1, sizeof(GuestMapping));
    gm->file = (hfile != W32_INVALID_HANDLE_VALUE) ? (GuestFile *)h_get(hfile, H_FILE) : NULL;
    gm->max_size = max_lo;
    if (gm->file && !gm->max_size) {
#ifdef _WIN32
        LARGE_INTEGER fsz;
        if (GetFileSizeEx(gm->file->h, &fsz)) {
            gm->max_size = (uint32_t)fsz.QuadPart;
        }
#else
        struct stat st;
        if (fstat(gm->file->fd, &st) == 0) {
            gm->max_size = (uint32_t)st.st_size;
        }
#endif
    }
    if (!gm->max_size) gm->max_size = 0x10000u;
    RET(h_new(H_MAPPING, gm), 6);
}

SHIM(MapViewOfFile) {
    GuestMapping *gm = (GuestMapping *)h_get(ARG(0), H_MAPPING);
    uint32_t off_hi = ARG(2), off_lo = ARG(3), nbytes = ARG(4);
    if (!gm) {
        rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
        RET(0, 5);
    }
    uint32_t map_sz = nbytes ? nbytes : gm->max_size;
    uint32_t va = gmap_reserve_and_commit(map_sz);
    if (!va) RET(0, 5);
    if (gm->file) {
#ifdef _WIN32
        LARGE_INTEGER pos, saved;
        pos.QuadPart = 0;
        SetFilePointerEx(gm->file->h, pos, &saved, FILE_CURRENT);
        pos.LowPart = off_lo;
        pos.HighPart = (LONG)(int32_t)off_hi;
        SetFilePointerEx(gm->file->h, pos, NULL, FILE_BEGIN);
        DWORD nr = 0;
        ReadFile(gm->file->h, MEM + va, map_sz, &nr, NULL);
        SetFilePointerEx(gm->file->h, saved, NULL, FILE_BEGIN);
#else
        off_t off = (off_t)(((uint64_t)off_hi << 32) | (uint64_t)off_lo);
        (void)pread(gm->file->fd, MEM + va, map_sz, off);
#endif
    }
    gm->mapped_va = va;
    gm->mapped_size = map_sz;
    RET(va, 5);
}

SHIM(UnmapViewOfFile) {
    gmap_release(ARG(0));
    RET(1, 1);
}

/* =========================================================================
 * Process, Module, Dynamic Load, Console, Env
 * ========================================================================= */
SHIM(ExitProcess) {
    uint32_t code = ARG(0);
    LOG("[k32] ExitProcess(%u) called from 0x%08X", code, M32(c->r[4]));
    rt_diag_flush();
    exit((int)code);
}

SHIM(TerminateProcess) {
    uint32_t code = ARG(1);
    LOG("[k32] TerminateProcess(%u) called from 0x%08X", code, M32(c->r[4]));
    rt_diag_flush();
    exit((int)code);
}

SHIM(GetCurrentProcess)   { RET(W32_CUR_PROCESS_HANDLE, 0); }
SHIM(GetCurrentProcessId) { RET(0x1000u, 0); }

SHIM(GetProcessAffinityMask) {
    uint32_t p_proc = ARG(1), p_sys = ARG(2);
    if (p_proc) M32(p_proc) = 0x0Fu;
    if (p_sys)  M32(p_sys)  = 0x0Fu;
    RET(1, 3);
}

SHIM(GetCommandLineA) {
    RET(g_guest_cmdline_a, 0);
}

SHIM(GetStartupInfoA) {
    uint32_t dst = ARG(0);
    if (dst) {
        memset(MEM + dst, 0, 68);
        M32(dst + 0u) = 68u; /* cb */
    }
    RET(0, 1);
}

SHIM(GetEnvironmentStrings)   { RET(g_guest_env_a, 0); }
SHIM(FreeEnvironmentStringsA) { RET(1, 1); }
SHIM(GetEnvironmentStringsW)  { RET(g_guest_env_w, 0); }
SHIM(FreeEnvironmentStringsW) { RET(1, 1); }
SHIM(SetEnvironmentVariableA) { RET(1, 2); }
SHIM(GetEnvironmentVariableA) {
    const char *name = GSTR(ARG(0));
    uint32_t dst = ARG(1), cap = ARG(2);
    const char *val = name ? getenv(name) : NULL;
    if (!val) {
        rt_set_last_error(c, 203u /* ERROR_ENVVAR_NOT_FOUND */);
        RET(0u, 3);
    }
    uint32_t len = (uint32_t)strlen(val);
    if (dst && cap > len) {
        memcpy(MEM + dst, val, len + 1u);
        RET(len, 3);
    }
    RET(len + 1u, 3);
}
SHIM(SetHandleCount)          { RET(ARG(0), 1); }
SHIM(GetStdHandle)            { RET(ARG(0), 1); }
SHIM(SetStdHandle)            { RET(1, 2); }
SHIM(GetConsoleMode)          { uint32_t p = ARG(1); if (p) M32(p) = 0; RET(0, 2); }
SHIM(GetConsoleCP)            { RET(1252u, 0); }
SHIM(GetConsoleOutputCP)      { RET(1252u, 0); }

SHIM(WriteConsoleA) {
    const char *s = GSTR(ARG(1));
    uint32_t n = ARG(2), nw = ARG(3);
    if (s && n) fwrite(s, 1, n, stderr);
    if (nw) M32(nw) = n;
    RET(1, 5);
}

SHIM(WriteConsoleW) {
    const uint16_t *w = GWSTR(ARG(1));
    uint32_t n = ARG(2), nw = ARG(3);
    if (w && n) {
        for (uint32_t i = 0; i < n; ++i) fputc(w[i] < 128u ? (char)w[i] : '?', stderr);
    }
    if (nw) M32(nw) = n;
    RET(1, 5);
}

SHIM(OutputDebugStringA) {
    const char *s = GSTR(ARG(0));
    if (s) LOG("[OutputDebugStringA] %s", s);
    RET(0, 1);
}

SHIM(IsDebuggerPresent) { RET(0, 0); }

SHIM(GetSystemDirectoryA) {
    const char *sysdir = "C:\\Windows\\System32";
    uint32_t dst = ARG(0), cap = ARG(1);
    uint32_t len = (uint32_t)strlen(sysdir);
    if (dst && cap > len) {
        memcpy(MEM + dst, sysdir, len + 1u);
        RET(len, 2);
    }
    RET(len + 1u, 2);
}

SHIM(GetWindowsDirectoryA) {
    const char *windir = "C:\\Windows";
    uint32_t dst = ARG(0), cap = ARG(1);
    uint32_t len = (uint32_t)strlen(windir);
    if (dst && cap > len) {
        memcpy(MEM + dst, windir, len + 1u);
        RET(len, 2);
    }
    RET(len + 1u, 2);
}

static uint32_t open_fake_module(const char *name) {
    if (!name || !name[0] || strcasecmp(name, "ffxiiiimg.exe") == 0) {
        return FF13_IMAGE_BASE;
    }
    ensure_hlock();
    rt_mutex_lock(&g_hlock);
    for (uint32_t i = 1; i < MAX_HANDLES; ++i) {
        if (g_handles[i].type == H_MODULE && g_handles[i].obj) {
            GuestModule *existing = (GuestModule *)g_handles[i].obj;
            if (strcasecmp(existing->name, name) == 0) {
                uint32_t h = existing->base_handle;
                rt_mutex_unlock(&g_hlock);
                return h;
            }
        }
    }
    rt_mutex_unlock(&g_hlock);

    GuestModule *gm = (GuestModule *)calloc(1, sizeof(GuestModule));
    snprintf(gm->name, sizeof(gm->name), "%s", name);
    uint32_t h = h_new(H_MODULE, gm);
    gm->base_handle = h;
    LOG("[loader] dynamic module opened: \"%s\" -> HMODULE 0x%08X", name, h);
    return h;
}

SHIM(GetModuleHandleA) {
    const char *name = GSTR(ARG(0));
    if (!name) RET(FF13_IMAGE_BASE, 1);
    if (strcasecmp(name, "ffxiiiimg.exe") == 0) RET(FF13_IMAGE_BASE, 1);
    RET(open_fake_module(name), 1);
}

SHIM(GetModuleHandleW) {
    const uint16_t *w = GWSTR(ARG(0));
    if (!w) RET(FF13_IMAGE_BASE, 1);
    char name[256];
    w16_to_ascii(w, name, sizeof(name));
    if (strcasecmp(name, "ffxiiiimg.exe") == 0) RET(FF13_IMAGE_BASE, 1);
    RET(open_fake_module(name), 1);
}

SHIM(GetModuleFileNameA) {
    uint32_t hmod = ARG(0), dst = ARG(1), cap = ARG(2);
    const char *src = g_rt_cfg.exe_path;
    if (hmod && hmod != FF13_IMAGE_BASE) {
        GuestModule *gm = (GuestModule *)h_get(hmod, H_MODULE);
        if (gm) src = gm->name;
    }
    uint32_t len = (uint32_t)strlen(src);
    if (dst && cap) {
        uint32_t cp = (len < cap) ? len : (cap - 1u);
        memcpy(MEM + dst, src, cp);
        M8(dst + cp) = 0;
        RET(cp, 3);
    }
    RET(0, 3);
}

SHIM(GetModuleFileNameW) {
    uint32_t hmod = ARG(0), dst = ARG(1), cap = ARG(2);
    const char *src = g_rt_cfg.exe_path;
    if (hmod && hmod != FF13_IMAGE_BASE) {
        GuestModule *gm = (GuestModule *)h_get(hmod, H_MODULE);
        if (gm) src = gm->name;
    }
    uint32_t len = (uint32_t)strlen(src);
    if (dst && cap) {
        uint32_t cp = (len < cap) ? len : (cap - 1u);
        uint16_t *out = GWSTR(dst);
        for (uint32_t i = 0; i < cp; ++i) out[i] = (uint16_t)(unsigned char)src[i];
        out[cp] = 0;
        RET(cp, 3);
    }
    RET(0, 3);
}

SHIM(LoadLibraryA) {
    const char *name = GSTR(ARG(0));
    LOG("[k32] LoadLibraryA(\"%s\")", name ? name : "<NULL>");
    if (!name) RET(0, 1);
    RET(open_fake_module(name), 1);
}

SHIM(LoadLibraryW) {
    const uint16_t *w = GWSTR(ARG(0));
    char name[256];
    w16_to_ascii(w, name, sizeof(name));
    LOG("[k32] LoadLibraryW(\"%s\")", name);
    if (!name[0]) RET(0, 1);
    RET(open_fake_module(name), 1);
}

SHIM(FreeLibrary) {
    uint32_t hmod = ARG(0);
    if (hmod && hmod != FF13_IMAGE_BASE) h_close(hmod);
    RET(1, 1);
}

SHIM(EncodePointer) { RET(ARG(0), 1); }
SHIM(DecodePointer) { RET(ARG(0), 1); }
SHIM(IsProcessorFeaturePresent) {
    uint32_t feat = ARG(0);
    int supported = (feat == 2u || feat == 3u || feat == 6u || feat == 8u || feat == 10u);
    RET(supported ? 1u : 0u, 1);
}

SHIM(GetProcAddress) {
    uint32_t hmod = ARG(0);
    uint32_t proc_arg = ARG(1);
    const char *dll = "KERNEL32.dll";
    if (hmod && hmod != FF13_IMAGE_BASE) {
        GuestModule *gm = (GuestModule *)h_get(hmod, H_MODULE);
        if (gm) dll = gm->name;
    }
    char dll_norm[256];
    snprintf(dll_norm, sizeof(dll_norm), "%s", dll);
    if (!strchr(dll_norm, '.')) {
        snprintf(dll_norm, sizeof(dll_norm), "%s.dll", dll);
    }
    char ord_buf[32];
    const char *proc = NULL;
    if (proc_arg < 0x10000u) {
        snprintf(ord_buf, sizeof(ord_buf), "#%u", proc_arg);
        proc = ord_buf;
    } else {
        proc = GSTR(proc_arg);
    }
    if (!proc) RET(0, 2);

    uint32_t thunk = rt_import_opt(dll_norm, proc);
    if (!thunk) {
        thunk = rt_dynamic_get_proc(dll_norm, proc);
    }
    LOG("[k32] GetProcAddress(dll=\"%s\", proc=\"%s\") -> 0x%08X", dll_norm, proc, thunk);
    RET(thunk, 2);
}

/* =========================================================================
 * Time & SEH & LastError
 * ========================================================================= */
/* Guest QPC clock: 10 MHz (100 ns/tick) matching Windows 10/11 QueryPerformanceFrequency.
 * Crystal Tools computes (qpc * 1000000LL) / qpf in signed 64-bit integer arithmetic
 * (f_43D500, f_CB1B30, f_DCD4D0, f_EA62D0) and truncates raw QPC to 32-bit in
 * SceneObject+0x108 (f_EE7310). Using raw 1 GHz CLOCK_MONOTONIC overflows int64_t
 * after only 2.56 hours of device uptime and wraps 32-bit QPC every 4.29 seconds.
 * Rebasing to process start (+1 s so QPC is always non-zero) gives 10.67 continuous
 * days of overflow-free 64-bit microsecond math and 429.5 s 32-bit wrap matching PC. */
uint64_t rt_guest_qpc_now(void) {
#ifdef _WIN32
    LARGE_INTEGER li;
    QueryPerformanceCounter(&li);
    return (uint64_t)li.QuadPart;
#else
    static uint64_t s_epoch_ns = 0;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    uint64_t ep = __atomic_load_n(&s_epoch_ns, __ATOMIC_RELAXED);
    if (ep == 0) {
        uint64_t expected = 0;
        __atomic_compare_exchange_n(&s_epoch_ns, &expected, now_ns, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        ep = __atomic_load_n(&s_epoch_ns, __ATOMIC_ACQUIRE);
    }
    uint64_t delta_ns = (now_ns >= ep) ? (now_ns - ep) : 0ull;
    return (delta_ns / 100ull) + 10000000ull;
#endif
}

SHIM(QueryPerformanceCounter) {
    uint32_t dst = ARG(0);
    if (dst) M64(dst) = rt_guest_qpc_now();
    RET(1, 1);
}

SHIM(QueryPerformanceFrequency) {
    uint32_t dst = ARG(0);
#ifdef _WIN32
    LARGE_INTEGER li;
    QueryPerformanceFrequency(&li);
    if (dst) M64(dst) = (uint64_t)li.QuadPart;
#else
    if (dst) M64(dst) = 10000000ull;
#endif
    RET(1, 1);
}

SHIM(GetTickCount) {
#ifdef _WIN32
    RET((uint32_t)GetTickCount(), 0);
#else
    RET((uint32_t)posix_mono_ms(), 0);
#endif
}

SHIM(GetSystemTimeAsFileTime) {
    uint32_t dst = ARG(0);
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    if (dst) { M32(dst) = ft.dwLowDateTime; M32(dst + 4u) = ft.dwHighDateTime; }
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t ft = (uint64_t)ts.tv_sec * 10000000ull + (uint64_t)(ts.tv_nsec / 100) + 116444736000000000ull;
    if (dst) M64(dst) = ft;
#endif
    RET(0, 1);
}

SHIM(GetTimeZoneInformation) {
    uint32_t dst = ARG(0);
    if (dst) memset(MEM + dst, 0, 172);
    RET(0u /* TIME_ZONE_ID_UNKNOWN */, 1);
}

SHIM(GetLastError) { RET(rt_get_last_error(c), 0); }
SHIM(SetLastError) { rt_set_last_error(c, ARG(0)); RET(0, 1); }

static uint32_t g_uef = 0;
SHIM(SetUnhandledExceptionFilter) {
    uint32_t prev = g_uef;
    g_uef = ARG(0);
    RET(prev, 1);
}

SHIM(UnhandledExceptionFilter) { RET(1u /* EXCEPTION_EXECUTE_HANDLER */, 1); }

SHIM(RaiseException) {
    uint32_t code = ARG(0), flags = ARG(1), nargs = ARG(2);
    LOG("[seh] RaiseException(code=0x%08X flags=0x%X nargs=%u) from 0x%08X",
        code, flags, nargs, M32(c->r[4]));
    /* Ignore MS VC++ thread-naming exception 0x406D1388. */
    if (code == 0x406D1388u) {
        RET(0, 4);
    }
    rt_fatal("unhandled guest RaiseException(code=0x%08X, flags=0x%X)", code, flags);
}

SHIM(RtlUnwind) {
    LOG("[seh] RtlUnwind called from 0x%08X (stub return)", M32(c->r[4]));
    RET(0, 4);
}

/* =========================================================================
 * Locale, Codepage & String Conversion (Portable fixed-width uint16_t)
 * ========================================================================= */
SHIM(GetACP)              { RET(1252u, 0); }
SHIM(GetOEMCP)            { RET(437u, 0); }
SHIM(GetUserDefaultLCID)  { RET(0x0409u, 0); }
SHIM(IsValidCodePage)     { RET(1u, 1); }
SHIM(IsValidLocale)       { RET(1u, 2); }
SHIM(EnumSystemLocalesA)  { RET(1u, 2); }

SHIM(GetCPInfo) {
    uint32_t dst = ARG(1);
    if (!dst) RET(0, 2);
    memset(MEM + dst, 0, 20);
    M32(dst + 0u) = 1u;   /* MaxCharSize */
    M8(dst + 4u)  = '?';  /* DefaultChar */
    RET(1, 2);
}

SHIM(MultiByteToWideChar) {
    uint32_t src_va = ARG(2);
    int32_t  src_len = (int32_t)ARG(3);
    uint32_t dst_va = ARG(4);
    int32_t  dst_cap = (int32_t)ARG(5);

    if (!src_va) { rt_set_last_error(c, W32_ERROR_INVALID_PARAM); RET(0, 6); }
    const uint8_t *src = (const uint8_t *)(MEM + src_va);
    uint32_t n = (src_len < 0) ? ((uint32_t)strlen((const char *)src) + 1u) : (uint32_t)src_len;
    if (dst_cap == 0) RET(n, 6);
    if (!dst_va || (uint32_t)dst_cap < n) {
        rt_set_last_error(c, W32_ERROR_INSUFFICIENT_BUF);
        RET(0, 6);
    }
    uint16_t *dst = GWSTR(dst_va);
    for (uint32_t i = 0; i < n; ++i) dst[i] = (uint16_t)src[i];
    RET(n, 6);
}

SHIM(WideCharToMultiByte) {
    uint32_t src_va = ARG(2);
    int32_t  src_len = (int32_t)ARG(3);
    uint32_t dst_va = ARG(4);
    int32_t  dst_cap = (int32_t)ARG(5);
    uint32_t used_def_va = ARG(7);

    if (!src_va) { rt_set_last_error(c, W32_ERROR_INVALID_PARAM); RET(0, 8); }
    const uint16_t *src = GWSTR(src_va);
    uint32_t n = (src_len < 0) ? (w16_len(src) + 1u) : (uint32_t)src_len;
    if (used_def_va) M32(used_def_va) = 0u;
    if (dst_cap == 0) RET(n, 8);
    if (!dst_va || (uint32_t)dst_cap < n) {
        rt_set_last_error(c, W32_ERROR_INSUFFICIENT_BUF);
        RET(0, 8);
    }
    uint8_t *dst = MEM + dst_va;
    for (uint32_t i = 0; i < n; ++i) {
        dst[i] = (src[i] < 256u) ? (uint8_t)src[i] : (uint8_t)'?';
    }
    RET(n, 8);
}

static uint16_t char_ctype1(uint32_t ch) {
    uint16_t mask = 0;
    if (ch < 128u) {
        if (isupper((int)ch))  mask |= 0x0001u | 0x0100u; /* C1_UPPER | C1_ALPHA */
        if (islower((int)ch))  mask |= 0x0002u | 0x0100u; /* C1_LOWER | C1_ALPHA */
        if (isdigit((int)ch))  mask |= 0x0004u;           /* C1_DIGIT */
        if (isspace((int)ch))  mask |= 0x0008u;           /* C1_SPACE */
        if (ispunct((int)ch))  mask |= 0x0010u;           /* C1_PUNCT */
        if (iscntrl((int)ch))  mask |= 0x0020u;           /* C1_CNTRL */
        if (ch == ' ' || ch == '\t') mask |= 0x0040u;     /* C1_BLANK */
        if (isxdigit((int)ch)) mask |= 0x0080u;           /* C1_XDIGIT */
    }
    return mask;
}

SHIM(GetStringTypeA) {
    uint32_t info_type = ARG(1), src_va = ARG(2);
    int32_t  src_len = (int32_t)ARG(3);
    uint32_t dst_va = ARG(4);
    if (!src_va || !dst_va) RET(0, 5);
    const uint8_t *src = MEM + src_va;
    uint32_t n = (src_len < 0) ? ((uint32_t)strlen((const char *)src) + 1u) : (uint32_t)src_len;
    uint16_t *dst = GWSTR(dst_va);
    for (uint32_t i = 0; i < n; ++i) {
        dst[i] = (info_type == 1u) ? char_ctype1(src[i]) : 0u;
    }
    RET(1, 5);
}

SHIM(GetStringTypeW) {
    uint32_t info_type = ARG(0), src_va = ARG(1);
    int32_t  src_len = (int32_t)ARG(2);
    uint32_t dst_va = ARG(3);
    if (!src_va || !dst_va) RET(0, 4);
    const uint16_t *src = GWSTR(src_va);
    uint32_t n = (src_len < 0) ? (w16_len(src) + 1u) : (uint32_t)src_len;
    uint16_t *dst = GWSTR(dst_va);
    for (uint32_t i = 0; i < n; ++i) {
        dst[i] = (info_type == 1u) ? char_ctype1(src[i]) : 0u;
    }
    RET(1, 4);
}

static const char *locale_info_value(uint32_t lctype) {
    switch (lctype & 0xFFFFu) {
    case 0x0001u: return "0409";    /* LOCALE_ILANGUAGE */
    case 0x0002u: return "English"; /* LOCALE_SLANGUAGE */
    case 0x0003u: return "ENU";     /* LOCALE_SABBREVLANGNAME */
    case 0x000Bu: return "1252";    /* LOCALE_IDEFAULTANSICODEPAGE */
    case 0x000Eu: return ".";       /* LOCALE_SDECIMAL */
    case 0x000Fu: return ",";       /* LOCALE_STHOUSAND */
    case 0x0010u: return "3;0";     /* LOCALE_SGROUPING */
    case 0x0014u: return "$";       /* LOCALE_SCURRENCY */
    case 0x0015u: return "USD";     /* LOCALE_SINTLSYMBOL */
    case 0x0016u: return ".";       /* LOCALE_SMONDECIMALSEP */
    case 0x0017u: return ",";       /* LOCALE_SMONTHOUSANDSEP */
    case 0x0018u: return "3;0";     /* LOCALE_SMONGROUPING */
    case 0x0019u: return "2";       /* LOCALE_ICURRDIGITS */
    case 0x001Bu: return "0";       /* LOCALE_ICURRENCY */
    case 0x001Cu: return "0";       /* LOCALE_INEGCURR */
    case 0x0050u: return "";        /* LOCALE_SPOSITIVESIGN */
    case 0x0051u: return "-";       /* LOCALE_SNEGATIVESIGN */
    case 0x1001u: return "English"; /* LOCALE_SENGLANGUAGE */
    case 0x1002u: return "United States"; /* LOCALE_SENGCOUNTRY */
    case 0x1004u: return "1252";    /* LOCALE_IDEFAULTANSICODEPAGE */
    default:      return "0";
    }
}

SHIM(GetLocaleInfoA) {
    uint32_t lctype = ARG(1), dst = ARG(2), cap = ARG(3);
    const char *val = locale_info_value(lctype);
    uint32_t n = (uint32_t)strlen(val) + 1u;
    if (cap == 0u) RET(n, 4);
    if (!dst || cap < n) RET(0, 4);
    memcpy(MEM + dst, val, n);
    RET(n, 4);
}

SHIM(GetLocaleInfoW) {
    uint32_t lctype = ARG(1), dst = ARG(2), cap = ARG(3);
    const char *val = locale_info_value(lctype);
    uint32_t n = (uint32_t)strlen(val) + 1u;
    if (cap == 0u) RET(n, 4);
    if (!dst || cap < n) RET(0, 4);
    uint16_t *out = GWSTR(dst);
    for (uint32_t i = 0; i < n; ++i) out[i] = (uint16_t)(unsigned char)val[i];
    RET(n, 4);
}

SHIM(LCMapStringA) {
    uint32_t flags = ARG(1), src_va = ARG(2);
    int32_t  src_len = (int32_t)ARG(3);
    uint32_t dst_va = ARG(4), dst_cap = ARG(5);
    if (!src_va) RET(0, 6);
    const uint8_t *src = MEM + src_va;
    uint32_t n = (src_len < 0) ? ((uint32_t)strlen((const char *)src) + 1u) : (uint32_t)src_len;
    if (dst_cap == 0u) RET(n, 6);
    if (!dst_va || dst_cap < n) RET(0, 6);
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t ch = src[i];
        if (flags & 0x0100u /* LCMAP_LOWERCASE */) ch = (uint8_t)tolower(ch);
        if (flags & 0x0200u /* LCMAP_UPPERCASE */) ch = (uint8_t)toupper(ch);
        M8(dst_va + i) = ch;
    }
    RET(n, 6);
}

SHIM(LCMapStringW) {
    uint32_t flags = ARG(1), src_va = ARG(2);
    int32_t  src_len = (int32_t)ARG(3);
    uint32_t dst_va = ARG(4), dst_cap = ARG(5);
    if (!src_va) RET(0, 6);
    const uint16_t *src = GWSTR(src_va);
    uint32_t n = (src_len < 0) ? (w16_len(src) + 1u) : (uint32_t)src_len;
    if (dst_cap == 0u) RET(n, 6);
    if (!dst_va || dst_cap < n) RET(0, 6);
    uint16_t *dst = GWSTR(dst_va);
    for (uint32_t i = 0; i < n; ++i) {
        uint16_t ch = src[i];
        if (ch < 128u) {
            if (flags & 0x0100u) ch = (uint16_t)tolower((int)ch);
            if (flags & 0x0200u) ch = (uint16_t)toupper((int)ch);
        }
        dst[i] = ch;
    }
    RET(n, 6);
}

SHIM(CompareStringA) {
    uint32_t flags = ARG(1);
    const uint8_t *s1 = (const uint8_t *)GSTR(ARG(2));
    int32_t n1 = (int32_t)ARG(3);
    const uint8_t *s2 = (const uint8_t *)GSTR(ARG(4));
    int32_t n2 = (int32_t)ARG(5);
    if (!s1 || !s2) RET(0, 6);
    uint32_t l1 = (n1 < 0) ? (uint32_t)strlen((const char *)s1) : (uint32_t)n1;
    uint32_t l2 = (n2 < 0) ? (uint32_t)strlen((const char *)s2) : (uint32_t)n2;
    uint32_t m = l1 < l2 ? l1 : l2;
    for (uint32_t i = 0; i < m; ++i) {
        int a = (flags & 1u) ? tolower(s1[i]) : s1[i];
        int b = (flags & 1u) ? tolower(s2[i]) : s2[i];
        if (a != b) RET(a < b ? 1u : 3u, 6); /* CSTR_LESS_THAN=1, CSTR_GREATER_THAN=3 */
    }
    if (l1 != l2) RET(l1 < l2 ? 1u : 3u, 6);
    RET(2u /* CSTR_EQUAL */, 6);
}

SHIM(CompareStringW) {
    uint32_t flags = ARG(1);
    const uint16_t *s1 = GWSTR(ARG(2));
    int32_t n1 = (int32_t)ARG(3);
    const uint16_t *s2 = GWSTR(ARG(4));
    int32_t n2 = (int32_t)ARG(5);
    if (!s1 || !s2) RET(0, 6);
    uint32_t l1 = (n1 < 0) ? w16_len(s1) : (uint32_t)n1;
    uint32_t l2 = (n2 < 0) ? w16_len(s2) : (uint32_t)n2;
    uint32_t m = l1 < l2 ? l1 : l2;
    for (uint32_t i = 0; i < m; ++i) {
        int a = (flags & 1u && s1[i] < 128u) ? tolower(s1[i]) : s1[i];
        int b = (flags & 1u && s2[i] < 128u) ? tolower(s2[i]) : s2[i];
        if (a != b) RET(a < b ? 1u : 3u, 6);
    }
    if (l1 != l2) RET(l1 < l2 ? 1u : 3u, 6);
    RET(2u, 6);
}

SHIM(lstrcpyA) {
    uint32_t dst = ARG(0), src = ARG(1);
    if (dst && src) strcpy((char *)(MEM + dst), (const char *)(MEM + src));
    RET(dst, 2);
}

SHIM(lstrcatA) {
    uint32_t dst = ARG(0), src = ARG(1);
    if (dst && src) strcat((char *)(MEM + dst), (const char *)(MEM + src));
    RET(dst, 2);
}

/* =========================================================================
 * Registration table (all 135 KERNEL32.dll imports)
 * ========================================================================= */
#define K32(name) { "KERNEL32.dll", #name, shim_##name }

static const ShimDef g_k32_shims[] = {
    K32(IsValidLocale),
    K32(ExitProcess),
    K32(LeaveCriticalSection),
    K32(EnterCriticalSection),
    K32(OutputDebugStringA),
    K32(QueryPerformanceCounter),
    K32(QueryPerformanceFrequency),
    K32(DeleteCriticalSection),
    K32(CloseHandle),
    K32(InitializeCriticalSection),
    K32(ReleaseMutex),
    K32(WaitForSingleObject),
    K32(CreateSemaphoreA),
    K32(GetTickCount),
    K32(ReleaseSemaphore),
    K32(CreateMutexA),
    K32(GetLastError),
    K32(SetThreadPriority),
    K32(InterlockedIncrement),
    K32(InterlockedDecrement),
    K32(InterlockedExchangeAdd),
    K32(InterlockedExchange),
    K32(InterlockedCompareExchange),
    K32(Sleep),
    K32(GetCurrentThreadId),
    K32(GetModuleHandleA),
    K32(DeleteFileA),
    K32(CreateFileA),
    K32(ReadFile),
    K32(WriteFile),
    K32(SetFilePointer),
    K32(SetEvent),
    K32(CreateEventA),
    K32(FindClose),
    K32(FindFirstFileA),
    K32(FindNextFileA),
    K32(FileTimeToSystemTime),
    K32(FileTimeToLocalFileTime),
    K32(GetFileTime),
    K32(CreateDirectoryA),
    K32(GetFileAttributesA),
    K32(GetDiskFreeSpaceExA),
    K32(LocalFree),
    K32(IsBadReadPtr),
    K32(lstrcpyA),
    K32(LocalAlloc),
    K32(GlobalUnlock),
    K32(GetLocaleInfoW),
    K32(TryEnterCriticalSection),
    K32(ResetEvent),
    K32(SetFilePointerEx),
    K32(FreeLibrary),
    K32(GetProcAddress),
    K32(GetModuleFileNameA),
    K32(LoadLibraryA),
    K32(EnumSystemLocalesA),
    K32(GetUserDefaultLCID),
    K32(GetStringTypeA),
    K32(GetLocaleInfoA),
    K32(FlushFileBuffers),
    K32(GetConsoleMode),
    K32(GetConsoleCP),
    K32(SetStdHandle),
    K32(GetCurrentProcessId),
    K32(SetHandleCount),
    K32(GetEnvironmentStringsW),
    K32(FreeEnvironmentStringsW),
    K32(GetEnvironmentStrings),
    K32(FreeEnvironmentStringsA),
    K32(GetTimeZoneInformation),
    K32(GetCurrentThread),
    K32(WriteConsoleA),
    K32(GetConsoleOutputCP),
    K32(GlobalMemoryStatusEx),
    K32(HeapCreate),
    K32(LoadLibraryW),
    K32(SetThreadIdealProcessor),
    K32(GlobalMemoryStatus),
    K32(CreateThread),
    K32(InitializeCriticalSectionAndSpinCount),
    K32(IsValidCodePage),
    K32(GetOEMCP),
    K32(GetACP),
    K32(GetDriveTypeA),
    K32(HeapSize),
    K32(SetLastError),
    K32(TlsFree),
    K32(TlsSetValue),
    K32(TlsAlloc),
    K32(TlsGetValue),
    K32(GetStringTypeW),
    K32(GetCPInfo),
    K32(LCMapStringW),
    K32(RaiseException),
    K32(LCMapStringA),
    K32(RtlUnwind),
    K32(SetCurrentDirectoryA),
    K32(GetCurrentDirectoryA),
    K32(SetEnvironmentVariableA),
    K32(IsDebuggerPresent),
    K32(SetUnhandledExceptionFilter),
    K32(UnhandledExceptionFilter),
    K32(TerminateProcess),
    K32(VirtualAlloc),
    K32(GlobalLock),
    K32(SetEndOfFile),
    K32(VirtualFree),
    K32(HeapReAlloc),
    K32(GetSystemTimeAsFileTime),
    K32(GetStartupInfoA),
    K32(GetCommandLineA),
    K32(HeapAlloc),
    K32(HeapFree),
    K32(GetModuleFileNameW),
    K32(GetStdHandle),
    K32(GetFileType),
    K32(WriteConsoleW),
    K32(ExitThread),
    K32(CompareStringW),
    K32(CompareStringA),
    K32(GetProcessHeap),
    K32(GetModuleHandleW),
    K32(GetFullPathNameA),
    K32(MultiByteToWideChar),
    K32(WideCharToMultiByte),
    K32(OpenThread),
    K32(MapViewOfFile),
    K32(CreateFileMappingA),
    K32(UnmapViewOfFile),
    K32(SleepEx),
    K32(GetProcessAffinityMask),
    K32(GetCurrentProcess),
    K32(lstrcatA),
    K32(GetSystemDirectoryA),
    K32(GetThreadPriority),
    K32(EncodePointer),
    K32(DecodePointer),
    K32(IsProcessorFeaturePresent),
    K32(SetThreadAffinityMask),
    K32(ResumeThread),
    K32(DisableThreadLibraryCalls),
    K32(SetErrorMode),
    K32(GetSystemInfo),
    K32(GetEnvironmentVariableA),
    K32(GetWindowsDirectoryA),
    { NULL, NULL, NULL }
};

void rt_register_kernel32(void) {
    rt_register_shims(g_k32_shims);
}
