/* Out-of-tree patched DxvkDevice for ff13-recomp Android ARM64.
 *
 * Adds a bounded 64-entry LRU cache to DxvkDevice::createFramebuffer() so
 * mobile Vulkan drivers with expensive kernel KGSL allocations inside
 * vkCreateFramebuffer() (measured ~90% of DxvkCsThread on Adreno 618 stock)
 * reuse existing VkFramebuffer objects across FF13's 50+ SetRenderTarget
 * transitions per frame instead of recreating/destroying them every draw.
 *
 * refs/Skyrim_Android stays strictly read-only; android/jni/CMakeLists.txt
 * swaps this translation unit in place of refs/.../dxvk_device.cpp.
 */
#include "dxvk_device.h"
#include "dxvk_gpl_cache.h"
#include "dxvk_instance.h"

#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>
#ifdef __ANDROID__
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace dxvk {


  namespace {
    std::atomic<int32_t> g_dxvkCsThreadTid{0};
    std::mutex           g_activeDevMutex;
    DxvkDevice*          g_activeDxvkDevice = nullptr;
  }

  extern "C" __attribute__((visibility("default"))) int32_t ff13_dxvk_get_cs_thread_tid(void) {
    return g_dxvkCsThreadTid.load(std::memory_order_acquire);
  }

  namespace {

    struct FbCacheKey {
      const DxvkDevice* device;
      const DxvkImageView* depthView;
      VkImageLayout depthLayout;
      const DxvkImageView* colorViews[MaxNumRenderTargets];
      VkImageLayout colorLayouts[MaxNumRenderTargets];

      bool operator==(const FbCacheKey& o) const {
        if (device != o.device || depthView != o.depthView || depthLayout != o.depthLayout)
          return false;
        for (uint32_t i = 0; i < MaxNumRenderTargets; ++i) {
          if (colorViews[i] != o.colorViews[i] || colorLayouts[i] != o.colorLayouts[i])
            return false;
        }
        return true;
      }
    };

    struct FbCacheEntry {
      FbCacheKey key;
      Rc<DxvkFramebuffer> fb;
      uint64_t lastUse;
    };

    constexpr size_t kMaxCachedFramebuffers = 128u;
    std::mutex g_fbCacheMutex;
    std::vector<FbCacheEntry> g_fbCache;
    uint64_t g_fbCacheClock = 0u;

    FbCacheKey makeFbCacheKey(const DxvkDevice* dev, const DxvkRenderTargets& rt) {
      FbCacheKey k{};
      k.device = dev;
      k.depthView = rt.depth.view.ptr();
      k.depthLayout = rt.depth.layout;
      for (uint32_t i = 0; i < MaxNumRenderTargets; ++i) {
        k.colorViews[i] = rt.color[i].view.ptr();
        k.colorLayouts[i] = rt.color[i].layout;
      }
      return k;
    }

    void purgeDeviceFbCache(const DxvkDevice* dev) {
      std::lock_guard<std::mutex> lock(g_fbCacheMutex);
      for (size_t i = 0; i < g_fbCache.size(); ) {
        if (g_fbCache[i].key.device == dev) {
          g_fbCache[i] = std::move(g_fbCache.back());
          g_fbCache.pop_back();
        } else {
          ++i;
        }
      }
    }

    void pruneStaleFbCache(const DxvkDevice* dev) {
      std::lock_guard<std::mutex> lock(g_fbCacheMutex);
      uint64_t now = g_fbCacheClock;
      for (size_t i = 0; i < g_fbCache.size(); ) {
        if (g_fbCache[i].key.device == dev && (now - g_fbCache[i].lastUse) > 4096u) {
          g_fbCache[i] = std::move(g_fbCache.back());
          g_fbCache.pop_back();
        } else {
          ++i;
        }
      }
    }

  } // namespace

  DxvkDevice::DxvkDevice(
    const Rc<DxvkInstance>&         instance,
    const Rc<DxvkAdapter>&          adapter,
    const Rc<vk::DeviceFn>&         vkd,
    const DxvkDeviceExtensions&     extensions,
    const DxvkDeviceFeatures&       features)
  : m_options           (instance->options()),
    m_instance          (instance),
    m_adapter           (adapter),
    m_vkd               (vkd),
    m_extensions        (extensions),
    m_features          (features),
    m_properties        (adapter->devicePropertiesExt()),
    m_perfHints         (getPerfHints()),
    m_objects           (this),
    m_submissionQueue   (this) {
    g_depthClampSupported = features.core.features.depthClamp;
    auto queueFamilies = m_adapter->findQueueFamilies();
    m_queues.graphics = getQueue(queueFamilies.graphics, 0);
    m_queues.transfer = getQueue(queueFamilies.transfer, 0);
    {
      std::lock_guard<std::mutex> lock(g_activeDevMutex);
      g_activeDxvkDevice = this;
    }
  }


  DxvkDevice::~DxvkDevice() {
    {
      std::lock_guard<std::mutex> lock(g_activeDevMutex);
      if (g_activeDxvkDevice == this)
        g_activeDxvkDevice = nullptr;
    }
    purgeDeviceFbCache(this);

    // Wait for all pending Vulkan commands to be
    // executed before we destroy any resources.
    this->waitForIdle();

    // Stop workers explicitly in order to prevent
    // access to structures that are being destroyed.
    m_objects.pipelineManager().stopWorkerThreads();

    // Release cached VK_EXT_graphics_pipeline_library sub-libraries before vkDestroyDevice.
    gplCacheShutdown(m_vkd);
  }


  bool DxvkDevice::isUnifiedMemoryArchitecture() const {
    return m_adapter->isUnifiedMemoryArchitecture();
  }


  VkPipelineStageFlags DxvkDevice::getShaderPipelineStages() const {
    VkPipelineStageFlags result = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                                | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
                                | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;

    if (m_features.core.features.geometryShader)
      result |= VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT;

    if (m_features.core.features.tessellationShader) {
      result |= VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT
             |  VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT;
    }

    return result;
  }


  DxvkDeviceOptions DxvkDevice::options() const {
    DxvkDeviceOptions options;
    options.maxNumDynamicUniformBuffers = m_properties.core.properties.limits.maxDescriptorSetUniformBuffersDynamic;
    options.maxNumDynamicStorageBuffers = m_properties.core.properties.limits.maxDescriptorSetStorageBuffersDynamic;
    return options;
  }


  Rc<DxvkCommandList> DxvkDevice::createCommandList() {
    Rc<DxvkCommandList> cmdList = m_recycledCommandLists.retrieveObject();

    if (cmdList == nullptr)
      cmdList = new DxvkCommandList(this);

    return cmdList;
  }


  Rc<DxvkDescriptorPool> DxvkDevice::createDescriptorPool() {
    Rc<DxvkDescriptorPool> pool = m_recycledDescriptorPools.retrieveObject();

    if (pool == nullptr)
      pool = new DxvkDescriptorPool(m_vkd);

    return pool;
  }


  Rc<DxvkContext> DxvkDevice::createContext() {
    return new DxvkContext(this);
  }


  Rc<DxvkGpuEvent> DxvkDevice::createGpuEvent() {
    return new DxvkGpuEvent(m_vkd);
  }


  Rc<DxvkGpuQuery> DxvkDevice::createGpuQuery(
          VkQueryType           type,
          VkQueryControlFlags   flags,
          uint32_t              index) {
    return new DxvkGpuQuery(m_vkd, type, flags, index);
  }


  Rc<DxvkFramebuffer> DxvkDevice::createFramebuffer(
    const DxvkRenderTargets& renderTargets) {
    FbCacheKey key = makeFbCacheKey(this, renderTargets);
    {
      std::lock_guard<std::mutex> lock(g_fbCacheMutex);
      for (auto& e : g_fbCache) {
        if (e.key == key) {
          e.lastUse = ++g_fbCacheClock;
          return e.fb;
        }
      }
    }

    const DxvkFramebufferSize defaultSize = {
      m_properties.core.properties.limits.maxFramebufferWidth,
      m_properties.core.properties.limits.maxFramebufferHeight,
      m_properties.core.properties.limits.maxFramebufferLayers };

    auto renderPassFormat = DxvkFramebuffer::getRenderPassFormat(renderTargets);
    auto renderPassObject = m_objects.renderPassPool().getRenderPass(renderPassFormat);

    Rc<DxvkFramebuffer> fb = new DxvkFramebuffer(m_vkd,
      renderPassObject, renderTargets, defaultSize);

    {
      std::lock_guard<std::mutex> lock(g_fbCacheMutex);
      uint64_t now = ++g_fbCacheClock;
      if (g_fbCache.size() >= kMaxCachedFramebuffers) {
        size_t victim = 0u;
        uint64_t oldest = g_fbCache[0].lastUse;
        for (size_t i = 1u; i < g_fbCache.size(); ++i) {
          if (g_fbCache[i].lastUse < oldest) {
            oldest = g_fbCache[i].lastUse;
            victim = i;
          }
        }
        g_fbCache[victim] = FbCacheEntry{ key, fb, now };
      } else {
        g_fbCache.push_back(FbCacheEntry{ key, fb, now });
      }
    }
    return fb;
  }


  Rc<DxvkBuffer> DxvkDevice::createBuffer(
    const DxvkBufferCreateInfo& createInfo,
          VkMemoryPropertyFlags memoryType) {
    return new DxvkBuffer(this, createInfo, m_objects.memoryManager(), memoryType);
  }


  Rc<DxvkBufferView> DxvkDevice::createBufferView(
    const Rc<DxvkBuffer>&           buffer,
    const DxvkBufferViewCreateInfo& createInfo) {
    return new DxvkBufferView(m_vkd, buffer, createInfo);
  }


  Rc<DxvkImage> DxvkDevice::createImage(
    const DxvkImageCreateInfo&  createInfo,
          VkMemoryPropertyFlags memoryType) {
    return new DxvkImage(m_vkd, createInfo, m_objects.memoryManager(), memoryType);
  }


  Rc<DxvkImage> DxvkDevice::createImageFromVkImage(
    const DxvkImageCreateInfo&  createInfo,
          VkImage               image) {
    return new DxvkImage(m_vkd, createInfo, image);
  }

  Rc<DxvkImageView> DxvkDevice::createImageView(
    const Rc<DxvkImage>&            image,
    const DxvkImageViewCreateInfo&  createInfo) {
    return new DxvkImageView(m_vkd, image, createInfo);
  }


  Rc<DxvkSampler> DxvkDevice::createSampler(
    const DxvkSamplerCreateInfo&  createInfo) {
    return new DxvkSampler(this, createInfo);
  }


  Rc<DxvkShader> DxvkDevice::createShader(
          VkShaderStageFlagBits     stage,
          uint32_t                  slotCount,
    const DxvkResourceSlot*         slotInfos,
    const DxvkInterfaceSlots&       iface,
    const SpirvCodeBuffer&          code) {
    return new DxvkShader(stage,
      slotCount, slotInfos, iface, code,
      DxvkShaderOptions(),
      DxvkShaderConstData());
  }


  DxvkStatCounters DxvkDevice::getStatCounters() {
    DxvkPipelineCount pipe = m_objects.pipelineManager().getPipelineCount();

    DxvkStatCounters result;
    result.setCtr(DxvkStatCounter::PipeCountGraphics, pipe.numGraphicsPipelines);
    result.setCtr(DxvkStatCounter::PipeCountCompute,  pipe.numComputePipelines);
    result.setCtr(DxvkStatCounter::PipeCompilerBusy,  m_objects.pipelineManager().isCompilingShaders());
    result.setCtr(DxvkStatCounter::GpuIdleTicks,      m_submissionQueue.gpuIdleTicks());

    std::lock_guard<sync::Spinlock> lock(m_statLock);
    result.merge(m_statCounters);
    return result;
  }


  DxvkMemoryStats DxvkDevice::getMemoryStats(uint32_t heap) {
    return m_objects.memoryManager().getMemoryStats(heap);
  }


  uint32_t DxvkDevice::getCurrentFrameId() const {
    return m_statCounters.getCtr(DxvkStatCounter::QueuePresentCount);
  }


  void DxvkDevice::initResources() {
    m_objects.dummyResources().clearResources(this);
  }


  void DxvkDevice::registerShader(const Rc<DxvkShader>& shader) {
    m_objects.pipelineManager().registerShader(shader);
  }


  void DxvkDevice::presentImage(
    const Rc<vk::Presenter>&        presenter,
          DxvkSubmitStatus*         status) {
#ifdef __ANDROID__
    if (g_dxvkCsThreadTid.load(std::memory_order_relaxed) == 0) {
      int32_t tid = static_cast<int32_t>(syscall(SYS_gettid));
      if (tid > 0)
        g_dxvkCsThreadTid.store(tid, std::memory_order_release);
    }
#endif
    status->result = VK_NOT_READY;

    DxvkPresentInfo presentInfo;
    presentInfo.presenter = presenter;
    m_submissionQueue.present(presentInfo, status);

    uint32_t frameId = 0u;
    {
      std::lock_guard<sync::Spinlock> statLock(m_statLock);
      m_statCounters.addCtr(DxvkStatCounter::QueuePresentCount, 1);
      frameId = m_statCounters.getCtr(DxvkStatCounter::QueuePresentCount);
    }
    if ((frameId & 127u) == 0u)
      pruneStaleFbCache(this);
  }


  void DxvkDevice::submitCommandList(
    const Rc<DxvkCommandList>&      commandList,
          VkSemaphore               waitSync,
          VkSemaphore               wakeSync) {
    DxvkSubmitInfo submitInfo;
    submitInfo.cmdList  = commandList;
    submitInfo.waitSync = waitSync;
    submitInfo.wakeSync = wakeSync;
    m_submissionQueue.submit(submitInfo);

    std::lock_guard<sync::Spinlock> statLock(m_statLock);
    m_statCounters.merge(commandList->statCounters());
    m_statCounters.addCtr(DxvkStatCounter::QueueSubmitCount, 1);
  }


  VkResult DxvkDevice::waitForSubmission(DxvkSubmitStatus* status) {
    VkResult result = status->result.load();

    if (result == VK_NOT_READY) {
      m_submissionQueue.synchronizeSubmission(status);
      result = status->result.load();
    }

    return result;
  }


  void DxvkDevice::waitForIdle() {
    this->lockSubmission();
    if (m_vkd->vkDeviceWaitIdle(m_vkd->device()) != VK_SUCCESS)
      Logger::err("DxvkDevice: waitForIdle: Operation failed");
    this->unlockSubmission();
  }


  DxvkDevicePerfHints DxvkDevice::getPerfHints() {
    DxvkDevicePerfHints hints;
    hints.preferFbDepthStencilCopy = m_extensions.extShaderStencilExport
      && (m_adapter->matchesDriver(DxvkGpuVendor::Amd, VK_DRIVER_ID_MESA_RADV_KHR, 0, 0)
       || m_adapter->matchesDriver(DxvkGpuVendor::Amd, VK_DRIVER_ID_AMD_OPEN_SOURCE_KHR, 0, 0)
       || m_adapter->matchesDriver(DxvkGpuVendor::Amd, VK_DRIVER_ID_AMD_PROPRIETARY_KHR, 0, 0));
    hints.preferFbResolve = m_extensions.amdShaderFragmentMask
      && (m_adapter->matchesDriver(DxvkGpuVendor::Amd, VK_DRIVER_ID_AMD_OPEN_SOURCE_KHR, 0, 0)
       || m_adapter->matchesDriver(DxvkGpuVendor::Amd, VK_DRIVER_ID_AMD_PROPRIETARY_KHR, 0, 0));
    return hints;
  }


  void DxvkDevice::recycleCommandList(const Rc<DxvkCommandList>& cmdList) {
    m_recycledCommandLists.returnObject(cmdList);
  }


  void DxvkDevice::recycleDescriptorPool(const Rc<DxvkDescriptorPool>& pool) {
    m_recycledDescriptorPools.returnObject(pool);
  }


  DxvkDeviceQueue DxvkDevice::getQueue(
          uint32_t                family,
          uint32_t                index) const {
    VkQueue queue = VK_NULL_HANDLE;
    m_vkd->vkGetDeviceQueue(m_vkd->device(), family, index, &queue);
    return DxvkDeviceQueue { queue, family, index };
  }

  extern "C" __attribute__((visibility("default"))) void ff13_dxvk_get_mem_stats(
      uint64_t *vk_alloc_bytes,
      uint64_t *vk_used_bytes,
      uint32_t *gfx_pipelines,
      uint32_t *fb_cache_count) {
    uint64_t allocTotal = 0ull;
    uint64_t usedTotal  = 0ull;
    uint32_t pipes      = 0u;
    uint32_t fbCount    = 0u;
    {
      std::lock_guard<std::mutex> lock(g_activeDevMutex);
      if (g_activeDxvkDevice != nullptr) {
        const auto memProps = g_activeDxvkDevice->adapter()->memoryProperties();
        for (uint32_t h = 0u; h < memProps.memoryHeapCount; ++h) {
          DxvkMemoryStats st = g_activeDxvkDevice->getMemoryStats(h);
          allocTotal += st.memoryAllocated;
          usedTotal  += st.memoryUsed;
        }
        pipes = g_activeDxvkDevice->getStatCounters().getCtr(DxvkStatCounter::PipeCountGraphics);
      }
    }
    {
      std::lock_guard<std::mutex> fbLock(g_fbCacheMutex);
      fbCount = static_cast<uint32_t>(g_fbCache.size());
    }
    if (vk_alloc_bytes) *vk_alloc_bytes = allocTotal;
    if (vk_used_bytes)  *vk_used_bytes  = usedTotal;
    if (gfx_pipelines)  *gfx_pipelines  = pipes;
    if (fb_cache_count) *fb_cache_count = fbCount;
  }

}
