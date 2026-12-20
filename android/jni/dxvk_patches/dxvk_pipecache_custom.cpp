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

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace {

struct GpuCacheIdentity {
  bool     valid         = false;
  uint32_t vendorID      = 0;
  uint32_t deviceID      = 0;
  uint32_t driverVersion = 0;
  uint8_t  uuid[VK_UUID_SIZE] = {0};
};

std::mutex                   g_pc_mtx;
GpuCacheIdentity             g_pc_gpu;
dxvk::Rc<dxvk::vk::DeviceFn> g_pc_vkd;
VkPipelineCache              g_pc_handle      = VK_NULL_HANDLE;
std::string                  g_pc_path;
size_t                       g_pc_saved_size  = 0;
bool                         g_pc_loaded_ok   = false;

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
  // Anti-shrink guard: never let FF13's temporary 1x1 D3D9 probe device (empty cache)
  // overwrite a valid warm cache already saved on disk for the same driver UUID.
  // During explicit :precompile (FF13_PRECOMPILE_MODE=1) with force=true, allow saving a
  // newly compiled cache even if smaller (e.g. compact FP16 shaders or changed config).
  const char *preMode = std::getenv("FF13_PRECOMPILE_MODE");
  const bool inPrecompile = (preMode && preMode[0] == '1');
  if (g_pc_loaded_ok && g_pc_saved_size >= 64u && sz < g_pc_saved_size) {
    if (!(inPrecompile && force && sz >= 4096u))
      return;
  }
  if (!force && g_pc_saved_size > 0 && sz <= g_pc_saved_size + 4096u)
    return;

  std::vector<uint8_t> data(sz);
  if (g_pc_vkd->vkGetPipelineCacheData(g_pc_vkd->device(), g_pc_handle, &sz, data.data()) != VK_SUCCESS)
    return;
  if (sz < 32)
    return;

  std::string tmpPath = g_pc_path + ".tmp";
  {
    std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
    if (!out) return;
    out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(sz));
    out.flush();
    if (!out) return;
  }
  if (std::rename(tmpPath.c_str(), g_pc_path.c_str()) != 0) {
    std::remove(tmpPath.c_str());
    return;
  }
  g_pc_saved_size = sz;
  g_pc_loaded_ok  = true;
#ifdef __ANDROID__
  __android_log_print(ANDROID_LOG_INFO, "FF13Shader",
    "Saved VkPipelineCache: %.1f KB -> %s", (double)sz / 1024.0, g_pc_path.c_str());
#endif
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

extern "C" __attribute__((visibility("default"))) void ff13_dxvk_flush_pipeline_cache(void) {
  std::lock_guard<std::mutex> lk(g_pc_mtx);
  save_cache_locked(false);
}

extern "C" __attribute__((visibility("default"))) void ff13_dxvk_force_flush_pipeline_cache(void) {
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
    std::vector<uint8_t> initial;
    bool loadedValid = false;

    GpuCacheIdentity gpuSnap;
    {
      std::lock_guard<std::mutex> lk(g_pc_mtx);
      gpuSnap = g_pc_gpu;
    }

    if (!path.empty()) {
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

    std::lock_guard<std::mutex> lk(g_pc_mtx);
    g_pc_vkd        = m_vkd;
    g_pc_handle     = m_handle;
    g_pc_path       = path;
    g_pc_saved_size = initial.size();
    g_pc_loaded_ok  = loadedValid;
  }


  DxvkPipelineCache::~DxvkPipelineCache() {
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
