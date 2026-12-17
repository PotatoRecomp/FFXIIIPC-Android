/* KERNEL32.dll HLE implementation covering all 135 static imports of ffxiiiimg.exe.
 *
 * Strictly uses fixed-width guest types (uint32_t, int32_t, uint16_t) for LLP64/LP64 portability.
 * Unconditionally logs every failed CreateFileA / FindFirstFileA call per M2.3 diagnostics.
 */
#include "rt.h"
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
#include <strings.h>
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

/* Removed from the history: h_new(). Taken over from another project, rewritten later. */

/* Removed from the history: h_lookup(). Taken over from another project, rewritten later. */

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
int rt_host_path(const char *guest_path, char *out, size_t outsz) {
    if (!guest_path || !guest_path[0] || !outsz) return 0;

    /* Strip leading \\?\ if present. */
    if (strncmp(guest_path, "\\\\?\\", 4) == 0) guest_path += 4;

    /* If already an absolute drive path (e.g. D:\...), pass through cleanly. */
    if (isalpha((unsigned char)guest_path[0]) && guest_path[1] == ':') {
        snprintf(out, outsz, "%s", guest_path);
        return 1;
    }

    /* Relative path: resolve against current working dir (starts in bin_dir). */
    snprintf(out, outsz, "%s", guest_path);
    return 1;
}

/* =========================================================================
 * Waitable Objects (Event, Mutex, Semaphore, Thread)
 * ========================================================================= */
typedef struct Waitable {
    int kind;       /* H_EVENT, H_MUTEX, H_SEM, H_THREAD */
    int signaled;
    int manual;
    int32_t count;
    int32_t max_count;
    uint32_t owner_tid;
    int32_t recursion;
    int32_t refs;
    char name[128];
} Waitable;

static rt_mutex_t g_wlock;
static rt_cond_t  g_wcond;
static int g_wlock_init = 0;

static void ensure_wlock(void) {
    if (!g_wlock_init) {
        rt_mutex_init(&g_wlock);
        rt_cond_init(&g_wcond);
        g_wlock_init = 1;
    }
}

static uint32_t cur_guest_tid(CPU *c) {
    GuestThread *gt = c ? (GuestThread *)c->thread : rt_current_thread();
    return gt ? gt->guest_tid : 1u;
}

static Waitable *waitable_new(int kind) {
    Waitable *w = (Waitable *)calloc(1, sizeof(Waitable));
    w->kind = kind;
    w->refs = 1;
    return w;
}

static void waitable_release(Waitable *w) {
    if (!w) return;
    ensure_wlock();
    rt_mutex_lock(&g_wlock);
    w->refs--;
    int dead = (w->refs <= 0);
    rt_mutex_unlock(&g_wlock);
    if (dead) free(w);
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

/* Removed from the history: waitable_acquire(). Taken over from another project, rewritten later. */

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
} GuestFile;

typedef struct {
#ifdef _WIN32
    HANDLE h;
    WIN32_FIND_DATAA data;
    int have_first;
#else
    void *dir;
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
    ensure_wlock();
    rt_mutex_lock(&g_wlock);
    w->signaled = 1;
    rt_cond_broadcast(&g_wcond);
    rt_mutex_unlock(&g_wlock);
    RET(1, 1);
}

SHIM(ResetEvent) {
    Waitable *w = (Waitable *)h_get(ARG(0), H_EVENT);
    if (!w) {
        rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
        RET(0, 1);
    }
    ensure_wlock();
    rt_mutex_lock(&g_wlock);
    w->signaled = 0;
    rt_mutex_unlock(&g_wlock);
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

SHIM(ReleaseMutex) {
    Waitable *w = (Waitable *)h_get(ARG(0), H_MUTEX);
    if (!w) {
        rt_set_last_error(c, W32_ERROR_INVALID_HANDLE);
        RET(0, 1);
    }
    ensure_wlock();
    rt_mutex_lock(&g_wlock);
    if (w->owner_tid == cur_guest_tid(c) && w->recursion > 0) {
        w->recursion--;
        if (w->recursion == 0) {
            w->owner_tid = 0;
            rt_cond_broadcast(&g_wcond);
        }
        rt_mutex_unlock(&g_wlock);
        RET(1, 1);
    }
    rt_mutex_unlock(&g_wlock);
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
    ensure_wlock();
    rt_mutex_lock(&g_wlock);
    int32_t prev = w->count;
    if (prev + release_cnt > w->max_count) {
        rt_mutex_unlock(&g_wlock);
        RET(0, 3);
    }
    w->count = prev + release_cnt;
    if (prev_ptr) M32(prev_ptr) = (uint32_t)prev;
    rt_cond_broadcast(&g_wcond);
    rt_mutex_unlock(&g_wlock);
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

    ensure_wlock();
    rt_mutex_lock(&g_wlock);
    if (waitable_ready(w, tid)) {
        waitable_acquire(w, tid);
        rt_mutex_unlock(&g_wlock);
        RET(W32_WAIT_OBJECT_0, 2);
    }
    if (ms == 0u) {
        rt_mutex_unlock(&g_wlock);
        RET(W32_WAIT_TIMEOUT, 2);
    }

#ifdef _WIN32
    ULONGLONG t_start = GetTickCount64();
    ULONGLONG deadline = (ms == 0xFFFFFFFFu) ? 0 : (t_start + ms);
    while (!waitable_ready(w, tid)) {
        uint32_t rem = 0xFFFFFFFFu;
        if (ms != 0xFFFFFFFFu) {
            ULONGLONG now = GetTickCount64();
            if (now >= deadline) {
                rt_mutex_unlock(&g_wlock);
                if (ms >= 50u) {
                    TRACE("[k32] WaitForSingleObject TIMEOUT h=0x%X type=%d ms=%u caller=0x%08X tid=%u",
                          h, s->type, ms, M32(c->r[4]), tid);
                }
                RET(W32_WAIT_TIMEOUT, 2);
            }
            rem = (uint32_t)(deadline - now);
        }
        rt_cond_wait_ms(&g_wcond, &g_wlock, rem);
    }
    ULONGLONG elapsed = GetTickCount64() - t_start;
    if (elapsed >= 100u) {
        TRACE("[k32] WaitForSingleObject SLOW h=0x%X type=%d ms=%u elapsed=%llu caller=0x%08X tid=%u",
              h, s->type, ms, (unsigned long long)elapsed, M32(c->r[4]), tid);
    }
#endif
    waitable_acquire(w, tid);
    rt_mutex_unlock(&g_wlock);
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

    ensure_wlock();
    rt_mutex_lock(&g_wlock);
    w->signaled = 1;
    rt_cond_broadcast(&g_wcond);
    rt_mutex_unlock(&g_wlock);
    waitable_release(w);

    rt_thread_free(gt);
    return (unsigned)ret;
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
#endif
    if (tid_ptr) M32(tid_ptr) = tid;
    RET(h_new(H_THREAD, w), 6);
}

SHIM(ExitThread) {
    uint32_t code = ARG(0);
    LOG("[thread] T%u called ExitThread(%u)", cur_guest_tid(c), code);
#ifdef _WIN32
    _endthreadex(code);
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

SHIM(Sleep) {
    uint32_t ms = ARG(0);
    if (ms >= 50u) {
        TRACE("[k32] Sleep(%u ms) caller=0x%08X tid=%u", ms, M32(c->r[4]), cur_guest_tid(c));
    }
#ifdef _WIN32
    Sleep(ms);
#endif
    RET(0, 1);
}

SHIM(SleepEx) {
    uint32_t ms = ARG(0);
#ifdef _WIN32
    Sleep(ms);
#endif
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
/* Removed from the history: VirtualAlloc(). Taken over from another project, rewritten later. */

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
    snprintf(gf->path, sizeof(gf->path), "%s", hpath);
    uint32_t gh = h_new(H_FILE, gf);
    LOG("[file] CreateFileA OK: \"%s\" -> handle=0x%X (access=0x%X disp=%u)", gname, gh, access, disp);
    rt_set_last_error(c, W32_ERROR_SUCCESS);
    RET(gh, 7);
#else
    RET(W32_INVALID_HANDLE_VALUE, 7);
#endif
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
#ifdef _WIN32
    DWORD nr = 0;
    BOOL ok = ReadFile(gf->h, MEM + buf, nbytes, &nr, NULL);
    if (nread_ptr) M32(nread_ptr) = (uint32_t)nr;
    if (!ok) rt_set_last_error(c, (uint32_t)GetLastError());
    RET(ok ? 1u : 0u, 5);
#else
    RET(0, 5);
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
    RET(0, 5);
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
    RET(0xFFFFFFFFu, 4);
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
    RET(0, 5);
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
    RET(0, 1);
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
    RET(0, 4);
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
    RET(0, 2);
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
    RET(0, 1);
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
    RET(0, 2);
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
    RET(0xFFFFFFFFu, 1);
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
    RET(0, 4);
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
    RET(0, 2);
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
    RET(0, 1);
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
    RET(W32_INVALID_HANDLE_VALUE, 2);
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
    RET(0, 2);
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
SHIM(QueryPerformanceCounter) {
    uint32_t dst = ARG(0);
#ifdef _WIN32
    LARGE_INTEGER li;
    QueryPerformanceCounter(&li);
    if (dst) M64(dst) = (uint64_t)li.QuadPart;
#endif
    RET(1, 1);
}

SHIM(QueryPerformanceFrequency) {
    uint32_t dst = ARG(0);
#ifdef _WIN32
    LARGE_INTEGER li;
    QueryPerformanceFrequency(&li);
    if (dst) M64(dst) = (uint64_t)li.QuadPart;
#endif
    RET(1, 1);
}

SHIM(GetTickCount) {
#ifdef _WIN32
    RET((uint32_t)GetTickCount(), 0);
#else
    RET(0, 0);
#endif
}

SHIM(GetSystemTimeAsFileTime) {
    uint32_t dst = ARG(0);
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    if (dst) { M32(dst) = ft.dwLowDateTime; M32(dst + 4u) = ft.dwHighDateTime; }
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
    { NULL, NULL, NULL }
};

void rt_register_kernel32(void) {
    rt_register_shims(g_k32_shims);
}
