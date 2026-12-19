/* Out-of-tree persistent VkPipelineCache for ff13-recomp (refs/ stays read-only).
 *
 * Loads serialized Vulkan GPU machine-code pipelines on device creation and saves
 * them atomically (tmp -> rename) whenever shader pre-warming completes or on exit,
 * so Turnip, Adreno Stock, Mali, and Xclipse never recompile 1,400+ pipelines from
 * scratch on subsequent launches.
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

std::mutex              g_pc_mtx;
dxvk::Rc<dxvk::vk::DeviceFn> g_pc_vkd;
VkPipelineCache         g_pc_handle = VK_NULL_HANDLE;
std::string             g_pc_path;
size_t                  g_pc_saved_size = 0;

uint32_t fnv1a_str(const char *s) {
  uint32_t h = 2166136261u;
  if (!s) return h;
  while (*s) {
    h ^= (uint8_t)(*s++);
    h *= 16777619u;
  }
  return h;
}

std::string build_cache_path() {
  const char *dir = std::getenv("FF13_VK_PIPE_CACHE_DIR");
  if (!dir || !dir[0]) dir = std::getenv("DXVK_STATE_CACHE_PATH");
  if (!dir || !dir[0]) return {};

  const char *drv = std::getenv("FF13_GPU_DRIVER_SO");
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
  if (sz < 32 || sz > (128u << 20))
    return;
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
#ifdef __ANDROID__
  __android_log_print(ANDROID_LOG_INFO, "FF13Shader",
    "Saved VkPipelineCache: %.1f KB -> %s", (double)sz / 1024.0, g_pc_path.c_str());
#endif
}

} // namespace

extern "C" void ff13_dxvk_flush_pipeline_cache(void) {
  std::lock_guard<std::mutex> lk(g_pc_mtx);
  save_cache_locked(false);
}

namespace dxvk {

  DxvkPipelineCache::DxvkPipelineCache(
    const Rc<vk::DeviceFn>& vkd)
  : m_vkd(vkd), m_handle(VK_NULL_HANDLE) {
    std::string path = build_cache_path();
    std::vector<uint8_t> initial;

    if (!path.empty()) {
      std::ifstream in(path, std::ios::binary | std::ios::ate);
      if (in) {
        std::streamoff sz = in.tellg();
        if (sz >= 32 && sz <= (128ll << 20)) {
          initial.resize(static_cast<size_t>(sz));
          in.seekg(0, std::ios::beg);
          if (!in.read(reinterpret_cast<char *>(initial.data()), sz)) {
            initial.clear();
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
