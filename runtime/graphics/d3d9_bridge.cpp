// Guest 32-bit <-> Host 64-bit Direct3D 9 COM Bridge for ff13-recomp.
//
// Bridges all 15 Direct3D 9 COM interfaces directly to native Windows d3d9.dll in M3
// (and DXVK-Native in M4). Recording APIs (StateBlock, Query) are forwarded 1:1 to the
// real device — never no-op'd.
//
// Struct layout differences verified between x86-32 and x64 via clang-cl <d3d9.h>:
//   - D3DADAPTER_IDENTIFIER9:       x86=1100 B, x64=1104 B (4 B trailing pad on x64)
//   - D3DPRESENT_PARAMETERS:        x86=56 B,   x64=64 B   (HWND field)
//   - D3DDEVICE_CREATION_PARAMETERS:x86=16 B,   x64=24 B   (HWND field)
//   - D3DLOCKED_RECT:               x86=8 B,    x64=16 B   (void* pBits)
//   - D3DLOCKED_BOX:                x86=12 B,   x64=16 B   (void* pBits)
#include "d3d9_bridge.h"
#include "wide_draw.h"
extern "C" {
#include "widescreen.h"
}

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <set>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#else
#include <errno.h>
#include <sys/stat.h>
#include <time.h>
#ifdef __ANDROID__
#include <dlfcn.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#endif

#ifdef FF13_PGO_GENERATE
extern "C" {
void __llvm_profile_set_filename(const char *name);
int  __llvm_profile_write_file(void);
}
#endif

static inline uint64_t d3d_now_us(void) {
#ifdef _WIN32
    static LARGE_INTEGER s_freq = {};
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

static inline uint32_t d3d_now_ms(void) {
#ifdef _WIN32
    return (uint32_t)GetTickCount();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull);
#endif
}

static inline uint64_t current_tid_u64(void) {
#ifdef _WIN32
    return (uint64_t)GetCurrentThreadId();
#else
    return (uint64_t)(uintptr_t)pthread_self();
#endif
}

// ----------------------------------------------------------------- Usage & per-frame telemetry
static std::atomic<uint64_t> g_dev_method_hits[128];
static std::atomic<uint64_t> g_present_count{0};
static std::atomic<uint32_t> g_d3d9_create_count{0};

static int      g_perf_stats_init = 0;
static int      g_perf_stats_on   = 0;
#ifdef __ANDROID__
extern "C" void     ff13_dxvk_get_shader_compile_status(uint32_t *pending, uint32_t *compiled);
extern "C" uint32_t ff13_dxvk_get_hud_shader_pending(void);
extern "C" void     ff13_dxvk_wait_shader_prewarm(uint32_t max_ms);
extern "C" int      ff13_dxvk_has_gpl(void);
extern "C" int      ff13_dxvk_prefer_etc2(void);
extern "C" int32_t  ff13_dxvk_get_cs_thread_tid(void);
extern "C" const char* ff13_dxvk_gpu_profile_name(void);
extern "C" const char* ff13_dxvk_driver_origin_name(void);
extern "C" int      ff13_dxvk_get_async_mode(void);
extern "C" int      ff13_dxvk_gpu_lost(void);
extern "C" int32_t  ff13_dxvk_get_state_cache_workers(void);
extern "C" int      ff13_dxvk_get_buffer_lock_policy(void);
extern "C" int      ff13_dxvk_get_ui_range_upload(void);
extern "C" int      ff13_dxvk_get_cs_big_core_pin(void);
extern "C" int      ff13_dxvk_state_cache_loading_only(void);
extern "C" void     ff13_dxvk_take_sync_pipeline_stats(uint32_t *count, uint64_t *total_us, uint32_t *max_us);
extern "C" void     ff13_dxvk_get_mem_stats(uint64_t *vk_alloc_bytes, uint64_t *vk_used_bytes,
                                            uint32_t *gfx_pipelines, uint32_t *fb_cache_count);
extern "C" void     ff13_dxvk_get_reclaimed_mem_stats(uint32_t *chunks_out, uint64_t *bytes_out);
extern "C" void     ff13_dxvk_flush_pipeline_cache_async(void);
extern "C" void     ff13_dxvk_force_flush_pipeline_cache(void);
#endif

/* Backbuffer size of the game's real device (not the 1x1 probe), for resolution-dependent fixes. */
static std::atomic<uint32_t> g_backbuffer_w{0};
static std::atomic<uint32_t> g_backbuffer_h{0};

static uint32_t g_frame_draws     = 0;
static uint32_t g_frame_consts    = 0;
static uint32_t g_frame_states    = 0;
static uint32_t g_frame_dedup     = 0;
/* VB/IB Lock cost over the current [perf] window, measured before changing the lock policy. */
static uint64_t g_perf_locks          = 0; /* Lock calls */
static uint64_t g_perf_lock_us        = 0; /* time spent inside IDirect3D*Buffer9::Lock */
static uint64_t g_perf_lock_sync      = 0; /* write locks without DISCARD/NOOVERWRITE (may wait on the GPU) */
static uint64_t g_perf_lock_upg       = 0; /* partial flags==0 locks upgraded to full-buffer DISCARD */
static uint64_t g_perf_lock_upg_extra = 0; /* bytes re-uploaded beyond the guest range by those upgrades */
static uint64_t g_perf_copy_us        = 0; /* guest mirror -> GPU memory copy time in IDirect3D*Buffer9::Unlock */
static uint64_t g_perf_copy_bytes     = 0;
static uint64_t g_perf_ui_locks       = 0; /* 2D batcher locks served by the range upload */
static uint64_t g_perf_ui_discards    = 0; /* ... that started a fresh buffer slice */
static uint64_t g_perf_ui_fallbacks   = 0; /* ... that had to upload the whole buffer after all */
static std::atomic<uint32_t> g_shaders_created_burst{0};

extern "C" uint32_t rt_d3d9_get_shader_compile_pending(void) {
#ifdef __ANDROID__
    return ff13_dxvk_get_hud_shader_pending();
#else
    return 0u;
#endif
}

extern "C" int rt_d3d9_gpu_lost(void) {
#ifdef __ANDROID__
    return ff13_dxvk_gpu_lost();
#else
    return 0;
#endif
}

/* The driver gave up on this process (VK_ERROR_DEVICE_LOST). Direct3D would now fail in places the game does not
 * check, so its thread stops here and FF13Activity restarts the game or asks the player. */
static void stop_if_gpu_lost(void) {
#ifdef __ANDROID__
    if (!ff13_dxvk_gpu_lost()) return;
    LOG("[d3d9] the GPU driver reported VK_ERROR_DEVICE_LOST: game stopped, waiting for the restart");
    rt_log_flush();
    for (;;) usleep(100000);
#endif
}

struct D3d9StateCache {
    IDirect3DDevice9            *dev;
    uint8_t                      rs_valid[256];
    DWORD                        rs_val[256];
    uint8_t                      ss_valid[21][16];
    DWORD                        ss_val[21][16];
    uint8_t                      ss_lod_applied[16];
    int                          last_applied_lod;
    uint8_t                      tex_valid[21];
    IDirect3DBaseTexture9       *tex_ptr[21];
    uint8_t                      rt_valid[4];
    IDirect3DSurface9           *rt_ptr[4];
    uint8_t                      ds_valid;
    uint8_t                      ds_has_stencil;
    IDirect3DSurface9           *ds_ptr;
    uint8_t                      vp_valid;
    D3DVIEWPORT9                 vp_val;
    uint8_t                      scissor_valid;
    RECT                         scissor_val;
    uint8_t                      stream_valid[16];
    IDirect3DVertexBuffer9      *stream_vb[16];
    UINT                         stream_off[16];
    UINT                         stream_stride[16];
    uint8_t                      freq_valid[16];
    UINT                         freq_val[16];
    uint8_t                      vdecl_valid;
    IDirect3DVertexDeclaration9 *vdecl_ptr;
    uint8_t                      fvf_valid;
    DWORD                        fvf_val;
    uint8_t                      vs_valid;
    IDirect3DVertexShader9      *vs_ptr;
    uint8_t                      ps_valid;
    IDirect3DPixelShader9       *ps_ptr;
    uint8_t                      ib_valid;
    IDirect3DIndexBuffer9       *ib_ptr;
    uint8_t                      vs_cb_valid[16];
    BOOL                         vs_cb[16];
    uint8_t                      vs_cf_valid[256];
    float                        vs_cf[256][4];
    uint8_t                      ps_cf_valid[224];
    float                        ps_cf[224][4];
};

static D3d9StateCache g_d3d_cache = {};

static inline void d3d9_cache_reset(IDirect3DDevice9 *dev) {
    memset(&g_d3d_cache, 0, sizeof(g_d3d_cache));
    g_d3d_cache.dev = dev;
}

static inline void d3d9_cache_forget_obj(void *h) {
    if (!h) return;
    if (h == (void *)g_d3d_cache.dev) {
        d3d9_cache_reset(nullptr);
        return;
    }
    for (uint32_t s = 0; s < 16u; ++s) {
        if ((void *)g_d3d_cache.stream_vb[s] == h) {
            g_d3d_cache.stream_valid[s] = 0u;
            g_d3d_cache.stream_vb[s]    = nullptr;
        }
    }
    for (uint32_t s = 0; s < 21u; ++s) {
        if ((void *)g_d3d_cache.tex_ptr[s] == h) {
            g_d3d_cache.tex_valid[s] = 0u;
            g_d3d_cache.tex_ptr[s]   = nullptr;
        }
    }
    for (uint32_t r = 0; r < 4u; ++r) {
        if ((void *)g_d3d_cache.rt_ptr[r] == h) {
            g_d3d_cache.rt_valid[r] = 0u;
            g_d3d_cache.rt_ptr[r]   = nullptr;
        }
    }
    if ((void *)g_d3d_cache.ds_ptr == h)    { g_d3d_cache.ds_valid = 0u;    g_d3d_cache.ds_ptr = nullptr; g_d3d_cache.ds_has_stencil = 0u; }
    if ((void *)g_d3d_cache.vdecl_ptr == h) { g_d3d_cache.vdecl_valid = 0u; g_d3d_cache.vdecl_ptr = nullptr; }
    if ((void *)g_d3d_cache.vs_ptr == h)    { g_d3d_cache.vs_valid = 0u;    g_d3d_cache.vs_ptr = nullptr; }
    if ((void *)g_d3d_cache.ps_ptr == h)    { g_d3d_cache.ps_valid = 0u;    g_d3d_cache.ps_ptr = nullptr; }
    if ((void *)g_d3d_cache.ib_ptr == h)    { g_d3d_cache.ib_valid = 0u;    g_d3d_cache.ib_ptr = nullptr; }
}

static inline bool d3d9_rt_audit_enabled(void) {
    static int s_audit = -1;
    if (s_audit < 0) {
        const char *e = getenv("FF13_RT_AUDIT");
        s_audit = (e && e[0] == '1') ? 1 : 0;
    }
    return s_audit != 0;
}

static inline bool d3d9_tbdr_clear_opt_enabled(void) {
#ifdef DXVK_NATIVE
    static int s_opt = -1;
    if (s_opt < 0) {
        const char *e = getenv("FF13_DXVK_TBDR");
        s_opt = (e && e[0] == '0') ? 0 : 1;
    }
    return s_opt != 0;
#else
    return false;
#endif
}

static inline bool d3d9_fast_hdr_rt_enabled(void) {
#ifdef DXVK_NATIVE
    static int s_hdr = -1;
    if (s_hdr < 0) {
        const char *e = getenv("FF13_FAST_HDR_RT");
        s_hdr = (e && e[0] == '1') ? 1 : 0;
    }
    return s_hdr != 0;
#else
    return false;
#endif
}

static inline bool d3d9_fmt_has_stencil(D3DFORMAT fmt) {
    switch ((uint32_t)fmt) {
    case D3DFMT_D24S8:
    case D3DFMT_D24FS8:
    case D3DFMT_D15S1:
    case D3DFMT_D24X4S4:
    case MAKEFOURCC('I', 'N', 'T', 'Z'):
        return true;
    default:
        return false;
    }
}

static inline bool d3d9_vec4_eq(const float a[4], const float b[4]) {
    uint64_t a0, a1, b0, b1;
    memcpy(&a0, a, 8u);
    memcpy(&a1, a + 2, 8u);
    memcpy(&b0, b, 8u);
    memcpy(&b1, b + 2, 8u);
    return a0 == b0 && a1 == b1;
}

static inline int perf_stats_enabled(void) {
    if (!g_perf_stats_init) {
        /* On by default (also on Android since Beta 18) so every tester log carries [perf],
         * [perf-lock] and [perf-pipe] every 120 frames; FF13_PERF_STATS=0 turns it off. */
        const char *e = getenv("FF13_PERF_STATS");
        g_perf_stats_on = (e && e[0] == '0') ? 0 : 1;
        g_perf_stats_init = 1;
    }
    return g_perf_stats_on;
}

extern "C" void rt_pgo_flush(void) {
#ifdef FF13_PGO_GENERATE
    static std::mutex s_pgo_mtx;
    std::lock_guard<std::mutex> lk(s_pgo_mtx);
    char dir[1088], tmp_path[1152], final_path[1152];
#ifdef __ANDROID__
    const char *env_pgo = getenv("FF13_PGO_DIR");
    if (env_pgo && env_pgo[0]) {
        snprintf(dir, sizeof(dir), "%s", env_pgo);
    } else if (g_rt_cfg.game_dir[0]) {
        snprintf(dir, sizeof(dir), "%s/PGO", g_rt_cfg.game_dir);
    } else if (g_rt_cfg.save_dir[0]) {
        snprintf(dir, sizeof(dir), "%s/pgo", g_rt_cfg.save_dir);
    } else {
        return;
    }
    mkdir(dir, 0755);
#else
    if (!g_rt_cfg.save_dir[0]) return;
    snprintf(dir, sizeof(dir), "%s/pgo", g_rt_cfg.save_dir);
#ifdef _WIN32
    _mkdir(dir);
#else
    mkdir(dir, 0755);
#endif
#endif
    snprintf(tmp_path, sizeof(tmp_path), "%s/ff13.profraw.tmp", dir);
    snprintf(final_path, sizeof(final_path), "%s/ff13.profraw", dir);
    __llvm_profile_set_filename(tmp_path);
    int rc = __llvm_profile_write_file();
    if (rc == 0) {
#ifdef _WIN32
        remove(final_path);
#endif
        rename(tmp_path, final_path);
    }
    LOG("[pgo] flushed %s (frame=%llu rc=%d)",
        final_path, (unsigned long long)g_present_count.load(std::memory_order_relaxed), rc);
#endif
}

void d3d9_note_dev_method(uint32_t slot, const char *name) {
    (void)name;
    /* D3D9 spec: DrawPrimitiveUP (83) and DrawIndexedPrimitiveUP (84) implicitly clear Stream 0 to NULL. */
    if (slot == 83u || slot == 84u) {
        g_d3d_cache.stream_valid[0] = 0u;
    } else if (slot == 89u) {
        /* SetFVF (89) replaces the active vertex declaration. */
        g_d3d_cache.vdecl_valid = 0u;
    } else if (slot == 60u || slot == 61u) {
        /* BeginStateBlock / EndStateBlock: drop cached mirror to guarantee exact replay semantics. */
        d3d9_cache_reset(g_d3d_cache.dev);
    } else if (slot == 91u || slot == 106u) {
        /* CreateVertexShader (91) / CreatePixelShader (106): track zone-load shader bursts for upfront pre-warm. */
        g_shaders_created_burst.fetch_add(1u, std::memory_order_relaxed);
    }
#ifndef __ANDROID__
    if (slot < 128u) {
        g_dev_method_hits[slot].fetch_add(1u, std::memory_order_relaxed);
    }
#endif
    if (perf_stats_enabled()) {
        if (slot >= 81u && slot <= 84u) {
            g_frame_draws++;
        } else if (slot == 94u || slot == 109u) {
            g_frame_consts++;
        } else if (slot == 57u || slot == 65u || slot == 69u || slot == 87u || slot == 92u || slot == 107u) {
            g_frame_states++;
        }
    }
}

void d3d9_trace_call(CPU *c, const char *name, int nargs) {
    static std::atomic<uint32_t> trace_n{0};
    uint32_t seq = trace_n.fetch_add(1u, std::memory_order_relaxed);
    if (seq < 5000u) {
        rt_log("[d3d9-trace #%u] %s(a1=0x%X a2=0x%X a3=0x%X)",
               seq, name,
               nargs >= 1 ? ARG(1) : 0u,
               nargs >= 2 ? ARG(2) : 0u,
               nargs >= 3 ? ARG(3) : 0u);
    }
}

void d3d9_dump_usage_summary(void) {
    rt_log("[d3d9] === IDirect3DDevice9 method usage summary (presents=%llu) ===",
           (unsigned long long)g_present_count.load(std::memory_order_relaxed));
    uint32_t used = 0;
    for (uint32_t i = 0; i < g_d3d9_dev_method_count && i < 128u; ++i) {
        uint64_t cnt = g_dev_method_hits[i].load(std::memory_order_relaxed);
        if (cnt > 0) {
            rt_log("[d3d9]   slot %3u %-32s : %llu", i, g_d3d9_dev_method_names[i], (unsigned long long)cnt);
            used++;
        }
    }
    rt_log("[d3d9] === Total unique Device9 methods called: %u / %u ===", used, g_d3d9_dev_method_count);
    rt_diag_flush();
}

// ----------------------------------------------------------------- Shadow forward decls
static void shadow_flush(void *obj);
static void shadow_forget(void *obj);
static void shadow_get_stats(uint32_t *persist_cnt, uint32_t *bufm_cnt, uint32_t *bc_cnt,
                             uint64_t *managed_locks, uint64_t *managed_relocks,
                             uint64_t *relock_us, uint32_t *relock_max_us);

// ----------------------------------------------------------------- COM object registry
namespace {
struct IfaceInfo {
    const char *name = nullptr;
    uint32_t vtbl = 0;
};

IfaceInfo g_ifaces[64];
std::recursive_mutex g_com_lock;
std::unordered_map<void *, uint32_t> g_host_to_guest;
// Parent-child sub-object ownership (e.g. texture -> GetSurfaceLevel/GetCubeMapSurface/GetVolumeLevel).
// In D3D9/DXVK, sub-surfaces forward AddRef/Release to their parent texture, so when the shared
// refcount hits 0 on either parent or child, the entire group dies together and must be cleaned up.
std::unordered_map<void *, std::vector<void *>> g_com_children;
std::unordered_map<void *, void *>              g_com_parent;
// Lock-free COM slot table so com_host() never takes a mutex on hot D3D9 draw/state calls.
static constexpr uint32_t k_max_com_objs = 65536u;
static constexpr uint32_t k_com_magic    = 0x46463133u; // 'FF13'
std::atomic<void *> g_obj_slots[k_max_com_objs];
uint32_t g_obj_next_id = 1u;
std::vector<uint32_t> g_free_ids;

void com_detach_hierarchy_locked(void *h) {
    if (!h) return;
    auto pit = g_com_parent.find(h);
    if (pit != g_com_parent.end()) {
        void *parent = pit->second;
        g_com_parent.erase(pit);
        auto cit = g_com_children.find(parent);
        if (cit != g_com_children.end()) {
            auto &vec = cit->second;
            vec.erase(std::remove(vec.begin(), vec.end(), h), vec.end());
            if (vec.empty()) g_com_children.erase(cit);
        }
    }
    auto cit = g_com_children.find(h);
    if (cit != g_com_children.end()) {
        for (void *ch : cit->second) {
            auto cpit = g_com_parent.find(ch);
            if (cpit != g_com_parent.end() && cpit->second == h)
                g_com_parent.erase(cpit);
        }
        g_com_children.erase(cit);
    }
}

void com_forget_single_locked(void *h, uint32_t g_hint) {
    uint32_t g = g_hint;
    if (h) {
        auto it = g_host_to_guest.find(h);
        if (it != g_host_to_guest.end()) {
            if (!g) g = it->second;
            g_host_to_guest.erase(it);
        }
        d3d9_cache_forget_obj(h);
        shadow_forget(h);
    }
    if (g && rt_mem_is_valid_ptr(g, 16u) && M32(g + 12u) == k_com_magic) {
        uint32_t id = M32(g + 4u);
        if (id > 0u && id < k_max_com_objs) {
            void *cur = g_obj_slots[id].load(std::memory_order_relaxed);
            if (!h || cur == h) {
                g_obj_slots[id].store(nullptr, std::memory_order_release);
                g_free_ids.push_back(id);
            }
        }
        M32(g) = 0xDEAD0000u;
        M32(g + 12u) = 0u;
        gfree(g);
    }
}

void com_get_stats(uint32_t *live_out, uint32_t *hwm_out) {
    std::lock_guard<std::recursive_mutex> lock(g_com_lock);
    uint32_t hwm = (g_obj_next_id > 1u) ? (g_obj_next_id - 1u) : 0u;
    uint32_t free_cnt = (uint32_t)g_free_ids.size();
    if (live_out) *live_out = (hwm >= free_cnt) ? (hwm - free_cnt) : 0u;
    if (hwm_out)  *hwm_out  = hwm;
}
} // namespace

/* Builds the guest vtable of an interface: one thunk per method. */
void com_register_iface(int iface, const char *name, const ShimFn *fns, int n) {
    const uint32_t vtable = gmisc_alloc(4u * (uint32_t)n, 16u);
    for (int slot = 0; slot < n; ++slot) {
        const std::string label = std::string(name) + "#" + std::to_string(slot);
        M32(vtable + 4u * (uint32_t)slot) = rt_thunk(fns[slot], strdup(label.c_str()));  /* the thunk keeps the label */
    }
    IfaceInfo &info = g_ifaces[iface];
    info.vtbl = vtable;
    info.name = name;
}

static inline void *com_host_fast(uint32_t g) {
    if (!g) return nullptr;
    if (g >= 0x00010000u && g <= 0xFFFE0000u) {
        if (M32(g + 12u) != k_com_magic) {
            uint32_t inner = M32(g + 8u);
            if (inner >= 0x00010000u && inner <= 0xFFFE0000u && M32(inner + 12u) == k_com_magic) {
                g = inner;
            } else {
                return com_host(g);
            }
        }
        uint32_t id = M32(g + 4u);
        if (id > 0u && id < k_max_com_objs) {
            return g_obj_slots[id].load(std::memory_order_relaxed);
        }
    }
    return com_host(g);
}

void *com_host(uint32_t g) {
    if (!g) return nullptr;
    if (!rt_mem_is_valid_ptr(g, 16u)) {
        rt_log("[d3d9] warning: invalid guest COM ptr 0x%08X", g);
        return nullptr;
    }
    // Crystal Tools wraps D3D9 COM objects in its own C++ proxy classes whose inner
    // real COM pointer lives at [proxy + 8] (verified at 0x00EC3330/0x00EC3C50/0x00EC34D0).
    if (M32(g + 12u) != k_com_magic) {
        uint32_t inner = M32(g + 8u);
        if (inner && rt_mem_is_valid_ptr(inner, 16u) && M32(inner + 12u) == k_com_magic) {
            g = inner;
        } else {
            rt_log("[d3d9] warning: unrecognized guest COM object 0x%08X (vtbl=0x%08X +8=0x%08X +12=0x%08X)",
                   g, M32(g), inner, M32(g + 12u));
            return nullptr;
        }
    }
    uint32_t id = M32(g + 4u);
    if (id == 0u || id >= k_max_com_objs) {
        rt_log("[d3d9] warning: stale/bad guest COM object 0x%08X (id=%u)", g, id);
        return nullptr;
    }
    return g_obj_slots[id].load(std::memory_order_acquire);
}

static uint32_t take_object_slot(void *host) {
    uint32_t id;
    if (g_free_ids.empty()) {
        id = g_obj_next_id++;
        if (id >= k_max_com_objs) rt_fatal("[d3d9] exceeded max COM objects (%u)", k_max_com_objs);
    } else {
        id = g_free_ids.back();
        g_free_ids.pop_back();
    }
    g_obj_slots[id].store(host, std::memory_order_release);
    return id;
}

/* The guest's view of a host object: { vtable, slot in g_obj_slots, interface, magic }. An object keeps its wrapper
 * until com_forget(), so the guest can compare pointers. */
uint32_t com_wrap(void *host, int iface) {
    if (!host) return 0u;
    std::lock_guard<std::recursive_mutex> lock(g_com_lock);
    uint32_t &wrapper = g_host_to_guest[host];
    if (wrapper) {
        if (M32(wrapper + 8u) == (uint32_t)iface) return wrapper;
        /* The host reused the address of a dead object for another type (e.g. a texture level surface). The old
         * wrapper is not freed: the guest may still hold it. */
        com_detach_hierarchy_locked(host);
        const uint32_t stale = M32(wrapper + 4u);
        if (stale - 1u < k_max_com_objs - 1u) {
            g_obj_slots[stale].store(nullptr, std::memory_order_release);
            g_free_ids.push_back(stale);
        }
        M32(wrapper) = 0xDEAD0000u;
    }
    const uint32_t fields[] = {g_ifaces[iface].vtbl, take_object_slot(host), (uint32_t)iface, k_com_magic};
    wrapper = gmalloc(sizeof(fields));
    if (!wrapper) rt_fatal("[d3d9] out of guest memory wrapping COM object");
    memcpy(MEM + wrapper, fields, sizeof(fields));
    return wrapper;
}

void com_register_subobject(void *parent, void *child) {
    if (!parent || !child || parent == child) return;
    std::lock_guard<std::recursive_mutex> lock(g_com_lock);
    auto pit = g_com_parent.find(child);
    if (pit != g_com_parent.end()) {
        if (pit->second == parent) return;
        auto oldCit = g_com_children.find(pit->second);
        if (oldCit != g_com_children.end()) {
            auto &ov = oldCit->second;
            ov.erase(std::remove(ov.begin(), ov.end(), child), ov.end());
            if (ov.empty()) g_com_children.erase(oldCit);
        }
    }
    g_com_parent[child] = parent;
    auto &vec = g_com_children[parent];
    if (std::find(vec.begin(), vec.end(), child) == vec.end()) {
        vec.push_back(child);
    }
}

static void com_forget(uint32_t g) {
    std::lock_guard<std::recursive_mutex> lock(g_com_lock);
    if (g && rt_mem_is_valid_ptr(g, 16u) && M32(g + 12u) != k_com_magic) {
        uint32_t inner = M32(g + 8u);
        if (inner && rt_mem_is_valid_ptr(inner, 16u) && M32(inner + 12u) == k_com_magic) {
            g = inner;
        }
    }
    uint32_t id = (g && rt_mem_is_valid_ptr(g, 16u)) ? M32(g + 4u) : 0u;
    void *h = (id > 0u && id < k_max_com_objs) ? g_obj_slots[id].load(std::memory_order_relaxed) : nullptr;
    if (!h) {
        com_forget_single_locked(nullptr, g);
        return;
    }

    void *root = h;
    auto pit = g_com_parent.find(h);
    if (pit != g_com_parent.end()) {
        root = pit->second;
    }

    std::vector<void *> children;
    auto cit = g_com_children.find(root);
    if (cit != g_com_children.end()) {
        children = std::move(cit->second);
        g_com_children.erase(cit);
        for (void *ch : children) {
            auto cpit = g_com_parent.find(ch);
            if (cpit != g_com_parent.end() && cpit->second == root)
                g_com_parent.erase(cpit);
        }
    }
    g_com_parent.erase(h);
    g_com_parent.erase(root);

    for (void *ch : children) {
        if (ch == h) continue;
        com_forget_single_locked(ch, 0u);
    }
    if (root != h) {
        com_forget_single_locked(root, 0u);
    }
    com_forget_single_locked(h, g);
}

void com_AddRef(CPU *c) {
    IUnknown *host = (IUnknown *)com_host(ARG(0));
    RET(host ? (uint32_t)host->AddRef() : 0u, 1);
}

void com_Release(CPU *c) {
    const uint32_t wrapper = ARG(0);
    IUnknown *host = (IUnknown *)com_host(wrapper);
    if (!host) { RET(0u, 1); }
    /* Drop the bookkeeping before the host object dies, in one g_com_lock section: a loader thread can get
     * the same host address for a new texture as soon as Release() frees it, and forgetting afterwards
     * would erase the new object's wrapper and BC format. */
    std::lock_guard<std::recursive_mutex> lock(g_com_lock);
    host->AddRef();
    const bool last_ref = host->Release() == 1u;
    if (last_ref) com_forget(wrapper);
    const ULONG refs = host->Release();
    if (!refs && !last_ref) com_forget(wrapper);
    RET((uint32_t)refs, 1);
}

void com_QueryInterface(CPU *c) {
    const uint32_t wrapper = ARG(0), iid_va = ARG(1), result_va = ARG(2);
    IUnknown *host = (IUnknown *)com_host(wrapper);
    HRESULT hr = E_INVALIDARG;
    uint32_t result = 0u;
    if (host && iid_va) {
        void *object = nullptr;
        const GUID iid = *(const GUID *)GHOST_PTR(iid_va);
        hr = host->QueryInterface(iid, &object);
        if (SUCCEEDED(hr) && object && result_va) {
            const int known = d3d9_iface_from_iid(iid);
            result = d3d9_wrap(object, known >= 0 ? known : (int)M32(wrapper + 8u));  /* else: the same interface */
        }
    }
    if (result_va) M32(result_va) = result;
    RET((uint32_t)hr, 3);
}

int d3d9_iface_from_iid(const GUID &iid) {
#define MATCH_IID(T) if (iid == __uuidof(T)) return IFACE_##T;
    MATCH_IID(IDirect3D9)
    MATCH_IID(IDirect3DDevice9)
    MATCH_IID(IDirect3DSwapChain9)
    MATCH_IID(IDirect3DTexture9)
    MATCH_IID(IDirect3DCubeTexture9)
    MATCH_IID(IDirect3DVolumeTexture9)
    MATCH_IID(IDirect3DVolume9)
    MATCH_IID(IDirect3DSurface9)
    MATCH_IID(IDirect3DVertexBuffer9)
    MATCH_IID(IDirect3DIndexBuffer9)
    MATCH_IID(IDirect3DVertexDeclaration9)
    MATCH_IID(IDirect3DVertexShader9)
    MATCH_IID(IDirect3DPixelShader9)
    MATCH_IID(IDirect3DStateBlock9)
    MATCH_IID(IDirect3DQuery9)
#undef MATCH_IID
    if (iid == __uuidof(IDirect3DBaseTexture9)) return IFACE_IDirect3DBaseTexture9;
    return -1;
}

// Guest wrapper of a host object. GetTexture() and GetContainer() only know "some texture": the guest needs the vtable of
// the real type.
uint32_t d3d9_wrap(void *host, int iface) {
    if (!host) return 0u;
    if (iface != IFACE_IDirect3DBaseTexture9) return com_wrap(host, iface);
    const D3DRESOURCETYPE type = static_cast<IDirect3DBaseTexture9 *>(host)->GetType();
    return com_wrap(host, type == D3DRTYPE_VOLUMETEXTURE ? IFACE_IDirect3DVolumeTexture9
                        : type == D3DRTYPE_CUBETEXTURE ? IFACE_IDirect3DCubeTexture9 : IFACE_IDirect3DTexture9);
}

// ----------------------------------------------------------------- Struct marshalling
/* D3DPRESENT_PARAMETERS of a 32-bit program. */
struct GuestPresentParams {
    uint32_t width, height, format, count;
    uint32_t multisample, multisample_quality;
    uint32_t swap_effect, window, windowed;
    uint32_t auto_depth, auto_depth_format;
    uint32_t flags, refresh_rate, interval;
};

static void pp_from_guest(uint32_t g, D3DPRESENT_PARAMETERS *pp, uint32_t fallback_guest_hwnd) {
    GuestPresentParams in;
    memcpy(&in, GHOST_PTR(g), sizeof(in));
    const uint32_t window = in.window ? in.window : fallback_guest_hwnd;
    *pp = D3DPRESENT_PARAMETERS{};
    pp->hDeviceWindow = (HWND)rt_user32_get_host_hwnd(window);
    pp->Windowed = TRUE;  /* always, whatever the game asks for: the platform layer owns the window */
    pp->SwapEffect = (D3DSWAPEFFECT)in.swap_effect;
    pp->BackBufferCount = in.count;
    pp->BackBufferWidth = in.width;
    pp->BackBufferHeight = in.height;
    pp->BackBufferFormat = in.format ? (D3DFORMAT)in.format : D3DFMT_X8R8G8B8;
    pp->MultiSampleType = (D3DMULTISAMPLE_TYPE)in.multisample;
    pp->MultiSampleQuality = in.multisample_quality;
    pp->EnableAutoDepthStencil = in.auto_depth != 0u;
    pp->AutoDepthStencilFormat = (D3DFORMAT)in.auto_depth_format;
    pp->PresentationInterval = in.interval;
    pp->Flags = in.flags;
}

/* Reports the back buffer that was created. */
static void pp_to_guest(const D3DPRESENT_PARAMETERS *pp, uint32_t g) {
    const uint32_t made[] = {pp->BackBufferWidth, pp->BackBufferHeight, (uint32_t)pp->BackBufferFormat, pp->BackBufferCount};
    memcpy(GHOST_PTR(g), made, sizeof(made));
}

namespace {
struct BcEmulInfo {
    D3DFORMAT bc_fmt   = D3DFMT_UNKNOWN;
    D3DFORMAT host_fmt = D3DFMT_UNKNOWN;
};
bool is_block_format(D3DFORMAT f);
D3DFORMAT etc2_for_bc(D3DFORMAT bc);
bool allow_etc2_transcode(void);
BcEmulInfo bc_emul_get(void *obj);
void bc_emul_set(void *obj, D3DFORMAT bc_fmt, D3DFORMAT host_fmt);
} // namespace

// ----------------------------------------------------------------- IDirect3D9 hand-written
void B_IDirect3D9_GetAdapterMonitor(CPU *c) {
    RET(0x00200001u, 2);
}

static bool d3d9_msaa_disabled(void) {
#ifdef __ANDROID__
    static int s_disabled = -1;
    if (s_disabled < 0) {
        const char *e = getenv("FF13_MSAA");
        int msaa = e ? atoi(e) : 0;
        s_disabled = (msaa <= 1) ? 1 : 0;
    }
    return s_disabled != 0;
#else
    return false;
#endif
}

void B_IDirect3D9_CheckDeviceFormat(CPU *c) {
    auto *d3d = (IDirect3D9 *)com_host(ARG(0));
    if (!d3d) { RET((uint32_t)D3DERR_INVALIDCALL, 7); }
    UINT adapter = ARG(1);
    D3DDEVTYPE dev_type = (D3DDEVTYPE)ARG(2);
    D3DFORMAT adapter_fmt = (D3DFORMAT)ARG(3);
    DWORD usage = ARG(4);
    D3DRESOURCETYPE rtype = (D3DRESOURCETYPE)ARG(5);
    D3DFORMAT check_fmt = (D3DFORMAT)ARG(6);
    // When MSAA is disabled (1x single-sampled RT), advertising ATOC/A2M1 makes DXVK disable
    // D3D9 alpha-test in favor of Vulkan alphaToCoverageEnable on 1-sample attachments, which
    // breaks alpha-tested hair/eyelashes on mobile Stock Vulkan drivers.
    if (d3d9_msaa_disabled() &&
        (check_fmt == (D3DFORMAT)MAKEFOURCC('A', 'T', 'O', 'C') ||
         check_fmt == (D3DFORMAT)MAKEFOURCC('A', '2', 'M', '1'))) {
        LOG("[d3d9] CheckDeviceFormat(ATOC/A2M1) -> D3DERR_NOTAVAILABLE (MSAA=0; using standard alpha-test)");
        RET((uint32_t)D3DERR_NOTAVAILABLE, 7);
    }
    HRESULT hr = d3d->CheckDeviceFormat(adapter, dev_type, adapter_fmt, usage, rtype, check_fmt);
    if (FAILED(hr) && is_block_format(check_fmt) &&
        !(usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) &&
        (rtype == D3DRTYPE_TEXTURE || rtype == D3DRTYPE_CUBETEXTURE || rtype == D3DRTYPE_SURFACE)) {
        if (allow_etc2_transcode()) {
            D3DFORMAT etc_fmt = etc2_for_bc(check_fmt);
            if (etc_fmt != D3DFMT_UNKNOWN) {
                hr = d3d->CheckDeviceFormat(adapter, dev_type, adapter_fmt, usage, rtype, etc_fmt);
            }
        }
        if (FAILED(hr)) {
            hr = d3d->CheckDeviceFormat(adapter, dev_type, adapter_fmt, usage, rtype, D3DFMT_A8R8G8B8);
        }
    }
    RET((uint32_t)hr, 7);
}

void B_IDirect3D9_GetAdapterIdentifier(CPU *c) {
    auto *d3d = (IDirect3D9 *)com_host(ARG(0));
    uint32_t dst_va = ARG(3);
    if (!d3d || !dst_va) { RET((uint32_t)D3DERR_INVALIDCALL, 4); }
    D3DADAPTER_IDENTIFIER9 id;
    memset(&id, 0, sizeof(id));
    HRESULT hr = d3d->GetAdapterIdentifier(ARG(1), ARG(2), &id);
    if (SUCCEEDED(hr)) {
        // Verified x86-32 sizeof(D3DADAPTER_IDENTIFIER9) == 1100 bytes (x64 adds 4 B trailing pad).
        memcpy(MEM + dst_va, &id, 1100u);
        LOG("[d3d9] GetAdapterIdentifier -> \"%s\" (vendor=0x%04X device=0x%04X)",
            id.Description, (unsigned)id.VendorId, (unsigned)id.DeviceId);
    }
    RET((uint32_t)hr, 4);
}

void B_IDirect3D9_CreateDevice(CPU *c) {
    auto *d3d = (IDirect3D9 *)com_host(ARG(0));
    uint32_t adapter = ARG(1);
    D3DDEVTYPE dev_type = (D3DDEVTYPE)ARG(2);
    uint32_t focus_ghwnd = ARG(3);
    DWORD flags = ARG(4) | D3DCREATE_MULTITHREADED;
    uint32_t pp_va = ARG(5);
    uint32_t out_va = ARG(6);

    if (!d3d || !pp_va || !out_va) { RET((uint32_t)D3DERR_INVALIDCALL, 7); }

    D3DPRESENT_PARAMETERS pp;
    pp_from_guest(pp_va, &pp, focus_ghwnd);
    HWND focus_hwnd = (HWND)rt_user32_get_host_hwnd(focus_ghwnd);
    if (!focus_hwnd) focus_hwnd = pp.hDeviceWindow;
    if (!pp.hDeviceWindow) pp.hDeviceWindow = focus_hwnd;

    LOG("[d3d9] IDirect3D9::CreateDevice(adapter=%u type=%u focus=0x%08X->%p flags=0x%X %ux%u fmt=%u ds=%d/%u windowed_guest=%u interval=0x%X)",
        adapter, (unsigned)dev_type, focus_ghwnd, (void *)focus_hwnd, (unsigned)flags,
        (unsigned)pp.BackBufferWidth, (unsigned)pp.BackBufferHeight, (unsigned)pp.BackBufferFormat,
        (int)pp.EnableAutoDepthStencil, (unsigned)pp.AutoDepthStencilFormat,
        M32(pp_va + 32u), (unsigned)pp.PresentationInterval);

    IDirect3DDevice9 *dev = nullptr;
    /* On multi-big-core SoCs (>= 3 big cores, e.g. Dimensity 7300 4x A78 + 4x A55 or
     * Snapdragon 7+/8 Gen 2/3), keep big-core affinity during CreateDevice so DXVK's
     * DxvkCsThread runs on a spare big core instead of drifting onto LITTLE cores
     * (shader compiler threads explicitly re-pin themselves to LITTLE cores). On 2-big
     * SoCs, allow all cores so DxvkCsThread does not contend with T1. */
    const int nbig = rt_affinity_big_core_count();
    int cs_big_pin = 0;
#ifdef __ANDROID__
    cs_big_pin = ff13_dxvk_get_cs_big_core_pin();
#endif
    /* Per driver path (GpuProfileConfig::csThreadBigCorePin, FF13_CS_BIG_PIN): Beta 14 never pinned;
     * Beta 15-17 pinned on every >= 3-big SoC, including Snapdragon 870 where FPS dropped. */
    if (nbig >= 3 && cs_big_pin) {
        rt_affinity_pin_big_cores();
        static int s_logged_cs_pin = 0;
        if (!s_logged_cs_pin) {
            s_logged_cs_pin = 1;
            LOG("[affinity] DxvkCsThread pinned to %d big cores (multi-big SoC)", nbig);
        }
    } else {
        rt_affinity_allow_all_cores();
    }
    HRESULT hr = d3d->CreateDevice(adapter, dev_type, focus_hwnd, flags, &pp, &dev);
    rt_affinity_pin_big_cores();
    if (SUCCEEDED(hr)) d3d9_cache_reset(dev);
    if (SUCCEEDED(hr) && pp.BackBufferWidth > 1u && pp.BackBufferHeight > 1u) {
        g_backbuffer_w.store(pp.BackBufferWidth, std::memory_order_relaxed);
        g_backbuffer_h.store(pp.BackBufferHeight, std::memory_order_relaxed);
    }
    pp_to_guest(&pp, pp_va);
    M32(out_va) = SUCCEEDED(hr) ? d3d9_wrap(dev, IFACE_IDirect3DDevice9) : 0u;
    LOG("[d3d9] IDirect3D9::CreateDevice -> hr=0x%08X guest_dev=0x%08X host_dev=%p",
        (uint32_t)hr, M32(out_va), (void *)dev);
#ifdef __ANDROID__
    if (SUCCEEDED(hr)) {
        /* One line per device so tester logs show the per-path policy actually in effect. */
        const char *hyb = getenv("FF13_HYBRID_PREWARMED");
        const char *low = getenv("FF13_PRECOMPILE_LOW_RAM");
        const int buf_policy = ff13_dxvk_get_buffer_lock_policy();
        LOG("[dxvk] profile=%s origin=%s gpl=%d async_mode=%d state_cache_workers=%d hybrid_prewarmed=%d low_ram=%d"
            " buf_policy=%s cs_big_pin=%d sc_loading_only=%d ui_range=%d",
            ff13_dxvk_gpu_profile_name(), ff13_dxvk_driver_origin_name(), ff13_dxvk_has_gpl(),
            ff13_dxvk_get_async_mode(), (int)ff13_dxvk_get_state_cache_workers(),
            (hyb && hyb[0] == '1') ? 1 : 0, (low && low[0] == '1') ? 1 : 0,
            buf_policy == 1 ? "split" : (buf_policy == 2 ? "hybrid" : "direct"),
            (nbig >= 3 && cs_big_pin) ? 1 : 0, ff13_dxvk_state_cache_loading_only(),
            (buf_policy != 1 && ff13_dxvk_get_ui_range_upload()) ? 1 : 0);
    }
#endif
    rt_diag_flush();
    RET((uint32_t)hr, 7);
}

// ----------------------------------------------------------------- IDirect3DDevice9 hand-written
void B_IDirect3DDevice9_GetCreationParameters(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    d3d9_note_dev_method(9u, "GetCreationParameters");
    uint32_t g = ARG(1);
    if (!d || !g) { RET((uint32_t)D3DERR_INVALIDCALL, 2); }
    D3DDEVICE_CREATION_PARAMETERS p;
    HRESULT hr = d->GetCreationParameters(&p);
    if (SUCCEEDED(hr)) {
        M32(g + 0u)  = p.AdapterOrdinal;
        M32(g + 4u)  = (uint32_t)p.DeviceType;
        M32(g + 8u)  = rt_user32_get_main_guest_hwnd();
        M32(g + 12u) = p.BehaviorFlags;
    }
    RET((uint32_t)hr, 2);
}

void B_IDirect3DDevice9_CreateAdditionalSwapChain(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    d3d9_note_dev_method(13u, "CreateAdditionalSwapChain");
    uint32_t pp_va = ARG(1);
    uint32_t out_va = ARG(2);
    if (!d || !pp_va || !out_va) { RET((uint32_t)D3DERR_INVALIDCALL, 3); }
    D3DPRESENT_PARAMETERS pp;
    pp_from_guest(pp_va, &pp, rt_user32_get_main_guest_hwnd());
    IDirect3DSwapChain9 *sc = nullptr;
    HRESULT hr = d->CreateAdditionalSwapChain(&pp, &sc);
    pp_to_guest(&pp, pp_va);
    M32(out_va) = SUCCEEDED(hr) ? d3d9_wrap(sc, IFACE_IDirect3DSwapChain9) : 0u;
    RET((uint32_t)hr, 3);
}

void B_IDirect3DDevice9_Reset(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    d3d9_note_dev_method(16u, "Reset");
    uint32_t pp_va = ARG(1);
    if (!d || !pp_va) { RET((uint32_t)D3DERR_INVALIDCALL, 2); }
    D3DPRESENT_PARAMETERS pp;
    pp_from_guest(pp_va, &pp, rt_user32_get_main_guest_hwnd());
    HRESULT hr = d->Reset(&pp);
    d3d9_cache_reset(SUCCEEDED(hr) ? d : nullptr);
    if (SUCCEEDED(hr) && pp.BackBufferWidth > 1u && pp.BackBufferHeight > 1u) {
        g_backbuffer_w.store(pp.BackBufferWidth, std::memory_order_relaxed);
        g_backbuffer_h.store(pp.BackBufferHeight, std::memory_order_relaxed);
    }
    pp_to_guest(&pp, pp_va);
    LOG("[d3d9] IDirect3DDevice9::Reset(%ux%u fmt=%u) -> hr=0x%08X",
        (unsigned)pp.BackBufferWidth, (unsigned)pp.BackBufferHeight,
        (unsigned)pp.BackBufferFormat, (uint32_t)hr);
    RET((uint32_t)hr, 2);
}

static std::atomic<void *> g_bc_probe_dev{nullptr};
static std::atomic<int>    g_bc_probe_mode{0}; // 0=unknown, 1=native BC, 2=ETC2/EAC, 3=A8R8G8B8

static int bc_probe_mode_for(IDirect3DDevice9 *d) {
    if (g_bc_probe_dev.load(std::memory_order_acquire) == d) {
        return g_bc_probe_mode.load(std::memory_order_relaxed);
    }
    /* Probe format support via CheckDeviceFormat first so devices without native BC
     * (ARM Mali / Adreno Stock) jump straight to ETC2/EAC without emitting a spurious
     * "err: D3D9: Cannot create texture" log entry on the first CreateCubeTexture/CreateTexture. */
    IDirect3D9 *d3d = nullptr;
    if (d && SUCCEEDED(d->GetDirect3D(&d3d)) && d3d) {
        int detected = 0;
#ifdef __ANDROID__
        /* Mesa PanVK on ARM Mali advertises textureCompressionBC=1 via internal software/compute
         * emulation (ARM Mali hardware lacks native BC decoders), bloating RAM by ~1 GB (2.2-2.4 GB).
         * Prefer our 1:1 hardware BC->ETC2/EAC transcoder on PanVK so VRAM stays compact and native. */
        const bool prefer_etc2 = (ff13_dxvk_prefer_etc2() != 0) && allow_etc2_transcode();
        if (prefer_etc2 &&
            SUCCEEDED(d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, 0, D3DRTYPE_TEXTURE, FF13_FMT_ETC2_RGB8A1))) {
            detected = 2;
            LOG("[d3d9] PanVK/Mali software-BC guard: forcing hardware BC->ETC2/EAC transcoding (compact VRAM)");
        }
#endif
        if (detected == 0 &&
            SUCCEEDED(d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, 0, D3DRTYPE_TEXTURE, D3DFMT_DXT1))) {
            detected = 1;
        } else if (detected == 0 && allow_etc2_transcode() &&
                   SUCCEEDED(d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, 0, D3DRTYPE_TEXTURE, FF13_FMT_ETC2_RGB8A1))) {
            detected = 2;
        } else if (detected == 0) {
            detected = 3;
        }
        d3d->Release();
        if (detected != 0) {
            g_bc_probe_mode.store(detected, std::memory_order_relaxed);
            g_bc_probe_dev.store(d, std::memory_order_release);
            return detected;
        }
    }
    return 0;
}

static void bc_probe_remember(IDirect3DDevice9 *d, int mode) {
    g_bc_probe_mode.store(mode, std::memory_order_relaxed);
    g_bc_probe_dev.store(d, std::memory_order_release);
}

void B_IDirect3DDevice9_CreateTexture(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    d3d9_note_dev_method(23u, "CreateTexture");
    uint32_t out_va = ARG(7);
    if (!d || !out_va) { RET((uint32_t)D3DERR_INVALIDCALL, 9); }
    UINT w = ARG(1), h = ARG(2), levels = ARG(3);
    DWORD usage = ARG(4);
    D3DFORMAT fmt = (D3DFORMAT)ARG(5);
    D3DPOOL pool = (D3DPOOL)ARG(6);
    IDirect3DTexture9 *tex = nullptr;
    HRESULT hr = D3DERR_INVALIDCALL;
    if (is_block_format(fmt)) {
        int mode = bc_probe_mode_for(d);
        D3DFORMAT etc_fmt = allow_etc2_transcode() ? etc2_for_bc(fmt) : D3DFMT_UNKNOWN;
        if (mode == 0 || mode == 1) {
            hr = d->CreateTexture(w, h, levels, usage, fmt, pool, &tex, nullptr);
            if (SUCCEEDED(hr) && mode == 0) bc_probe_remember(d, 1);
        }
        if (FAILED(hr) && mode != 3 && etc_fmt != D3DFMT_UNKNOWN) {
            hr = d->CreateTexture(w, h, levels, usage, etc_fmt, pool, &tex, nullptr);
            if (SUCCEEDED(hr) && tex) {
                if (mode == 0) bc_probe_remember(d, 2);
                bc_emul_set(tex, fmt, etc_fmt);
                static uint32_t s_etc2_count = 0;
                if (++s_etc2_count <= 8u || (s_etc2_count % 200u) == 0u) {
                    LOG("[d3d9] BC->ETC2 hardware transcode #%u: CreateTexture(%ux%u mips=%u fmt=0x%08X -> 0x%08X)",
                        s_etc2_count, w, h, levels, (uint32_t)fmt, (uint32_t)etc_fmt);
                }
            }
        }
        if (FAILED(hr)) {
            hr = d->CreateTexture(w, h, levels, usage, D3DFMT_A8R8G8B8, pool, &tex, nullptr);
            if (SUCCEEDED(hr) && tex) {
                if (mode == 0) bc_probe_remember(d, 3);
                bc_emul_set(tex, fmt, D3DFMT_A8R8G8B8);
                static uint32_t s_bc_fallback_count = 0;
                if (++s_bc_fallback_count <= 8u || (s_bc_fallback_count % 100u) == 0u) {
                    LOG("[d3d9] BC software fallback #%u: CreateTexture(%ux%u mips=%u fmt=0x%08X -> A8R8G8B8)",
                        s_bc_fallback_count, w, h, levels, (uint32_t)fmt);
                }
            }
        }
    } else {
        if (d3d9_fast_hdr_rt_enabled() && (usage & D3DUSAGE_RENDERTARGET) && fmt == D3DFMT_A16B16G16R16F) {
            hr = d->CreateTexture(w, h, levels, usage, FF13_FMT_R11G11B10F, pool, &tex, nullptr);
            if (SUCCEEDED(hr) && tex) {
                LOG("[d3d9] Fast HDR RT: CreateTexture(%ux%u mips=%u A16B16G16R16F -> R11G11B10F)", w, h, levels);
            }
        }
        if (FAILED(hr)) {
            hr = d->CreateTexture(w, h, levels, usage, fmt, pool, &tex, nullptr);
        }
    }
    if (d3d9_rt_audit_enabled() && (usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL))) {
        rt_log("[rt-audit] CreateTexture(%ux%u mips=%u usage=0x%X fmt=%u(0x%X) pool=%u) -> hr=0x%08X host=%p",
               w, h, levels, (unsigned)usage, (unsigned)fmt, (unsigned)fmt, (unsigned)pool, (uint32_t)hr, (void *)tex);
    }
    M32(out_va) = SUCCEEDED(hr) ? d3d9_wrap(tex, IFACE_IDirect3DTexture9) : 0u;
    RET((uint32_t)hr, 9);
}

void B_IDirect3DDevice9_CreateRenderTarget(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    d3d9_note_dev_method(28u, "CreateRenderTarget");
    uint32_t out_va = ARG(7);
    if (!d || !out_va) { RET((uint32_t)D3DERR_INVALIDCALL, 9); }
    UINT w = ARG(1), h = ARG(2);
    D3DFORMAT fmt = (D3DFORMAT)ARG(3);
    D3DMULTISAMPLE_TYPE ms = (D3DMULTISAMPLE_TYPE)ARG(4);
    DWORD msq = ARG(5);
    BOOL lockable = ARG(6) ? TRUE : FALSE;
    IDirect3DSurface9 *surf = nullptr;
    HRESULT hr = D3DERR_INVALIDCALL;
    if (d3d9_fast_hdr_rt_enabled() && fmt == D3DFMT_A16B16G16R16F && !lockable) {
        hr = d->CreateRenderTarget(w, h, FF13_FMT_R11G11B10F, ms, msq, lockable, &surf, nullptr);
        if (SUCCEEDED(hr) && surf) {
            LOG("[d3d9] Fast HDR RT: CreateRenderTarget(%ux%u A16B16G16R16F -> R11G11B10F)", w, h);
        }
    }
    if (FAILED(hr)) {
        hr = d->CreateRenderTarget(w, h, fmt, ms, msq, lockable, &surf, nullptr);
    }
    if (d3d9_rt_audit_enabled()) {
        rt_log("[rt-audit] CreateRenderTarget(%ux%u fmt=%u(0x%X) ms=%u lock=%d) -> hr=0x%08X host=%p",
               w, h, (unsigned)fmt, (unsigned)fmt, (unsigned)ms, (int)lockable, (uint32_t)hr, (void *)surf);
    }
    M32(out_va) = SUCCEEDED(hr) ? d3d9_wrap(surf, IFACE_IDirect3DSurface9) : 0u;
    RET((uint32_t)hr, 9);
}

void B_IDirect3DDevice9_CreateDepthStencilSurface(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    d3d9_note_dev_method(29u, "CreateDepthStencilSurface");
    uint32_t out_va = ARG(7);
    if (!d || !out_va) { RET((uint32_t)D3DERR_INVALIDCALL, 9); }
    UINT w = ARG(1), h = ARG(2);
    D3DFORMAT fmt = (D3DFORMAT)ARG(3);
    D3DMULTISAMPLE_TYPE ms = (D3DMULTISAMPLE_TYPE)ARG(4);
    DWORD msq = ARG(5);
    BOOL discard = ARG(6) ? TRUE : FALSE;
    IDirect3DSurface9 *surf = nullptr;
    HRESULT hr = d->CreateDepthStencilSurface(w, h, fmt, ms, msq, discard, &surf, nullptr);
    if (d3d9_rt_audit_enabled()) {
        rt_log("[rt-audit] CreateDepthStencilSurface(%ux%u fmt=%u(0x%X) ms=%u discard=%d) -> hr=0x%08X host=%p",
               w, h, (unsigned)fmt, (unsigned)fmt, (unsigned)ms, (int)discard, (uint32_t)hr, (void *)surf);
    }
    M32(out_va) = SUCCEEDED(hr) ? d3d9_wrap(surf, IFACE_IDirect3DSurface9) : 0u;
    RET((uint32_t)hr, 9);
}

void B_IDirect3DDevice9_CreateCubeTexture(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    d3d9_note_dev_method(25u, "CreateCubeTexture");
    uint32_t out_va = ARG(6);
    if (!d || !out_va) { RET((uint32_t)D3DERR_INVALIDCALL, 8); }
    UINT edge = ARG(1), levels = ARG(2);
    DWORD usage = ARG(3);
    D3DFORMAT fmt = (D3DFORMAT)ARG(4);
    D3DPOOL pool = (D3DPOOL)ARG(5);
    IDirect3DCubeTexture9 *tex = nullptr;
    HRESULT hr = D3DERR_INVALIDCALL;
    if (is_block_format(fmt)) {
        int mode = bc_probe_mode_for(d);
        D3DFORMAT etc_fmt = allow_etc2_transcode() ? etc2_for_bc(fmt) : D3DFMT_UNKNOWN;
        if (mode == 0 || mode == 1) {
            hr = d->CreateCubeTexture(edge, levels, usage, fmt, pool, &tex, nullptr);
            if (SUCCEEDED(hr) && mode == 0) bc_probe_remember(d, 1);
        }
        if (FAILED(hr) && mode != 3 && etc_fmt != D3DFMT_UNKNOWN) {
            hr = d->CreateCubeTexture(edge, levels, usage, etc_fmt, pool, &tex, nullptr);
            if (SUCCEEDED(hr) && tex) {
                if (mode == 0) bc_probe_remember(d, 2);
                bc_emul_set(tex, fmt, etc_fmt);
                LOG("[d3d9] BC->ETC2 hardware transcode: CreateCubeTexture(%u mips=%u fmt=0x%08X -> 0x%08X)",
                    edge, levels, (uint32_t)fmt, (uint32_t)etc_fmt);
            }
        }
        if (FAILED(hr)) {
            hr = d->CreateCubeTexture(edge, levels, usage, D3DFMT_A8R8G8B8, pool, &tex, nullptr);
            if (SUCCEEDED(hr) && tex) {
                if (mode == 0) bc_probe_remember(d, 3);
                bc_emul_set(tex, fmt, D3DFMT_A8R8G8B8);
                LOG("[d3d9] BC software fallback: CreateCubeTexture(%u mips=%u fmt=0x%08X -> A8R8G8B8)",
                    edge, levels, (uint32_t)fmt);
            }
        }
    } else {
        hr = d->CreateCubeTexture(edge, levels, usage, fmt, pool, &tex, nullptr);
    }
    M32(out_va) = SUCCEEDED(hr) ? d3d9_wrap(tex, IFACE_IDirect3DCubeTexture9) : 0u;
    RET((uint32_t)hr, 8);
}

void B_IDirect3DTexture9_GetSurfaceLevel(CPU *c) {
    auto *t = (IDirect3DTexture9 *)com_host(ARG(0));
    uint32_t out_va = ARG(2);
    if (!t || !out_va) { RET((uint32_t)D3DERR_INVALIDCALL, 3); }
    IDirect3DSurface9 *surf = nullptr;
    HRESULT hr = t->GetSurfaceLevel(ARG(1), &surf);
    if (SUCCEEDED(hr) && surf) {
        com_register_subobject(t, surf);
        BcEmulInfo bc = bc_emul_get(t);
        if (bc.bc_fmt != D3DFMT_UNKNOWN) bc_emul_set(surf, bc.bc_fmt, bc.host_fmt);
    }
    M32(out_va) = SUCCEEDED(hr) ? d3d9_wrap(surf, IFACE_IDirect3DSurface9) : 0u;
    RET((uint32_t)hr, 3);
}

void B_IDirect3DCubeTexture9_GetCubeMapSurface(CPU *c) {
    auto *t = (IDirect3DCubeTexture9 *)com_host(ARG(0));
    uint32_t out_va = ARG(3);
    if (!t || !out_va) { RET((uint32_t)D3DERR_INVALIDCALL, 4); }
    IDirect3DSurface9 *surf = nullptr;
    HRESULT hr = t->GetCubeMapSurface((D3DCUBEMAP_FACES)ARG(1), ARG(2), &surf);
    if (SUCCEEDED(hr) && surf) {
        com_register_subobject(t, surf);
        BcEmulInfo bc = bc_emul_get(t);
        if (bc.bc_fmt != D3DFMT_UNKNOWN) bc_emul_set(surf, bc.bc_fmt, bc.host_fmt);
    }
    M32(out_va) = SUCCEEDED(hr) ? d3d9_wrap(surf, IFACE_IDirect3DSurface9) : 0u;
    RET((uint32_t)hr, 4);
}

static void save_backbuffer_bmp(IDirect3DDevice9 *dev, uint64_t frame_no) {
    if (!dev) return;
    IDirect3DSurface9 *bb = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return;
    D3DSURFACE_DESC desc{};
    bb->GetDesc(&desc);
    IDirect3DSurface9 *sys = nullptr;
    if (SUCCEEDED(dev->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr)) && sys) {
        if (SUCCEEDED(dev->GetRenderTargetData(bb, sys))) {
            D3DLOCKED_RECT lr{};
            if (SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY)) && lr.pBits) {
                char path[512];
                snprintf(path, sizeof(path), "D:\\Data\\Vscode\\ff13-recomp\\generated\\runs\\frame_%llu.bmp",
                         (unsigned long long)frame_no);
                FILE *f = fopen(path, "wb");
                if (f) {
                    uint32_t w = desc.Width, h = desc.Height;
                    uint32_t row_bytes = w * 3u;
                    uint32_t pad = (4u - (row_bytes & 3u)) & 3u;
                    uint32_t img_sz = (row_bytes + pad) * h;
                    uint8_t hdr[54] = {0};
                    hdr[0] = 'B'; hdr[1] = 'M';
                    uint32_t fsz = 54u + img_sz;
                    memcpy(hdr + 2, &fsz, 4);
                    uint32_t off = 54u;
                    memcpy(hdr + 10, &off, 4);
                    uint32_t bih = 40u;
                    memcpy(hdr + 14, &bih, 4);
                    memcpy(hdr + 18, &w, 4);
                    int32_t neg_h = -(int32_t)h;
                    memcpy(hdr + 22, &neg_h, 4);
                    uint16_t planes = 1u, bpp = 24u;
                    memcpy(hdr + 26, &planes, 2);
                    memcpy(hdr + 28, &bpp, 2);
                    memcpy(hdr + 34, &img_sz, 4);
                    fwrite(hdr, 1, 54, f);
                    std::vector<uint8_t> row(row_bytes + pad, 0);
                    uint64_t non_black = 0;
                    for (uint32_t y = 0; y < h; ++y) {
                        const uint8_t *src = (const uint8_t *)lr.pBits + (size_t)y * (size_t)lr.Pitch;
                        for (uint32_t x = 0; x < w; ++x) {
                            uint8_t b = src[x * 4 + 0];
                            uint8_t g = src[x * 4 + 1];
                            uint8_t r = src[x * 4 + 2];
                            row[x * 3 + 0] = b;
                            row[x * 3 + 1] = g;
                            row[x * 3 + 2] = r;
                            if (r || g || b) non_black++;
                        }
                        fwrite(row.data(), 1, row.size(), f);
                    }
                    fclose(f);
                    rt_log("[d3d9] Saved backbuffer %ux%u -> %s (non_black_pixels=%llu / %llu)",
                           w, h, path, (unsigned long long)non_black, (unsigned long long)w * h);
                }
                sys->UnlockRect();
            }
        }
        sys->Release();
    }
    bb->Release();
}

static std::atomic<float>    g_current_fps{0.0f};
static std::atomic<float>    g_current_frametime_ms{0.0f};
static std::atomic<float>    g_current_max_ft_ms{0.0f};
static std::atomic<float>    g_current_1pct_low_fps{0.0f};
static std::atomic<float>    g_current_proc_cpu_pct{-1.0f};
static std::atomic<float>    g_current_main_cpu_pct{-1.0f};
static std::atomic<uint64_t> g_last_present_us{0};
static std::atomic<int>      g_fps_cap{0};
static std::atomic<int>      g_game_paused{0};

/* 256 samples so the HUD "1% Low" is a real 99th percentile (3rd-worst frame); the overlay
 * graph still reads only the last <= 64 entries. */
static constexpr int kFtRingLen = 256;
static std::mutex g_ft_mtx;
static float      g_ft_ring[kFtRingLen] = {};
static int        g_ft_head = 0;
static int        g_ft_count = 0;

static inline uint64_t telemetry_now_us(void) {
#ifdef _WIN32
    static LARGE_INTEGER s_freq = {0};
    if (s_freq.QuadPart == 0) QueryPerformanceFrequency(&s_freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (uint64_t)((now.QuadPart * 1000000ULL) / (uint64_t)s_freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
#endif
}

static inline bool telemetry_is_stalled(uint64_t *stall_ms_out) {
    if (g_game_paused.load(std::memory_order_acquire)) return false;
    uint64_t last = g_last_present_us.load(std::memory_order_acquire);
    if (last == 0) return false;
    uint64_t now = telemetry_now_us();
    if (now > last && (now - last) > 1500000ULL) {
        if (stall_ms_out) *stall_ms_out = (now - last) / 1000ULL;
        return true;
    }
    return false;
}

extern "C" uint64_t rt_d3d9_get_present_count(void) {
    return g_present_count.load(std::memory_order_relaxed);
}

static std::atomic<int> g_present_tid{0};

extern "C" int rt_d3d9_get_present_tid(void) {
    return g_present_tid.load(std::memory_order_relaxed);
}

extern "C" int rt_d3d9_is_game_paused(void) {
    return g_game_paused.load(std::memory_order_acquire);
}

extern "C" float rt_d3d9_get_fps(void) {
    if (telemetry_is_stalled(nullptr)) return 0.0f;
    return g_current_fps.load(std::memory_order_relaxed);
}

extern "C" float rt_d3d9_get_frametime_ms(void) {
    uint64_t stall_ms = 0;
    if (telemetry_is_stalled(&stall_ms)) return (float)stall_ms;
    return g_current_frametime_ms.load(std::memory_order_relaxed);
}

extern "C" int rt_d3d9_get_telemetry(float *out_stats, int max_stats,
                                     float *out_ft_hist, int max_ft_hist) {
    uint64_t stall_ms = 0;
    bool stalled = telemetry_is_stalled(&stall_ms);
    if (out_stats && max_stats > 0) {
        if (max_stats > 0) out_stats[0] = stalled ? 0.0f : g_current_fps.load(std::memory_order_relaxed);
        if (max_stats > 1) out_stats[1] = stalled ? (float)stall_ms : g_current_frametime_ms.load(std::memory_order_relaxed);
        if (max_stats > 2) out_stats[2] = stalled ? (float)stall_ms : g_current_max_ft_ms.load(std::memory_order_relaxed);
        if (max_stats > 3) out_stats[3] = stalled ? 0.0f : g_current_1pct_low_fps.load(std::memory_order_relaxed);
        if (max_stats > 4) out_stats[4] = g_current_proc_cpu_pct.load(std::memory_order_relaxed);
        if (max_stats > 5) out_stats[5] = g_current_main_cpu_pct.load(std::memory_order_relaxed);
    }
    if (!out_ft_hist || max_ft_hist <= 0) return 0;
    std::lock_guard<std::mutex> lk(g_ft_mtx);
    int n = g_ft_count;
    if (n > max_ft_hist) n = max_ft_hist;
    int start = (g_ft_head - n + kFtRingLen) % kFtRingLen;
    for (int i = 0; i < n; ++i) {
        out_ft_hist[i] = g_ft_ring[(start + i) % kFtRingLen];
    }
    return n;
}

extern "C" void rt_d3d9_set_fps_cap(int fps_cap) {
    if (fps_cap < 0) fps_cap = 0;
    if (fps_cap > 240) fps_cap = 240;
    int prev = g_fps_cap.exchange(fps_cap, std::memory_order_relaxed);
    if (prev != fps_cap) {
        LOG("[d3d9] fps_cap = %d", fps_cap);
    }
}

extern "C" void rt_d3d9_set_game_paused(int paused) {
    g_game_paused.store(paused ? 1 : 0, std::memory_order_release);
}

extern "C" void rt_d3d9_flush_pipeline_cache(int synchronous) {
#ifdef __ANDROID__
    if (synchronous) ff13_dxvk_force_flush_pipeline_cache();
    else             ff13_dxvk_flush_pipeline_cache_async();
#else
    (void)synchronous;
#endif
}

static void enforce_fps_cap(void) {
    int cap = g_fps_cap.load(std::memory_order_relaxed);
    if (cap <= 0) return;
#ifndef _WIN32
    static int64_t s_next_ns = 0;
    struct timespec now_ts;
    clock_gettime(CLOCK_MONOTONIC, &now_ts);
    int64_t now_ns = (int64_t)now_ts.tv_sec * 1000000000ll + (int64_t)now_ts.tv_nsec;
    int64_t period_ns = 1000000000ll / (int64_t)cap;
    if (s_next_ns == 0 || now_ns - s_next_ns > period_ns * 2) {
        s_next_ns = now_ns + period_ns;
        return;
    }
    if (s_next_ns > now_ns) {
        struct timespec target_ts;
        target_ts.tv_sec = (time_t)(s_next_ns / 1000000000ll);
        target_ts.tv_nsec = (long)(s_next_ns % 1000000000ll);
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &target_ts, nullptr) == EINTR) {}
    }
    s_next_ns += period_ns;
#else
    static LARGE_INTEGER s_freq{};
    static int64_t s_next_qpc = 0;
    if (s_freq.QuadPart == 0) QueryPerformanceFrequency(&s_freq);
    LARGE_INTEGER now_qpc;
    QueryPerformanceCounter(&now_qpc);
    int64_t period = s_freq.QuadPart / (int64_t)cap;
    if (s_next_qpc == 0 || now_qpc.QuadPart - s_next_qpc > period * 2) {
        s_next_qpc = now_qpc.QuadPart + period;
        return;
    }
    while (now_qpc.QuadPart < s_next_qpc) {
        int64_t rem_ms = (s_next_qpc - now_qpc.QuadPart) * 1000ll / s_freq.QuadPart;
        if (rem_ms > 2) Sleep((DWORD)(rem_ms - 1));
        else SwitchToThread();
        QueryPerformanceCounter(&now_qpc);
    }
    s_next_qpc += period;
#endif
}

#ifdef __ANDROID__
/* Native NDK ADPF (APerformanceHintManager, Android 12+ / API 31+) tracking the REAL
 * render threads (T1 + DxvkCsThread) per frame instead of the idle Java UI thread.
 * Loaded dynamically via dlsym so minSdk stays 28 with zero link-time dependency. */
namespace {
struct APerformanceHintManager;
struct APerformanceHintSession;
using PfnAdpfGetMgr    = APerformanceHintManager *(*)(void);
using PfnAdpfCreate    = APerformanceHintSession *(*)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
using PfnAdpfUpdTarget = int (*)(APerformanceHintSession *, int64_t);
using PfnAdpfReport    = int (*)(APerformanceHintSession *, int64_t);
using PfnAdpfClose     = void (*)(APerformanceHintSession *);

struct NativeAdpfState {
    bool                     probed = false;
    bool                     enabled = true;
    PfnAdpfGetMgr            fnGetMgr = nullptr;
    PfnAdpfCreate            fnCreate = nullptr;
    PfnAdpfUpdTarget         fnUpdTarget = nullptr;
    PfnAdpfReport            fnReport = nullptr;
    PfnAdpfClose             fnClose = nullptr;
    APerformanceHintSession *session = nullptr;
    int32_t                  t1Tid = 0;
    int32_t                  csTid = 0;
    int64_t                  targetNs = 0;

    ~NativeAdpfState() {
        if (session && fnClose) {
            fnClose(session);
            session = nullptr;
        }
    }

    static int64_t targetNsForCap(int fpsCap) {
        /* Always report a 16.67 ms active-work budget to ADPF even when FpsCap=30:
         * enforce_fps_cap() already sleeps for the remaining frame period, and relaxing the
         * ADPF target to 33.33 ms caused MediaTek Dimensity Power HAL to downclock big cores
         * below battle requirements (Infinix X6876: 36 FPS uncapped vs 16-21 FPS at FpsCap=30). */
        (void)fpsCap;
        return 16666667LL;
    }

    void initOrUpdate(int fpsCap) {
        if (!probed) {
            probed = true;
            /* Always enable Native NDK ADPF performance hints on Android 12+ independently
             * of FF13_THERMAL_CTRL (turning off thermal worker backoff must never disable
             * Power HAL CPU/GPU frequency hints for T1 + DxvkCsThread). */
            const char *adpfEnv = std::getenv("FF13_ADPF");
            enabled = !(adpfEnv && adpfEnv[0] == '0');
            void *libAnd = dlopen("libandroid.so", RTLD_NOW | RTLD_NOLOAD);
            if (!libAnd) libAnd = dlopen("libandroid.so", RTLD_NOW);
            void *symHandle = libAnd ? libAnd : RTLD_DEFAULT;
            fnGetMgr    = (PfnAdpfGetMgr)dlsym(symHandle, "APerformanceHint_getManager");
            fnCreate    = (PfnAdpfCreate)dlsym(symHandle, "APerformanceHint_createSession");
            fnUpdTarget = (PfnAdpfUpdTarget)dlsym(symHandle, "APerformanceHint_updateTargetWorkDuration");
            fnReport    = (PfnAdpfReport)dlsym(symHandle, "APerformanceHint_reportActualWorkDuration");
            fnClose     = (PfnAdpfClose)dlsym(symHandle, "APerformanceHint_closeSession");
            if (!enabled || !fnGetMgr || !fnCreate || !fnReport) {
                LOG("[adpf] Native NDK ADPF unavailable (enabled=%d lib=%p getMgr=%p create=%p report=%p)",
                    enabled ? 1 : 0, libAnd, (void *)fnGetMgr, (void *)fnCreate, (void *)fnReport);
            }
        }
        if (!enabled || !fnGetMgr || !fnCreate || !fnReport) return;

        int32_t curT1 = (int32_t)syscall(SYS_gettid);
        int32_t curCs = ff13_dxvk_get_cs_thread_tid();
        int64_t wantTarget = targetNsForCap(fpsCap);

        /* Recreate session once DxvkCsThread TID becomes available (frame #1 -> #2). */
        if (session == nullptr || (csTid == 0 && curCs > 0 && curCs != curT1)) {
            if (session && fnClose) {
                fnClose(session);
                session = nullptr;
            }
            APerformanceHintManager *mgr = fnGetMgr();
            if (!mgr) {
                static int s_logged_nomgr = 0;
                if (!s_logged_nomgr++) LOG("[adpf] APerformanceHint_getManager returned null on this ROM/SoC");
                return;
            }
            int32_t tids[2];
            size_t count = 0;
            if (curT1 > 0) tids[count++] = curT1;
            if (curCs > 0 && curCs != curT1) tids[count++] = curCs;
            if (count == 0) return;
            session = fnCreate(mgr, tids, count, wantTarget);
            if (session) {
                t1Tid = curT1;
                csTid = curCs;
                targetNs = wantTarget;
                LOG("[adpf] Native NDK PerformanceHintSession active (T1=%d, DxvkCsThread=%d, target=%.2f ms)",
                    t1Tid, csTid, (double)targetNs / 1000000.0);
            } else {
                static int s_logged_nosess = 0;
                if (!s_logged_nosess++) {
                    LOG("[adpf] APerformanceHint_createSession returned null (T1=%d, DxvkCsThread=%d) — Power HAL unsupported on this ROM, disabling ADPF", curT1, curCs);
                }
                if (curCs > 0 || curT1 > 0) {
                    enabled = false;
                }
            }
            return;
        }

        if (session && fnUpdTarget && wantTarget != targetNs) {
            if (fnUpdTarget(session, wantTarget) == 0) {
                targetNs = wantTarget;
            }
        }
    }

    void reportWorkUs(uint64_t workUs, int fpsCap) {
        initOrUpdate(fpsCap);
        if (!session || !fnReport || workUs < 500ull) return;
        int64_t ns = (int64_t)workUs * 1000LL;
        if (ns < 1000000LL) ns = 1000000LL;
        if (ns > 100000000LL) ns = 100000000LL;
        fnReport(session, ns);
    }
};

NativeAdpfState g_native_adpf;
} // namespace
#endif

static uint64_t s_adpf_work_start_us = 0;

/* The end of the work of a frame: report it to Android, then wait for the FPS cap. Returns the time after the wait. */
static uint64_t finish_frame_work(uint64_t *cap_sleep_us) {
    uint64_t pre_cap_us = d3d_now_us();
#ifdef __ANDROID__
    if (s_adpf_work_start_us != 0 && pre_cap_us > s_adpf_work_start_us &&
        !g_game_paused.load(std::memory_order_relaxed)) {
        g_native_adpf.reportWorkUs(pre_cap_us - s_adpf_work_start_us,
                                   g_fps_cap.load(std::memory_order_relaxed));
    }
#endif
    enforce_fps_cap();
    uint64_t post_cap_us = d3d_now_us();
    *cap_sleep_us = (post_cap_us > pre_cap_us) ? (post_cap_us - pre_cap_us) : 0ull;
    s_adpf_work_start_us = post_cap_us;
    return post_cap_us;
}

extern "C" void rt_d3d9_skip_present(void) {
    uint64_t cap_sleep_us = 0;
    finish_frame_work(&cap_sleep_us);
    rt_perf_add_t1_wait_us(cap_sleep_us);
    rt_user32_pump_host_messages();
}

static void on_present_completed(IDirect3DDevice9 *dev, uint32_t present_ms, uint64_t present_us) {
#ifdef __ANDROID__
    /* Zone-load shader pre-warming (non-GPL Hybrid Fallback only). Blocks T1, so it only fires
     * after a large shader-creation burst (>= 32, i.e. a zone load) followed by 6 quiet frames,
     * at most once per 10 s, for at most 400 ms (Beta 15 limits; Beta 16's 16/2/6 s/1200 ms
     * fired during normal play). It is a no-op unless gameplay state-cache workers have queued
     * work (0 workers on every path except Stock Adreno). */
    static uint32_t s_burst_accum = 0;
    static uint32_t s_quiet_frames = 0;
    static uint64_t s_last_prewarm_us = 0;
    uint32_t newly_created = g_shaders_created_burst.exchange(0u, std::memory_order_relaxed);
    if (newly_created > 0u) {
        s_burst_accum += newly_created;
        s_quiet_frames = 0u;
    } else if (s_burst_accum >= 32u) {
        s_quiet_frames++;
        if (s_quiet_frames >= 6u) {
            s_burst_accum = 0u;
            s_quiet_frames = 0u;
            static int s_prewarm_ms = -1;
            if (s_prewarm_ms < 0) {
                const char *e = getenv("FF13_SHADER_PREWARM_MS");
                s_prewarm_ms = (e && e[0]) ? atoi(e) : 400;
                if (s_prewarm_ms < 0) s_prewarm_ms = 0;
                if (s_prewarm_ms > 10000) s_prewarm_ms = 10000;
            }
            uint64_t now_prewarm_us = d3d_now_us();
            uint32_t pending_before = 0u, compiled_before = 0u;
            ff13_dxvk_get_shader_compile_status(&pending_before, &compiled_before);
            /* Loading-only workers (Stock Adreno) compile right after shader creation on their own;
             * T1 never waits for them (realme Adreno 650 Beta 17: 4 x 400 ms blocks). */
            if (s_prewarm_ms > 0 && pending_before > 0u && ff13_dxvk_has_gpl() == 0 &&
                ff13_dxvk_state_cache_loading_only() == 0 &&
                (s_last_prewarm_us == 0u || now_prewarm_us - s_last_prewarm_us >= 10000000ULL)) {
                s_last_prewarm_us = now_prewarm_us;
                ff13_dxvk_wait_shader_prewarm((uint32_t)s_prewarm_ms);
                uint32_t pending_after = 0u, compiled_after = 0u;
                ff13_dxvk_get_shader_compile_status(&pending_after, &compiled_after);
                rt_log("[shader] zone-load prewarm blocked T1 %llu ms (budget %d ms): compiled %u, remaining %u",
                       (unsigned long long)((d3d_now_us() - now_prewarm_us) / 1000ull), s_prewarm_ms,
                       compiled_after - compiled_before, pending_after);
            }
        }
    }
#endif
    static uint32_t s_first_ms = 0;
    static uint64_t s_win_start_us = 0;
    static uint32_t s_win_frames = 0;
    static double   s_win_ft_sum_ms = 0.0;
    static float    s_win_ft_max_ms = 0.0f;
    static uint64_t s_last_frame_us = 0;
#ifndef _WIN32
    static uint64_t s_prev_proc_ns = 0;
    static uint64_t s_prev_t1_ns = 0;
    static int      s_num_cpus = 0;
    auto read_clk_ns = [](clockid_t clk) -> uint64_t {
        struct timespec ts;
        if (clock_gettime(clk, &ts) != 0) return 0ULL;
        return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
    };
    if (s_num_cpus <= 0) {
        long nc = sysconf(_SC_NPROCESSORS_CONF);
        s_num_cpus = (nc > 0 && nc <= 256) ? (int)nc : 1;
    }
#endif
    static uint64_t s_perf_wall_us = 0;
    static uint64_t s_perf_wait_us = 0;
    static uint64_t s_perf_pres_us = 0;
    static uint64_t s_perf_draws = 0;
    static uint64_t s_perf_consts = 0;
    static uint64_t s_perf_states = 0;
    static uint64_t s_perf_dedup = 0;
    static uint32_t s_perf_frames = 0;
    static uint32_t s_slow_34 = 0, s_slow_51 = 0, s_slow_100 = 0;

    uint64_t cap_sleep_us = 0;
    uint64_t post_cap_us = finish_frame_work(&cap_sleep_us);
    rt_gfx_latch_frame();
    uint64_t n = g_present_count.fetch_add(1u, std::memory_order_relaxed) + 1u;
    uint32_t now_ms = d3d_now_ms();
    uint64_t now_us = post_cap_us;
    uint64_t t1_wait_us = rt_perf_take_t1_wait_us() + cap_sleep_us;

    if (s_last_frame_us != 0 && perf_stats_enabled()) {
        uint64_t wall_us = (now_us > s_last_frame_us) ? (now_us - s_last_frame_us) : 0ull;
        s_perf_wall_us += wall_us;
        s_perf_wait_us += (t1_wait_us < wall_us) ? t1_wait_us : wall_us;
        s_perf_pres_us += (present_us < wall_us) ? present_us : wall_us;
        s_perf_draws   += g_frame_draws;
        s_perf_consts  += g_frame_consts;
        s_perf_states  += g_frame_states;
        s_perf_dedup   += g_frame_dedup;
        s_perf_frames++;
        if (wall_us > 34000ull)  s_slow_34++;
        if (wall_us > 51000ull)  s_slow_51++;
        if (wall_us > 100000ull) s_slow_100++;
        if (s_perf_frames >= 120u) {
            double nf = (double)s_perf_frames;
            double wall_m = (double)s_perf_wall_us / (1000.0 * nf);
            double wait_m = (double)s_perf_wait_us / (1000.0 * nf);
            double pres_m = (double)s_perf_pres_us / (1000.0 * nf);
            double busy_m = wall_m - wait_m - pres_m;
            if (busy_m < 0.0) busy_m = 0.0;
            double wfps = (wall_m > 0.01) ? (1000.0 / wall_m) : 0.0;
            LOG("[perf] f=%llu..%llu fps=%.1f wall=%.2fms (busy=%.2f wait=%.2f pres=%.2f) slow(>34=%u >51=%u >100=%u) draws/f=%.0f consts/f=%.0f states/f=%.0f dedup/f=%.0f",
                (unsigned long long)(n - s_perf_frames + 1u), (unsigned long long)n,
                wfps, wall_m, busy_m, wait_m, pres_m,
                s_slow_34, s_slow_51, s_slow_100,
                (double)s_perf_draws / nf, (double)s_perf_consts / nf,
                (double)s_perf_states / nf, (double)s_perf_dedup / nf);
            LOG("[perf-lock] f=%llu..%llu locks/f=%.1f lock_ms/f=%.3f sync/f=%.2f discard_upg/f=%.2f upg_extra_kb/f=%.1f copy_ms/f=%.3f copy_kb/f=%.0f ui/f=%.1f ui_disc/f=%.2f ui_full=%llu",
                (unsigned long long)(n - s_perf_frames + 1u), (unsigned long long)n,
                (double)g_perf_locks / nf, (double)g_perf_lock_us / (1000.0 * nf),
                (double)g_perf_lock_sync / nf, (double)g_perf_lock_upg / nf,
                (double)g_perf_lock_upg_extra / (1024.0 * nf),
                (double)g_perf_copy_us / (1000.0 * nf), (double)g_perf_copy_bytes / (1024.0 * nf),
                (double)g_perf_ui_locks / nf, (double)g_perf_ui_discards / nf,
                (unsigned long long)g_perf_ui_fallbacks);
            {
                char wbuf[192];
                rt_perf_format_t1_wait(wbuf, sizeof(wbuf), s_perf_frames);
                LOG("[perf-wait] f=%llu..%llu %s",
                    (unsigned long long)(n - s_perf_frames + 1u), (unsigned long long)n, wbuf);
            }
#ifdef __ANDROID__
            {
                /* Pipelines DxvkCsThread created on the spot in this window (each one stalls the frame). */
                uint32_t pipe_count = 0u, pipe_max_us = 0u;
                uint64_t pipe_us = 0ull;
                ff13_dxvk_take_sync_pipeline_stats(&pipe_count, &pipe_us, &pipe_max_us);
                LOG("[perf-pipe] f=%llu..%llu sync_pipes=%u sync_ms=%.1f max_ms=%.1f",
                    (unsigned long long)(n - s_perf_frames + 1u), (unsigned long long)n,
                    pipe_count, (double)pipe_us / 1000.0, (double)pipe_max_us / 1000.0);
            }
#endif
            {
                static uint32_t s_mem_win = 0u;
                if (s_mem_win == 0u || (s_mem_win % 5u) == 0u) {
                    uint32_t rss_kb = 0u, anon_kb = 0u, file_kb = 0u, swap_kb = 0u;
#ifndef _WIN32
                    if (FILE *sf = fopen("/proc/self/status", "r")) {
                        char line[160];
                        while (fgets(line, sizeof(line), sf)) {
                            unsigned long val = 0;
                            if (sscanf(line, "VmRSS: %lu kB", &val) == 1)        rss_kb  = (uint32_t)val;
                            else if (sscanf(line, "RssAnon: %lu kB", &val) == 1) anon_kb = (uint32_t)val;
                            else if (sscanf(line, "RssFile: %lu kB", &val) == 1) file_kb = (uint32_t)val;
                            else if (sscanf(line, "VmSwap: %lu kB", &val) == 1)  swap_kb = (uint32_t)val;
                        }
                        fclose(sf);
                    }
#endif
                    uint64_t vk_alloc = 0ull, vk_used = 0ull;
                    uint32_t vk_pipes = 0u, vk_fb = 0u;
                    uint32_t vk_rec_ch = 0u;
                    uint64_t vk_rec_b = 0ull;
#ifdef __ANDROID__
                    ff13_dxvk_get_mem_stats(&vk_alloc, &vk_used, &vk_pipes, &vk_fb);
                    ff13_dxvk_get_reclaimed_mem_stats(&vk_rec_ch, &vk_rec_b);
#endif
                    RtMemStats ms{};
                    rt_mem_get_stats(&ms);
                    uint32_t com_live = 0u, com_hwm = 0u;
                    com_get_stats(&com_live, &com_hwm);
                    uint32_t persist_cnt = 0u, bufm_cnt = 0u, bc_cnt = 0u;
                    uint64_t mlocks = 0ull, mrelocks = 0ull, relock_us = 0ull;
                    uint32_t relock_max_us = 0u;
                    shadow_get_stats(&persist_cnt, &bufm_cnt, &bc_cnt, &mlocks, &mrelocks, &relock_us, &relock_max_us);
                    uint32_t ctab_live = rt_d3dx9_get_ctab_live_count();
                    LOG("[perf-mem] f=%llu..%llu rss=%uMB(anon=%u file=%u) swap=%uMB vk=%u/%uMB(rec=%u/%uMB) pipes=%u fb=%u "
                        "heap=%u/%uMB misc=%u/%uKB va=%uMB(%u) com=%u/%u ctab=%u persist=%u bufm=%u bc=%u mlock=%llu/%llu relock_ms=%.1f(max=%.1f)",
                        (unsigned long long)(n - s_perf_frames + 1u), (unsigned long long)n,
                        rss_kb >> 10, anon_kb >> 10, file_kb >> 10, swap_kb >> 10,
                        (unsigned)(vk_used >> 20), (unsigned)(vk_alloc >> 20),
                        vk_rec_ch, (unsigned)(vk_rec_b >> 20), vk_pipes, vk_fb,
                        ms.heap_top_kb >> 10, ms.heap_committed_kb >> 10,
                        ms.misc_used_kb, ms.misc_cap_kb,
                        ms.va_reserved_kb >> 10, ms.va_regions_used,
                        com_live, com_hwm, ctab_live,
                        persist_cnt, bufm_cnt, bc_cnt,
                        (unsigned long long)mrelocks, (unsigned long long)mlocks,
                        relock_us / 1000.0, relock_max_us / 1000.0);
                }
#ifdef __ANDROID__
                rt_perf_cpu_clock((s_mem_win % 5u) == 0u);
#endif
                s_mem_win++;
            }
            g_perf_locks = g_perf_lock_us = g_perf_lock_sync = g_perf_lock_upg = g_perf_lock_upg_extra = 0;
            g_perf_copy_us = g_perf_copy_bytes = 0;
            g_perf_ui_locks = g_perf_ui_discards = g_perf_ui_fallbacks = 0;
            s_perf_wall_us = s_perf_wait_us = s_perf_pres_us = 0;
            s_perf_draws = s_perf_consts = s_perf_states = s_perf_dedup = 0;
            s_perf_frames = 0;
            s_slow_34 = s_slow_51 = s_slow_100 = 0;
        }
    }
    uint64_t prev_frame_us = s_last_frame_us;
    s_last_frame_us = now_us;
    g_last_present_us.store(now_us, std::memory_order_release);
    g_frame_draws = g_frame_consts = g_frame_states = g_frame_dedup = 0;

#ifdef FF13_PGO_GENERATE
    if ((n % 300u) == 0u) {
        rt_pgo_flush();
    }
#endif

    if (n == 1u) {
        s_first_ms = now_ms;
        s_win_start_us = now_us;
        s_win_frames = 0;
        s_win_ft_sum_ms = 0.0;
        s_win_ft_max_ms = 0.0f;
#ifndef _WIN32
        s_prev_proc_ns = read_clk_ns(CLOCK_PROCESS_CPUTIME_ID);
        s_prev_t1_ns = read_clk_ns(CLOCK_THREAD_CPUTIME_ID);
#endif
    } else {
        if (prev_frame_us != 0 && now_us > prev_frame_us) {
            float ft_ms = (float)(now_us - prev_frame_us) * 0.001f;
            if (ft_ms < 0.1f) ft_ms = 0.1f;
            if (ft_ms > 2000.0f) ft_ms = 2000.0f; /* keep 0.5-2 s hitches visible in MAX / 1% Low */
            {
                std::lock_guard<std::mutex> lk(g_ft_mtx);
                g_ft_ring[g_ft_head] = ft_ms;
                g_ft_head = (g_ft_head + 1) % kFtRingLen;
                if (g_ft_count < kFtRingLen) g_ft_count++;
            }
            s_win_ft_sum_ms += (double)ft_ms;
            if (ft_ms > s_win_ft_max_ms) s_win_ft_max_ms = ft_ms;
            s_win_frames++;
        }
        uint64_t dt_win_us = (now_us > s_win_start_us) ? (now_us - s_win_start_us) : 0ULL;
        if (dt_win_us >= 500000ULL && s_win_frames > 0u) {
            /* Pure 500 ms rolling window — zero double-EMA lag or fake 1000/smooth_fps distortion */
            float real_fps = (float)((double)s_win_frames * 1000000.0 / (double)dt_win_us);
            float real_avg_ft = (float)(s_win_ft_sum_ms / (double)s_win_frames);
            float real_max_ft = s_win_ft_max_ms;

            /* Real 1% Low FPS (99th-percentile frame time) from the last <= 256 frame times */
            float one_pct_low = real_fps;
            float tmp_ft[kFtRingLen];
            int cnt = 0;
            {
                std::lock_guard<std::mutex> lk(g_ft_mtx);
                cnt = g_ft_count;
                int start = (g_ft_head - cnt + kFtRingLen) % kFtRingLen;
                for (int i = 0; i < cnt; ++i) {
                    tmp_ft[i] = g_ft_ring[(start + i) % kFtRingLen];
                }
            }
            if (cnt >= 4) {
                std::sort(tmp_ft, tmp_ft + cnt);
                int p99_idx = (cnt * 99) / 100;
                if (p99_idx >= cnt) p99_idx = cnt - 1;
                float p99_ms = tmp_ft[p99_idx];
                if (p99_ms > 0.1f) {
                    one_pct_low = 1000.0f / p99_ms;
                    if (one_pct_low > real_fps) one_pct_low = real_fps;
                }
            }

            g_current_fps.store(real_fps, std::memory_order_relaxed);
            g_current_frametime_ms.store(real_avg_ft, std::memory_order_relaxed);
            g_current_max_ft_ms.store(real_max_ft, std::memory_order_relaxed);
            g_current_1pct_low_fps.store(one_pct_low, std::memory_order_relaxed);

#ifndef _WIN32
            uint64_t proc_ns = read_clk_ns(CLOCK_PROCESS_CPUTIME_ID);
            uint64_t t1_ns = read_clk_ns(CLOCK_THREAD_CPUTIME_ID);
            double wall_ns = (double)dt_win_us * 1000.0;
            if (s_prev_proc_ns > 0 && proc_ns >= s_prev_proc_ns && wall_ns > 1.0) {
                double proc_pct = ((double)(proc_ns - s_prev_proc_ns) / (wall_ns * (double)s_num_cpus)) * 100.0;
                if (proc_pct < 0.0) proc_pct = 0.0;
                if (proc_pct > 100.0) proc_pct = 100.0;
                g_current_proc_cpu_pct.store((float)proc_pct, std::memory_order_relaxed);
            }
            if (s_prev_t1_ns > 0 && t1_ns >= s_prev_t1_ns && wall_ns > 1.0) {
                double t1_pct = ((double)(t1_ns - s_prev_t1_ns) / wall_ns) * 100.0;
                if (t1_pct < 0.0) t1_pct = 0.0;
                if (t1_pct > 100.0) t1_pct = 100.0;
                g_current_main_cpu_pct.store((float)t1_pct, std::memory_order_relaxed);
            }
            s_prev_proc_ns = proc_ns;
            s_prev_t1_ns = t1_ns;
#endif
            s_win_start_us = now_us;
            s_win_frames = 0;
            s_win_ft_sum_ms = 0.0;
            s_win_ft_max_ms = 0.0f;
        }
    }
    rt_user32_pump_host_messages();
    if (g_game_paused.load(std::memory_order_acquire)) {
        while (g_game_paused.load(std::memory_order_acquire)) {
            rt_user32_pump_host_messages();
#ifdef _WIN32
            Sleep(10);
#else
            struct timespec ts{0, 10000000L};
            nanosleep(&ts, nullptr);
#endif
        }
        uint64_t resume_us = d3d_now_us();
        s_win_start_us = resume_us;
        s_win_frames = 0;
        s_win_ft_sum_ms = 0.0;
        s_win_ft_max_ms = 0.0f;
        s_last_frame_us = 0; /* skip first post-pause delta so pause duration never pollutes frametime */
        g_last_present_us.store(resume_us, std::memory_order_release);
#ifndef _WIN32
        s_prev_proc_ns = read_clk_ns(CLOCK_PROCESS_CPUTIME_ID);
        s_prev_t1_ns = read_clk_ns(CLOCK_THREAD_CPUTIME_ID);
#endif
#ifdef __ANDROID__
        s_adpf_work_start_us = resume_us;
#endif
        (void)rt_perf_take_t1_wait_us();
    }
    for (int i = 0; i < g_rt_cfg.dump_frame_count; ++i) {
        if (g_rt_cfg.dump_frames[i] > 0 && n == (uint64_t)g_rt_cfg.dump_frames[i]) {
            save_backbuffer_bmp(dev, n);
            break;
        }
    }
    if (n == 1u) {
#ifdef __ANDROID__
        g_present_tid.store((int)gettid(), std::memory_order_relaxed);
#endif
        rt_log("================================================================");
        rt_log("[d3d9] FIRST Present() SUCCEEDED! (frame #1, present=%u ms)", present_ms);
        rt_log("================================================================");
        d3d9_dump_usage_summary();
    } else if (n <= 10u || (n % 60u) == 0u) {
        LOG("[d3d9] Present() frame #%llu (+%u ms, %.1f FPS, d3d_present=%u ms)",
            (unsigned long long)n, now_ms - s_first_ms,
            (double)g_current_fps.load(std::memory_order_relaxed), present_ms);
        rt_diag_flush();
    }
    if (g_rt_cfg.max_presents > 0 && n >= (uint64_t)g_rt_cfg.max_presents) {
        rt_pgo_flush();
        rt_log("[d3d9] Reached --max-presents=%d cleanly (+%u ms); dumping stats and exiting.",
               g_rt_cfg.max_presents, now_ms - s_first_ms);
        d3d9_dump_usage_summary();
        rt_xaudio2_dump_stats();
        exit(0);
    }
}

void B_IDirect3DDevice9_Present(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    d3d9_note_dev_method(17u, "Present");
    if (!d) { RET((uint32_t)D3DERR_INVALIDCALL, 5); }
    const RECT *src = (const RECT *)GHOST_PTR(ARG(1));
    const RECT *dst = (const RECT *)GHOST_PTR(ARG(2));
    HWND dest_wnd = ARG(3) ? (HWND)rt_user32_get_host_hwnd(ARG(3)) : nullptr;
    const RGNDATA *dirty = (const RGNDATA *)GHOST_PTR(ARG(4));
    uint64_t t0_us = d3d_now_us();
    HRESULT hr = d->Present(src, dst, dest_wnd, dirty);
    stop_if_gpu_lost();
    uint64_t dt_us = d3d_now_us() - t0_us;
    uint32_t dt = (uint32_t)(dt_us / 1000ull);
    if (SUCCEEDED(hr)) {
        on_present_completed(d, dt, dt_us);
    } else {
        LOG("[d3d9] IDirect3DDevice9::Present failed hr=0x%08X", (uint32_t)hr);
    }
    RET((uint32_t)hr, 5);
}

// Lightweight non-stalling D3DQUERYTYPE_EVENT query to eliminate FF13's synchronous
// GPU-drain spin loop (f_EB1670: CreateQuery(EVENT) -> Issue(END) -> while GetData == S_FALSE Sleep(0)),
// which otherwise burns ~42% of main-thread time and prevents CPU/GPU overlap on mobile Vulkan.
namespace {
// Fast non-stalling D3D9 query for EVENT and TIMESTAMP queries.
// Crystal Tools calls CreateQuery(EVENT) in f_EB1670 and CreateQuery(TIMESTAMP) in f_EAFD50
// followed by a tight GetData(D3DGETDATA_FLUSH) + Sleep(0) loop every frame, which drains
// the entire Vulkan GPU pipeline and serializes CPU and GPU execution on mobile drivers.
class FastEventQuery final : public IDirect3DQuery9 {
    std::atomic<ULONG> refs_{1};
    IDirect3DDevice9 *dev_;
    D3DQUERYTYPE qtype_;
    uint64_t issued_ts_{0};
public:
    FastEventQuery(IDirect3DDevice9 *dev, D3DQUERYTYPE qtype) : dev_(dev), qtype_(qtype) {
        if (dev_) dev_->AddRef();
    }
    ~FastEventQuery() {
        if (dev_) dev_->Release();
    }
    static uint64_t mono_ns() {
#ifdef _WIN32
        LARGE_INTEGER li, freq;
        QueryPerformanceCounter(&li);
        QueryPerformanceFrequency(&freq);
        return (uint64_t)((double)li.QuadPart * 1e9 / (double)freq.QuadPart);
#else
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) noexcept override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DQuery9)) {
            AddRef();
            *ppv = static_cast<IDirect3DQuery9 *>(this);
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override {
        return refs_.fetch_add(1u, std::memory_order_relaxed) + 1u;
    }
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        ULONG r = refs_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
        if (r == 0u) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **ppDevice) noexcept override {
        if (!ppDevice) return D3DERR_INVALIDCALL;
        if (dev_) dev_->AddRef();
        *ppDevice = dev_;
        return S_OK;
    }
    D3DQUERYTYPE STDMETHODCALLTYPE GetType() noexcept override { return qtype_; }
    DWORD STDMETHODCALLTYPE GetDataSize() noexcept override {
        if (qtype_ == D3DQUERYTYPE_TIMESTAMP || qtype_ == D3DQUERYTYPE_TIMESTAMPFREQ)
            return sizeof(uint64_t);
        return sizeof(BOOL);
    }
    HRESULT STDMETHODCALLTYPE Issue(DWORD) noexcept override {
        if (qtype_ == D3DQUERYTYPE_TIMESTAMP) issued_ts_ = mono_ns();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetData(void *pData, DWORD dwSize, DWORD) noexcept override {
        if (pData) {
            if (qtype_ == D3DQUERYTYPE_TIMESTAMP && dwSize >= sizeof(uint64_t)) {
                uint64_t ts = issued_ts_ ? issued_ts_ : mono_ns();
                memcpy(pData, &ts, sizeof(uint64_t));
            } else if (qtype_ == D3DQUERYTYPE_TIMESTAMPFREQ && dwSize >= sizeof(uint64_t)) {
                uint64_t freq = 1000000000ull;
                memcpy(pData, &freq, sizeof(uint64_t));
            } else if (qtype_ == D3DQUERYTYPE_TIMESTAMPDISJOINT && dwSize >= sizeof(BOOL)) {
                BOOL disjoint = FALSE;
                memcpy(pData, &disjoint, sizeof(BOOL));
            } else if (qtype_ == D3DQUERYTYPE_OCCLUSION && dwSize >= sizeof(DWORD)) {
                DWORD vis = 100000u;
                memcpy(pData, &vis, sizeof(DWORD));
            } else if (dwSize >= sizeof(BOOL)) {
                BOOL done = TRUE;
                memcpy(pData, &done, sizeof(BOOL));
            }
        }
        return S_OK;
    }
};
} // namespace

void B_IDirect3DDevice9_CreateQuery(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    d3d9_note_dev_method(118u, "CreateQuery");
    D3DQUERYTYPE qtype = (D3DQUERYTYPE)ARG(1);
    uint32_t out_va = ARG(2);
    if (!d) { RET((uint32_t)D3DERR_INVALIDCALL, 3); }
    if (qtype == D3DQUERYTYPE_EVENT ||
        qtype == D3DQUERYTYPE_TIMESTAMP ||
        qtype == D3DQUERYTYPE_TIMESTAMPDISJOINT ||
        qtype == D3DQUERYTYPE_TIMESTAMPFREQ) {
        if (!out_va) { RET((uint32_t)D3D_OK, 3); }
        auto *q = new FastEventQuery(d, qtype);
        M32(out_va) = d3d9_wrap(static_cast<IDirect3DQuery9 *>(q), IFACE_IDirect3DQuery9);
        RET((uint32_t)D3D_OK, 3);
    }
    IDirect3DQuery9 *q = nullptr;
    HRESULT hr = d->CreateQuery(qtype, out_va ? &q : nullptr);
    if (out_va) M32(out_va) = SUCCEEDED(hr) ? d3d9_wrap(q, IFACE_IDirect3DQuery9) : 0u;
    RET((uint32_t)hr, 3);
}

void B_IDirect3DDevice9_GetNPatchMode(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    d3d9_note_dev_method(80u, "GetNPatchMode");
    float v = d ? d->GetNPatchMode() : 0.0f;
    fpush(c, (double)v);
    RET(0u, 1);
}

/* Both methods copy out of system memory, and the game may have written there since its last Unlock(). */
template <class T> static bool update_ends(CPU *c, int from_arg, int to_arg, T *&from, T *&to) {
    from = (T *)com_host(ARG(from_arg));
    to = (T *)com_host(ARG(to_arg));
    if (from && to) shadow_flush(from);
    return from && to;
}

void B_IDirect3DDevice9_UpdateTexture(CPU *c) {
    DEVICE_SHIM(31u, UpdateTexture, 2);
    IDirect3DBaseTexture9 *from, *to;
    const bool ok = update_ends(c, 1, 2, from, to);
    RET(ok ? self->UpdateTexture(from, to) : D3DERR_INVALIDCALL, 3);
}

void B_IDirect3DDevice9_UpdateSurface(CPU *c) {
    DEVICE_SHIM(30u, UpdateSurface, 4);
    IDirect3DSurface9 *from, *to;
    const bool ok = update_ends(c, 1, 3, from, to);
    const auto *area = (const RECT *)GHOST_PTR(ARG(2));
    const auto *corner = (const POINT *)GHOST_PTR(ARG(4));
    RET(ok ? self->UpdateSurface(from, area, to, corner) : D3DERR_INVALIDCALL, 5);
}

void B_IDirect3DDevice9_StretchRect(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host(ARG(0));
    d3d9_note_dev_method(34u, "StretchRect");
    auto *src = (IDirect3DSurface9 *)com_host(ARG(1));
    const RECT *src_rc = (const RECT *)GHOST_PTR(ARG(2));
    auto *dst = (IDirect3DSurface9 *)com_host(ARG(3));
    const RECT *dst_rc = (const RECT *)GHOST_PTR(ARG(4));
    D3DTEXTUREFILTERTYPE flt = (D3DTEXTUREFILTERTYPE)ARG(5);
    if (!dev || !src || !dst) {
        rt_log("[d3d9] StretchRect INVALID: dev=%p src=0x%08X(%p) dst=0x%08X(%p)",
               (void *)dev, ARG(1), (void *)src, ARG(3), (void *)dst);
        RET((uint32_t)D3DERR_INVALIDCALL, 6);
    }
    HRESULT hr = dev->StretchRect(src, src_rc, dst, dst_rc, flt);
    if (FAILED(hr)) {
        D3DSURFACE_DESC sd{}, dd{};
        src->GetDesc(&sd);
        dst->GetDesc(&dd);
        rt_log("[d3d9] StretchRect FAILED hr=0x%08X src(%ux%u fmt=%u pool=%u usage=0x%X ms=%u) dst(%ux%u fmt=%u pool=%u usage=0x%X ms=%u) flt=%u",
               (uint32_t)hr, sd.Width, sd.Height, (unsigned)sd.Format, (unsigned)sd.Pool, (unsigned)sd.Usage, (unsigned)sd.MultiSampleType,
               dd.Width, dd.Height, (unsigned)dd.Format, (unsigned)dd.Pool, (unsigned)dd.Usage, (unsigned)dd.MultiSampleType, (unsigned)flt);
    }
    RET((uint32_t)hr, 6);
}

void B_IDirect3DDevice9_SetRenderTarget(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 3); }
    DWORD idx = (DWORD)ARG(1);
    uint32_t rt_g = ARG(2);
    auto *rt = rt_g ? (IDirect3DSurface9 *)com_host_fast(rt_g) : nullptr;
    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    /* D3D9 spec: SetRenderTarget(0, ...) implicitly resets viewport & scissor to full RT size,
     * so only deduplicate RT1..RT3 unconditionally (eliminates ~45 redundant NULL binds/frame). */
    if (idx >= 1u && idx < 4u && g_d3d_cache.rt_valid[idx] && g_d3d_cache.rt_ptr[idx] == rt) {
        g_frame_dedup++;
        RET((uint32_t)D3D_OK, 3);
    }
    d3d9_note_dev_method(37u, "SetRenderTarget");
    HRESULT hr = dev->SetRenderTarget(idx, rt);
    if (SUCCEEDED(hr) && idx < 4u) {
        g_d3d_cache.rt_valid[idx] = 1u;
        g_d3d_cache.rt_ptr[idx]   = rt;
        if (idx == 0u) {
            g_d3d_cache.vp_valid      = 0u;
            g_d3d_cache.scissor_valid = 0u;
        }
    }
    RET((uint32_t)hr, 3);
}

void B_IDirect3DDevice9_SetDepthStencilSurface(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 2); }
    uint32_t ds_g = ARG(1);
    auto *ds = ds_g ? (IDirect3DSurface9 *)com_host_fast(ds_g) : nullptr;
    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if (g_d3d_cache.ds_valid && g_d3d_cache.ds_ptr == ds) {
        g_frame_dedup++;
        RET((uint32_t)D3D_OK, 2);
    }
    d3d9_note_dev_method(39u, "SetDepthStencilSurface");
    HRESULT hr = dev->SetDepthStencilSurface(ds);
    if (SUCCEEDED(hr)) {
        g_d3d_cache.ds_valid = 1u;
        g_d3d_cache.ds_ptr   = ds;
        uint8_t has_s = 0u;
        if (ds) {
            D3DSURFACE_DESC desc{};
            if (SUCCEEDED(ds->GetDesc(&desc))) {
                has_s = d3d9_fmt_has_stencil(desc.Format) ? 1u : 0u;
            }
        }
        g_d3d_cache.ds_has_stencil = has_s;
    }
    RET((uint32_t)hr, 2);
}

void B_IDirect3DDevice9_Clear(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    d3d9_note_dev_method(43u, "Clear");
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 7); }
    DWORD count = ARG(1);
    const D3DRECT *rects = (const D3DRECT *)GHOST_PTR(ARG(2));
    DWORD flags = ARG(3);
    D3DCOLOR color = ARG(4);
    float z = ARGF(5);
    DWORD stencil = ARG(6);

    /* TBDR optimization (Track 11.2): when FF13 clears full-surface depth on a D24S8/INTZ
     * attachment without D3DCLEAR_STENCIL, DXVK keeps stencil loadOp=LOAD and initialLayout!=UNDEFINED,
     * forcing Adreno/Mali TBDR to unresolve the entire depth/stencil buffer from LPDDR4X RAM.
     * Adding D3DCLEAR_STENCIL (stencil=0) makes DXVK clear both aspects with layout=UNDEFINED
     * and unlocks hardware LRZ / UBWC fast depth clears (0% visual loss). */
    if (d3d9_tbdr_clear_opt_enabled() && count == 0u &&
        (flags & D3DCLEAR_ZBUFFER) && !(flags & D3DCLEAR_STENCIL)) {
        if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
        bool has_s = g_d3d_cache.ds_valid ? (g_d3d_cache.ds_has_stencil != 0u) : false;
        if (!g_d3d_cache.ds_valid) {
            IDirect3DSurface9 *ds = nullptr;
            if (SUCCEEDED(dev->GetDepthStencilSurface(&ds)) && ds) {
                D3DSURFACE_DESC desc{};
                if (SUCCEEDED(ds->GetDesc(&desc))) {
                    has_s = d3d9_fmt_has_stencil(desc.Format);
                    g_d3d_cache.ds_valid = 1u;
                    g_d3d_cache.ds_ptr = ds;
                    g_d3d_cache.ds_has_stencil = has_s ? 1u : 0u;
                }
                ds->Release();
            }
        }
        if (has_s) {
            flags |= D3DCLEAR_STENCIL;
            stencil = 0u;
        }
    }
    HRESULT hr = dev->Clear(count, rects, flags, color, z, stencil);
    RET((uint32_t)hr, 7);
}

void B_IDirect3DDevice9_SetViewport(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    const D3DVIEWPORT9 *vp_in = (const D3DVIEWPORT9 *)GHOST_PTR(ARG(1));
    if (!dev || !vp_in) { RET((uint32_t)D3DERR_INVALIDCALL, 2); }
    D3DVIEWPORT9 vp = *vp_in;
    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if (g_d3d_cache.vp_valid && memcmp(&g_d3d_cache.vp_val, &vp, sizeof(vp)) == 0) {
        g_frame_dedup++;
        RET((uint32_t)D3D_OK, 2);
    }
    d3d9_note_dev_method(47u, "SetViewport");
    HRESULT hr = dev->SetViewport(&vp);
    if (FAILED(hr)) {
        /* Low-res safety (< 540p): clamp out-of-bounds viewports to the active RT dimensions. */
        IDirect3DSurface9 *rt = nullptr;
        if (SUCCEEDED(dev->GetRenderTarget(0, &rt)) && rt) {
            D3DSURFACE_DESC desc{};
            if (SUCCEEDED(rt->GetDesc(&desc)) && desc.Width > 0 && desc.Height > 0) {
                D3DVIEWPORT9 clamped = vp;
                if (clamped.X >= desc.Width) clamped.X = 0;
                if (clamped.Y >= desc.Height) clamped.Y = 0;
                if (clamped.X + clamped.Width > desc.Width) clamped.Width = desc.Width - clamped.X;
                if (clamped.Y + clamped.Height > desc.Height) clamped.Height = desc.Height - clamped.Y;
                if (clamped.Width == 0) clamped.Width = 1;
                if (clamped.Height == 0) clamped.Height = 1;
                static std::atomic<uint32_t> s_vp_clamp_logs{0};
                if (s_vp_clamp_logs.fetch_add(1u, std::memory_order_relaxed) < 8u) {
                    rt_log("[d3d9] SetViewport clamped (%u,%u %ux%u) -> (%u,%u %ux%u) for RT %ux%u",
                           (unsigned)vp.X, (unsigned)vp.Y, (unsigned)vp.Width, (unsigned)vp.Height,
                           (unsigned)clamped.X, (unsigned)clamped.Y, (unsigned)clamped.Width, (unsigned)clamped.Height,
                           (unsigned)desc.Width, (unsigned)desc.Height);
                }
                hr = dev->SetViewport(&clamped);
                if (SUCCEEDED(hr)) vp = clamped;
            }
            rt->Release();
        }
    }
    if (SUCCEEDED(hr)) {
        g_d3d_cache.vp_valid = 1u;
        g_d3d_cache.vp_val   = vp;
    }
    RET((uint32_t)hr, 2);
}

void B_IDirect3DDevice9_SetScissorRect(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    const RECT *rc_in = (const RECT *)GHOST_PTR(ARG(1));
    if (!dev || !rc_in) { RET((uint32_t)D3DERR_INVALIDCALL, 2); }
    RECT rc = *rc_in;
    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if (g_d3d_cache.scissor_valid && memcmp(&g_d3d_cache.scissor_val, &rc, sizeof(rc)) == 0) {
        g_frame_dedup++;
        RET((uint32_t)D3D_OK, 2);
    }
    d3d9_note_dev_method(75u, "SetScissorRect");
    HRESULT hr = dev->SetScissorRect(&rc);
    if (SUCCEEDED(hr)) {
        g_d3d_cache.scissor_valid = 1u;
        g_d3d_cache.scissor_val   = rc;
    }
    RET((uint32_t)hr, 2);
}

/* FF13 draws a full-screen quad through DrawPrimitiveUP (triangle fan, 2 primitives, stride 20) whose
 * D3D9 half-pixel offset is hard-coded for 1280x720 (x - 1/1280, y + 1/720). At any other resolution its
 * screen-space passes sample a fraction of a pixel off. FF13Fix (d3d9ex/AutoFix.cpp, AdjustVertexData)
 * swaps in the same quad with the offset for the real resolution; at 1280x720 nothing changes.
 * FF13_QUAD_HALF_PIXEL_FIX=0 disables it. */
static int quad_half_pixel_fix_enabled(void) {
    static int s_enabled = -1;
    if (s_enabled < 0) {
        const char *e = getenv("FF13_QUAD_HALF_PIXEL_FIX");
        s_enabled = (e && e[0] == '0') ? 0 : 1;
    }
    return s_enabled;
}

static bool is_ff13_720p_fullscreen_quad(const float *v) {
    static const float kExpected[20] = {
        -1.00f - 1.0f / 1280.0f,  1.00f + 1.0f / 720.0f, 0.0f, 0.0f, 0.0f,
         1.00f - 1.0f / 1280.0f,  1.00f + 1.0f / 720.0f, 0.0f, 1.0f, 0.0f,
         1.00f - 1.0f / 1280.0f, -1.00f + 1.0f / 720.0f, 0.0f, 1.0f, 1.0f,
        -1.00f - 1.0f / 1280.0f, -1.00f + 1.0f / 720.0f, 0.0f, 0.0f, 1.0f,
    };
    for (int i = 0; i < 20; i++) {
        if (std::fabs(kExpected[i] - v[i]) > 0.000001f) return false;
    }
    return true;
}

/* Widescreen Hor+: a movie covers only the 16:9 middle, and the world the game stopped drawing over stays visible next
 * to it. Black, as beside every 16:9 picture. */
static void wide_black_beside_movie(IDirect3DDevice9 *dev, const float *quad) {
    D3DVIEWPORT9 vp{};
    if (FAILED(dev->GetViewport(&vp))) return;
    const LONG side = (LONG)rt_wide_movie_side(quad, vp.Width);
    if (side <= 0) return;
    const LONG left = (LONG)vp.X, top = (LONG)vp.Y, right = left + (LONG)vp.Width, bottom = top + (LONG)vp.Height;
    const D3DRECT bars[2] = { { left, top, left + side, bottom }, { right - side, top, right, bottom } };
    const HRESULT hr = dev->Clear(2, bars, D3DCLEAR_TARGET, D3DCOLOR_ARGB(255, 0, 0, 0), 1.0f, 0);
    static std::atomic<int> s_logged{0};
    if (!s_logged.exchange(1)) LOG("[wide] black beside movies: %ld pixels on each side, hr=0x%08X", (long)side, (unsigned)hr);
}

void B_IDirect3DDevice9_DrawPrimitiveUP(CPU *c) {
    IDirect3DDevice9 *self = (IDirect3DDevice9 *)com_host(ARG(0));
    d3d9_note_dev_method(83, "DrawPrimitiveUP");
    if (!self) { RET((uint32_t)D3DERR_INVALIDCALL, 5); }
    if (g_rt_cfg.trace_d3d) d3d9_trace_call(c, "IDirect3DDevice9::DrawPrimitiveUP", 4);
    const D3DPRIMITIVETYPE type = (D3DPRIMITIVETYPE)ARG(1);
    const UINT count  = ARG(2);
    const UINT stride = ARG(4);
    const void *data  = GHOST_PTR(ARG(3));
    float fixed_quad[20];
    if (g_rt_wide.on && type == D3DPT_TRIANGLEFAN && count == 2u && stride == 20u && data)
        wide_black_beside_movie(self, (const float *)data);
    if (type == D3DPT_TRIANGLEFAN && count == 2u && stride == 20u && data && quad_half_pixel_fix_enabled()) {
        const uint32_t w = g_backbuffer_w.load(std::memory_order_relaxed);
        const uint32_t h = g_backbuffer_h.load(std::memory_order_relaxed);
        if (w > 1u && h > 1u && (w != 1280u || h != 720u) &&
            is_ff13_720p_fullscreen_quad((const float *)data)) {
            static const float kBase[20] = {
                -1.0f,  1.0f, 0.0f, 0.0f, 0.0f,
                 1.0f,  1.0f, 0.0f, 1.0f, 0.0f,
                 1.0f, -1.0f, 0.0f, 1.0f, 1.0f,
                -1.0f, -1.0f, 0.0f, 0.0f, 1.0f,
            };
            memcpy(fixed_quad, kBase, sizeof(fixed_quad));
            for (int i = 0; i < 4; i++) {
                fixed_quad[i * 5]     -= 1.0f / (float)w;
                fixed_quad[i * 5 + 1] += 1.0f / (float)h;
            }
            data = fixed_quad;
            static std::atomic<int> s_logged{0};
            if (!s_logged.exchange(1)) {
                LOG("[d3d9] full-screen quad half-pixel offset corrected for %ux%u (FF13Fix AdjustVertexData)",
                    (unsigned)w, (unsigned)h);
            }
        }
    }
    HRESULT r = self->DrawPrimitiveUP(type, count, data, stride);
    RET((uint32_t)r, 5);
}

void B_IDirect3DDevice9_SetRenderState(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 3); }
    D3DRENDERSTATETYPE state = (D3DRENDERSTATETYPE)ARG(1);
    DWORD value = (DWORD)ARG(2);

    if (d3d9_msaa_disabled() &&
        ((state == D3DRS_ADAPTIVETESS_Y && value == (DWORD)MAKEFOURCC('A', 'T', 'O', 'C')) ||
         (state == D3DRS_POINTSIZE && value == (DWORD)MAKEFOURCC('A', '2', 'M', '1')))) {
        static bool s_logged_atoc = false;
        if (!s_logged_atoc) {
            s_logged_atoc = true;
            LOG("[d3d9] Suppressed ATOC/A2M1 render state while MSAA=0 (preserving D3D9 alpha-test)");
        }
        RET((uint32_t)D3D_OK, 3);
    }

    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if ((uint32_t)state < 256u) {
        if (g_d3d_cache.rs_valid[state] && g_d3d_cache.rs_val[state] == value) {
            g_frame_dedup++;
            RET((uint32_t)D3D_OK, 3);
        }
    }
    d3d9_note_dev_method(57u, "SetRenderState");
    HRESULT hr = dev->SetRenderState(state, value);
    if (SUCCEEDED(hr) && (uint32_t)state < 256u) {
        g_d3d_cache.rs_valid[state] = 1u;
        g_d3d_cache.rs_val[state]   = value;
    }
    RET((uint32_t)hr, 3);
}

void B_IDirect3DDevice9_SetStreamSource(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 5); }
    UINT stream = (UINT)ARG(1);
    uint32_t vb_g = ARG(2);
    auto *vb = vb_g ? (IDirect3DVertexBuffer9 *)com_host_fast(vb_g) : nullptr;
    UINT offset = (UINT)ARG(3);
    UINT stride = (UINT)ARG(4);

    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if (stream < 16u && g_d3d_cache.stream_valid[stream] &&
        g_d3d_cache.stream_vb[stream] == vb &&
        g_d3d_cache.stream_off[stream] == offset &&
        g_d3d_cache.stream_stride[stream] == stride) {
        g_frame_dedup++;
        RET((uint32_t)D3D_OK, 5);
    }
    d3d9_note_dev_method(100u, "SetStreamSource");
    HRESULT hr = dev->SetStreamSource(stream, vb, offset, stride);
    if (SUCCEEDED(hr) && stream < 16u) {
        g_d3d_cache.stream_valid[stream]  = 1u;
        g_d3d_cache.stream_vb[stream]     = vb;
        g_d3d_cache.stream_off[stream]    = offset;
        g_d3d_cache.stream_stride[stream] = stride;
    }
    RET((uint32_t)hr, 5);
}

void B_IDirect3DDevice9_SetStreamSourceFreq(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 3); }
    UINT stream  = (UINT)ARG(1);
    UINT divider = (UINT)ARG(2);

    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if (stream < 16u && g_d3d_cache.freq_valid[stream] && g_d3d_cache.freq_val[stream] == divider) {
        g_frame_dedup++;
        RET((uint32_t)D3D_OK, 3);
    }
    d3d9_note_dev_method(102u, "SetStreamSourceFreq");
    HRESULT hr = dev->SetStreamSourceFreq(stream, divider);
    if (SUCCEEDED(hr) && stream < 16u) {
        g_d3d_cache.freq_valid[stream] = 1u;
        g_d3d_cache.freq_val[stream]   = divider;
    }
    RET((uint32_t)hr, 3);
}

/* The value SetSamplerState really applies: the user's texture filter and LOD bias settings on top of the game's. */
static inline DWORD d3d9_map_sampler_value(D3DSAMPLERSTATETYPE type, DWORD value) {
    int tf = g_rt_gfx.tex_filter;
    if (tf > 0) {
        if (type == D3DSAMP_MAXANISOTROPY) {
            value = 1u;
        } else if (type == D3DSAMP_MAGFILTER) {
            if (value == D3DTEXF_ANISOTROPIC) value = D3DTEXF_LINEAR;
        } else if (type == D3DSAMP_MINFILTER) {
            if (tf >= 2) {
                value = D3DTEXF_POINT;
            } else if (value == D3DTEXF_ANISOTROPIC) {
                value = D3DTEXF_LINEAR;
            }
        } else if (type == D3DSAMP_MIPFILTER) {
            /* Keep D3DTEXF_POINT (never D3DTEXF_NONE!) so mipmapping stays active and
             * low-res / MIPMAPLODBIAS actually sample smaller mips instead of forcing Mip 0. */
            if (value > D3DTEXF_POINT) {
                value = D3DTEXF_POINT;
            }
        }
    }
    int lod = g_rt_gfx.mip_lod_bias;
    if (lod > 0 && type == D3DSAMP_MIPMAPLODBIAS) {
        float f = 0.0f;
        memcpy(&f, &value, sizeof(f));
        f += (float)lod;
        memcpy(&value, &f, sizeof(value));
    }
    return value;
}

void B_IDirect3DDevice9_SetSamplerState(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 4); }
    DWORD sampler = (DWORD)ARG(1);
    D3DSAMPLERSTATETYPE type = (D3DSAMPLERSTATETYPE)ARG(2);
    DWORD value = (DWORD)ARG(3);

    value = d3d9_map_sampler_value(type, value);

    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    int s_idx = (sampler < 16u) ? (int)sampler : ((sampler >= 256u && sampler <= 260u) ? (int)(16u + (sampler - 256u)) : -1);
    int t_idx = ((uint32_t)type >= 1u && (uint32_t)type < 16u) ? (int)type : -1;
    if (s_idx >= 0 && t_idx >= 0 && g_d3d_cache.ss_valid[s_idx][t_idx] && g_d3d_cache.ss_val[s_idx][t_idx] == value) {
        g_frame_dedup++;
        RET((uint32_t)D3D_OK, 4);
    }

    d3d9_note_dev_method(69u, "SetSamplerState");
    HRESULT hr = dev->SetSamplerState(sampler, type, value);
    if (SUCCEEDED(hr) && s_idx >= 0 && t_idx >= 0) {
        g_d3d_cache.ss_valid[s_idx][t_idx] = 1u;
        g_d3d_cache.ss_val[s_idx][t_idx]   = value;
    }
    RET((uint32_t)hr, 4);
}

void B_IDirect3DDevice9_SetTexture(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 3); }
    DWORD stage = (DWORD)ARG(1);
    uint32_t tex_g = ARG(2);
    auto *tex = tex_g ? (IDirect3DBaseTexture9 *)com_host_fast(tex_g) : nullptr;
    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    int s_idx = (stage < 16u) ? (int)stage : ((stage >= 256u && stage <= 260u) ? (int)(16u + (stage - 256u)) : -1);
    if (s_idx >= 0 && g_d3d_cache.tex_valid[s_idx] && g_d3d_cache.tex_ptr[s_idx] == tex) {
        g_frame_dedup++;
        RET((uint32_t)D3D_OK, 3);
    }
    d3d9_note_dev_method(65u, "SetTexture");
    HRESULT hr = dev->SetTexture(stage, tex);
    if (SUCCEEDED(hr) && s_idx >= 0) {
        g_d3d_cache.tex_valid[s_idx] = 1u;
        g_d3d_cache.tex_ptr[s_idx]   = tex;
        /* Ensure D3DSAMP_MIPMAPLODBIAS is applied on active 3D stages even when Crystal Tools
         * never calls SetSamplerState(stage, D3DSAMP_MIPMAPLODBIAS) explicitly. */
        if (tex && stage < 16u) {
            int lod = g_rt_gfx.mip_lod_bias;
            if (lod != g_d3d_cache.last_applied_lod) {
                memset(g_d3d_cache.ss_lod_applied, 0, sizeof(g_d3d_cache.ss_lod_applied));
                g_d3d_cache.last_applied_lod = lod;
            }
            if (!g_d3d_cache.ss_lod_applied[stage]) {
                g_d3d_cache.ss_lod_applied[stage] = 1u;
                float bias = (float)lod;
                DWORD bits = 0u;
                memcpy(&bits, &bias, sizeof(bits));
                if ((lod > 0) ||
                    (g_d3d_cache.ss_valid[stage][D3DSAMP_MIPMAPLODBIAS] &&
                     g_d3d_cache.ss_val[stage][D3DSAMP_MIPMAPLODBIAS] != bits)) {
                    if (!g_d3d_cache.ss_valid[stage][D3DSAMP_MIPMAPLODBIAS] ||
                        g_d3d_cache.ss_val[stage][D3DSAMP_MIPMAPLODBIAS] != bits) {
                        if (SUCCEEDED(dev->SetSamplerState(stage, D3DSAMP_MIPMAPLODBIAS, bits))) {
                            g_d3d_cache.ss_valid[stage][D3DSAMP_MIPMAPLODBIAS] = 1u;
                            g_d3d_cache.ss_val[stage][D3DSAMP_MIPMAPLODBIAS]   = bits;
                        }
                    }
                }
            }
        }
    }
    RET((uint32_t)hr, 3);
}

void B_IDirect3DDevice9_SetVertexDeclaration(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 2); }
    uint32_t g = ARG(1);
    auto *decl = g ? (IDirect3DVertexDeclaration9 *)com_host_fast(g) : nullptr;
    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if (g_d3d_cache.vdecl_valid && g_d3d_cache.vdecl_ptr == decl) {
        g_frame_dedup++;
        RET((uint32_t)D3D_OK, 2);
    }
    d3d9_note_dev_method(87u, "SetVertexDeclaration");
    HRESULT hr = dev->SetVertexDeclaration(decl);
    if (SUCCEEDED(hr)) {
        g_d3d_cache.vdecl_valid = 1u;
        g_d3d_cache.vdecl_ptr   = decl;
        g_d3d_cache.fvf_valid   = 0u;
    }
    RET((uint32_t)hr, 2);
}

void B_IDirect3DDevice9_SetFVF(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 2); }
    DWORD fvf = (DWORD)ARG(1);
    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if (g_d3d_cache.fvf_valid && g_d3d_cache.fvf_val == fvf) {
        g_frame_dedup++;
        RET((uint32_t)D3D_OK, 2);
    }
    d3d9_note_dev_method(89u, "SetFVF");
    HRESULT hr = dev->SetFVF(fvf);
    if (SUCCEEDED(hr)) {
        g_d3d_cache.fvf_valid   = 1u;
        g_d3d_cache.fvf_val     = fvf;
        g_d3d_cache.vdecl_valid = 0u;
    }
    RET((uint32_t)hr, 2);
}

void B_IDirect3DDevice9_SetVertexShader(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 2); }
    uint32_t g = ARG(1);
    auto *vs = g ? (IDirect3DVertexShader9 *)com_host_fast(g) : nullptr;
    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if (g_d3d_cache.vs_valid && g_d3d_cache.vs_ptr == vs) {
        g_frame_dedup++;
        RET((uint32_t)D3D_OK, 2);
    }
    d3d9_note_dev_method(92u, "SetVertexShader");
    HRESULT hr = dev->SetVertexShader(vs);
    if (SUCCEEDED(hr)) {
        g_d3d_cache.vs_valid = 1u;
        g_d3d_cache.vs_ptr   = vs;
    }
    RET((uint32_t)hr, 2);
}

void B_IDirect3DDevice9_SetPixelShader(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 2); }
    uint32_t g = ARG(1);
    auto *ps = g ? (IDirect3DPixelShader9 *)com_host_fast(g) : nullptr;
    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if (g_d3d_cache.ps_valid && g_d3d_cache.ps_ptr == ps) {
        g_frame_dedup++;
        RET((uint32_t)D3D_OK, 2);
    }
    d3d9_note_dev_method(107u, "SetPixelShader");
    HRESULT hr = dev->SetPixelShader(ps);
    if (SUCCEEDED(hr)) {
        g_d3d_cache.ps_valid = 1u;
        g_d3d_cache.ps_ptr   = ps;
    }
    RET((uint32_t)hr, 2);
}

void B_IDirect3DDevice9_SetIndices(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 2); }
    uint32_t g = ARG(1);
    auto *ib = g ? (IDirect3DIndexBuffer9 *)com_host_fast(g) : nullptr;
    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if (g_d3d_cache.ib_valid && g_d3d_cache.ib_ptr == ib) {
        g_frame_dedup++;
        RET((uint32_t)D3D_OK, 2);
    }
    d3d9_note_dev_method(104u, "SetIndices");
    HRESULT hr = dev->SetIndices(ib);
    if (SUCCEEDED(hr)) {
        g_d3d_cache.ib_valid = 1u;
        g_d3d_cache.ib_ptr   = ib;
    }
    RET((uint32_t)hr, 2);
}

void B_IDirect3DDevice9_SetVertexShaderConstantB(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 4); }
    UINT start_reg = (UINT)ARG(1);
    const BOOL *src = (const BOOL *)GHOST_PTR(ARG(2));
    UINT count = (UINT)ARG(3);
    if (!src || count == 0u) {
        d3d9_note_dev_method(98u, "SetVertexShaderConstantB");
        RET((uint32_t)dev->SetVertexShaderConstantB(start_reg, src, count), 4);
    }
    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if (start_reg < 16u && count <= 16u - start_reg) {
        bool same = true;
        for (UINT i = 0; i < count; ++i) {
            BOOL v = src[i] ? 1 : 0;
            if (!g_d3d_cache.vs_cb_valid[start_reg + i] || g_d3d_cache.vs_cb[start_reg + i] != v) {
                same = false;
                break;
            }
        }
        if (same) {
            g_frame_dedup++;
            RET((uint32_t)D3D_OK, 4);
        }
        d3d9_note_dev_method(98u, "SetVertexShaderConstantB");
        HRESULT hr = dev->SetVertexShaderConstantB(start_reg, src, count);
        if (SUCCEEDED(hr)) {
            for (UINT i = 0; i < count; ++i) {
                g_d3d_cache.vs_cb_valid[start_reg + i] = 1u;
                g_d3d_cache.vs_cb[start_reg + i]       = src[i] ? 1 : 0;
            }
        }
        RET((uint32_t)hr, 4);
    }
    d3d9_note_dev_method(98u, "SetVertexShaderConstantB");
    RET((uint32_t)dev->SetVertexShaderConstantB(start_reg, src, count), 4);
}

void B_IDirect3DDevice9_SetVertexShaderConstantF(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 4); }
    UINT start_reg = (UINT)ARG(1);
    const float *src = (const float *)GHOST_PTR(ARG(2));
    UINT count = (UINT)ARG(3);
    if (!src || count == 0u) {
        d3d9_note_dev_method(94u, "SetVertexShaderConstantF");
        HRESULT hr = dev->SetVertexShaderConstantF(start_reg, src, count);
        RET((uint32_t)hr, 4);
    }
    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if (start_reg < 256u && count <= 256u - start_reg) {
        UINT lo = start_reg;
        UINT hi = start_reg + count;
        while (lo < hi && g_d3d_cache.vs_cf_valid[lo] &&
               d3d9_vec4_eq(g_d3d_cache.vs_cf[lo], src + (lo - start_reg) * 4u)) {
            lo++;
        }
        while (hi > lo && g_d3d_cache.vs_cf_valid[hi - 1u] &&
               d3d9_vec4_eq(g_d3d_cache.vs_cf[hi - 1u], src + (hi - 1u - start_reg) * 4u)) {
            hi--;
        }
        if (lo >= hi) {
            g_frame_dedup++;
            RET((uint32_t)D3D_OK, 4);
        }
        d3d9_note_dev_method(94u, "SetVertexShaderConstantF");
        HRESULT hr = dev->SetVertexShaderConstantF(lo, src + (lo - start_reg) * 4u, hi - lo);
        if (SUCCEEDED(hr)) {
            memcpy(g_d3d_cache.vs_cf[lo], src + (lo - start_reg) * 4u, (size_t)(hi - lo) * 16u);
            memset(g_d3d_cache.vs_cf_valid + lo, 1, (size_t)(hi - lo));
        }
        RET((uint32_t)hr, 4);
    }
    d3d9_note_dev_method(94u, "SetVertexShaderConstantF");
    HRESULT hr = dev->SetVertexShaderConstantF(start_reg, src, count);
    RET((uint32_t)hr, 4);
}

void B_IDirect3DDevice9_SetPixelShaderConstantF(CPU *c) {
    auto *dev = (IDirect3DDevice9 *)com_host_fast(ARG(0));
    if (!dev) { RET((uint32_t)D3DERR_INVALIDCALL, 4); }
    UINT start_reg = (UINT)ARG(1);
    const float *src = (const float *)GHOST_PTR(ARG(2));
    UINT count = (UINT)ARG(3);
    if (!src || count == 0u) {
        d3d9_note_dev_method(109u, "SetPixelShaderConstantF");
        HRESULT hr = dev->SetPixelShaderConstantF(start_reg, src, count);
        RET((uint32_t)hr, 4);
    }
    if (dev != g_d3d_cache.dev) d3d9_cache_reset(dev);
    if (start_reg < 224u && count <= 224u - start_reg) {
        UINT lo = start_reg;
        UINT hi = start_reg + count;
        while (lo < hi && g_d3d_cache.ps_cf_valid[lo] &&
               d3d9_vec4_eq(g_d3d_cache.ps_cf[lo], src + (lo - start_reg) * 4u)) {
            lo++;
        }
        while (hi > lo && g_d3d_cache.ps_cf_valid[hi - 1u] &&
               d3d9_vec4_eq(g_d3d_cache.ps_cf[hi - 1u], src + (hi - 1u - start_reg) * 4u)) {
            hi--;
        }
        if (lo >= hi) {
            g_frame_dedup++;
            RET((uint32_t)D3D_OK, 4);
        }
        d3d9_note_dev_method(109u, "SetPixelShaderConstantF");
        HRESULT hr = dev->SetPixelShaderConstantF(lo, src + (lo - start_reg) * 4u, hi - lo);
        if (SUCCEEDED(hr)) {
            memcpy(g_d3d_cache.ps_cf[lo], src + (lo - start_reg) * 4u, (size_t)(hi - lo) * 16u);
            memset(g_d3d_cache.ps_cf_valid + lo, 1, (size_t)(hi - lo));
        }
        RET((uint32_t)hr, 4);
    }
    d3d9_note_dev_method(109u, "SetPixelShaderConstantF");
    HRESULT hr = dev->SetPixelShaderConstantF(start_reg, src, count);
    RET((uint32_t)hr, 4);
}

// ------------------------------------------------------- "already set?" checks for the native state senders
/* FF13 re-sends nearly all render, sampler and stream state for every draw (about 100 redundant calls per draw). These
 * use the same comparison as the duplicate filters above, so the senders in xrc_bvh_simd_overrides.c can stop before
 * the call instead of walking wrapper -> proxy -> bridge to find out. FF13_STATE_SKIP=0 turns them off. */
extern "C" int g_d3d9_state_skip;
int g_d3d9_state_skip = [] { const char *e = getenv("FF13_STATE_SKIP"); return (e && e[0] == '0') ? 0 : 1; }();

static inline bool state_dev(uint32_t dev_g) {
    return g_d3d9_state_skip && g_d3d_cache.dev && com_host_fast(dev_g) == (void *)g_d3d_cache.dev;
}

static inline bool vec4_range_set(const uint8_t *valid, const float (*cur)[4], uint32_t limit,
                                  uint32_t reg, uint32_t src_g, uint32_t n) {
    if (!src_g || n == 0u || reg >= limit || n > limit - reg) return false;
    const float *src = (const float *)(MEM + src_g);
    for (uint32_t i = 0; i < n; ++i) {
        if (!valid[reg + i] || !d3d9_vec4_eq(cur[reg + i], src + i * 4u)) return false;
    }
    return true;
}

extern "C" int rt_d3d9_is_set_rs(uint32_t dev_g, uint32_t state, uint32_t value) {
    if (state >= 256u || !state_dev(dev_g) || !g_d3d_cache.rs_valid[state] || g_d3d_cache.rs_val[state] != value) return 0;
    g_frame_dedup++;
    return 1;
}

extern "C" int rt_d3d9_is_set_ss(uint32_t dev_g, uint32_t sampler, uint32_t type, uint32_t value) {
    const int s = (sampler < 16u) ? (int)sampler : ((sampler >= 256u && sampler <= 260u) ? (int)(16u + (sampler - 256u)) : -1);
    if (s < 0 || type < 1u || type >= 16u || !state_dev(dev_g) || !g_d3d_cache.ss_valid[s][type] ||
        g_d3d_cache.ss_val[s][type] != d3d9_map_sampler_value((D3DSAMPLERSTATETYPE)type, value)) return 0;
    g_frame_dedup++;
    return 1;
}

extern "C" int rt_d3d9_is_set_tex(uint32_t dev_g, uint32_t stage, uint32_t tex_g) {
    const int s = (stage < 16u) ? (int)stage : ((stage >= 256u && stage <= 260u) ? (int)(16u + (stage - 256u)) : -1);
    if (s < 0 || !state_dev(dev_g) || !g_d3d_cache.tex_valid[s] ||
        (void *)g_d3d_cache.tex_ptr[s] != (tex_g ? com_host_fast(tex_g) : nullptr)) return 0;
    g_frame_dedup++;
    return 1;
}

extern "C" int rt_d3d9_is_set_stream(uint32_t dev_g, uint32_t stream, uint32_t vb_g, uint32_t offset, uint32_t stride) {
    if (stream >= 16u || !state_dev(dev_g) || !g_d3d_cache.stream_valid[stream] ||
        g_d3d_cache.stream_off[stream] != offset || g_d3d_cache.stream_stride[stream] != stride ||
        (void *)g_d3d_cache.stream_vb[stream] != (vb_g ? com_host_fast(vb_g) : nullptr)) return 0;
    g_frame_dedup++;
    return 1;
}

extern "C" int rt_d3d9_is_set_freq(uint32_t dev_g, uint32_t stream, uint32_t divider) {
    if (stream >= 16u || !state_dev(dev_g) || !g_d3d_cache.freq_valid[stream] ||
        g_d3d_cache.freq_val[stream] != divider) return 0;
    g_frame_dedup++;
    return 1;
}

extern "C" int rt_d3d9_is_set_vsf(uint32_t dev_g, uint32_t reg, uint32_t src_g, uint32_t n) {
    if (!state_dev(dev_g) || !vec4_range_set(g_d3d_cache.vs_cf_valid, g_d3d_cache.vs_cf, 256u, reg, src_g, n)) return 0;
    g_frame_dedup++;
    return 1;
}

extern "C" int rt_d3d9_is_set_psf(uint32_t dev_g, uint32_t reg, uint32_t src_g, uint32_t n) {
    if (!state_dev(dev_g) || !vec4_range_set(g_d3d_cache.ps_cf_valid, g_d3d_cache.ps_cf, 224u, reg, src_g, n)) return 0;
    g_frame_dedup++;
    return 1;
}

// ----------------------------------------------------------------- IDirect3DSwapChain9 hand-written
void B_IDirect3DSwapChain9_Present(CPU *c) {
    auto *s = (IDirect3DSwapChain9 *)com_host(ARG(0));
    if (!s) { RET((uint32_t)D3DERR_INVALIDCALL, 6); }
    const RECT *src = (const RECT *)GHOST_PTR(ARG(1));
    const RECT *dst = (const RECT *)GHOST_PTR(ARG(2));
    HWND dest_wnd = ARG(3) ? (HWND)rt_user32_get_host_hwnd(ARG(3)) : nullptr;
    const RGNDATA *dirty = (const RGNDATA *)GHOST_PTR(ARG(4));
    uint64_t t0_us = d3d_now_us();
    HRESULT hr = s->Present(src, dst, dest_wnd, dirty, ARG(5));
    stop_if_gpu_lost();
    uint64_t dt_us = d3d_now_us() - t0_us;
    uint32_t dt = (uint32_t)(dt_us / 1000ull);
    if (SUCCEEDED(hr)) {
        IDirect3DDevice9 *dev = nullptr;
        s->GetDevice(&dev);
        on_present_completed(dev, dt, dt_us);
        if (dev) dev->Release();
    } else {
        static uint32_t s_failed = 0;
        if (s_failed++ < 20u) LOG("[d3d9] IDirect3DSwapChain9::Present failed hr=0x%08X", (uint32_t)hr);
    }
    RET((uint32_t)hr, 6);
}

void B_IDirect3DSwapChain9_GetPresentParameters(CPU *c) {
    auto *s = (IDirect3DSwapChain9 *)com_host(ARG(0));
    uint32_t g = ARG(1);
    if (!s || !g) { RET((uint32_t)D3DERR_INVALIDCALL, 2); }
    D3DPRESENT_PARAMETERS pp;
    HRESULT hr = s->GetPresentParameters(&pp);
    if (SUCCEEDED(hr)) {
        M32(g + 0u)  = pp.BackBufferWidth;
        M32(g + 4u)  = pp.BackBufferHeight;
        M32(g + 8u)  = (uint32_t)pp.BackBufferFormat;
        M32(g + 12u) = pp.BackBufferCount;
        M32(g + 16u) = (uint32_t)pp.MultiSampleType;
        M32(g + 20u) = pp.MultiSampleQuality;
        M32(g + 24u) = (uint32_t)pp.SwapEffect;
        M32(g + 28u) = rt_user32_get_main_guest_hwnd();
        M32(g + 32u) = pp.Windowed ? 1u : 0u;
        M32(g + 36u) = pp.EnableAutoDepthStencil ? 1u : 0u;
        M32(g + 40u) = (uint32_t)pp.AutoDepthStencilFormat;
        M32(g + 44u) = pp.Flags;
        M32(g + 48u) = pp.FullScreen_RefreshRateInHz;
        M32(g + 52u) = pp.PresentationInterval;
    }
    RET((uint32_t)hr, 2);
}

// ----------------------------------------------------------------- Resource lock shadows
namespace {
struct Shadow {
    uint32_t  guest;
    void     *host;
    size_t    size;
    DWORD     flags;
    bool      persist;
    uint64_t  tid;
    D3DFORMAT bc_fmt;
    D3DFORMAT host_fmt;
    uint32_t  bc_w;
    uint32_t  bc_h;
    INT       bc_dst_pitch;
    uint32_t  ui_from = UINT32_MAX; /* 2D batcher lock: first byte not uploaded yet (UINT32_MAX = normal lock) */
};

struct Persist {
    uint32_t guest;
    size_t   size;
    std::function<void(const uint8_t *)> upload;
};

struct BufMirror {
    uint32_t guest;
    uint32_t total;
    bool     is_dynamic;
    bool     ui_live = false; /* current GPU slice holds every 2D batch appended since the last DISCARD */
};

std::mutex g_shadow_lock;
std::map<std::pair<void *, uint32_t>, std::vector<Shadow>> g_shadows;
std::map<std::pair<void *, uint32_t>, Persist> g_persist;
std::unordered_map<void *, BufMirror> g_bufmirror; // host obj -> guest mirror + total size + dynamic flag
std::unordered_map<void *, BcEmulInfo> g_bc_emul; // host tex/surf emulated via ETC2/EAC or A8R8G8B8
std::set<std::pair<void *, uint32_t>> g_managed_locked_subs; // tracks D3DPOOL_MANAGED re-locks for diagnostics
uint64_t g_managed_tex_locks = 0ull;
uint64_t g_managed_tex_relocks = 0ull;
uint64_t g_managed_relock_us = 0ull;  // LockRect time of re-locks: GPU readback when evictManagedOnUnlock is on
uint32_t g_managed_relock_max_us = 0u;

bool allow_etc2_transcode(void) {
#ifdef DXVK_NATIVE
    static int s_allow = -1;
    if (s_allow < 0) {
        const char *e = getenv("FF13_DISABLE_ETC2");
        s_allow = (e && e[0] == '1') ? 0 : 1;
    }
    return s_allow != 0;
#else
    return false;
#endif
}

D3DFORMAT etc2_for_bc(D3DFORMAT bc) {
    switch ((uint32_t)bc) {
    case D3DFMT_DXT1:
        return FF13_FMT_ETC2_RGB8A1;
    case D3DFMT_DXT2:
    case D3DFMT_DXT3:
    case D3DFMT_DXT4:
    case D3DFMT_DXT5:
        return FF13_FMT_ETC2_RGBA8;
    case MAKEFOURCC('A', 'T', 'I', '1'):
        return FF13_FMT_EAC_R11;
    case MAKEFOURCC('A', 'T', 'I', '2'):
        return FF13_FMT_EAC_RG11;
    default:
        return D3DFMT_UNKNOWN;
    }
}

BcEmulInfo bc_emul_get(void *obj) {
    std::lock_guard<std::mutex> lock(g_shadow_lock);
    auto it = g_bc_emul.find(obj);
    return (it != g_bc_emul.end()) ? it->second : BcEmulInfo{};
}

void bc_emul_set(void *obj, D3DFORMAT bc_fmt, D3DFORMAT host_fmt) {
    if (!obj || bc_fmt == D3DFMT_UNKNOWN) return;
    std::lock_guard<std::mutex> lock(g_shadow_lock);
    g_bc_emul[obj] = BcEmulInfo{bc_fmt, host_fmt};
}

static inline uint32_t pack_argb8888(uint32_t a, uint32_t r, uint32_t g, uint32_t b) {
    return (a << 24) | (r << 16) | (g << 8) | b;
}

static inline void unpack_rgb565(uint16_t c, uint32_t &r, uint32_t &g, uint32_t &b) {
    r = (c >> 11) & 31u; r = (r << 3) | (r >> 2);
    g = (c >> 5)  & 63u; g = (g << 2) | (g >> 4);
    b =  c        & 31u; b = (b << 3) | (b >> 2);
}

static inline uint32_t div3_exact(uint32_t x) { return (x * 43691u) >> 17; }
static inline uint32_t div5_exact(uint32_t x) { return (x * 13108u) >> 16; }
static inline uint32_t div7_exact(uint32_t x) { return (x * 9363u)  >> 16; }

static inline void bc_alpha_block_pal(const uint8_t *blk, uint8_t pal[8], uint64_t &bits) {
    uint32_t a0 = blk[0], a1 = blk[1];
    pal[0] = (uint8_t)a0;
    pal[1] = (uint8_t)a1;
    if (a0 > a1) {
        pal[2] = (uint8_t)div7_exact(6u * a0 + 1u * a1 + 3u);
        pal[3] = (uint8_t)div7_exact(5u * a0 + 2u * a1 + 3u);
        pal[4] = (uint8_t)div7_exact(4u * a0 + 3u * a1 + 3u);
        pal[5] = (uint8_t)div7_exact(3u * a0 + 4u * a1 + 3u);
        pal[6] = (uint8_t)div7_exact(2u * a0 + 5u * a1 + 3u);
        pal[7] = (uint8_t)div7_exact(1u * a0 + 6u * a1 + 3u);
    } else {
        pal[2] = (uint8_t)div5_exact(4u * a0 + 1u * a1 + 2u);
        pal[3] = (uint8_t)div5_exact(3u * a0 + 2u * a1 + 2u);
        pal[4] = (uint8_t)div5_exact(2u * a0 + 3u * a1 + 2u);
        pal[5] = (uint8_t)div5_exact(1u * a0 + 4u * a1 + 2u);
        pal[6] = 0u;
        pal[7] = 255u;
    }
    bits = (uint64_t)blk[2] | ((uint64_t)blk[3] << 8) | ((uint64_t)blk[4] << 16) |
           ((uint64_t)blk[5] << 24) | ((uint64_t)blk[6] << 32) | ((uint64_t)blk[7] << 40);
}

static void bc_decode_to_argb8888(D3DFORMAT fmt, const uint8_t *src, uint8_t *dst,
                                  uint32_t w, uint32_t h, INT dst_pitch, uint32_t src_pitch = 0) {
    if (!src || !dst || !w || !h || dst_pitch <= 0) return;
    uint32_t bw = (w + 3u) / 4u;
    uint32_t bh = (h + 3u) / 4u;
    bool is_bc1 = (fmt == D3DFMT_DXT1);
    bool is_bc2 = (fmt == D3DFMT_DXT2 || fmt == D3DFMT_DXT3);
    bool is_bc3 = (fmt == D3DFMT_DXT4 || fmt == D3DFMT_DXT5);
    bool is_bc4 = (fmt == (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1'));
    bool is_bc5 = (fmt == (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '2'));
    size_t bsz = (is_bc1 || is_bc4) ? 8u : 16u;
    size_t row_stride = (src_pitch >= bw * bsz) ? (size_t)src_pitch : ((size_t)bw * bsz);

    for (uint32_t by = 0; by < bh; ++by) {
        const uint8_t *row_src = src + (size_t)by * row_stride;
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint8_t *blk = row_src + (size_t)bx * bsz;
            uint32_t px_out[16];
            if (is_bc4 || is_bc5) {
                uint8_t rpal[8], gpal[8];
                uint64_t rbits = 0, gbits = 0;
                bc_alpha_block_pal(blk, rpal, rbits);
                if (is_bc5) bc_alpha_block_pal(blk + 8, gpal, gbits);
                for (int i = 0; i < 16; ++i) {
                    uint32_t r = rpal[(rbits >> (3 * i)) & 7u];
                    uint32_t g = is_bc5 ? gpal[(gbits >> (3 * i)) & 7u] : r;
                    uint32_t b = is_bc5 ? 255u : r;
                    px_out[i] = pack_argb8888(255u, r, g, b);
                }
            } else {
                const uint8_t *cblk = is_bc1 ? blk : (blk + 8);
                uint16_t c0 = (uint16_t)(cblk[0] | ((uint16_t)cblk[1] << 8));
                uint16_t c1 = (uint16_t)(cblk[2] | ((uint16_t)cblk[3] << 8));
                uint32_t cbits = (uint32_t)cblk[4] | ((uint32_t)cblk[5] << 8) |
                                 ((uint32_t)cblk[6] << 16) | ((uint32_t)cblk[7] << 24);
                uint32_t r0, g0, b0, r1, g1, b1;
                unpack_rgb565(c0, r0, g0, b0);
                unpack_rgb565(c1, r1, g1, b1);
                uint32_t cpal[4];
                cpal[0] = pack_argb8888(255u, r0, g0, b0);
                cpal[1] = pack_argb8888(255u, r1, g1, b1);
                if (!is_bc1 || c0 > c1) {
                    cpal[2] = pack_argb8888(255u, div3_exact(2u * r0 + r1 + 1u),
                                                  div3_exact(2u * g0 + g1 + 1u),
                                                  div3_exact(2u * b0 + b1 + 1u));
                    cpal[3] = pack_argb8888(255u, div3_exact(r0 + 2u * r1 + 1u),
                                                  div3_exact(g0 + 2u * g1 + 1u),
                                                  div3_exact(b0 + 2u * b1 + 1u));
                } else {
                    cpal[2] = pack_argb8888(255u, (r0 + r1) >> 1, (g0 + g1) >> 1, (b0 + b1) >> 1);
                    cpal[3] = 0x00000000u;
                }

                uint8_t apal[8];
                uint64_t abits = 0;
                if (is_bc3) bc_alpha_block_pal(blk, apal, abits);

                for (int i = 0; i < 16; ++i) {
                    uint32_t rgb = cpal[(cbits >> (2 * i)) & 3u];
                    if (is_bc2) {
                        uint32_t a4 = (blk[i >> 1] >> ((i & 1) * 4)) & 0xFu;
                        uint32_t a8 = (a4 << 4) | a4;
                        px_out[i] = (rgb & 0x00FFFFFFu) | (a8 << 24);
                    } else if (is_bc3) {
                        uint32_t a8 = apal[(abits >> (3 * i)) & 7u];
                        px_out[i] = (rgb & 0x00FFFFFFu) | (a8 << 24);
                    } else {
                        px_out[i] = rgb;
                    }
                }
            }
            for (uint32_t py = 0; py < 4u; ++py) {
                uint32_t y = by * 4u + py;
                if (y >= h) break;
                uint32_t *drow = (uint32_t *)(dst + (size_t)y * (size_t)dst_pitch);
                uint32_t x0 = bx * 4u;
                uint32_t lim = (x0 + 4u <= w) ? 4u : (w - x0);
                for (uint32_t px = 0; px < lim; ++px) {
                    drow[x0 + px] = px_out[py * 4u + px];
                }
            }
        }
    }
}

// ---- Fast O(1) BC1..BC5 -> Mobile Hardware ETC2 / EAC Block Transcoder ----
static const int kEtc1Mod[8][4] = {
    {  2,   8,  -2,   -8 },
    {  5,  17,  -5,  -17 },
    {  9,  29,  -9,  -29 },
    { 13,  42, -13,  -42 },
    { 18,  60, -18,  -60 },
    { 24,  80, -24,  -80 },
    { 33, 106, -33, -106 },
    { 47, 183, -47, -183 },
};

static const int kEacMod[16][8] = {
    { -3, -6,  -9, -15, 2, 5, 8, 14 },
    { -3, -7, -10, -13, 2, 6, 9, 12 },
    { -2, -5,  -8, -13, 1, 4, 7, 12 },
    { -2, -4,  -6, -13, 1, 3, 5, 12 },
    { -3, -6,  -8, -12, 2, 5, 7, 11 },
    { -3, -7,  -9, -11, 2, 6, 8, 10 },
    { -4, -7,  -8, -11, 3, 6, 7, 10 },
    { -3, -5,  -8, -11, 2, 4, 7, 10 },
    { -2, -6,  -8, -10, 1, 5, 7,  9 },
    { -2, -5,  -8, -10, 1, 4, 7,  9 },
    { -2, -4,  -8, -10, 1, 3, 7,  9 },
    { -2, -5,  -7, -10, 1, 4, 6,  9 },
    { -3, -4,  -7, -10, 2, 3, 6,  9 },
    { -1, -2,  -3, -10, 0, 1, 2,  9 },
    { -4, -6,  -8,  -9, 3, 5, 7,  8 },
    { -3, -5,  -7,  -9, 2, 4, 6,  8 },
};

static inline int etc_clamp8(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }
static inline int etc_ext4to8(int v) { v &= 15; return (v << 4) | v; }
static inline int etc_ext5to8(int v) { v &= 31; return (v << 3) | (v >> 2); }

static inline int pick_etc1_cw(int half_span) {
    if (half_span <=  12) return 0;
    if (half_span <=  23) return 1;
    if (half_span <=  35) return 2;
    if (half_span <=  51) return 3;
    if (half_span <=  70) return 4;
    if (half_span <=  93) return 5;
    if (half_span <= 144) return 6;
    return 7;
}

static inline void encode_eac_channel(const uint8_t src16[16], uint8_t dst[8], bool is_11bit) {
    uint8_t vmin = 255u, vmax = 0u;
    for (int i = 0; i < 16; ++i) {
        if (src16[i] < vmin) vmin = src16[i];
        if (src16[i] > vmax) vmax = src16[i];
    }
    if (vmin == vmax) {
        dst[0] = vmin;
        dst[1] = (uint8_t)(((is_11bit ? 1u : 0u) << 4) | 13u);
        dst[2] = 0x92u; dst[3] = 0x49u; dst[4] = 0x24u;
        dst[5] = 0x92u; dst[6] = 0x49u; dst[7] = 0x24u;
        return;
    }

    int span = (int)vmax - (int)vmin;
    int tbl = (span >= 120) ? 0 : 11;
    int negMin = kEacMod[tbl][3];
    int posMax = kEacMod[tbl][7];
    int tblSpan = posMax - negMin;
    int mult = (span + tblSpan - 1) / tblSpan;
    if (mult < 1) mult = 1;
    if (mult > 15) mult = 15;
    int base = etc_clamp8((int)vmin - negMin * mult);

    int dec[8];
    for (int m = 0; m < 8; ++m) dec[m] = etc_clamp8(base + kEacMod[tbl][m] * mult);

    uint64_t bits = 0ull;
    for (int x = 0; x < 4; ++x) {
        for (int y = 0; y < 4; ++y) {
            int v = src16[y * 4 + x];
            int bestM = 0, bErr = 9999;
            for (int m = 0; m < 8; ++m) {
                int e = v - dec[m];
                if (e < 0) e = -e;
                if (e < bErr) { bErr = e; bestM = m; }
            }
            int p = x * 4 + y;
            bits |= (uint64_t)bestM << (45 - 3 * p);
        }
    }

    dst[0] = (uint8_t)base;
    dst[1] = (uint8_t)((mult << 4) | tbl);
    for (int i = 0; i < 6; ++i) {
        dst[2 + i] = (uint8_t)((bits >> (40 - 8 * i)) & 0xFFu);
    }
}

static inline void clamp_etc2_diff5(int &a, int &b) {
    int d = b - a;
    if (d > 3) {
        int mid = (a + b) >> 1;
        a = mid - 1;
        if (a < 0) a = 0;
        if (a > 28) a = 28;
        b = a + 3;
    } else if (d < -4) {
        int mid = (a + b) >> 1;
        a = mid + 2;
        if (a < 4) a = 4;
        if (a > 31) a = 31;
        b = a - 4;
    }
}

static inline void encode_etc2_color(const uint8_t px[16][4], bool punchthrough, bool has_transp,
                                     const uint8_t endpoint0[3], const uint8_t endpoint1[3], uint8_t dst[8]) {
    // Fast path: solid opaque block (c0 == c1) in Differential mode (dr=dg=db=0, never overflows).
    if (!has_transp &&
        endpoint0[0] == endpoint1[0] &&
        endpoint0[1] == endpoint1[1] &&
        endpoint0[2] == endpoint1[2]) {
        int r5 = ((int)endpoint0[0] * 31 + 127) / 255;
        int g5 = ((int)endpoint0[1] * 31 + 127) / 255;
        int b5 = ((int)endpoint0[2] * 31 + 127) / 255;
        int br = etc_ext5to8(r5), bg = etc_ext5to8(g5), bb = etc_ext5to8(b5);
        int lumDelta = ((int)endpoint0[0] - br) + ((int)endpoint0[1] - bg) + ((int)endpoint0[2] - bb);
        uint16_t msb16 = (lumDelta < 0) ? 0xFFFFu : 0x0000u;
        dst[0] = (uint8_t)(r5 << 3);
        dst[1] = (uint8_t)(g5 << 3);
        dst[2] = (uint8_t)(b5 << 3);
        dst[3] = 0x02u; // cw0=0, cw1=0, diff/opaque=1, flip=0
        dst[4] = (uint8_t)(msb16 >> 8);
        dst[5] = (uint8_t)(msb16 & 0xFFu);
        dst[6] = 0u;
        dst[7] = 0u;
        return;
    }

    const bool transparent_mode = (punchthrough && has_transp);
    uint32_t bestErr = 0xFFFFFFFFu;
    uint8_t bestBlk[8] = {0};

    // Pure Khronos DFS 1.3 Differential/Individual + Punchthrough Differential encoding.
    // Differential deltas are guaranteed to keep (c5_0 + dc) in [0..31], so ETC2 T/H/Planar
    // overflow modes can never trigger.
    for (int flip = 0; flip < 2; ++flip) {
        int sum[2][3] = {{0}}, cnt[2] = {0, 0};
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                int s = y * 4 + x;
                if (transparent_mode && px[s][3] < 128u) continue;
                int sub = flip ? (y >= 2 ? 1 : 0) : (x >= 2 ? 1 : 0);
                sum[sub][0] += px[s][0];
                sum[sub][1] += px[s][1];
                sum[sub][2] += px[s][2];
                cnt[sub]++;
            }
        }
        if (transparent_mode && cnt[0] == 0 && cnt[1] == 0) {
            // Fully transparent ETC2_RGB8A1 block: opaque=0, all pixel indices = 2 (msb=1, lsb=0).
            dst[0] = 0u; dst[1] = 0u; dst[2] = 0u; dst[3] = 0u;
            dst[4] = 0xFFu; dst[5] = 0xFFu; dst[6] = 0u; dst[7] = 0u;
            return;
        }
        int avg[2][3] = {{0}};
        for (int sub = 0; sub < 2; ++sub) {
            int src_sub = (cnt[sub] > 0) ? sub : (1 - sub);
            int n = cnt[src_sub];
            avg[sub][0] = (sum[src_sub][0] + (n >> 1)) / n;
            avg[sub][1] = (sum[src_sub][1] + (n >> 1)) / n;
            avg[sub][2] = (sum[src_sub][2] + (n >> 1)) / n;
        }

        int r5_0 = (avg[0][0] * 31 + 127) / 255, r5_1 = (avg[1][0] * 31 + 127) / 255;
        int g5_0 = (avg[0][1] * 31 + 127) / 255, g5_1 = (avg[1][1] * 31 + 127) / 255;
        int b5_0 = (avg[0][2] * 31 + 127) / 255, b5_1 = (avg[1][2] * 31 + 127) / 255;
        int dr = r5_1 - r5_0, dg = g5_1 - g5_0, db = b5_1 - b5_0;
        bool canDiff = (dr >= -4 && dr <= 3 && dg >= -4 && dg <= 3 && db >= -4 && db <= 3);

        int base[2][3];
        uint8_t h0, h1, h2;
        bool useDiff = canDiff || punchthrough;
        if (useDiff) {
            if (!canDiff) {
                clamp_etc2_diff5(r5_0, r5_1);
                clamp_etc2_diff5(g5_0, g5_1);
                clamp_etc2_diff5(b5_0, b5_1);
                dr = r5_1 - r5_0;
                dg = g5_1 - g5_0;
                db = b5_1 - b5_0;
            }
            base[0][0] = etc_ext5to8(r5_0); base[1][0] = etc_ext5to8(r5_1);
            base[0][1] = etc_ext5to8(g5_0); base[1][1] = etc_ext5to8(g5_1);
            base[0][2] = etc_ext5to8(b5_0); base[1][2] = etc_ext5to8(b5_1);
            h0 = (uint8_t)((r5_0 << 3) | (dr & 7));
            h1 = (uint8_t)((g5_0 << 3) | (dg & 7));
            h2 = (uint8_t)((b5_0 << 3) | (db & 7));
        } else {
            int r4_0 = (avg[0][0] * 15 + 127) / 255, r4_1 = (avg[1][0] * 15 + 127) / 255;
            int g4_0 = (avg[0][1] * 15 + 127) / 255, g4_1 = (avg[1][1] * 15 + 127) / 255;
            int b4_0 = (avg[0][2] * 15 + 127) / 255, b4_1 = (avg[1][2] * 15 + 127) / 255;
            base[0][0] = etc_ext4to8(r4_0); base[1][0] = etc_ext4to8(r4_1);
            base[0][1] = etc_ext4to8(g4_0); base[1][1] = etc_ext4to8(g4_1);
            base[0][2] = etc_ext4to8(b4_0); base[1][2] = etc_ext4to8(b4_1);
            h0 = (uint8_t)((r4_0 << 4) | r4_1);
            h1 = (uint8_t)((g4_0 << 4) | g4_1);
            h2 = (uint8_t)((b4_0 << 4) | b4_1);
        }

        int maxDev[2] = {0, 0};
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                int s = y * 4 + x;
                if (transparent_mode && px[s][3] < 128u) continue;
                int sub = flip ? (y >= 2 ? 1 : 0) : (x >= 2 ? 1 : 0);
                int dl = ((int)px[s][0] - base[sub][0]) +
                         2 * ((int)px[s][1] - base[sub][1]) +
                         ((int)px[s][2] - base[sub][2]);
                if (dl < 0) dl = -dl;
                dl >>= 2;
                if (dl > maxDev[sub]) maxDev[sub] = dl;
            }
        }
        int cw[2] = { pick_etc1_cw(maxDev[0]), pick_etc1_cw(maxDev[1]) };

        uint32_t msbs = 0u, lsbs = 0u, err = 0u;
        for (int x = 0; x < 4; ++x) {
            for (int y = 0; y < 4; ++y) {
                int s = y * 4 + x;
                int p = x * 4 + y;
                int sub = flip ? (y >= 2 ? 1 : 0) : (x >= 2 ? 1 : 0);
                int bestIdx = 0;
                if (transparent_mode) {
                    if (px[s][3] < 128u) {
                        bestIdx = 2; // Khronos Table 18.4: opaque=0, idx=2 (msb=1,lsb=0) -> transparent
                    } else {
                        // Khronos Table 18.4: opaque=0 -> idx 0: 0, idx 1: +large, idx 3: -large
                        static const int kPtIdx[3] = { 0, 1, 3 };
                        const int ptMod[3] = { 0, kEtc1Mod[cw[sub]][1], kEtc1Mod[cw[sub]][3] };
                        uint32_t peBest = 0xFFFFFFFFu;
                        for (int j = 0; j < 3; ++j) {
                            int m = ptMod[j];
                            int dr2 = (int)px[s][0] - etc_clamp8(base[sub][0] + m);
                            int dg2 = (int)px[s][1] - etc_clamp8(base[sub][1] + m);
                            int db2 = (int)px[s][2] - etc_clamp8(base[sub][2] + m);
                            uint32_t pe = (uint32_t)(dr2 * dr2 + dg2 * dg2 + db2 * db2);
                            if (pe < peBest) { peBest = pe; bestIdx = kPtIdx[j]; }
                        }
                        err += peBest;
                    }
                } else {
                    uint32_t peBest = 0xFFFFFFFFu;
                    for (int k = 0; k < 4; ++k) {
                        int m = kEtc1Mod[cw[sub]][k];
                        int dr2 = (int)px[s][0] - etc_clamp8(base[sub][0] + m);
                        int dg2 = (int)px[s][1] - etc_clamp8(base[sub][1] + m);
                        int db2 = (int)px[s][2] - etc_clamp8(base[sub][2] + m);
                        uint32_t pe = (uint32_t)(dr2 * dr2 + dg2 * dg2 + db2 * db2);
                        if (pe < peBest) { peBest = pe; bestIdx = k; }
                    }
                    err += peBest;
                }
                if (bestIdx & 2) msbs |= (1u << p);
                if (bestIdx & 1) lsbs |= (1u << p);
            }
        }
        if (err < bestErr) {
            bestErr = err;
            bestBlk[0] = h0;
            bestBlk[1] = h1;
            bestBlk[2] = h2;
            uint32_t bit33 = punchthrough ? (transparent_mode ? 0u : 1u) : (useDiff ? 1u : 0u);
            bestBlk[3] = (uint8_t)((cw[0] << 5) | (cw[1] << 2) | (bit33 << 1) | flip);
            bestBlk[4] = (uint8_t)(msbs >> 8);
            bestBlk[5] = (uint8_t)(msbs & 0xFFu);
            bestBlk[6] = (uint8_t)(lsbs >> 8);
            bestBlk[7] = (uint8_t)(lsbs & 0xFFu);
            if (err <= 256u) {
                memcpy(dst, bestBlk, 8);
                return;
            }
        }
    }

    memcpy(dst, bestBlk, 8);
}

static void bc_transcode_rows_etc2(D3DFORMAT src_fmt, D3DFORMAT dst_fmt,
                                   const uint8_t *src, uint8_t *dst,
                                   uint32_t bw, uint32_t by_begin, uint32_t by_end,
                                   INT dst_pitch, size_t src_stride) {
    bool is_bc1 = (src_fmt == D3DFMT_DXT1);
    bool is_bc2 = (src_fmt == D3DFMT_DXT2 || src_fmt == D3DFMT_DXT3);
    bool is_bc3 = (src_fmt == D3DFMT_DXT4 || src_fmt == D3DFMT_DXT5);
    bool is_bc4 = (src_fmt == (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1'));
    bool is_bc5 = (src_fmt == (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '2'));
    size_t src_bsz = (is_bc1 || is_bc4) ? 8u : 16u;
    size_t dst_bsz = (dst_fmt == FF13_FMT_ETC2_RGB8A1 || dst_fmt == FF13_FMT_EAC_R11) ? 8u : 16u;

    for (uint32_t by = by_begin; by < by_end; ++by) {
        const uint8_t *row_src = src + (size_t)by * src_stride;
        uint8_t *row_dst = dst + (size_t)by * (size_t)dst_pitch;
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint8_t *blk = row_src + (size_t)bx * src_bsz;
            uint8_t *out = row_dst + (size_t)bx * dst_bsz;
            if (is_bc4 || is_bc5) {
                uint8_t rpal[8], r16[16];
                uint64_t rbits = 0ull;
                bc_alpha_block_pal(blk, rpal, rbits);
                for (int i = 0; i < 16; ++i) r16[i] = rpal[(rbits >> (3 * i)) & 7u];
                encode_eac_channel(r16, out, true);
                if (is_bc5 && dst_bsz == 16u) {
                    uint8_t gpal[8], g16[16];
                    uint64_t gbits = 0ull;
                    bc_alpha_block_pal(blk + 8, gpal, gbits);
                    for (int i = 0; i < 16; ++i) g16[i] = gpal[(gbits >> (3 * i)) & 7u];
                    encode_eac_channel(g16, out + 8, true);
                }
            } else {
                const uint8_t *cblk = is_bc1 ? blk : (blk + 8);
                uint16_t c0 = (uint16_t)(cblk[0] | ((uint16_t)cblk[1] << 8));
                uint16_t c1 = (uint16_t)(cblk[2] | ((uint16_t)cblk[3] << 8));
                uint32_t cbits = (uint32_t)cblk[4] | ((uint32_t)cblk[5] << 8) |
                                 ((uint32_t)cblk[6] << 16) | ((uint32_t)cblk[7] << 24);
                uint32_t r0, g0, b0, r1, g1, b1;
                unpack_rgb565(c0, r0, g0, b0);
                unpack_rgb565(c1, r1, g1, b1);
                uint8_t cpal[4][4];
                cpal[0][0] = (uint8_t)r0; cpal[0][1] = (uint8_t)g0; cpal[0][2] = (uint8_t)b0; cpal[0][3] = 255u;
                cpal[1][0] = (uint8_t)r1; cpal[1][1] = (uint8_t)g1; cpal[1][2] = (uint8_t)b1; cpal[1][3] = 255u;
                if (!is_bc1 || c0 > c1) {
                    cpal[2][0] = (uint8_t)div3_exact(2u * r0 + r1 + 1u);
                    cpal[2][1] = (uint8_t)div3_exact(2u * g0 + g1 + 1u);
                    cpal[2][2] = (uint8_t)div3_exact(2u * b0 + b1 + 1u);
                    cpal[2][3] = 255u;
                    cpal[3][0] = (uint8_t)div3_exact(r0 + 2u * r1 + 1u);
                    cpal[3][1] = (uint8_t)div3_exact(g0 + 2u * g1 + 1u);
                    cpal[3][2] = (uint8_t)div3_exact(b0 + 2u * b1 + 1u);
                    cpal[3][3] = 255u;
                } else {
                    cpal[2][0] = (uint8_t)((r0 + r1) >> 1);
                    cpal[2][1] = (uint8_t)((g0 + g1) >> 1);
                    cpal[2][2] = (uint8_t)((b0 + b1) >> 1);
                    cpal[2][3] = 255u;
                    cpal[3][0] = 0u; cpal[3][1] = 0u; cpal[3][2] = 0u; cpal[3][3] = 0u;
                }

                uint8_t apal[8], a16[16];
                uint64_t abits = 0ull;
                if (is_bc3) bc_alpha_block_pal(blk, apal, abits);

                uint8_t px[16][4];
                bool has_transp = false;
                for (int i = 0; i < 16; ++i) {
                    uint32_t ci = (cbits >> (2 * i)) & 3u;
                    px[i][0] = cpal[ci][0];
                    px[i][1] = cpal[ci][1];
                    px[i][2] = cpal[ci][2];
                    if (is_bc2) {
                        uint32_t a4 = (blk[i >> 1] >> ((i & 1) * 4)) & 0xFu;
                        a16[i] = (uint8_t)((a4 << 4) | a4);
                        px[i][3] = a16[i];
                    } else if (is_bc3) {
                        a16[i] = apal[(abits >> (3 * i)) & 7u];
                        px[i][3] = a16[i];
                    } else {
                        px[i][3] = cpal[ci][3];
                        a16[i] = px[i][3];
                        if (px[i][3] == 0u) has_transp = true;
                    }
                }

                uint8_t ep0[3] = { (uint8_t)r0, (uint8_t)g0, (uint8_t)b0 };
                uint8_t ep1[3] = { (uint8_t)r1, (uint8_t)g1, (uint8_t)b1 };
                if (dst_fmt == FF13_FMT_ETC2_RGB8A1) {
                    encode_etc2_color(px, true, has_transp, ep0, ep1, out);
                } else {
                    encode_eac_channel(a16, out, false);
                    encode_etc2_color(px, false, false, ep0, ep1, out + 8);
                }
            }
        }
    }
}

/* Persistent 3-worker pool for parallelizing large (>= 256x256) BC->ETC2/EAC texture
 * transcodes across spare CPU cores so zone-streaming texture uploads do not stall T1. */
class BcTranscodePool {
public:
    static constexpr uint32_t kWorkers = 3u;

    ~BcTranscodePool() {
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_stop = true;
        }
        m_cvWork.notify_all();
        for (auto &t : m_threads) {
            if (t.joinable()) t.join();
        }
    }

    void dispatch(D3DFORMAT src_fmt, D3DFORMAT dst_fmt,
                  const uint8_t *src, uint8_t *dst,
                  uint32_t bw, uint32_t bh, INT dst_pitch, size_t src_stride) {
        std::lock_guard<std::mutex> dispatchLk(m_dispatchMtx);
        ensureStarted();

        const uint32_t totalSlices = kWorkers + 1u;
        const uint32_t baseRows = bh / totalSlices;
        const uint32_t remRows  = bh % totalSlices;

        uint32_t cur = 0u;
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_srcFmt    = src_fmt;
            m_dstFmt    = dst_fmt;
            m_src       = src;
            m_dst       = dst;
            m_bw        = bw;
            m_dstPitch  = dst_pitch;
            m_srcStride = src_stride;
            for (uint32_t i = 0; i < kWorkers; ++i) {
                uint32_t rows = baseRows + (i < remRows ? 1u : 0u);
                m_sliceBegin[i] = cur;
                m_sliceEnd[i]   = cur + rows;
                cur += rows;
            }
            m_remaining = kWorkers;
            m_generation++;
        }
        m_cvWork.notify_all();

        /* T1 executes the final slice concurrently with the 3 workers. */
        if (cur < bh) {
            bc_transcode_rows_etc2(src_fmt, dst_fmt, src, dst, bw, cur, bh, dst_pitch, src_stride);
        }

        std::unique_lock<std::mutex> lk(m_mtx);
        m_cvDone.wait(lk, [this]() { return m_remaining == 0u; });
    }

private:
    std::mutex              m_dispatchMtx;
    std::mutex              m_mtx;
    std::condition_variable m_cvWork;
    std::condition_variable m_cvDone;
    std::vector<std::thread> m_threads;
    bool                    m_started = false;
    bool                    m_stop = false;
    uint64_t                m_generation = 0u;
    uint32_t                m_remaining = 0u;
    uint32_t                m_sliceBegin[kWorkers] = {};
    uint32_t                m_sliceEnd[kWorkers] = {};
    D3DFORMAT               m_srcFmt = D3DFMT_UNKNOWN;
    D3DFORMAT               m_dstFmt = D3DFMT_UNKNOWN;
    const uint8_t          *m_src = nullptr;
    uint8_t                *m_dst = nullptr;
    uint32_t                m_bw = 0u;
    INT                     m_dstPitch = 0;
    size_t                  m_srcStride = 0u;

    void ensureStarted() {
        if (m_started) return;
        m_started = true;
        m_threads.reserve(kWorkers);
        for (uint32_t i = 0; i < kWorkers; ++i) {
            m_threads.emplace_back([this, i]() { workerLoop(i); });
        }
    }

    void workerLoop(uint32_t idx) {
#ifdef __ANDROID__
        setpriority(PRIO_PROCESS, 0, 2);
#endif
        uint64_t lastGen = 0u;
        while (true) {
            uint32_t b0 = 0u, b1 = 0u, bw = 0u;
            D3DFORMAT sf = D3DFMT_UNKNOWN, df = D3DFMT_UNKNOWN;
            const uint8_t *src = nullptr;
            uint8_t *dst = nullptr;
            INT dp = 0;
            size_t ss = 0u;
            {
                std::unique_lock<std::mutex> lk(m_mtx);
                m_cvWork.wait(lk, [this, lastGen]() { return m_stop || m_generation != lastGen; });
                if (m_stop) return;
                lastGen = m_generation;
                b0 = m_sliceBegin[idx];
                b1 = m_sliceEnd[idx];
                sf = m_srcFmt;
                df = m_dstFmt;
                src = m_src;
                dst = m_dst;
                bw = m_bw;
                dp = m_dstPitch;
                ss = m_srcStride;
            }
            if (b0 < b1) {
                bc_transcode_rows_etc2(sf, df, src, dst, bw, b0, b1, dp, ss);
            }
            {
                std::lock_guard<std::mutex> lk(m_mtx);
                if (m_remaining > 0u && --m_remaining == 0u) {
                    m_cvDone.notify_one();
                }
            }
        }
    }
};

static BcTranscodePool &bc_transcode_pool() {
    static BcTranscodePool s_pool;
    return s_pool;
}

static void bc_transcode_to_etc2(D3DFORMAT src_fmt, D3DFORMAT dst_fmt,
                                 const uint8_t *src, uint8_t *dst,
                                 uint32_t w, uint32_t h, INT dst_pitch, uint32_t src_pitch = 0) {
    if (!src || !dst || !w || !h || dst_pitch <= 0) return;
    uint32_t bw = (w + 3u) / 4u;
    uint32_t bh = (h + 3u) / 4u;
    bool is_bc1 = (src_fmt == D3DFMT_DXT1);
    bool is_bc4 = (src_fmt == (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1'));
    size_t src_bsz = (is_bc1 || is_bc4) ? 8u : 16u;
    size_t src_stride = (src_pitch >= bw * src_bsz) ? (size_t)src_pitch : ((size_t)bw * src_bsz);

    /* Parallelize textures >= 256x256 (4096 blocks) across 4 threads (3 workers + T1). */
    if ((uint64_t)bw * (uint64_t)bh >= 4096ull && bh >= 8u) {
        bc_transcode_pool().dispatch(src_fmt, dst_fmt, src, dst, bw, bh, dst_pitch, src_stride);
    } else {
        bc_transcode_rows_etc2(src_fmt, dst_fmt, src, dst, bw, 0u, bh, dst_pitch, src_stride);
    }
}

/* A locked resource lives in host memory, which the guest cannot address. It writes to a copy in guest memory, and
 * Unlock() carries the copy over. The functions below need g_shadow_lock unless they take it themselves. */
static uint32_t alloc_guest_copy(size_t size) {
    const uint32_t copy = gmalloc((uint32_t)(size ? size : 16u) + 16u);
    if (!copy) rt_fatal("[d3d9] out of guest memory for a %zu-byte lock", size);
    return copy;
}

/* Subresources with an upload callback keep one copy for all their locks: the game writes to it after Unlock() too. */
static uint32_t lasting_guest_copy(void *obj, uint32_t sub, const void *hostbits, size_t size,
                                   std::function<void(const uint8_t *)> upload) {
    Persist &entry = g_persist[{obj, sub}];
    if (entry.guest && entry.size == size) return entry.guest;
    if (entry.guest) gfree(entry.guest);
    entry = Persist{alloc_guest_copy(size), size, std::move(upload)};
    if (size && hostbits) memcpy(MEM + entry.guest, hostbits, size);
    return entry.guest;
}

uint32_t shadow_begin(void *obj, uint32_t sub, void *hostbits, size_t size, DWORD flags,
                      std::function<void(const uint8_t *)> upload = nullptr,
                      D3DFORMAT bc_fmt = D3DFMT_UNKNOWN, D3DFORMAT host_fmt = D3DFMT_UNKNOWN,
                      uint32_t bc_w = 0, uint32_t bc_h = 0, INT bc_dst_pitch = 0) {
    const bool transcoded = bc_fmt != D3DFMT_UNKNOWN;  /* the host texture has another format */
    const bool lasting = upload != nullptr && !transcoded;
    std::lock_guard<std::mutex> lock(g_shadow_lock);
    uint32_t copy;
    if (lasting) {
        copy = lasting_guest_copy(obj, sub, hostbits, size, std::move(upload));
    } else {
        copy = alloc_guest_copy(size);
        if (transcoded) {
            memset(MEM + copy, 0, size);
        } else if (size && hostbits && !(flags & D3DLOCK_DISCARD)) {
            memcpy(MEM + copy, hostbits, size);
        }
    }
    g_shadows[{obj, sub}].push_back(Shadow{copy, hostbits, size, flags, lasting, current_tid_u64(),
                                           bc_fmt, host_fmt, bc_w, bc_h, bc_dst_pitch});
    return copy;
}

/* Ends the lock this thread began last or, if it has none, the last one of any thread. */
static bool take_shadow(void *obj, uint32_t sub, Shadow &taken) {
    std::lock_guard<std::mutex> lock(g_shadow_lock);
    const auto entry = g_shadows.find({obj, sub});
    if (entry == g_shadows.end()) return false;
    std::vector<Shadow> &open = entry->second;
    if (open.empty()) return false;
    const uint64_t self = current_tid_u64();
    const auto mine = std::find_if(open.rbegin(), open.rend(), [self](const Shadow &s) { return s.tid == self; });
    const auto which = mine == open.rend() ? open.end() - 1 : mine.base() - 1;
    taken = *which;
    open.erase(which);
    if (open.empty()) g_shadows.erase(entry);
    return true;
}

/* Pending 2D batch [start, end) at Unlock; the default means unknown. */
struct UiBatch {
    uint32_t start = UINT32_MAX;
    uint32_t end   = UINT32_MAX;
};

/* Sets *ui_full (guest mirror) instead of copying when a 2D batcher lock cannot be uploaded as a range;
 * the caller then uploads the whole buffer. */
bool shadow_end(void *obj, uint32_t sub, size_t *copied = nullptr, UiBatch ui = {},
                uint32_t *ui_full = nullptr) {
    Shadow s{};
    if (!take_shadow(obj, sub, s)) return false;
    if (s.ui_from != UINT32_MAX && s.size && s.host) {
        /* A start below ui_from means the batcher rewound while the buffer was locked. */
        if (ui.start >= s.ui_from && ui.end >= ui.start && ui.end <= s.size) {
            const size_t n = ui.end - s.ui_from;
            if (n) memcpy((uint8_t *)s.host + s.ui_from, MEM + s.guest + s.ui_from, n);
            if (copied) *copied = n;
        } else if (ui_full) {
            *ui_full = s.guest;
        }
        return true;
    }
    if (s.size && s.host && !(s.flags & D3DLOCK_READONLY)) {
        if (s.bc_fmt != D3DFMT_UNKNOWN) {
            if (d3d9_is_etc2_format(s.host_fmt)) {
                bc_transcode_to_etc2(s.bc_fmt, s.host_fmt, MEM + s.guest, (uint8_t *)s.host,
                                     s.bc_w, s.bc_h, s.bc_dst_pitch);
            } else {
                bc_decode_to_argb8888(s.bc_fmt, MEM + s.guest, (uint8_t *)s.host,
                                      s.bc_w, s.bc_h, s.bc_dst_pitch);
            }
        } else {
            memcpy(s.host, MEM + s.guest, s.size);
            if (copied) *copied = s.size;
        }
    }
    if (!s.persist) gfree(s.guest);
    return true;
}

uint32_t buffer_shadow(void *obj, uint32_t total, uint32_t off, void *hostbits, uint32_t copy_off,
                       uint32_t copy_size, DWORD flags, bool is_dynamic, uint32_t ui_from) {
    std::lock_guard<std::mutex> lock(g_shadow_lock);
    /* One copy of the whole buffer, so that a lock always returns the same guest address. */
    BufMirror &mirror = g_bufmirror[obj];
    if (!mirror.guest || mirror.total != total) {
        if (mirror.guest) gfree(mirror.guest);
        mirror = BufMirror{alloc_guest_copy(total), total, is_dynamic};
        memset(MEM + mirror.guest, 0, total);
        const bool keep_contents = !is_dynamic && !(flags & D3DLOCK_DISCARD);
        if (keep_contents && copy_size && hostbits) memcpy(MEM + mirror.guest + copy_off, hostbits, copy_size);
    }
    Shadow locked{mirror.guest + copy_off, hostbits, copy_size, flags, true, current_tid_u64()};
    locked.ui_from = ui_from;
    g_shadows[{obj, 0u}].push_back(locked);
    mirror.ui_live = ui_from != UINT32_MAX;
    return mirror.guest + off;
}

/* Bytes per 4x4 block of a compressed format, ETC2 and EAC of the host included. 0 for all other formats. */
static uint32_t block_bytes(D3DFORMAT f) {
    if (f == FF13_FMT_ETC2_RGB8A1 || f == FF13_FMT_EAC_R11) return 8u;
    if (d3d9_is_etc2_format(f)) return 16u;
    switch ((uint32_t)f) {
    case D3DFMT_DXT1:
    case MAKEFOURCC('A', 'T', 'I', '1'):
        return 8u;
    case D3DFMT_DXT2: case D3DFMT_DXT3: case D3DFMT_DXT4: case D3DFMT_DXT5:
    case MAKEFOURCC('A', 'T', 'I', '2'):
        return 16u;
    }
    return 0u;
}

/* DXT and ATI formats, which the game may ask for on a GPU without them. */
bool is_block_format(D3DFORMAT f) {
    return block_bytes(f) && !d3d9_is_etc2_format(f);
}

/* Bytes per pixel of an uncompressed format. Those not listed have 4. */
static uint32_t pixel_bytes(D3DFORMAT f) {
    static const struct { uint32_t bytes; D3DFORMAT formats[14]; } k_sizes[] = {
        {1u,  {D3DFMT_A8, D3DFMT_L8, D3DFMT_P8, D3DFMT_A4L4, D3DFMT_R3G3B2}},
        {2u,  {D3DFMT_R5G6B5, D3DFMT_X1R5G5B5, D3DFMT_A1R5G5B5, D3DFMT_A4R4G4B4, D3DFMT_X4R4G4B4, D3DFMT_A8R3G3B2,
               D3DFMT_A8L8, D3DFMT_L16, D3DFMT_R16F, D3DFMT_V8U8, D3DFMT_L6V5U5, D3DFMT_D16, D3DFMT_D16_LOCKABLE}},
        {3u,  {D3DFMT_R8G8B8}},
        {8u,  {D3DFMT_A16B16G16R16, D3DFMT_A16B16G16R16F, D3DFMT_Q16W16V16U16, D3DFMT_G32R32F}},
        {16u, {D3DFMT_A32B32G32R32F}},
    };
    if (f != D3DFMT_UNKNOWN) {
        for (const auto &size : k_sizes)
            if (std::find(std::begin(size.formats), std::end(size.formats), f) != std::end(size.formats)) return size.bytes;
    }
    return 4u;
}

/* How many bytes a locked rectangle spans: full pitches, except for the last row. */
size_t rect_bytes(const D3DSURFACE_DESC &desc, const RECT *rect, INT pitch) {
    size_t columns = rect ? (uint32_t)(rect->right - rect->left) : desc.Width;
    size_t rows = rect ? (uint32_t)(rect->bottom - rect->top) : desc.Height;
    size_t unit = block_bytes(desc.Format);
    if (unit) {
        columns = (columns + 3u) / 4u;
        rows = (rows + 3u) / 4u;
    } else {
        unit = pixel_bytes(desc.Format);
    }
    if (!rows || pitch <= 0) return 0u;
    return (rows - 1u) * (size_t)pitch + std::min(columns * unit, (size_t)pitch);
}

void lock_rect_common(void *obj, uint32_t sub, const D3DSURFACE_DESC &desc, HRESULT hr,
                      const D3DLOCKED_RECT &lr, const RECT *r, DWORD flags, uint32_t out_va,
                      std::function<void(const uint8_t *)> upload = nullptr) {
    if (FAILED(hr) || !lr.pBits) {
        if (out_va) { M32(out_va + 0u) = 0u; M32(out_va + 4u) = 0u; }
        return;
    }
    if (desc.Pool == D3DPOOL_MANAGED) {
        std::lock_guard<std::mutex> lock(g_shadow_lock);
        g_managed_tex_locks++;
        if (!g_managed_locked_subs.insert({obj, sub}).second) {
            g_managed_tex_relocks++;
        }
    }
    BcEmulInfo bc = bc_emul_get(obj);
    if (bc.bc_fmt != D3DFMT_UNKNOWN) {
        uint32_t w = r ? (uint32_t)(r->right - r->left) : desc.Width;
        uint32_t h = r ? (uint32_t)(r->bottom - r->top) : desc.Height;
        uint32_t bw = (w + 3u) / 4u;
        uint32_t bh = (h + 3u) / 4u;
        bool b8 = (bc.bc_fmt == D3DFMT_DXT1 || bc.bc_fmt == (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1'));
        uint32_t gpitch = bw * (b8 ? 8u : 16u);
        size_t bytes = (size_t)gpitch * (size_t)bh;
        uint32_t g = shadow_begin(obj, sub, lr.pBits, bytes, flags, nullptr,
                                  bc.bc_fmt, bc.host_fmt, w, h, lr.Pitch);
        if (out_va) {
            M32(out_va + 0u) = gpitch;
            M32(out_va + 4u) = g;
        }
        return;
    }
    if (desc.Pool != D3DPOOL_SYSTEMMEM || r) upload = nullptr;
    size_t bytes = rect_bytes(desc, r, lr.Pitch);
    uint32_t g = shadow_begin(obj, sub, lr.pBits, bytes, flags, std::move(upload));
    if (out_va) {
        M32(out_va + 0u) = (uint32_t)lr.Pitch;
        M32(out_va + 4u) = g;
    }
}

/* The same for volumes, whose slices are always copied whole. */
void lock_box_common(void *obj, uint32_t sub, const D3DVOLUME_DESC &desc, HRESULT hr,
                     const D3DLOCKED_BOX &lb, const D3DBOX *box, DWORD flags, uint32_t out_va) {
    uint32_t result[3] = {};  /* D3DLOCKED_BOX: row pitch, slice pitch, address */
    if (SUCCEEDED(hr) && lb.pBits) {
        const size_t slices = box ? box->Back - box->Front : desc.Depth;
        result[0] = (uint32_t)lb.RowPitch;
        result[1] = (uint32_t)lb.SlicePitch;
        result[2] = shadow_begin(obj, sub, lb.pBits, slices * (size_t)lb.SlicePitch, flags);
    }
    if (out_va) memcpy(MEM + out_va, result, sizeof(result));
}
} // namespace

bool d3d9_is_etc2_format(D3DFORMAT fmt) {
    switch ((uint32_t)fmt) {
    case (uint32_t)FF13_FMT_ETC2_RGB8A1:
    case (uint32_t)FF13_FMT_ETC2_RGBA8:
    case (uint32_t)FF13_FMT_EAC_R11:
    case (uint32_t)FF13_FMT_EAC_RG11:
        return true;
    default:
        return false;
    }
}

void d3d9_note_managed_surface_lock(void *obj, uint32_t sub, uint32_t lock_us) {
    if (!obj) return;
    std::lock_guard<std::mutex> lock(g_shadow_lock);
    g_managed_tex_locks++;
    if (!g_managed_locked_subs.insert({obj, sub}).second) {
        g_managed_tex_relocks++;
        g_managed_relock_us += lock_us;
        if (lock_us > g_managed_relock_max_us) g_managed_relock_max_us = lock_us;
    }
}

void d3d9_bc_transcode_to_etc2(D3DFORMAT src_bc_fmt, D3DFORMAT dst_etc_fmt,
                               const uint8_t *src, uint8_t *dst,
                               uint32_t w, uint32_t h, INT dst_pitch, uint32_t src_pitch) {
    bc_transcode_to_etc2(src_bc_fmt, dst_etc_fmt, src, dst, w, h, dst_pitch, src_pitch);
}

void d3d9_bc_decode_to_argb8888(D3DFORMAT fmt, const uint8_t *src, uint8_t *dst,
                                uint32_t w, uint32_t h, INT dst_pitch, uint32_t src_pitch) {
    bc_decode_to_argb8888(fmt, src, dst, w, h, dst_pitch, src_pitch);
}

/* Uploads what the game wrote to the lasting copies of `obj` outside of a lock. */
static void shadow_flush(void *obj) {
    struct Upload {
        uint32_t copy;
        std::function<void(const uint8_t *)> send;
    };
    std::vector<Upload> uploads;
    std::unique_lock<std::mutex> lock(g_shadow_lock);
    for (auto entry = g_persist.lower_bound({obj, 0u}); entry != g_persist.end(); ++entry) {
        const auto &[part, copy] = *entry;
        if (part.first != obj) break;
        if (!g_shadows.contains(part)) uploads.push_back({copy.guest, copy.upload});
    }
    lock.unlock();  /* an upload locks the host resource */
    for (const Upload &upload : uploads) upload.send(MEM + upload.copy);
}

/* Frees everything kept for a resource that is about to be destroyed. */
static void shadow_forget(void *obj) {
    const std::pair<void *, uint32_t> first{obj, 0u}, last{obj, UINT32_MAX};
    std::lock_guard<std::mutex> lock(g_shadow_lock);
    if (const auto mirror = g_bufmirror.extract(obj); mirror && mirror.mapped().guest) gfree(mirror.mapped().guest);
    const auto begin = g_persist.lower_bound(first), end = g_persist.upper_bound(last);
    for (auto entry = begin; entry != end; ++entry) gfree(entry->second.guest);
    g_persist.erase(begin, end);
    g_managed_locked_subs.erase(g_managed_locked_subs.lower_bound(first), g_managed_locked_subs.upper_bound(last));
    g_bc_emul.erase(obj);
}

static void shadow_get_stats(uint32_t *persist_cnt, uint32_t *bufm_cnt, uint32_t *bc_cnt,
                             uint64_t *managed_locks, uint64_t *managed_relocks,
                             uint64_t *relock_us, uint32_t *relock_max_us) {
    std::lock_guard<std::mutex> lock(g_shadow_lock);
    if (persist_cnt)     *persist_cnt     = (uint32_t)g_persist.size();
    if (bufm_cnt)        *bufm_cnt        = (uint32_t)g_bufmirror.size();
    if (bc_cnt)          *bc_cnt          = (uint32_t)g_bc_emul.size();
    if (managed_locks)   *managed_locks   = g_managed_tex_locks;
    if (managed_relocks) *managed_relocks = g_managed_tex_relocks;
    if (relock_us)       *relock_us       = g_managed_relock_us;
    if (relock_max_us)   *relock_max_us   = g_managed_relock_max_us;
}

/* LockRect() and LockBox() differ between the interfaces only in how one part of the resource is named. A Part says
 * that: how many guest arguments name it, its key among the shadows, and the host calls. */
template <class T> struct Part;

struct RectPart { using Desc = D3DSURFACE_DESC; using Locked = D3DLOCKED_RECT; using Area = RECT; };
struct BoxPart  { using Desc = D3DVOLUME_DESC;  using Locked = D3DLOCKED_BOX;  using Area = D3DBOX; };

template <> struct Part<IDirect3DSurface9> : RectPart {
    static constexpr int names = 0;
    IDirect3DSurface9 *host;
    Part(IDirect3DSurface9 *h, CPU *) : host(h) {}
    uint32_t key() const { return 0u; }
    void describe(Desc *d) const { host->GetDesc(d); }
    HRESULT lock(Locked *l, const Area *a, DWORD flags) const { return host->LockRect(l, a, flags); }
    HRESULT unlock() const { return host->UnlockRect(); }
};
template <> struct Part<IDirect3DTexture9> : RectPart {
    static constexpr int names = 1;
    IDirect3DTexture9 *host;
    UINT level;
    Part(IDirect3DTexture9 *h, CPU *c) : host(h), level(ARG(1)) {}
    uint32_t key() const { return level; }
    void describe(Desc *d) const { host->GetLevelDesc(level, d); }
    HRESULT lock(Locked *l, const Area *a, DWORD flags) const { return host->LockRect(level, l, a, flags); }
    HRESULT unlock() const { return host->UnlockRect(level); }
};
template <> struct Part<IDirect3DCubeTexture9> : RectPart {
    static constexpr int names = 2;
    IDirect3DCubeTexture9 *host;
    D3DCUBEMAP_FACES face;
    UINT level;
    Part(IDirect3DCubeTexture9 *h, CPU *c) : host(h), face((D3DCUBEMAP_FACES)ARG(1)), level(ARG(2)) {}
    uint32_t key() const { return (uint32_t)face << 16 | level; }
    void describe(Desc *d) const { host->GetLevelDesc(level, d); }
    HRESULT lock(Locked *l, const Area *a, DWORD flags) const { return host->LockRect(face, level, l, a, flags); }
    HRESULT unlock() const { return host->UnlockRect(face, level); }
};
template <> struct Part<IDirect3DVolume9> : BoxPart {
    static constexpr int names = 0;
    IDirect3DVolume9 *host;
    Part(IDirect3DVolume9 *h, CPU *) : host(h) {}
    uint32_t key() const { return 0u; }
    void describe(Desc *d) const { host->GetDesc(d); }
    HRESULT lock(Locked *l, const Area *a, DWORD flags) const { return host->LockBox(l, a, flags); }
    HRESULT unlock() const { return host->UnlockBox(); }
};
template <> struct Part<IDirect3DVolumeTexture9> : BoxPart {
    static constexpr int names = 1;
    IDirect3DVolumeTexture9 *host;
    UINT level;
    Part(IDirect3DVolumeTexture9 *h, CPU *c) : host(h), level(ARG(1)) {}
    uint32_t key() const { return level; }
    void describe(Desc *d) const { host->GetLevelDesc(level, d); }
    HRESULT lock(Locked *l, const Area *a, DWORD flags) const { return host->LockBox(level, l, a, flags); }
    HRESULT unlock() const { return host->UnlockBox(level); }
};

/* Guest arguments: this, the names, then where the result goes, the area, and the flags. */
template <class T> static void lock_part(CPU *c) {
    using P = Part<T>;
    constexpr int args = P::names + 4;
    T *host = (T *)com_host_fast(ARG(0));
    if (!host) RET(D3DERR_INVALIDCALL, args);
    const P part(host, c);
    const uint32_t out_va = ARG(P::names + 1);
    const auto *area = (const typename P::Area *)GHOST_PTR(ARG(P::names + 2));
    DWORD flags = ARG(P::names + 3);

    typename P::Desc desc{};
    typename P::Locked locked{};
    part.describe(&desc);
    HRESULT hr;
    if constexpr (std::is_same_v<T, IDirect3DSurface9> || std::is_same_v<T, IDirect3DTexture9>) {
#ifdef DXVK_NATIVE
        /* A plain lock of a whole dynamic texture would wait for the GPU. */
        constexpr DWORD k_no_discard = D3DLOCK_READONLY | D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE;
        const bool dynamic = desc.Pool == D3DPOOL_DEFAULT && (desc.Usage & D3DUSAGE_DYNAMIC);
        if (dynamic && !area && !(flags & k_no_discard)) flags |= D3DLOCK_DISCARD;
#endif
        hr = part.lock(&locked, area, flags);
        const size_t whole = rect_bytes(desc, nullptr, locked.Pitch);
        lock_rect_common(host, part.key(), desc, hr, locked, area, flags, out_va, [part, whole](const uint8_t *copy) {
            D3DLOCKED_RECT target{};
            if (FAILED(part.lock(&target, nullptr, 0)) || !target.pBits || !whole) return;
            memcpy(target.pBits, copy, whole);
            part.unlock();
        });
    } else {
        hr = part.lock(&locked, area, flags);
        if constexpr (std::is_base_of_v<RectPart, P>) {
            lock_rect_common(host, part.key(), desc, hr, locked, area, flags, out_va);
        } else {
            lock_box_common(host, part.key(), desc, hr, locked, area, flags, out_va);
        }
    }
    RET((uint32_t)hr, args);
}

template <class T> static void unlock_part(CPU *c) {
    constexpr int args = Part<T>::names + 1;
    T *host = (T *)com_host_fast(ARG(0));
    if (!host) RET(D3DERR_INVALIDCALL, args);
    const Part<T> part(host, c);
    shadow_end(host, part.key());
    RET((uint32_t)part.unlock(), args);
}

void B_IDirect3DSurface9_LockRect(CPU *c)         { lock_part<IDirect3DSurface9>(c); }
void B_IDirect3DSurface9_UnlockRect(CPU *c)       { unlock_part<IDirect3DSurface9>(c); }
void B_IDirect3DTexture9_LockRect(CPU *c)         { lock_part<IDirect3DTexture9>(c); }
void B_IDirect3DTexture9_UnlockRect(CPU *c)       { unlock_part<IDirect3DTexture9>(c); }
void B_IDirect3DCubeTexture9_LockRect(CPU *c)     { lock_part<IDirect3DCubeTexture9>(c); }
void B_IDirect3DCubeTexture9_UnlockRect(CPU *c)   { unlock_part<IDirect3DCubeTexture9>(c); }
void B_IDirect3DVolumeTexture9_LockBox(CPU *c)    { lock_part<IDirect3DVolumeTexture9>(c); }
void B_IDirect3DVolumeTexture9_UnlockBox(CPU *c)  { unlock_part<IDirect3DVolumeTexture9>(c); }
void B_IDirect3DVolume9_LockBox(CPU *c)           { lock_part<IDirect3DVolume9>(c); }
void B_IDirect3DVolume9_UnlockBox(CPU *c)         { unlock_part<IDirect3DVolume9>(c); }

#ifdef DXVK_NATIVE
/* Partial write locks on buffers up to this size may be upgraded to a full-buffer DISCARD. */
constexpr UINT kSmallDynLimit = 262144u;

/* Per-driver-path VB/IB policy (ff13::BufferLockPolicy in ff13_gpu_profile.h, FF13_BUF_POLICY):
 * 0 direct = Beta 14, 1 split = Beta 15-17, 2 hybrid = Beta 14 placement + Beta 15 partial upgrade. */
static int buffer_lock_policy(void) {
    static int s_policy = -1;
    if (s_policy < 0) {
        int v = 0;
#ifdef __ANDROID__
        v = ff13_dxvk_get_buffer_lock_policy();
#endif
        s_policy = (v >= 0 && v <= 2) ? v : 0;
    }
    return s_policy;
}

static void place_guest_buffer(UINT length, DWORD &usage, D3DPOOL &pool) {
    const bool managedOrHw = pool == D3DPOOL_MANAGED ||
                             (pool == D3DPOOL_DEFAULT && !(usage & D3DUSAGE_SOFTWAREPROCESSING));
    if (buffer_lock_policy() == 1) {
        /* Split: large non-dynamic buffers use DXVK BUFFER map mode (staging copy per lock). */
        if (usage & D3DUSAGE_DYNAMIC) {
            pool = D3DPOOL_DEFAULT;
            usage |= D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY;
        } else if (managedOrHw) {
            pool = D3DPOOL_DEFAULT;
            if (length <= kSmallDynLimit) usage |= D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY;
            else                          usage &= ~(D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY);
        }
        return;
    }
    /* Direct / hybrid: every buffer stays DIRECT-mapped, so whole-buffer locks (FF13's 358,400-byte
     * 2D/HUD vertex buffer before each 2D element) rename a slice instead of copy + render-pass split. */
    if (managedOrHw) {
        pool = D3DPOOL_DEFAULT;
        usage |= D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY;
    }
}
#endif

void B_IDirect3DDevice9_CreateVertexBuffer(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    d3d9_note_dev_method(26u, "CreateVertexBuffer");
    if (!d) { RET((uint32_t)D3DERR_INVALIDCALL, 7); }
    UINT length = ARG(1);
    DWORD usage = ARG(2);
    DWORD fvf   = ARG(3);
    D3DPOOL pool = (D3DPOOL)ARG(4);
    uint32_t out_va = ARG(5);
#ifdef DXVK_NATIVE
    place_guest_buffer(length, usage, pool);
#endif
    IDirect3DVertexBuffer9 *vb = nullptr;
    HRESULT hr = d->CreateVertexBuffer(length, usage, fvf, pool, &vb, nullptr);
    if (SUCCEEDED(hr) && vb) {
        std::lock_guard<std::mutex> lock(g_shadow_lock);
        g_bufmirror[vb] = BufMirror{0u, length, (usage & D3DUSAGE_DYNAMIC) != 0u};
    }
    if (out_va) M32(out_va) = (SUCCEEDED(hr) && vb) ? d3d9_wrap(vb, IFACE_IDirect3DVertexBuffer9) : 0u;
    RET((uint32_t)hr, 7);
}

void B_IDirect3DDevice9_CreateIndexBuffer(CPU *c) {
    auto *d = (IDirect3DDevice9 *)com_host(ARG(0));
    d3d9_note_dev_method(27u, "CreateIndexBuffer");
    if (!d) { RET((uint32_t)D3DERR_INVALIDCALL, 7); }
    UINT length = ARG(1);
    DWORD usage = ARG(2);
    D3DFORMAT fmt = (D3DFORMAT)ARG(3);
    D3DPOOL pool = (D3DPOOL)ARG(4);
    uint32_t out_va = ARG(5);
#ifdef DXVK_NATIVE
    place_guest_buffer(length, usage, pool);
#endif
    IDirect3DIndexBuffer9 *ib = nullptr;
    HRESULT hr = d->CreateIndexBuffer(length, usage, fmt, pool, &ib, nullptr);
    if (SUCCEEDED(hr) && ib) {
        std::lock_guard<std::mutex> lock(g_shadow_lock);
        g_bufmirror[ib] = BufMirror{0u, length, (usage & D3DUSAGE_DYNAMIC) != 0u};
    }
    if (out_va) M32(out_va) = (SUCCEEDED(hr) && ib) ? d3d9_wrap(ib, IFACE_IDirect3DIndexBuffer9) : 0u;
    RET((uint32_t)hr, 7);
}

/* FF13 draws every 2D element (HUD, text, menus) through one batcher that appends 32-byte vertices to a
 * single 358,400-byte vertex buffer. Each element locks the WHOLE buffer with flags 0, writes a few
 * hundred bytes and unlocks, so mirroring the lock costs a 350 KB copy per element (12-50 per frame).
 * Batcher fields, from the lifted code: +0x08 engine vertex buffer (its +0x10 is a proxy of the D3D9 buffer),
 * +0x10 start of the pending batch, +0x14 write end.
 *   Lock:   f_93D150 -> f_75EB70 (returns to 0x93D222 / 0x75EBED), appends at +0x14.
 *   Unlock: f_8E3C30 (returns to 0x8E3C60), then draws exactly [+0x10, +0x14);
 *           f_8FA690 (returns to 0x8FA6BF), closes the batch without drawing.
 *   Rewind: f_8F91E0 sets both offsets to 0; nothing else moves the write end back.
 * So only the bytes appended since Lock are new, and earlier ones are never rewritten before a rewind. */
static bool ui_range_upload_enabled(void) {
    static int s_on = -1;
    if (s_on < 0) {
#ifdef __ANDROID__
        s_on = (buffer_lock_policy() != 1 && ff13_dxvk_get_ui_range_upload()) ? 1 : 0;
#else
        const char *env = getenv("FF13_UI_RANGE");
        s_on = (env && env[0] == '1') ? 1 : 0;
#endif
    }
    return s_on != 0;
}

/* Reads the pending batch of the batcher at guest address self, if it really owns this D3D9 buffer. */
static bool ui_batch_read(uint32_t self, uint32_t vb_g, UiBatch *out) {
    if (!rt_mem_is_valid_ptr(self, 0x20u)) return false;
    const uint32_t evb = M32(self + 0x08u);
    if (!rt_mem_is_valid_ptr(evb, 0x14u)) return false;
    /* Crystal Tools proxy: the D3D9 buffer is at +8 (same layout as com_host() unwraps). */
    const uint32_t proxy = M32(evb + 0x10u);
    if (proxy != vb_g && (!rt_mem_is_valid_ptr(proxy, 0x0Cu) || M32(proxy + 0x08u) != vb_g)) return false;
    out->start = M32(self + 0x10u);
    out->end   = M32(self + 0x14u);
    return true;
}

static bool ui_batch_at_lock(CPU *c, uint32_t total, uint32_t *append_at) {
    const uint32_t ebp = c->r[5];
    if (M32(c->r[4]) != 0x0075EBEDu || !rt_mem_is_valid_ptr(ebp, 8u) || M32(ebp + 4u) != 0x0093D222u)
        return false;
    const uint32_t outer = M32(ebp);
    UiBatch ui;
    if (!rt_mem_is_valid_ptr(outer - 0x30u, 0x34u) || !ui_batch_read(M32(outer - 0x30u), ARG(0), &ui) ||
        ui.start > ui.end || ui.end > total) return false;
    *append_at = (ui.end + 31u) & ~31u; /* same rounding as f_93D150 */
    return true;
}

static bool ui_batch_at_unlock(CPU *c, UiBatch *out) {
    const uint32_t ret = M32(c->r[4]);
    const uint32_t slot = (ret == 0x008E3C60u) ? c->r[5] - 0x0Cu : (ret == 0x008FA6BFu) ? c->r[5] - 0x08u : 0u;
    return slot != 0u && rt_mem_is_valid_ptr(slot, 4u) && ui_batch_read(M32(slot), ARG(0), out);
}

template <class B, class D>
static void buffer_lock_impl(CPU *c) {
    auto *b = (B *)com_host(ARG(0));
    if (!b) { RET((uint32_t)D3DERR_INVALIDCALL, 5); }
    uint32_t off = ARG(1), raw_size = ARG(2), out_va = ARG(3), flags = ARG(4);
    uint32_t size = raw_size;
    uint32_t total = 0;
    bool is_dynamic = false;
    bool ui_live = false;
    {
        std::lock_guard<std::mutex> lock(g_shadow_lock);
        auto it = g_bufmirror.find(b);
        if (it != g_bufmirror.end()) {
            total = it->second.total;
            is_dynamic = it->second.is_dynamic;
            ui_live = it->second.ui_live;
        }
    }
    if (total == 0u) {
        D desc{};
        b->GetDesc(&desc);
        total = desc.Size;
        is_dynamic = (desc.Usage & D3DUSAGE_DYNAMIC) != 0u;
    }
    if (off > total) off = total;
    if (size == 0u || (uint64_t)off + size > total) size = total - off;
    uint32_t lock_off = off;
    uint32_t lock_size = size;
    const bool perf = perf_stats_enabled() != 0;
    uint32_t ui_from = UINT32_MAX;
    if (flags == 0u && off == 0u && size == total && ui_range_upload_enabled() &&
        ui_batch_at_lock(c, total, &ui_from)) {
        if (is_dynamic) {
            /* A rewound (or not yet range-filled) buffer gets a fresh slice; appends go to the current one. */
            if (ui_from == 0u || !ui_live) {
                flags = D3DLOCK_DISCARD;
                ui_from = 0u;
                if (perf) g_perf_ui_discards++;
            } else {
                flags = D3DLOCK_NOOVERWRITE;
            }
        }
        if (perf) g_perf_ui_locks++;
    }
#ifdef DXVK_NATIVE
    /* On DIRECT-mapped buffers, DXVK's LockBuffer(flags==0) cannot enable staging uploads and
     * unconditionally calls WaitForResource() -> Flush() + waitIdle(), draining the GPU mid-frame.
     * Upgrade both full writes and small/medium (<= 256 KiB) partial writes to a race-free
     * full-buffer D3DLOCK_DISCARD backed by g_bufmirror (guest still writes at base_g + off;
     * Unlock copies the complete mirrored buffer into the fresh GPU ring slice).
     * The partial upgrade is part of the split/hybrid policies only; the direct (Beta 14) policy
     * discards whole-buffer writes alone. */
    if (is_dynamic && !(flags & D3DLOCK_READONLY) &&
        !(flags & (D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE))) {
        if (off == 0u && (raw_size == 0u || size == total)) {
            flags |= D3DLOCK_DISCARD;
        } else if (buffer_lock_policy() != 0 && total > 0u && total <= kSmallDynLimit) {
            flags |= D3DLOCK_DISCARD;
            lock_off = 0u;
            lock_size = total;
            if (perf) {
                g_perf_lock_upg++;
                g_perf_lock_upg_extra += (uint64_t)(total - size);
            }
        }
    }
#endif
    void *p = nullptr;
    const uint64_t lock_t0 = perf ? d3d_now_us() : 0ull;
    HRESULT hr = b->Lock(lock_off, lock_size, &p, flags);
    if (perf) {
        const uint64_t lock_t1 = d3d_now_us();
        g_perf_locks++;
        g_perf_lock_us += (lock_t1 > lock_t0) ? (lock_t1 - lock_t0) : 0ull;
        if (!(flags & (D3DLOCK_READONLY | D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE))) g_perf_lock_sync++;
    }
    if (FAILED(hr) || !p) {
        if (out_va) M32(out_va) = 0u;
        RET((uint32_t)hr, 5);
    }
    if (out_va) M32(out_va) = buffer_shadow(b, total, off, p, lock_off, lock_size, flags, is_dynamic, ui_from);
    RET((uint32_t)hr, 5);
}

/* The batch written since Lock is unknown (rewound while locked, or unlocked from somewhere else):
 * move the buffer to a fresh slice and upload the complete mirror, as a normal lock does. Leaves the
 * buffer locked once, like shadow_end(). */
template <class B>
static void ui_batch_upload_all(B *b, uint32_t mirror_g, uint32_t caller, size_t *copied) {
    uint32_t total = 0u;
    bool is_dynamic = false;
    {
        std::lock_guard<std::mutex> lock(g_shadow_lock);
        auto it = g_bufmirror.find(b);
        if (it == g_bufmirror.end()) return;
        total = it->second.total;
        is_dynamic = it->second.is_dynamic;
        it->second.ui_live = false;
    }
    b->Unlock();
    void *p = nullptr;
    const HRESULT hr = b->Lock(0u, 0u, &p, is_dynamic ? D3DLOCK_DISCARD : 0u);
    if (SUCCEEDED(hr) && p) {
        memcpy(p, MEM + mirror_g, total);
        *copied = total;
    }
    g_perf_ui_fallbacks++;
    static std::atomic<uint32_t> s_logged{0};
    if (s_logged.fetch_add(1u, std::memory_order_relaxed) < 8u)
        rt_log("[d3d9] 2D batch range unknown at Unlock (caller 0x%08X): uploaded the whole %u-byte buffer hr=0x%08X",
               caller, total, (uint32_t)hr);
}

/* Widescreen Hor+: the batch f_8E3C30 is about to draw, still in guest memory. */
static void wide_ui_batch(CPU *c) {
    if (M32(c->r[4]) != 0x008E3C60u) return;
    const uint32_t self = M32(c->r[5] - 0x0Cu);
    UiBatch ui;
    if (!ui_batch_read(self, ARG(0), &ui) || ui.end <= ui.start) return;
    const uint32_t bytes = ui.end - ui.start, first = M32(self + 0x1Cu) + ui.start;
    if (M32(self + 0x18u) != FF13_UI_VERTEX_SIZE || M32(self + 0x0Cu) != (uint32_t)D3DPT_TRIANGLELIST ||
        !rt_mem_is_valid_ptr(first, bytes)) return;
    for (int i = 0; i < 4; ++i)
        if (!g_d3d_cache.vs_cf_valid[i]) return;
    (void)rt_wide_ui_batch(&g_d3d_cache.vs_cf[0][0], MEM + first, bytes / FF13_UI_VERTEX_SIZE);
}

template <class B>
static void buffer_unlock_impl(CPU *c) {
    auto *b = (B *)com_host(ARG(0));
    if (!b) { RET((uint32_t)D3DERR_INVALIDCALL, 1); }
    if (std::is_same<B, IDirect3DVertexBuffer9>::value && g_rt_wide.on) wide_ui_batch(c);
    UiBatch ui;
    uint32_t ui_full = 0u;
    if (ui_range_upload_enabled()) (void)ui_batch_at_unlock(c, &ui);
    size_t copied = 0u;
    const bool perf = perf_stats_enabled() != 0;
    const uint64_t t0 = perf ? d3d_now_us() : 0ull;
    shadow_end(b, 0u, &copied, ui, &ui_full);
    if (ui_full != 0u) ui_batch_upload_all(b, ui_full, M32(c->r[4]), &copied);
    if (perf) {
        g_perf_copy_us += d3d_now_us() - t0;
        g_perf_copy_bytes += copied;
    }
    RET((uint32_t)b->Unlock(), 1);
}

void B_IDirect3DVertexBuffer9_Lock(CPU *c)   { buffer_lock_impl<IDirect3DVertexBuffer9, D3DVERTEXBUFFER_DESC>(c); }
void B_IDirect3DVertexBuffer9_Unlock(CPU *c) { buffer_unlock_impl<IDirect3DVertexBuffer9>(c); }
void B_IDirect3DIndexBuffer9_Lock(CPU *c)    { buffer_lock_impl<IDirect3DIndexBuffer9, D3DINDEXBUFFER_DESC>(c); }
void B_IDirect3DIndexBuffer9_Unlock(CPU *c)  { buffer_unlock_impl<IDirect3DIndexBuffer9>(c); }

// GetContainer(REFIID, void **) of a surface or a volume: the texture, swap chain or device it belongs to.
template <class Child>
static void get_container(CPU *c) {
    auto *const self = static_cast<Child *>(com_host(ARG(0)));
    const uint32_t iid_va = ARG(1), result_va = ARG(2);
    if (!self || !iid_va || !result_va) RET(D3DERR_INVALIDCALL, 3);
    GUID wanted;
    memcpy(&wanted, GHOST_PTR(iid_va), sizeof(wanted));
    const int iface = d3d9_iface_from_iid(wanted);
    void *container = nullptr;
    const HRESULT hr = self->GetContainer(wanted, &container);
    M32(result_va) = SUCCEEDED(hr) && iface >= 0 ? d3d9_wrap(container, iface) : 0u;
    RET(hr, 3);
}
void B_IDirect3DSurface9_GetContainer(CPU *c) { get_container<IDirect3DSurface9>(c); }
void B_IDirect3DVolume9_GetContainer(CPU *c)  { get_container<IDirect3DVolume9>(c); }

void B_IDirect3DSurface9_GetDC(CPU *c)     { RET((uint32_t)D3DERR_INVALIDCALL, 2); }
void B_IDirect3DSurface9_ReleaseDC(CPU *c) { RET((uint32_t)D3DERR_INVALIDCALL, 2); }

// ----------------------------------------------------------------- Entry points
static void shim_Direct3DCreate9(CPU *c) {
    static std::once_flag init_once;
    std::call_once(init_once, d3d9_register_vtables);

    uint32_t sdk_ver = ARG(0);
    uint32_t caller = M32(c->r[4]);
    uint32_t n = g_d3d9_create_count.fetch_add(1u, std::memory_order_relaxed) + 1u;

    rt_log("================================================================");
    rt_log("[d3d9] Direct3DCreate9 #%u (SDKVersion=0x%08X) called from 0x%08X", n, sdk_ver, caller);
    rt_log("================================================================");
    rt_diag_flush();

    if (g_rt_cfg.stop_at_d3d9 > 0 && n >= (uint32_t)g_rt_cfg.stop_at_d3d9) {
        rt_log("[M2 EXIT GATE] Reached Direct3DCreate9 #%u cleanly; exiting with code 0.", n);
        rt_diag_flush();
        exit(0);
    }

    rt_affinity_allow_all_cores();
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    rt_affinity_pin_big_cores();
    uint32_t g = d3d9_wrap(d3d, IFACE_IDirect3D9);
    LOG("[d3d9] Direct3DCreate9 #%u -> host=%p guest=0x%08X", n, (void *)d3d, g);
    RET(g, 1);
}

static void shim_D3DPERF_BeginEvent(CPU *c) { RET(0u, 2); }
static void shim_D3DPERF_EndEvent(CPU *c)   { RET(0u, 0); }

static const ShimDef g_d3d9_shims[] = {
    { "d3d9.dll", "Direct3DCreate9",    shim_Direct3DCreate9 },
    { "d3d9.dll", "D3DPERF_BeginEvent", shim_D3DPERF_BeginEvent },
    { "d3d9.dll", "D3DPERF_EndEvent",   shim_D3DPERF_EndEvent },
    { nullptr, nullptr, nullptr }
};

extern "C" void rt_register_d3d9(void) {
    rt_register_shims(g_d3d9_shims);
}
