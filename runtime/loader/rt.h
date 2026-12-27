/* Shared internal runtime declarations for ff13-recomp.
 *
 * Portable across Windows x64 (LLP64, clang-cl) and Android ARM64 (LP64, NDK clang).
 * All guest-facing values strictly use fixed-width integer types.
 */
#pragma once

#include "x86.h"
#include "rt_table.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Target binary identity (verified in M0/M1) ---- */
#define FF13_EXPECTED_SHA256 "0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75"
#define FF13_IMAGE_BASE      0x00400000u
#define FF13_ENTRY_VA        0x01013B3Cu

/* ---- Guest 32-bit virtual address map inside the 4 GiB MEM window ---- */
#define GUEST_STACK_BASE     0x10000000u  /* 128 slots x 1 MiB = 128 MiB */
#define GUEST_STACK_SIZE     0x00100000u  /* 1 MiB per thread */
#define GUEST_STACK_GUARD    0x00010000u  /* 64 KiB uncommitted guard at bottom */
#define GUEST_MAX_THREADS    128u

#define GUEST_TEB_BASE       0x18000000u  /* 128 slots x 16 KiB = 2 MiB (TEB + static TLS) */
#define GUEST_TEB_STRIDE     0x00004000u  /* 16 KiB per thread */

#define GUEST_MISC_BASE      0x18200000u  /* 14 MiB bump arena for PEB/env/strings/COM */
#define GUEST_MISC_SIZE      0x00E00000u

#define GUEST_HEAP_BASE      0x20000000u  /* 1 GiB guest heap */
#define GUEST_HEAP_END       0x60000000u

#define GUEST_VA_BASE        0x60000000u  /* 2 GiB VirtualAlloc & file mapping region */
#define GUEST_VA_END         0xE0000000u

#define GUEST_THUNK_BASE     0xFF000000u  /* Fake guest code VAs for HLE shims */
#define GUEST_MAX_THUNKS     8192u

/* ---- Portable synchronization primitives ---- */
#ifdef _WIN32
typedef CRITICAL_SECTION rt_mutex_t;
typedef CONDITION_VARIABLE rt_cond_t;
static inline void rt_mutex_init(rt_mutex_t *m) { InitializeCriticalSection(m); }
static inline void rt_mutex_destroy(rt_mutex_t *m) { DeleteCriticalSection(m); }
static inline void rt_mutex_lock(rt_mutex_t *m) { EnterCriticalSection(m); }
static inline int  rt_mutex_trylock(rt_mutex_t *m) { return TryEnterCriticalSection(m) ? 1 : 0; }
static inline void rt_mutex_unlock(rt_mutex_t *m) { LeaveCriticalSection(m); }
static inline void rt_cond_init(rt_cond_t *cv) { InitializeConditionVariable(cv); }
static inline void rt_cond_destroy(rt_cond_t *cv) { (void)cv; }
static inline void rt_cond_signal(rt_cond_t *cv) { WakeConditionVariable(cv); }
static inline void rt_cond_broadcast(rt_cond_t *cv) { WakeAllConditionVariable(cv); }
static inline int  rt_cond_wait_ms(rt_cond_t *cv, rt_mutex_t *m, uint32_t ms) {
    return SleepConditionVariableCS(cv, m, ms == 0xFFFFFFFFu ? INFINITE : ms) ? 1 : 0;
}
#else
typedef pthread_mutex_t rt_mutex_t;
typedef pthread_cond_t rt_cond_t;
static inline void rt_mutex_init(rt_mutex_t *m) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(m, &a);
    pthread_mutexattr_destroy(&a);
}
static inline void rt_mutex_destroy(rt_mutex_t *m) { pthread_mutex_destroy(m); }
static inline void rt_mutex_lock(rt_mutex_t *m) { pthread_mutex_lock(m); }
static inline int  rt_mutex_trylock(rt_mutex_t *m) { return pthread_mutex_trylock(m) == 0 ? 1 : 0; }
static inline void rt_mutex_unlock(rt_mutex_t *m) { pthread_mutex_unlock(m); }
static inline void rt_cond_init(rt_cond_t *cv) { pthread_cond_init(cv, NULL); }
static inline void rt_cond_destroy(rt_cond_t *cv) { pthread_cond_destroy(cv); }
static inline void rt_cond_signal(rt_cond_t *cv) { pthread_cond_signal(cv); }
static inline void rt_cond_broadcast(rt_cond_t *cv) { pthread_cond_broadcast(cv); }
int rt_cond_wait_ms(rt_cond_t *cv, rt_mutex_t *m, uint32_t ms);
#endif

/* ---- Logging & runtime options ---- */
typedef struct {
    char exe_path[1024];
    char game_dir[1024];        /* Root FF13 install directory (contains white_data/) */
    char bin_dir[1024];         /* Directory containing ffxiiiimg.exe */
    char save_dir[1024];        /* Isolated local save dir (never overwrites user's real saves) */
    char guest_cmdline[2048];   /* Command line passed to guest GetCommandLineA */
    char calltrace_path[1024];
    char log_path[1024];
    uint32_t firsthit_lo;
    uint32_t firsthit_hi;
    int log_level;              /* 0=errors, 1=normal, 2=verbose imports */
    int trace_imports;
    int trace_d3d;              /* Log D3D9 / D3DX9 calls */
    int stop_at_d3d9;           /* M2 exit gate: clean exit(0) upon Direct3DCreate9 #N (0=disabled) */
    int max_presents;           /* Optional M3 validation gate: clean exit(0) after N Present() calls */
    int timeout_sec;            /* Optional bring-up watchdog: dump state & exit after N seconds */
    int dump_frame;             /* Optional: save backbuffer BMP at Present() #N to generated/runs/ */
    int dump_frames[16];        /* Optional comma-separated frames to dump */
    int dump_frame_count;
    char script_keys[512];      /* Optional automated test input: "frame:dik:dur,..." */
} RtConfig;

extern RtConfig g_rt_cfg;
extern FILE *g_log_file;
extern uint32_t g_image_size;
extern uint32_t g_entry_va;
extern uint32_t g_tls_raw_start;
extern uint32_t g_tls_raw_end;
extern uint32_t g_tls_zero_size;
extern uint32_t g_tls_index_va;
extern uint32_t g_guest_peb_va;
extern uint32_t g_guest_cmdline_a;
extern uint32_t g_guest_env_a;
extern uint32_t g_guest_env_w;

void rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void rt_log_flush(void);
void rt_log_set_master_path(const char *master_path, const char *session_label);
void rt_log_sync_to_master(int finalize_session);
void rt_fatal(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));

#define LOG(...)   do { if (g_rt_cfg.log_level >= 1) rt_log(__VA_ARGS__); } while (0)
#define TRACE(...) do { if (g_rt_cfg.log_level >= 2 || g_rt_cfg.trace_imports) rt_log(__VA_ARGS__); } while (0)

/* ---- Shims & ABI helpers (x86-32 stdcall / cdecl) ---- */
typedef void (*ShimFn)(CPU *c);
typedef struct {
    const char *dll;
    const char *name;
    ShimFn fn;
} ShimDef;

#define ARG(n)        M32(c->r[4] + 4u + 4u * (uint32_t)(n))
#define ARGF(n)       MF32(c->r[4] + 4u + 4u * (uint32_t)(n))
#define RET(v, nargs) do { c->r[0] = (uint32_t)(v); c->r[4] += 4u + 4u * (uint32_t)(nargs); return; } while (0)
#define RETC(v)       do { c->r[0] = (uint32_t)(v); c->r[4] += 4u; return; } while (0)
#define SHIM(name)    static void shim_##name(CPU *c)

uint32_t rt_thunk(ShimFn fn, const char *name);
const char *rt_thunk_name(uint32_t va);
uint32_t rt_import(const char *dll, const char *name);
uint32_t rt_import_opt(const char *dll, const char *name);
void rt_register_shims(const ShimDef *defs);
uint32_t rt_invoke(CPU *c, uint32_t fn, int nargs, const uint32_t *args);

/* ---- Guest memory & allocators (mem.c) ---- */
void rt_mem_init(void);
int  rt_mem_commit(uint32_t guest_va, uint32_t size);
#ifdef FF13_ABI_CHECK
int  rt_mem_protect_read(uint32_t guest_va, uint32_t size); /* whole pages; writes fault afterwards */
#endif
void rt_mem_decommit(uint32_t guest_va, uint32_t size);
int  rt_mem_is_valid_ptr(uint32_t guest_va, uint32_t size);

uint32_t gmisc_alloc(uint32_t size, uint32_t align);
uint32_t gmisc_strdup(const char *s);
uint32_t gmisc_strdup_w(const char *s);

uint32_t gmalloc(uint32_t size);
void     gfree(uint32_t p);
uint32_t grealloc(uint32_t p, uint32_t size);
uint32_t gsize(uint32_t p);
uint32_t gstrdup(const char *s);
uint32_t gvalloc(uint32_t addr, uint32_t size, uint32_t alloc_type);
int      gvfree(uint32_t addr, uint32_t size, uint32_t free_type);
uint32_t gmap_reserve_and_commit(uint32_t size);
void     gmap_release(uint32_t addr);

typedef struct {
    uint32_t heap_top_kb;
    uint32_t heap_committed_kb;
    uint32_t misc_used_kb;
    uint32_t misc_cap_kb;
    uint32_t va_regions_used;
    uint32_t va_reserved_kb;
} RtMemStats;
void     rt_mem_get_stats(RtMemStats *out);

static inline char *GSTR(uint32_t a) { return a >= 0x10000u ? (char *)(MEM + a) : NULL; }
static inline uint16_t *GWSTR(uint32_t a) { return a >= 0x10000u ? (uint16_t *)(MEM + a) : NULL; }
static inline void *GHOST_PTR(uint32_t a) { return a >= 0x10000u ? (void *)(MEM + a) : NULL; }

/* ---- Thread / CPU / TEB management ---- */
#define ICALL_RING_SIZE 64u

typedef struct {
    uint32_t target;
    uint32_t caller_ret;
    uint32_t seq;
    const char *thunk_name;
} ICallRecord;

typedef struct GuestThread {
    CPU cpu;
    uint32_t slot;
    uint32_t guest_tid;
    uint32_t stack_base;
    uint32_t stack_top;
    uint32_t teb_va;
    uint32_t tls_block_va;
    uint32_t last_error;
    const char *last_import;
    uint32_t last_import_ret;
    uint32_t icall_head;
    uint32_t icall_seq;
    ICallRecord icall_ring[ICALL_RING_SIZE];
    int active;
} GuestThread;

GuestThread *rt_thread_alloc(uint32_t guest_tid);
void rt_thread_free(GuestThread *gt);
GuestThread *rt_current_thread(void);
void rt_set_current_thread(GuestThread *gt);
void rt_set_last_error(CPU *c, uint32_t err);
uint32_t rt_get_last_error(CPU *c);

/* ---- Diagnostics (dispatch.c & diag_win.c) ---- */
void rt_diag_init(void);
void rt_diag_install_crash_handler(void);
void rt_diag_dump_state(GuestThread *gt, const char *reason, uint32_t fault_va, int has_fault_va);
void rt_diag_flush(void);
#ifdef __ANDROID__
void rt_freeze_watch_start(void);   /* logs where the threads are when no frame is presented for seconds */
int  rt_platform_app_paused(void);  /* activity is in the background */
#endif

/* ---- SDL2 / Android platform layer hooks (platform_sdl.c when FF13_USE_SDL2) ---- */
void rt_platform_init(void);
void *rt_platform_window(void);
void rt_platform_pump(void);
void rt_platform_get_size(uint32_t *w, uint32_t *h);
void rt_platform_sample_dik(uint8_t out[256]);
void rt_platform_sample_mouse(int32_t *dx, int32_t *dy, uint8_t buttons[3]);
int  rt_platform_vk_down(int vk);
int  rt_platform_quit_requested(void);

/* ---- PE Loader (loader.c) ---- */
void rt_load_ff13_pe(const char *exe_path);
int  rt_load_bink2_pe(const char *bin_dir, CPU *c);
int  rt_bink2_is_loaded(void);

/* ---- Handle table & path mapping (kernel32.c) ---- */
enum {
    H_FREE = 0,
    H_FILE,
    H_EVENT,
    H_MUTEX,
    H_SEM,
    H_THREAD,
    H_FIND,
    H_HEAP,
    H_MODULE,
    H_MAPPING,
    H_OTHER
};

uint32_t h_new(int type, void *obj);
void    *h_get(uint32_t h, int type);
int      h_type(uint32_t h);
int      h_close(uint32_t h);
int      rt_host_path(const char *guest_path, char *out, size_t outsz);

/* ---- Windowing bridge (user32.c -> d3d9_bridge / dinput8) ---- */
void    *rt_user32_get_host_hwnd(uint32_t guest_hwnd);
uint32_t rt_user32_get_main_guest_hwnd(void);
void     rt_user32_get_client_size(uint32_t guest_hwnd, uint32_t *w, uint32_t *h);
void     rt_user32_pump_host_messages(void);
int      rt_user32_quit_requested(void);

/* ---- Subsystem shim registration ---- */
void rt_register_kernel32(void);
void rt_register_user32(void);
void rt_register_gdi32(void);
void rt_register_winmm(void);
void rt_register_misc_win32(void);
void rt_register_ole(void);
void rt_register_bink2(void);
void rt_register_sgw(void);
void rt_register_d3d9(void);
void rt_register_d3dx9(void);
void rt_register_dinput8(void);

/* ---- COM / XAudio2 dispatch hook (ole.c -> xaudio2.c) ---- */
int rt_xaudio2_cocreate(uint32_t rclsid_va, uint32_t riid_va, uint32_t ppv_va, uint32_t *out_hr);
int rt_xaudio2_get_class_object(uint32_t rclsid_va, uint32_t riid_va, uint32_t ppv_va, uint32_t *out_hr);
void rt_xaudio2_dump_stats(void);
void rt_xaudio2_set_master_volume(float vol);
void rt_xaudio2_set_paused(int paused);
void rt_xaudio2_set_perf_mode(int mode); /* 0=normal 48kHz, 1=low-CPU, 2=silent drain */

/* ---- Engine-level live graphics / raw-performance toggles (crt_overrides.c & d3d9_bridge.cpp) ---- */
typedef struct {
    int shadows;          /* 0=Off, 1=On (DrawShadow + DrawProjectionShadow) */
    int bloom;            /* 1=On, 0=Off (PostEffectImpl +0x25 Glare/Bloom) */
    int dof;              /* 1=On, 0=Off (PostEffectImpl +0x26 Depth of Field) */
    int blur;             /* 1=On, 0=Off (PostEffectImpl +0x28/+0x2A..+0x2D + RadialBlur) */
    int volumetric_light; /* 1=On, 0=Off (PostEffectImpl +0x24 VolumetricLightFilter) */
    int postfx;           /* 1=On, 0=Off (master PostEffectManager kill switch) */
    int lighting_mode;    /* 0=Full, 1=No Dynamic Point Lights, 2=Simple (no dynamic/volumetric) */
    int particles;        /* 1=On, 0=Off (VfxParticleSubmit 0x00C5CEC0) */
    int fog;              /* 1=On, 0=Off (FogShaderDriver::ApplyParam 0x00F82610) */
    int tex_filter;       /* 0=Game default, 1=Fast Bilinear (AF=1), 2=Point Mip */
    int mip_lod_bias;     /* 0=Default, 1=+1.0, 2=+2.0 */
    int draw_distance;    /* 0=Full, 1=High, 2=Medium, 3=Low, 4=Ultra Low (octree distance+screen-size cull) */
} RtGfxOpts;

extern volatile RtGfxOpts g_rt_gfx;
void rt_gfx_init_from_env(void);
void rt_gfx_set_opts(int shadows, int bloom, int dof, int blur, int vol_light,
                     int postfx, int lighting_mode, int particles, int fog,
                     int tex_filter, int mip_lod_bias, int draw_distance);
void rt_gfx_latch_frame(void);

/* ---- Bink2 FMV state hooks (bink2.c -> LSFG FMV auto-bypass & post-close input guard) ---- */
int      rt_bink2_is_playing(void);
int      rt_bink2_is_dummy_active(void);
uint64_t rt_bink2_last_close_frame(void);

/* ---- Thermal adaptive backoff (Android PowerManager / ADPF -> kernel32.c Sleep(0)) ---- */
void rt_k32_set_thermal_level(int level, int control_enabled, int temp_tenths, int os_status);

/* ---- Frame pacer unlock & T1 wait telemetry / PGO flush ---- */
void     rt_set_frame_pacer_unlock(int unlock);
int      rt_get_frame_pacer_unlock(void);
void     rt_perf_cpu_clock(int write_line); /* Android only */
void     rt_perf_add_t1_wait_us(uint64_t wait_us);
uint64_t rt_perf_take_t1_wait_us(void);
void     rt_perf_format_t1_wait(char *buf, size_t bufsz, uint32_t frames);
void     rt_pgo_flush(void);

/* ---- D3D9 frame telemetry & pacing ---- */
uint64_t rt_d3d9_get_present_count(void);
int      rt_d3d9_get_present_tid(void);  /* Android: thread that presented the first frame, else 0 */
int      rt_d3d9_is_game_paused(void);
/* 1 when the D3D9 device already has exactly this state, so sending it again would change nothing. */
int      rt_d3d9_is_set_rs(uint32_t dev_g, uint32_t state, uint32_t value);
int      rt_d3d9_is_set_ss(uint32_t dev_g, uint32_t sampler, uint32_t type, uint32_t value);
int      rt_d3d9_is_set_tex(uint32_t dev_g, uint32_t stage, uint32_t tex_g);
int      rt_d3d9_is_set_stream(uint32_t dev_g, uint32_t stream, uint32_t vb_g, uint32_t offset, uint32_t stride);
int      rt_d3d9_is_set_freq(uint32_t dev_g, uint32_t stream, uint32_t divider);
int      rt_d3d9_is_set_vsf(uint32_t dev_g, uint32_t reg, uint32_t src_g, uint32_t n);
int      rt_d3d9_is_set_psf(uint32_t dev_g, uint32_t reg, uint32_t src_g, uint32_t n);
float    rt_d3d9_get_fps(void);
float    rt_d3d9_get_frametime_ms(void);
int      rt_d3d9_get_telemetry(float *out_stats, int max_stats, float *out_ft_hist, int max_ft_hist);
void     rt_d3d9_set_fps_cap(int fps_cap);
void     rt_d3d9_skip_present(void);     /* frameskip: the end of a frame that was not drawn */
void     rt_d3d9_set_game_paused(int paused);
void     rt_d3d9_flush_pipeline_cache(int synchronous);
uint32_t rt_d3d9_get_shader_compile_pending(void);
int  rt_d3d9_gpu_lost(void);

/* ---- Dynamic module lookup hooks (sgw.dll, etc.) ---- */
uint32_t rt_dynamic_get_proc(const char *dll_name, const char *proc_name);

/* ---- CPU big-core affinity helpers (Android big.LITTLE, no-op on Windows) ---- */
void rt_affinity_init(void);
void rt_affinity_pin_big_cores(void);
void rt_affinity_pin_little_cores(void);
void rt_affinity_allow_all_cores(void);
int  rt_affinity_big_core_count(void);
int  rt_affinity_should_pin_workers(void);

/* ---- Main runtime entry (called by entry_win.c / Android glue) ---- */
int rt_main(int argc, char **argv);

#ifdef __cplusplus
}
#endif
