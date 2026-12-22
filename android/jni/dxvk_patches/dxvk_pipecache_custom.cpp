/* Out-of-tree persistent VkPipelineCache for ff13-recomp (refs/ stays read-only).
 *
 * Keyed per active GPU driver (FF13_GPU_DRIVER or "system_stock"), strictly validates
 * the Vulkan 1.0 32-byte VkPipelineCacheHeaderVersionOne (vendorID, deviceID, and
 * 16-byte pipelineCacheUUID) BEFORE passing disk blobs to vkCreatePipelineCache so
 * OS OTA updates or custom .zip driver swaps never feed incompatible binary caches to
 * Qualcomm/Mali/Turnip/PowerVR drivers. Also guards against the 1x1 D3D9 probe device
 * overwriting a warm larger cache with an empty 0-byte blob on shutdown.
 */
#include "dxvk_pipecache.h"
#include "ff13_gpu_profile.h"
#include "../util/log/log.h"
#include "../util/util_string.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef __ANDROID__
#include <android/log.h>
#include <sys/resource.h>
#endif

namespace dxvk {
  extern ff13::GpuProfileConfig g_dxvkGpuProfile;
}

namespace {

struct GpuCacheIdentity {
  bool     valid         = false;
  uint32_t vendorID      = 0;
  uint32_t deviceID      = 0;
  uint32_t driverVersion = 0;
  uint8_t  uuid[VK_UUID_SIZE] = {0};
};

std::mutex                   g_pc_mtx;
std::mutex                   g_pc_save_thread_mtx;
std::thread                  g_pc_save_thread;
std::atomic<bool>            g_pc_async_busy{false};
std::atomic<bool>            g_pc_async_force{false};
std::atomic<int64_t>         g_pc_last_async_ms{0};
std::atomic<uint32_t>        g_pc_dirty_compiles{0};
GpuCacheIdentity             g_pc_gpu;
dxvk::Rc<dxvk::vk::DeviceFn> g_pc_vkd;
VkPipelineCache              g_pc_handle      = VK_NULL_HANDLE;
std::string                  g_pc_path;
size_t                       g_pc_saved_size  = 0;
bool                         g_pc_loaded_ok   = false;

int64_t pc_now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
    std::chrono::steady_clock::now().time_since_epoch()).count();
}

void join_async_saver() {
  std::lock_guard<std::mutex> tlk(g_pc_save_thread_mtx);
  if (g_pc_save_thread.joinable()) {
    g_pc_save_thread.join();
  }
}

bool write_blob_to_disk(const std::string &path, const std::vector<uint8_t> &data) {
  if (path.empty() || data.size() < 32u) return false;
  std::string tmpPath = path + ".tmp";
  {
    std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
    out.flush();
    if (!out) return false;
  }
  if (std::rename(tmpPath.c_str(), path.c_str()) != 0) {
    std::remove(tmpPath.c_str());
    return false;
  }
  return true;
}

uint32_t fnv1a_str(const char *s) {
  uint32_t h = 2166136261u;
  if (!s) return h;
  while (*s) {
    h ^= (uint8_t)(*s++);
    h *= 16777619u;
  }
  return h;
}

uint32_t read_u32_le(const uint8_t *p) {
  uint32_t v = 0;
  std::memcpy(&v, p, sizeof(v));
  return v;
}

/* Validate standard Khronos VkPipelineCacheHeaderVersionOne (32 bytes):
 *   [0..3]   headerSize (>= 32)
 *   [4..7]   headerVersion (VK_PIPELINE_CACHE_HEADER_VERSION_ONE == 1)
 *   [8..11]  vendorID
 *   [12..15] deviceID
 *   [16..31] pipelineCacheUUID[16]
 */
bool validate_vk_pipeline_cache_header(const std::vector<uint8_t> &blob, const GpuCacheIdentity &gpu) {
  if (blob.size() < 32u) return false;
  uint32_t hdrSize = read_u32_le(blob.data() + 0);
  uint32_t hdrVer  = read_u32_le(blob.data() + 4);
  if (hdrSize < 32u || hdrSize > blob.size()) return false;
  if (hdrVer != VK_PIPELINE_CACHE_HEADER_VERSION_ONE) return false;
  if (!gpu.valid) return true;
  uint32_t vid = read_u32_le(blob.data() + 8);
  uint32_t did = read_u32_le(blob.data() + 12);
  if (vid != gpu.vendorID || did != gpu.deviceID) return false;
  if (std::memcmp(blob.data() + 16, gpu.uuid, VK_UUID_SIZE) != 0) return false;
  return true;
}

std::string build_cache_path() {
  const char *dir = std::getenv("FF13_VK_PIPE_CACHE_DIR");
  if (!dir || !dir[0]) dir = std::getenv("DXVK_STATE_CACHE_PATH");
  if (!dir || !dir[0]) return {};

  const char *drv = std::getenv("FF13_GPU_DRIVER");
  if (!drv || !drv[0]) drv = std::getenv("FF13_GPU_DRIVER_SO");
  if (!drv || !drv[0]) drv = "system_stock";
  uint32_t h = fnv1a_str(drv);

  char buf[1280];
  std::snprintf(buf, sizeof(buf), "%s/vk_pipeline_cache_%08x.bin", dir, h);
  return std::string(buf);
}

void save_cache_locked(bool force) {
  if (g_pc_vkd == nullptr || g_pc_handle == VK_NULL_HANDLE || g_pc_path.empty())
    return;

  size_t sz = 0;
  if (g_pc_vkd->vkGetPipelineCacheData(g_pc_vkd->device(), g_pc_handle, &sz, nullptr) != VK_SUCCESS)
    return;
  if (sz < 32 || sz > (256u << 20))
    return;
  // Anti-shrink guard: never let FF13's temporary 1x1 D3D9 probe device (empty cache, 0 compiles)
  // overwrite a valid warm cache already saved on disk for the same driver UUID.
  // During explicit :precompile (FF13_PRECOMPILE_MODE=1) with force=true, allow saving a
  // newly compiled cache even if smaller (e.g. compact FP16 shaders or changed config).
  // During gameplay, drivers with a fixed-cap LRU or compacting VkPipelineCache (e.g. ARM Mali)
  // may add newly compiled pipelines without increasing sz by >4 KiB; track g_pc_dirty_compiles
  // so force/exit flushes still persist updated blobs as long as sz is not an empty probe (<50%).
  const char *preMode = std::getenv("FF13_PRECOMPILE_MODE");
  const bool inPrecompile = (preMode && preMode[0] == '1');
  const uint32_t dirty = g_pc_dirty_compiles.load(std::memory_order_acquire);
  if (g_pc_loaded_ok && g_pc_saved_size >= 64u) {
    if (inPrecompile) {
      if (sz < g_pc_saved_size && !(force && sz >= 4096u))
        return;
    } else if (dirty > 0u && force) {
      if (sz < (g_pc_saved_size / 2u) || sz < 4096u)
        return;
    } else if (sz < g_pc_saved_size) {
      return;
    }
  }
  // Skip redundant full-blob disk rewrites when nothing meaningful changed (e.g. FF13's
  // temporary 1x1 D3D9 probe device destroying its VkPipelineCache at startup).
  const bool meaningfulGrowth = (g_pc_saved_size == 0u) || (sz > g_pc_saved_size + 4096u);
  const bool meaningfulDirty  = (!inPrecompile && dirty >= (force ? 1u : 8u) && sz >= 4096u);
  if (!inPrecompile && g_pc_loaded_ok && !meaningfulGrowth && !meaningfulDirty)
    return;
  if (!force && !meaningfulGrowth && !meaningfulDirty)
    return;

  std::vector<uint8_t> data(sz);
  if (g_pc_vkd->vkGetPipelineCacheData(g_pc_vkd->device(), g_pc_handle, &sz, data.data()) != VK_SUCCESS)
    return;
  if (sz < 32)
    return;
  data.resize(sz);

  if (!write_blob_to_disk(g_pc_path, data))
    return;
  g_pc_saved_size = sz;
  g_pc_loaded_ok  = true;
  if (dirty > 0u) {
    uint32_t cur = g_pc_dirty_compiles.load(std::memory_order_relaxed);
    while (cur > 0u && !g_pc_dirty_compiles.compare_exchange_weak(
             cur, cur > dirty ? (cur - dirty) : 0u, std::memory_order_release, std::memory_order_relaxed)) {}
  }
#ifdef __ANDROID__
  __android_log_print(ANDROID_LOG_INFO, "FF13Shader",
    "Saved VkPipelineCache: %.1f KB (dirty=%u) -> %s", (double)sz / 1024.0, dirty, g_pc_path.c_str());
#endif
  dxvk::Logger::info(dxvk::str::format("VkPipelineCache: saved ", (sz / 1024u), " KB (dirty=", dirty, ")"));
}

/* Snapshot VkPipelineCache bytes under g_pc_mtx, then release g_pc_mtx BEFORE writing
 * to storage so neither DxvkCsThread nor state-cache workers ever block on disk I/O. */
void save_cache_async_worker() {
#ifdef __ANDROID__
  setpriority(PRIO_PROCESS, 0, 15);
#endif
  std::vector<uint8_t> data;
  std::string pathCopy;
  size_t sz = 0;
  uint32_t dirtySnap = 0;
  const bool forcedPause = g_pc_async_force.exchange(false, std::memory_order_acq_rel);
  {
    std::lock_guard<std::mutex> lk(g_pc_mtx);
    if (g_pc_vkd == nullptr || g_pc_handle == VK_NULL_HANDLE || g_pc_path.empty()) {
      g_pc_async_busy.store(false, std::memory_order_release);
      return;
    }
    if (g_pc_vkd->vkGetPipelineCacheData(g_pc_vkd->device(), g_pc_handle, &sz, nullptr) != VK_SUCCESS ||
        sz < 32u || sz > (256u << 20)) {
      g_pc_async_busy.store(false, std::memory_order_release);
      return;
    }
    dirtySnap = g_pc_dirty_compiles.load(std::memory_order_acquire);
    if (g_pc_loaded_ok && g_pc_saved_size >= 64u && sz < (g_pc_saved_size / 2u)) {
      g_pc_async_busy.store(false, std::memory_order_release);
      return;
    }
    const bool grewEnough  = (!g_pc_loaded_ok || g_pc_saved_size < 64u || sz > g_pc_saved_size + 131072u);
    const bool dirtyEnough = (dirtySnap >= (forcedPause ? 1u : 64u) && sz >= 4096u);
    if (!grewEnough && !dirtyEnough) {
      g_pc_async_busy.store(false, std::memory_order_release);
      return;
    }
    data.resize(sz);
    if (g_pc_vkd->vkGetPipelineCacheData(g_pc_vkd->device(), g_pc_handle, &sz, data.data()) != VK_SUCCESS ||
        sz < 32u) {
      g_pc_async_busy.store(false, std::memory_order_release);
      return;
    }
    data.resize(sz);
    pathCopy = g_pc_path;
  }

  if (write_blob_to_disk(pathCopy, data)) {
    std::lock_guard<std::mutex> lk(g_pc_mtx);
    if (g_pc_path == pathCopy) {
      g_pc_saved_size = data.size();
      g_pc_loaded_ok  = true;
    }
    if (dirtySnap > 0u) {
      uint32_t cur = g_pc_dirty_compiles.load(std::memory_order_relaxed);
      while (cur > 0u && !g_pc_dirty_compiles.compare_exchange_weak(
               cur, cur > dirtySnap ? (cur - dirtySnap) : 0u, std::memory_order_release, std::memory_order_relaxed)) {}
    }
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "FF13Shader",
      "Async saved VkPipelineCache: %.1f KB (dirty=%u) -> %s", (double)data.size() / 1024.0, dirtySnap, pathCopy.c_str());
#endif
    dxvk::Logger::info(dxvk::str::format("VkPipelineCache: async saved ", (data.size() / 1024u), " KB (dirty=", dirtySnap, ")"));
  }
  g_pc_async_busy.store(false, std::memory_order_release);
}

} // namespace

extern "C" __attribute__((visibility("default"))) void ff13_dxvk_set_active_gpu_identity(
    uint32_t vendorID,
    uint32_t deviceID,
    uint32_t driverVersion,
    const uint8_t *pipelineCacheUUID) {
  std::lock_guard<std::mutex> lk(g_pc_mtx);
  g_pc_gpu.valid         = true;
  g_pc_gpu.vendorID      = vendorID;
  g_pc_gpu.deviceID      = deviceID;
  g_pc_gpu.driverVersion = driverVersion;
  if (pipelineCacheUUID)
    std::memcpy(g_pc_gpu.uuid, pipelineCacheUUID, VK_UUID_SIZE);
  else
    std::memset(g_pc_gpu.uuid, 0, VK_UUID_SIZE);
}

namespace {
void trigger_async_pipeline_cache_flush(bool ignoreCooldown) {
  const int64_t nowMs = pc_now_ms();
  const int64_t prevMs = g_pc_last_async_ms.load(std::memory_order_relaxed);
  /* Mid-gameplay periodic saves run at most once every 3 minutes (180 s) so 145+ MB Mali
   * VkPipelineCache blobs do not allocate transient heap copies and rewrite flash every minute
   * for small compile trickle; onPause (ignoreCooldown=true) and device shutdown always flush. */
  if (!ignoreCooldown && prevMs != 0 && (nowMs - prevMs) < 180000)
    return;
  if (g_pc_async_busy.exchange(true, std::memory_order_acq_rel))
    return;
  if (ignoreCooldown)
    g_pc_async_force.store(true, std::memory_order_release);
  g_pc_last_async_ms.store(nowMs, std::memory_order_relaxed);
  std::lock_guard<std::mutex> tlk(g_pc_save_thread_mtx);
  if (g_pc_save_thread.joinable()) {
    g_pc_save_thread.join();
  }
  g_pc_save_thread = std::thread(save_cache_async_worker);
}
} // namespace

extern "C" __attribute__((visibility("default"))) void ff13_dxvk_notify_pipeline_compiled(void) {
  g_pc_dirty_compiles.fetch_add(1u, std::memory_order_release);
}

extern "C" __attribute__((visibility("default"))) void ff13_dxvk_flush_pipeline_cache(void) {
  const char *preMode = std::getenv("FF13_PRECOMPILE_MODE");
  if (preMode && preMode[0] == '1') {
    join_async_saver();
    std::lock_guard<std::mutex> lk(g_pc_mtx);
    save_cache_locked(false);
    return;
  }
  // Mid-gameplay: non-blocking background flush with 60s cooldown so disk I/O never hitches frames.
  trigger_async_pipeline_cache_flush(false);
}

extern "C" __attribute__((visibility("default"))) void ff13_dxvk_flush_pipeline_cache_async(void) {
  // Lifecycle pause hook (onPause): non-blocking background flush bypassing the 60s gameplay cooldown.
  trigger_async_pipeline_cache_flush(true);
}

extern "C" __attribute__((visibility("default"))) void ff13_dxvk_force_flush_pipeline_cache(void) {
  join_async_saver();
  std::lock_guard<std::mutex> lk(g_pc_mtx);
  save_cache_locked(true);
}

extern "C" __attribute__((visibility("default"))) VkPipelineCache ff13_dxvk_get_pipeline_cache_handle(void) {
  std::lock_guard<std::mutex> lk(g_pc_mtx);
  return g_pc_handle;
}

namespace dxvk {

  DxvkPipelineCache::DxvkPipelineCache(
    const Rc<vk::DeviceFn>& vkd)
  : m_vkd(vkd), m_handle(VK_NULL_HANDLE) {
    std::string path = build_cache_path();
    const char *preMode = std::getenv("FF13_PRECOMPILE_MODE");
    const bool inPrecompile = (preMode && preMode[0] == '1');
    if (g_dxvkGpuProfile.volatilePipelineCache && !inPrecompile) {
      // An empty path disables both the load below and every save hook.
      path.clear();
      Logger::info(str::format("VkPipelineCache: disk persistence off for profile ",
        g_dxvkGpuProfile.name ? g_dxvkGpuProfile.name : "?"));
    }
    std::vector<uint8_t> initial;
    bool loadedValid = false;

    GpuCacheIdentity gpuSnap;
    {
      std::lock_guard<std::mutex> lk(g_pc_mtx);
      gpuSnap = g_pc_gpu;
    }

    const char *resetEnv = std::getenv("FF13_PRECOMPILE_RESET_CACHE");
    const bool skipLoadForCleanPrecompile = (resetEnv && resetEnv[0] == '1');

    if (!path.empty() && !skipLoadForCleanPrecompile) {
      std::ifstream in(path, std::ios::binary | std::ios::ate);
      if (in) {
        std::streamoff sz = in.tellg();
        if (sz >= 32 && sz <= (256ll << 20)) {
          initial.resize(static_cast<size_t>(sz));
          in.seekg(0, std::ios::beg);
          if (!in.read(reinterpret_cast<char *>(initial.data()), sz)) {
            initial.clear();
          } else if (!validate_vk_pipeline_cache_header(initial, gpuSnap)) {
#ifdef __ANDROID__
            __android_log_print(ANDROID_LOG_WARN, "FF13Shader",
              "Discarded stale/mismatched VkPipelineCache (%.1f KB) at %s (driver UUID/vendor changed)",
              (double)initial.size() / 1024.0, path.c_str());
#endif
            initial.clear();
          } else {
            loadedValid = true;
          }
        }
      }
    }

    VkPipelineCacheCreateInfo info{};
    info.sType           = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    info.pNext           = nullptr;
    info.flags           = 0;
    info.initialDataSize = initial.size();
    info.pInitialData    = initial.empty() ? nullptr : initial.data();

    VkResult vr = m_vkd->vkCreatePipelineCache(m_vkd->device(), &info, nullptr, &m_handle);
    if (vr != VK_SUCCESS && !initial.empty()) {
      // Driver rejected stale/corrupt blob: retry with a clean empty cache.
      initial.clear();
      loadedValid          = false;
      info.initialDataSize = 0;
      info.pInitialData    = nullptr;
      vr = m_vkd->vkCreatePipelineCache(m_vkd->device(), &info, nullptr, &m_handle);
    }
    if (vr != VK_SUCCESS)
      throw DxvkError("DxvkPipelineCache: Failed to create cache");

#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "FF13Shader",
      "Loaded VkPipelineCache: %.1f KB from %s",
      (double)initial.size() / 1024.0, path.empty() ? "<memory>" : path.c_str());
#endif
    dxvk::Logger::info(dxvk::str::format("VkPipelineCache: loaded ", (initial.size() / 1024u), " KB (",
      loadedValid ? "warm" : "cold", ")"));

    std::lock_guard<std::mutex> lk(g_pc_mtx);
    g_pc_vkd        = m_vkd;
    g_pc_handle     = m_handle;
    g_pc_path       = path;
    g_pc_saved_size = initial.size();
    g_pc_loaded_ok  = loadedValid;
    g_pc_dirty_compiles.store(0u, std::memory_order_release);
  }


  DxvkPipelineCache::~DxvkPipelineCache() {
    join_async_saver();
    {
      std::lock_guard<std::mutex> lk(g_pc_mtx);
      if (g_pc_handle == m_handle) {
        save_cache_locked(true);
        g_pc_handle = VK_NULL_HANDLE;
        g_pc_vkd    = nullptr;
      }
    }
    m_vkd->vkDestroyPipelineCache(m_vkd->device(), m_handle, nullptr);
  }

}
