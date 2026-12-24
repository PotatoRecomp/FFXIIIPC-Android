// Out-of-tree DXVK 1.9.2b Async Graphics Pipeline Compiler for ff13-recomp.
//
// Eliminates 300-2500 ms synchronous vkCreateGraphicsPipelines stalls when new 3D / blended
// shaders first appear during gameplay.
// Controlled via environment variable FF13_DXVK_ASYNC (default "1" = enabled, "0" = disabled).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#ifdef __ANDROID__
#include <android/log.h>
#include <cstdio>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>
#include "android_cpu_topology.h"
#endif

#include "../util/util_time.h"

#include "dxvk_device.h"
#include "dxvk_gpl_cache.h"
#include "dxvk_graphics.h"
#include "dxvk_pipemanager.h"
#include "dxvk_spec_const.h"
#include "dxvk_state_cache.h"
#include "ff13_gpu_profile.h"
#include "ff13_pipeline_form.h"

extern "C" int  ff13_dxvk_prefer_zero_stutter_async(void);
extern "C" void ff13_dxvk_notify_pipeline_compiled(void);
extern "C" void ff13_dxvk_flush_pipeline_cache(void);

namespace dxvk {

extern ff13::GpuProfileConfig g_dxvkGpuProfile;

namespace {
  thread_local bool t_ff13SpeculativeStateCache = false;

  /* Compact profiles count a compile as cold (worth persisting) only from 5 ms; the others keep the
   * Beta 23 behaviour of marking the cache dirty after every compile. */
  bool ff13IsColdCompile(int64_t us) {
    return !g_dxvkGpuProfile.compactMemory || us >= 5000ll;
  }
}

/* Scoped marker set by DxvkStateCache::compilePipelines() during gameplay so speculative
 * background shader-cache workers warm VkPipelineCache without retaining thousands of
 * never-drawn live VkPipeline handles in mobile driver RssAnon. */
void ff13SetSpeculativeStateCacheCompile(bool active) {
  t_ff13SpeculativeStateCache = active;
}

namespace {

/* Async pipeline compilation modes:
 *   0 = Disabled (synchronous)
 *   1 = Safe (blended 3D VFX + depth-only shadows only; opaque characters/world/skybox stay
 *       synchronous so characters never vanish and screens never smear).
 *   2 = Aggressive 3D Async (opt-in via FF13_DXVK_ASYNC_MODE=2: offloads all depth-buffered
 *       3D cold misses; may cause temporary object pop-in/smearing on uncached opaque meshes).
 * Default: mode 1 universally (flicker-free & smear-free; Ch.1-12 opaque pipelines are
 * pre-materialized from the 16K Hybrid VkPipelineCache during zone loads). */
int getAsyncPipelineMode() {
  static int s_mode = -1;
  int v = s_mode;
  if (v < 0) {
    const char* env = std::getenv("FF13_DXVK_ASYNC");
    if (env && env[0] == '0') {
      v = 0;
    } else {
      const char* modeEnv = std::getenv("FF13_DXVK_ASYNC_MODE");
      if (modeEnv && modeEnv[0] >= '0' && modeEnv[0] <= '2') {
        v = modeEnv[0] - '0';
      } else {
        const bool gplFast = (g_dxvkHasGpl && g_dxvkHasGplFastLink);
        const bool preferZero = (ff13_dxvk_prefer_zero_stutter_async() != 0);
        v = (!gplFast && preferZero) ? 2 : 1;
      }
    }
    s_mode = v;
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "FF13Async",
                        "DXVK async graphics pipeline mode: %d (%s)",
                        v,
                        v == 0 ? "DISABLED (sync)"
                               : (v == 2 ? "AGGRESSIVE_3D (opt-in)"
                                         : "SAFE_VFX_SHADOW (flicker-free default)"));
#endif
  }
  return v;
}

class AsyncPipelineCompiler {
public:
  struct Job {
    DxvkGraphicsPipeline*         pipe;
    DxvkGraphicsPipelineStateInfo state;
    const DxvkRenderPass*         renderPass;
    std::chrono::steady_clock::time_point lastWanted;
  };

  ~AsyncPipelineCompiler() {
    {
      std::lock_guard<std::mutex> lk(m_lock);
      m_stop = true;
    }
    m_cond.notify_all();
    for (auto& t : m_workers) {
      if (t.joinable())
        t.join();
    }
  }

  bool enqueue(
          DxvkGraphicsPipeline*          pipe,
    const DxvkGraphicsPipelineStateInfo& state,
    const DxvkRenderPass*                renderPass) {
    std::lock_guard<std::mutex> lk(m_lock);
    ensureStartedLocked();

    // Deduplicate against currently queued and in-flight jobs so 60 draws in the
    // same frame do not schedule 60 identical vkCreateGraphicsPipelines calls or
    // append duplicate state-cache records to disk.
    for (const auto& j : m_inFlight) {
      if (j.pipe == pipe && j.renderPass == renderPass && j.state == state)
        return false;
    }
    const auto now = std::chrono::steady_clock::now();
    for (auto& j : m_queue) {
      if (j.pipe == pipe && j.renderPass == renderPass && j.state == state) {
        j.lastWanted = now;
        return false;
      }
    }

    m_queue.push_back(Job{ pipe, state, renderPass, now });
    m_cond.notify_one();
    return true;
  }

  void cancelForPipeline(DxvkGraphicsPipeline* pipe) {
    std::unique_lock<std::mutex> lk(m_lock);
    m_queue.erase(
      std::remove_if(m_queue.begin(), m_queue.end(),
        [pipe](const Job& j) { return j.pipe == pipe; }),
      m_queue.end());

    m_doneCond.wait(lk, [this, pipe]() {
      for (const auto& j : m_inFlight) {
        if (j.pipe == pipe)
          return false;
      }
      return true;
    });
  }

private:
  static constexpr size_t kWorkerCount = 3;

  std::mutex                  m_lock;
  std::condition_variable     m_cond;
  std::condition_variable     m_doneCond;
  std::deque<Job>             m_queue;
  std::vector<Job>            m_inFlight;
  std::vector<std::thread>    m_workers;
  bool                        m_started = false;
  bool                        m_stop    = false;

  // Every draw that lacks its pipeline asks again, so a job nobody asked for lately belongs to an object that
  // left the screen. With asyncVisibleFirst those wait: a missing character would otherwise stay invisible until
  // the whole backlog in front of it is compiled. Order of arrival decides among visible jobs.
  std::deque<Job>::iterator nextJobLocked() {
    if (g_dxvkGpuProfile.asyncVisibleFirst) {
      const auto oldest = std::chrono::steady_clock::now() - std::chrono::milliseconds(250);
      auto it = std::find_if(m_queue.begin(), m_queue.end(),
        [oldest](const Job& j) { return j.lastWanted >= oldest; });
      if (it != m_queue.end())
        return it;
    }
    return m_queue.begin();
  }

  void ensureStartedLocked() {
    if (m_started)
      return;
    m_started = true;
    size_t workers = kWorkerCount;
    if (g_dxvkGpuProfile.precompileMaxWorkers > 0u && g_dxvkGpuProfile.precompileMaxWorkers < workers)
      workers = g_dxvkGpuProfile.precompileMaxWorkers;
    m_workers.reserve(workers);
    for (size_t i = 0; i < workers; ++i) {
      m_workers.emplace_back([this]() { this->workerLoop(); });
    }
  }

  void workerLoop() {
#ifdef __ANDROID__
    // Pin async VFX compiler workers to LITTLE cores + nice +8 so mid-combat compiles
    // never preempt T1 on big cores (uses 3-tier cpu_capacity/max_freq/cpu_part detection).
    setpriority(PRIO_PROCESS, 0, 8);
    {
      static std::once_flag s_topo_once;
      static int s_has_split = 0;
      static cpu_set_t s_little;
      std::call_once(s_topo_once, []() {
        FF13CpuTopologyResult topo;
        ff13_detect_android_cpu_topology(&topo);
        if (topo.has_split) {
          int ncpu = (int)sysconf(_SC_NPROCESSORS_CONF);
          if (ncpu < 1) ncpu = 1;
          if (ncpu > FF13_TOPO_MAX_CPUS) ncpu = FF13_TOPO_MAX_CPUS;
          ff13_mask_to_cpuset(topo.little_mask, ncpu, &s_little);
          s_has_split = 1;
        }
      });
      if (s_has_split) {
        (void)sched_setaffinity(0, sizeof(s_little), &s_little);
      } else {
        setpriority(PRIO_PROCESS, 0, 15);
      }
    }
#endif
    while (true) {
      Job job;
      {
        std::unique_lock<std::mutex> lk(m_lock);
        m_cond.wait(lk, [this]() { return m_stop || !m_queue.empty(); });
        if (m_stop && m_queue.empty())
          return;
        auto next = nextJobLocked();
        job = *next;
        m_queue.erase(next);
        m_inFlight.push_back(job);
      }

      job.pipe->compilePipeline(job.state, job.renderPass);

      {
        std::lock_guard<std::mutex> lk(m_lock);
        auto it = std::find_if(m_inFlight.begin(), m_inFlight.end(),
          [&job](const Job& cur) {
            return cur.pipe == job.pipe
                && cur.renderPass == job.renderPass
                && cur.state == job.state;
          });
        if (it != m_inFlight.end())
          m_inFlight.erase(it);
      }
      m_doneCond.notify_all();
    }
  }
};

AsyncPipelineCompiler& asyncCompiler() {
  static AsyncPipelineCompiler s_instance;
  return s_instance;
}

} // namespace

/* Pipelines DxvkCsThread had to create on the spot (the frame waits for each), for the
 * runtime's [perf-pipe] line. */
static std::atomic<uint32_t> g_syncPipeCount{0};
static std::atomic<uint64_t> g_syncPipeUs{0};
static std::atomic<uint32_t> g_syncPipeMaxUs{0};

static void recordSyncPipeline(long long us) {
  const uint32_t u = us <= 0 ? 0u : (us > 0xFFFFFFFFll ? 0xFFFFFFFFu : uint32_t(us));
  g_syncPipeCount.fetch_add(1u, std::memory_order_relaxed);
  g_syncPipeUs.fetch_add(u, std::memory_order_relaxed);
  uint32_t prev = g_syncPipeMaxUs.load(std::memory_order_relaxed);
  while (u > prev && !g_syncPipeMaxUs.compare_exchange_weak(prev, u, std::memory_order_relaxed)) {}
}

/* Returns and resets the counters since the previous call. */
extern "C" __attribute__((visibility("default"))) void ff13_dxvk_take_sync_pipeline_stats(
    uint32_t* count, uint64_t* total_us, uint32_t* max_us) {
  const uint32_t c = g_syncPipeCount.exchange(0u, std::memory_order_relaxed);
  const uint64_t t = g_syncPipeUs.exchange(0u, std::memory_order_relaxed);
  const uint32_t m = g_syncPipeMaxUs.exchange(0u, std::memory_order_relaxed);
  if (count)    *count = c;
  if (total_us) *total_us = t;
  if (max_us)   *max_us = m;
}

extern std::atomic<bool> g_ff13_gpu_lost;   // dxvk_queue.cpp, see android.patch

/* 1 after VK_ERROR_DEVICE_LOST: nothing can be drawn any more in this process. */
extern "C" __attribute__((visibility("default"))) int ff13_dxvk_gpu_lost(void) {
  return g_ff13_gpu_lost.load() ? 1 : 0;
}

/* Effective async mode (0/1/2) for the runtime's Logs/ff13.log device summary. */
extern "C" __attribute__((visibility("default"))) int ff13_dxvk_get_async_mode(void) {
  return getAsyncPipelineMode();
}


  DxvkGraphicsPipeline::DxvkGraphicsPipeline(
          DxvkPipelineManager*        pipeMgr,
          DxvkGraphicsPipelineShaders shaders)
  : m_vkd(pipeMgr->m_device->vkd()), m_pipeMgr(pipeMgr),
    m_shaders(std::move(shaders)) {
    if (m_shaders.vs  != nullptr) m_shaders.vs ->defineResourceSlots(m_slotMapping);
    if (m_shaders.tcs != nullptr) m_shaders.tcs->defineResourceSlots(m_slotMapping);
    if (m_shaders.tes != nullptr) m_shaders.tes->defineResourceSlots(m_slotMapping);
    if (m_shaders.gs  != nullptr) m_shaders.gs ->defineResourceSlots(m_slotMapping);
    if (m_shaders.fs  != nullptr) m_shaders.fs ->defineResourceSlots(m_slotMapping);

    m_slotMapping.makeDescriptorsDynamic(
      pipeMgr->m_device->options().maxNumDynamicUniformBuffers,
      pipeMgr->m_device->options().maxNumDynamicStorageBuffers);

    m_layout = new DxvkPipelineLayout(m_vkd,
      m_slotMapping, VK_PIPELINE_BIND_POINT_GRAPHICS);

    m_vsIn  = m_shaders.vs != nullptr ? m_shaders.vs->interfaceSlots().inputSlots  : 0;
    m_fsOut = m_shaders.fs != nullptr ? m_shaders.fs->interfaceSlots().outputSlots : 0;

    if (m_shaders.gs != nullptr && m_shaders.gs->flags().test(DxvkShaderFlag::HasTransformFeedback))
      m_flags.set(DxvkGraphicsPipelineFlag::HasTransformFeedback);

    if (m_layout->getStorageDescriptorStages())
      m_flags.set(DxvkGraphicsPipelineFlag::HasStorageDescriptors);

    m_common.msSampleShadingEnable = m_shaders.fs != nullptr && m_shaders.fs->flags().test(DxvkShaderFlag::HasSampleRateShading);
    m_common.msSampleShadingFactor = 1.0f;
  }


  DxvkGraphicsPipeline::~DxvkGraphicsPipeline() {
    asyncCompiler().cancelForPipeline(this);
    for (const auto& instance : m_pipelines)
      this->destroyPipeline(instance.pipeline());
  }


  Rc<DxvkShader> DxvkGraphicsPipeline::getShader(
          VkShaderStageFlagBits             stage) const {
    switch (stage) {
      case VK_SHADER_STAGE_VERTEX_BIT:                  return m_shaders.vs;
      case VK_SHADER_STAGE_GEOMETRY_BIT:                return m_shaders.gs;
      case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT:    return m_shaders.tcs;
      case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT: return m_shaders.tes;
      case VK_SHADER_STAGE_FRAGMENT_BIT:                return m_shaders.fs;
      default:
        return nullptr;
    }
  }


  VkPipeline DxvkGraphicsPipeline::getPipelineHandle(
    const DxvkGraphicsPipelineStateInfo& state,
    const DxvkRenderPass*                renderPass) {
    {
      std::lock_guard<sync::Spinlock> lock(m_mutex);
      if (auto* instance = this->findInstance(state, renderPass))
        return instance->pipeline();
    }

    if (!this->validatePipelineState(state) || renderPass == nullptr)
      return VK_NULL_HANDLE;

    const int asyncMode = getAsyncPipelineMode();
    if (asyncMode > 0) {
      const DxvkRenderPassFormat passFmt = renderPass->format();
      const bool hasDepth = (passFmt.depth.format != VK_FORMAT_UNDEFINED);
      const bool writesDepth = state.ds.enableDepthWrite()
                            && !util::isDepthReadOnlyLayout(passFmt.depth.layout);
      const bool isTransientBlendedVfx = hasDepth
                                      && state.omBlend[0].blendEnable()
                                      && !writesDepth;
      const bool isDepthOnlyShadowPass = hasDepth
                                      && (passFmt.color[0].format == VK_FORMAT_UNDEFINED)
                                      && writesDepth;
      // Mode 2 (Zero-Stutter 3D Async, default on non-GPL Stock Mali/Adreno & PanVK):
      // offload ALL depth-buffered 3D cold misses to LITTLE-core workers while keeping
      // 2D UI / HUD / menus / FMV passes (depth == UNDEFINED) 100% synchronous.
      // Mode 1 (GPL fast-link): offload VFX & shadow misses; exact FragKey hits link in <0.5 ms.
      const bool candidateAsync = (asyncMode >= 2)
        ? hasDepth
        : (isTransientBlendedVfx || isDepthOnlyShadowPass);
      const bool gplExactFsHot = gplIsEligiblePipeline(m_shaders, m_flags, state)
                              && gplHasExactFragmentLibrary(
                                   m_vkd->device(), m_layout, m_shaders, state,
                                   renderPass, m_fsOut, m_common.msSampleShadingEnable);
      if (candidateAsync && !gplExactFsHot) {
        if (asyncCompiler().enqueue(this, state, renderPass)) {
          this->writePipelineStateToCache(state, passFmt);
        }
        return VK_NULL_HANDLE;
      }
    }

    // Synchronous path: build outside m_mutex so concurrent lookups on already-compiled
    // variants of this shader never spin-wait on vkCreateGraphicsPipelines.
    // Note: if createPipeline() fails (VK_NULL_HANDLE), we MUST still insert a tombstone
    // instance into m_pipelines (matching upstream DXVK) so a driver-rejected pipeline
    // fails once instead of retrying vkCreateGraphicsPipelines on every draw call forever.
    const auto syncT0 = std::chrono::steady_clock::now();
    VkPipeline newPipelineHandle = this->createPipeline(state, renderPass);
    const auto syncUs = std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now() - syncT0).count();
    recordSyncPipeline(syncUs);

    VkPipeline result = VK_NULL_HANDLE;
    bool duplicate = false;
    {
      std::lock_guard<sync::Spinlock> lock(m_mutex);
      if (auto* existing = this->findInstance(state, renderPass)) {
        result = existing->pipeline();
        duplicate = true;
      } else {
        if (newPipelineHandle != VK_NULL_HANDLE)
          m_pipeMgr->m_numGraphicsPipelines += 1;
        result = m_pipelines.emplace_back(state, renderPass, newPipelineHandle).pipeline();
      }
    }
    if (duplicate) {
      this->destroyPipeline(newPipelineHandle);
    } else if (newPipelineHandle != VK_NULL_HANDLE) {
      this->writePipelineStateToCache(state, renderPass->format());
      // Only mark VkPipelineCache dirty when compilation actually took >= 5 ms (genuine cold
      // shader compile, not a ~0.5-3 ms warm cache hit), avoiding spurious 150+ MB async saves.
      if (ff13IsColdCompile(syncUs)) {
        ff13_dxvk_notify_pipeline_compiled();
        ff13_dxvk_flush_pipeline_cache();
      }
    }
    return result;
  }


  void DxvkGraphicsPipeline::compilePipeline(
    const DxvkGraphicsPipelineStateInfo& state,
    const DxvkRenderPass*                renderPass) {
    {
      std::lock_guard<sync::Spinlock> lock(m_mutex);
      if (this->findInstance(state, renderPass))
        return;
    }

    if (!this->validatePipelineState(state) || renderPass == nullptr)
      return;

    // Compile outside m_mutex so DxvkStateCache startup workers and async workers
    // never block DxvkCsThread lookups on m_mutex. Insert VK_NULL_HANDLE tombstones
    // on driver failure to prevent infinite retry loops during gameplay.
    const auto compT0 = std::chrono::steady_clock::now();
    VkPipeline newPipelineHandle = this->createPipeline(state, renderPass);
    const auto compUs = std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now() - compT0).count();

    // During standalone :precompile (FF13_PRECOMPILE_MODE=1), the process never draws —
    // its sole purpose is warming VkPipelineCache (vk_pipeline_cache_<driver>.bin).
    // Destroy the transient VkPipeline immediately after compilation so Hybrid pre-warming
    // of 6,700+ pipelines does not hold hundreds of MB of live driver pipeline objects in RAM
    // (critical on 3-4 GB Android Go / Mali devices). Per Vulkan 10.6, destroying a VkPipeline
    // never removes its compiled entry from VkPipelineCache.
    static const bool s_inPrecompile = []() {
      const char* e = std::getenv("FF13_PRECOMPILE_MODE");
      return (e != nullptr && e[0] == '1');
    }();
    if (s_inPrecompile) {
      if (newPipelineHandle != VK_NULL_HANDLE)
        this->destroyPipeline(newPipelineHandle);
      std::lock_guard<sync::Spinlock> lock(m_mutex);
      if (!this->findInstance(state, renderPass)) {
        m_pipeMgr->m_numGraphicsPipelines += 1;
        m_pipelines.emplace_back(state, renderPass, VK_NULL_HANDLE);
      }
      return;
    }

    // Gameplay speculative state-cache worker (loading-only): warm VkPipelineCache so cold
    // shaders never stall DxvkCsThread for 100+ ms, then immediately destroy the speculative
    // VkPipeline WITHOUT inserting a tombstone into m_pipelines. Pipelines actually drawn by
    // getPipelineHandle() hit the warm VkPipelineCache in ~0.8-1.4 ms once and stay live,
    // saving 300-800 MB of Mali RssAnon from thousands of never-drawn seed permutations.
    if (t_ff13SpeculativeStateCache) {
      if (newPipelineHandle != VK_NULL_HANDLE) {
        this->destroyPipeline(newPipelineHandle);
        if (compUs >= 5000ll) {
          ff13_dxvk_notify_pipeline_compiled();
          ff13_dxvk_flush_pipeline_cache();
        }
      }
      return;
    }

    bool duplicate = false;
    {
      std::lock_guard<sync::Spinlock> lock(m_mutex);
      if (this->findInstance(state, renderPass)) {
        duplicate = true;
      } else {
        if (newPipelineHandle != VK_NULL_HANDLE)
          m_pipeMgr->m_numGraphicsPipelines += 1;
        m_pipelines.emplace_back(state, renderPass, newPipelineHandle);
      }
    }
    if (duplicate) {
      this->destroyPipeline(newPipelineHandle);
    } else if (newPipelineHandle != VK_NULL_HANDLE && ff13IsColdCompile(compUs)) {
      ff13_dxvk_notify_pipeline_compiled();
      ff13_dxvk_flush_pipeline_cache();
    }
  }


  DxvkGraphicsPipelineInstance* DxvkGraphicsPipeline::createInstance(
    const DxvkGraphicsPipelineStateInfo& state,
    const DxvkRenderPass*                renderPass) {
    if (!this->validatePipelineState(state))
      return nullptr;

    VkPipeline newPipelineHandle = this->createPipeline(state, renderPass);

    m_pipeMgr->m_numGraphicsPipelines += 1;
    return &m_pipelines.emplace_back(state, renderPass, newPipelineHandle);
  }


  DxvkGraphicsPipelineInstance* DxvkGraphicsPipeline::findInstance(
    const DxvkGraphicsPipelineStateInfo& state,
    const DxvkRenderPass*                renderPass) {
    for (auto& instance : m_pipelines) {
      if (instance.isCompatible(state, renderPass))
        return &instance;
    }

    return nullptr;
  }


  VkPipeline DxvkGraphicsPipeline::createPipeline(
    const DxvkGraphicsPipelineStateInfo& state,
    const DxvkRenderPass*                renderPass) const {
    if (Logger::logLevel() <= LogLevel::Debug) {
      Logger::debug("Compiling graphics pipeline...");
      this->logPipelineState(LogLevel::Debug, state);
    }

    if (gplIsEligiblePipeline(m_shaders, m_flags, state)) {
      const auto& devFeatures = m_pipeMgr->m_device->features();
      VkPipeline gplPipe = gplCreateOrLinkPipeline(
        m_vkd,
        m_pipeMgr->m_cache->handle(),
        m_layout,
        m_slotMapping,
        m_shaders,
        state,
        renderPass,
        m_fsOut,
        m_common.msSampleShadingEnable,
        m_common.msSampleShadingFactor,
        devFeatures.core.features.depthClamp != VK_FALSE,
        devFeatures.extDepthClipEnable.depthClipEnable != VK_FALSE,
        devFeatures.extVertexAttributeDivisor.vertexAttributeInstanceRateDivisor != VK_FALSE);
      if (gplPipe != VK_NULL_HANDLE)
        return gplPipe;
    }

    DxvkRenderPassFormat passFormat = renderPass->format();

    std::array<VkDynamicState, 6> dynamicStates;
    uint32_t                      dynamicStateCount = 0;

    dynamicStates[dynamicStateCount++] = VK_DYNAMIC_STATE_VIEWPORT;
    dynamicStates[dynamicStateCount++] = VK_DYNAMIC_STATE_SCISSOR;

    if (state.useDynamicDepthBias())
      dynamicStates[dynamicStateCount++] = VK_DYNAMIC_STATE_DEPTH_BIAS;

    if (state.useDynamicDepthBounds())
      dynamicStates[dynamicStateCount++] = VK_DYNAMIC_STATE_DEPTH_BOUNDS;

    if (state.useDynamicBlendConstants())
      dynamicStates[dynamicStateCount++] = VK_DYNAMIC_STATE_BLEND_CONSTANTS;

    if (state.useDynamicStencilRef())
      dynamicStates[dynamicStateCount++] = VK_DYNAMIC_STATE_STENCIL_REFERENCE;

    VkSampleCountFlagBits sampleCount = VK_SAMPLE_COUNT_1_BIT;

    if (state.ms.sampleCount())
      sampleCount = VkSampleCountFlagBits(state.ms.sampleCount());
    else if (state.rs.sampleCount())
      sampleCount = VkSampleCountFlagBits(state.rs.sampleCount());

    DxvkSpecConstants specData;
    specData.set(uint32_t(DxvkSpecConstantId::RasterizerSampleCount), sampleCount, VK_SAMPLE_COUNT_1_BIT);

    for (uint32_t i = 0; i < m_layout->bindingCount(); i++)
      specData.set(i, state.bsBindingMask.test(i), true);

    for (uint32_t i = 0; i < MaxNumRenderTargets; i++) {
      if ((m_fsOut & (1 << i)) != 0) {
        specData.set(uint32_t(DxvkSpecConstantId::ColorComponentMappings) + i,
          state.omSwizzle[i].rIndex() << 0 | state.omSwizzle[i].gIndex() << 4 |
          state.omSwizzle[i].bIndex() << 8 | state.omSwizzle[i].aIndex() << 12, 0x3210u);
      }
    }

    for (uint32_t i = 0; i < MaxNumSpecConstants; i++)
      specData.set(getSpecId(i), state.sc.specConstants[i], 0u);

    VkSpecializationInfo specInfo = specData.getSpecInfo();

    auto vsm  = createShaderModule(m_shaders.vs,  state);
    auto tcsm = createShaderModule(m_shaders.tcs, state);
    auto tesm = createShaderModule(m_shaders.tes, state);
    auto gsm  = createShaderModule(m_shaders.gs,  state);
    auto fsm  = createShaderModule(m_shaders.fs,  state);

    std::vector<VkPipelineShaderStageCreateInfo> stages;
    if (vsm)  stages.push_back(vsm.stageInfo(&specInfo));
    if (tcsm) stages.push_back(tcsm.stageInfo(&specInfo));
    if (tesm) stages.push_back(tesm.stageInfo(&specInfo));
    if (gsm)  stages.push_back(gsm.stageInfo(&specInfo));
    if (fsm)  stages.push_back(fsm.stageInfo(&specInfo));

    std::array<VkPipelineColorBlendAttachmentState, MaxNumRenderTargets> omBlendAttachments;

    const VkColorComponentFlags fullMask
      = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
      | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    for (uint32_t i = 0; i < MaxNumRenderTargets; i++) {
      omBlendAttachments[i] = state.omBlend[i].state();

      if (omBlendAttachments[i].colorWriteMask != fullMask) {
        omBlendAttachments[i].colorWriteMask = util::remapComponentMask(
          state.omBlend[i].colorWriteMask(), state.omSwizzle[i].mapping());
      }

      if ((m_fsOut & (1 << i)) == 0)
        omBlendAttachments[i].colorWriteMask = 0;
    }

    std::array<VkVertexInputBindingDivisorDescriptionEXT, MaxNumVertexBindings> viDivisorDesc;
    uint32_t                                                                    viDivisorCount = 0;

    for (uint32_t i = 0; i < state.il.bindingCount(); i++) {
      if (state.ilBindings[i].inputRate() == VK_VERTEX_INPUT_RATE_INSTANCE
       && state.ilBindings[i].divisor()   != 1) {
        const uint32_t id = viDivisorCount++;

        viDivisorDesc[id].binding = i;
        viDivisorDesc[id].divisor = state.ilBindings[i].divisor();
      }
    }

    int32_t rasterizedStream = m_shaders.gs != nullptr
      ? m_shaders.gs->shaderOptions().rasterizedStream
      : 0;

    std::array<VkVertexInputAttributeDescription, MaxNumVertexAttributes> viAttribs;
    std::array<VkVertexInputBindingDescription,   MaxNumVertexBindings>   viBindings;
    std::array<uint32_t,                          MaxNumVertexBindings>   viBindingMap = { };

    for (uint32_t i = 0; i < state.il.bindingCount(); i++) {
      viBindings[i] = state.ilBindings[i].description();
      viBindings[i].binding = i;
      viBindingMap[state.ilBindings[i].binding()] = i;
    }

    for (uint32_t i = 0; i < state.il.attributeCount(); i++) {
      viAttribs[i] = state.ilAttributes[i].description();
      viAttribs[i].binding = viBindingMap[state.ilAttributes[i].binding()];
    }

    VkPipelineVertexInputDivisorStateCreateInfoEXT viDivisorInfo;
    viDivisorInfo.sType                     = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT;
    viDivisorInfo.pNext                     = nullptr;
    viDivisorInfo.vertexBindingDivisorCount = viDivisorCount;
    viDivisorInfo.pVertexBindingDivisors    = viDivisorDesc.data();

    VkPipelineVertexInputStateCreateInfo viInfo;
    viInfo.sType                            = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    viInfo.pNext                            = &viDivisorInfo;
    viInfo.flags                            = 0;
    viInfo.vertexBindingDescriptionCount    = state.il.bindingCount();
    viInfo.pVertexBindingDescriptions       = viBindings.data();
    viInfo.vertexAttributeDescriptionCount  = state.il.attributeCount();
    viInfo.pVertexAttributeDescriptions     = viAttribs.data();

    if (viDivisorCount == 0)
      viInfo.pNext = viDivisorInfo.pNext;

    if (!m_pipeMgr->m_device->features().extVertexAttributeDivisor.vertexAttributeInstanceRateDivisor)
      viInfo.pNext = viDivisorInfo.pNext;

    VkPipelineInputAssemblyStateCreateInfo iaInfo;
    iaInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    iaInfo.pNext                  = nullptr;
    iaInfo.flags                  = 0;
    iaInfo.topology               = state.ia.primitiveTopology();
    iaInfo.primitiveRestartEnable = state.ia.primitiveRestart();

    VkPipelineTessellationStateCreateInfo tsInfo;
    tsInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO;
    tsInfo.pNext                  = nullptr;
    tsInfo.flags                  = 0;
    tsInfo.patchControlPoints     = state.ia.patchVertexCount();

    VkPipelineViewportStateCreateInfo vpInfo;
    vpInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vpInfo.pNext                  = nullptr;
    vpInfo.flags                  = 0;
    vpInfo.viewportCount          = state.rs.viewportCount();
    vpInfo.pViewports             = nullptr;
    vpInfo.scissorCount           = state.rs.viewportCount();
    vpInfo.pScissors              = nullptr;

    VkPipelineRasterizationConservativeStateCreateInfoEXT conservativeInfo;
    conservativeInfo.sType        = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT;
    conservativeInfo.pNext        = nullptr;
    conservativeInfo.flags        = 0;
    conservativeInfo.conservativeRasterizationMode = state.rs.conservativeMode();
    conservativeInfo.extraPrimitiveOverestimationSize = 0.0f;

    VkPipelineRasterizationStateStreamCreateInfoEXT xfbStreamInfo;
    xfbStreamInfo.sType           = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_STREAM_CREATE_INFO_EXT;
    xfbStreamInfo.pNext           = nullptr;
    xfbStreamInfo.flags           = 0;
    xfbStreamInfo.rasterizationStream = uint32_t(rasterizedStream);

    VkPipelineRasterizationDepthClipStateCreateInfoEXT rsDepthClipInfo;
    rsDepthClipInfo.sType         = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT;
    rsDepthClipInfo.pNext         = nullptr;
    rsDepthClipInfo.flags         = 0;
    rsDepthClipInfo.depthClipEnable = state.rs.depthClipEnable();

    VkPipelineRasterizationStateCreateInfo rsInfo;
    rsInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rsInfo.pNext                  = nullptr;
    rsInfo.flags                  = 0;
    rsInfo.depthClampEnable       = g_depthClampSupported;
    rsInfo.rasterizerDiscardEnable = rasterizedStream < 0;
    rsInfo.polygonMode            = state.rs.polygonMode();
    rsInfo.cullMode               = state.rs.cullMode();
    rsInfo.frontFace              = state.rs.frontFace();
    rsInfo.depthBiasEnable        = state.rs.depthBiasEnable();
    rsInfo.depthBiasConstantFactor= 0.0f;
    rsInfo.depthBiasClamp         = 0.0f;
    rsInfo.depthBiasSlopeFactor   = 0.0f;
    rsInfo.lineWidth              = 1.0f;

    if (rasterizedStream > 0)
      xfbStreamInfo.pNext = std::exchange(rsInfo.pNext, &xfbStreamInfo);

    if (conservativeInfo.conservativeRasterizationMode != VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT)
      conservativeInfo.pNext = std::exchange(rsInfo.pNext, &conservativeInfo);

    if (m_pipeMgr->m_device->features().extDepthClipEnable.depthClipEnable)
      rsDepthClipInfo.pNext = std::exchange(rsInfo.pNext, &rsDepthClipInfo);
    else
      rsInfo.depthClampEnable = state.rs.depthClipEnable() ? VK_FALSE : g_depthClampSupported;

    uint32_t sampleMask = state.ms.sampleMask();

    VkPipelineMultisampleStateCreateInfo msInfo;
    msInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    msInfo.pNext                  = nullptr;
    msInfo.flags                  = 0;
    msInfo.rasterizationSamples   = sampleCount;
    msInfo.sampleShadingEnable    = m_common.msSampleShadingEnable;
    msInfo.minSampleShading       = m_common.msSampleShadingFactor;
    msInfo.pSampleMask            = &sampleMask;
    msInfo.alphaToCoverageEnable  = state.ms.enableAlphaToCoverage();
    msInfo.alphaToOneEnable       = VK_FALSE;

    VkPipelineDepthStencilStateCreateInfo dsInfo;
    dsInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    dsInfo.pNext                  = nullptr;
    dsInfo.flags                  = 0;
    dsInfo.depthTestEnable        = state.ds.enableDepthTest();
    dsInfo.depthWriteEnable       = state.ds.enableDepthWrite() && !util::isDepthReadOnlyLayout(passFormat.depth.layout);
    dsInfo.depthCompareOp         = state.ds.depthCompareOp();
    dsInfo.depthBoundsTestEnable  = state.ds.enableDepthBoundsTest();
    dsInfo.stencilTestEnable      = state.ds.enableStencilTest();
    dsInfo.front                  = state.dsFront.state();
    dsInfo.back                   = state.dsBack.state();
    dsInfo.minDepthBounds         = 0.0f;
    dsInfo.maxDepthBounds         = 1.0f;

    VkPipelineColorBlendStateCreateInfo cbInfo;
    cbInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cbInfo.pNext                  = nullptr;
    cbInfo.flags                  = 0;
    cbInfo.logicOpEnable          = state.om.enableLogicOp();
    cbInfo.logicOp                = state.om.logicOp();
    cbInfo.attachmentCount        = DxvkLimits::MaxNumRenderTargets;
    cbInfo.pAttachments           = omBlendAttachments.data();

    for (uint32_t i = 0; i < 4; i++)
      cbInfo.blendConstants[i] = 0.0f;

    VkPipelineDynamicStateCreateInfo dyInfo;
    dyInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyInfo.pNext                  = nullptr;
    dyInfo.flags                  = 0;
    dyInfo.dynamicStateCount      = dynamicStateCount;
    dyInfo.pDynamicStates         = dynamicStates.data();

    VkGraphicsPipelineCreateInfo info;
    info.sType                    = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext                    = nullptr;
    info.flags                    = 0;
    info.stageCount               = stages.size();
    info.pStages                  = stages.data();
    info.pVertexInputState        = &viInfo;
    info.pInputAssemblyState      = &iaInfo;
    info.pTessellationState       = &tsInfo;
    info.pViewportState           = &vpInfo;
    info.pRasterizationState      = &rsInfo;
    info.pMultisampleState        = &msInfo;
    info.pDepthStencilState       = &dsInfo;
    info.pColorBlendState         = &cbInfo;
    info.pDynamicState            = &dyInfo;
    info.layout                   = m_layout->pipelineLayout();
    info.renderPass               = renderPass->getDefaultHandle();
    info.subpass                  = 0;
    info.basePipelineHandle       = VK_NULL_HANDLE;
    info.basePipelineIndex        = -1;

    if (tsInfo.patchControlPoints == 0)
      info.pTessellationState = nullptr;

    dxvk::high_resolution_clock::time_point t0, t1;

    if (Logger::logLevel() <= LogLevel::Debug)
      t0 = dxvk::high_resolution_clock::now();

    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult vr = m_vkd->vkCreateGraphicsPipelines(m_vkd->device(),
          m_pipeMgr->m_cache->handle(), 1, &info, nullptr, &pipeline);

    // ARM Mali-G57 (driver r49p1 / Android 15) rejects pipelines whose vertex input state
    // contains a D3D9 NullStreamIdx (binding 16, stride 0) dummy binding alongside real
    // vertex attributes (e.g. skinned mesh VS_ff711023... + FS_785e7b06...). Retry once
    // with the stride=0 null-stream binding stripped and its missing vertex inputs synthesized
    // as constant (0,0,0,0) via DxvkShaderModuleCreateInfo::undefinedInputs.
    if (vr != VK_SUCCESS && m_shaders.vs != nullptr) {
      bool hasNullStream = false;
      for (uint32_t i = 0; i < state.il.bindingCount(); i++) {
        if (state.ilBindings[i].binding() >= 16u && state.ilBindings[i].stride() == 0u) {
          hasNullStream = true;
          break;
        }
      }
      if (hasNullStream) {
        std::array<VkVertexInputBindingDescription,   MaxNumVertexBindings>   fbBindings;
        std::array<VkVertexInputAttributeDescription, MaxNumVertexAttributes> fbAttribs;
        std::array<uint32_t,                          MaxNumVertexBindings>   fbBindingMap = { };
        uint32_t fbBindingCount = 0;
        uint32_t fbAttribCount  = 0;
        uint32_t providedInputs = 0;

        for (uint32_t i = 0; i < state.il.bindingCount(); i++) {
          if (state.ilBindings[i].binding() >= 16u && state.ilBindings[i].stride() == 0u)
            continue;
          fbBindings[fbBindingCount] = state.ilBindings[i].description();
          // Preserve the compacted Vulkan binding slot index `i` used by DxvkContext::bindVertexBuffers.
          fbBindings[fbBindingCount].binding = i;
          fbBindingMap[state.ilBindings[i].binding()] = i;
          fbBindingCount++;
        }
        for (uint32_t i = 0; i < state.il.attributeCount(); i++) {
          uint32_t origBind = state.ilAttributes[i].binding();
          bool isNullAttr = false;
          for (uint32_t b = 0; b < state.il.bindingCount(); b++) {
            if (state.ilBindings[b].binding() == origBind &&
                origBind >= 16u && state.ilBindings[b].stride() == 0u) {
              isNullAttr = true;
              break;
            }
          }
          if (isNullAttr)
            continue;
          fbAttribs[fbAttribCount] = state.ilAttributes[i].description();
          fbAttribs[fbAttribCount].binding = fbBindingMap[origBind];
          providedInputs |= 1u << fbAttribs[fbAttribCount].location;
          fbAttribCount++;
        }

        DxvkShaderModuleCreateInfo fbVsInfo;
        uint32_t consumedInputs = m_shaders.vs->interfaceSlots().inputSlots;
        fbVsInfo.undefinedInputs = (providedInputs & consumedInputs) ^ consumedInputs;
        auto fbVsm = m_shaders.vs->createShaderModule(m_vkd, m_slotMapping, fbVsInfo);
        if (fbVsm && !stages.empty() && stages[0].stage == VK_SHADER_STAGE_VERTEX_BIT) {
          stages[0] = fbVsm.stageInfo(&specInfo);
          viInfo.vertexBindingDescriptionCount   = fbBindingCount;
          viInfo.pVertexBindingDescriptions      = fbBindings.data();
          viInfo.vertexAttributeDescriptionCount = fbAttribCount;
          viInfo.pVertexAttributeDescriptions    = fbAttribs.data();
          VkResult vrRetry = m_vkd->vkCreateGraphicsPipelines(m_vkd->device(),
                m_pipeMgr->m_cache->handle(), 1, &info, nullptr, &pipeline);
          if (vrRetry == VK_SUCCESS) {
            Logger::info(str::format("DxvkGraphicsPipeline: NullStream fallback succeeded (vr=",
              int32_t(vr), " -> VK_SUCCESS, vs=", m_shaders.vs->debugName(), ")"));
            vr = VK_SUCCESS;
          } else {
            vr = vrRetry;
          }
        }
      }
    }

    if (vr != VK_SUCCESS) {
      Logger::err(str::format("DxvkGraphicsPipeline: Failed to compile pipeline (vr=", int32_t(vr), ")"));
      this->logPipelineState(LogLevel::Error, state);
      return VK_NULL_HANDLE;
    }

    if (Logger::logLevel() <= LogLevel::Debug) {
      t1 = dxvk::high_resolution_clock::now();
      auto td = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0);
      Logger::debug(str::format("DxvkGraphicsPipeline: Finished in ", td.count(), " ms"));
    }

    return pipeline;
  }


  void DxvkGraphicsPipeline::destroyPipeline(VkPipeline pipeline) const {
    if (pipeline != VK_NULL_HANDLE)
      m_vkd->vkDestroyPipeline(m_vkd->device(), pipeline, nullptr);
  }


  DxvkShaderModule DxvkGraphicsPipeline::createShaderModule(
    const Rc<DxvkShader>&                shader,
    const DxvkGraphicsPipelineStateInfo& state) const {
    if (shader == nullptr)
      return DxvkShaderModule();

    DxvkShaderModuleCreateInfo info;

    if (shader->stage() == VK_SHADER_STAGE_FRAGMENT_BIT) {
      info.fsDualSrcBlend = state.omBlend[0].blendEnable() && (
        util::isDualSourceBlendFactor(state.omBlend[0].srcColorBlendFactor()) ||
        util::isDualSourceBlendFactor(state.omBlend[0].dstColorBlendFactor()) ||
        util::isDualSourceBlendFactor(state.omBlend[0].srcAlphaBlendFactor()) ||
        util::isDualSourceBlendFactor(state.omBlend[0].dstAlphaBlendFactor()));
    }

    uint32_t consumedInputs = shader->interfaceSlots().inputSlots;
    uint32_t providedInputs = 0;

    if (shader->stage() == VK_SHADER_STAGE_VERTEX_BIT) {
      for (uint32_t i = 0; i < state.il.attributeCount(); i++)
        providedInputs |= 1u << state.ilAttributes[i].location();
    } else if (shader->stage() != VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT) {
      auto prevStage = getPrevStageShader(shader->stage());
      providedInputs = prevStage->interfaceSlots().outputSlots;
    } else {
      providedInputs = consumedInputs;
    }

    info.undefinedInputs = (providedInputs & consumedInputs) ^ consumedInputs;
    return shader->createShaderModule(m_vkd, m_slotMapping, info);
  }


  Rc<DxvkShader> DxvkGraphicsPipeline::getPrevStageShader(VkShaderStageFlagBits stage) const {
    if (stage == VK_SHADER_STAGE_VERTEX_BIT)
      return nullptr;

    if (stage == VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT)
      return m_shaders.tcs;

    Rc<DxvkShader> result = m_shaders.vs;

    if (stage == VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT)
      return result;

    if (m_shaders.tes != nullptr)
      result = m_shaders.tes;

    if (stage == VK_SHADER_STAGE_GEOMETRY_BIT)
      return result;

    if (m_shaders.gs != nullptr)
      result = m_shaders.gs;

    return result;
  }


  bool DxvkGraphicsPipeline::validatePipelineState(
    const DxvkGraphicsPipelineStateInfo& state) const {
    bool hasPatches = state.ia.primitiveTopology() == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;

    bool hasTcs = m_shaders.tcs != nullptr;
    bool hasTes = m_shaders.tes != nullptr;

    if (hasPatches != hasTcs || hasPatches != hasTes)
      return false;

    if (state.ia.primitiveTopology() == VK_PRIMITIVE_TOPOLOGY_MAX_ENUM)
      return false;

    if (state.il.attributeCount() > DxvkLimits::MaxNumVertexAttributes
     || state.il.bindingCount()   > DxvkLimits::MaxNumVertexBindings)
      return false;

    return true;
  }


  void DxvkGraphicsPipeline::writePipelineStateToCache(
    const DxvkGraphicsPipelineStateInfo& state,
    const DxvkRenderPassFormat&          format) const {
    if (m_pipeMgr->m_stateCache == nullptr)
      return;

    DxvkStateCacheKey key;
    if (m_shaders.vs  != nullptr) key.vs = m_shaders.vs->getShaderKey();
    if (m_shaders.tcs != nullptr) key.tcs = m_shaders.tcs->getShaderKey();
    if (m_shaders.tes != nullptr) key.tes = m_shaders.tes->getShaderKey();
    if (m_shaders.gs  != nullptr) key.gs = m_shaders.gs->getShaderKey();
    if (m_shaders.fs  != nullptr) key.fs = m_shaders.fs->getShaderKey();

    DxvkGraphicsPipelineStateInfo stored = state;
    removeClipPlaneBinding(stored.bsBindingMask, clipPlaneBinding(m_slotMapping));
    m_pipeMgr->m_stateCache->addGraphicsPipeline(key, stored, format);
  }


  void DxvkGraphicsPipeline::logPipelineState(
          LogLevel                       level,
    const DxvkGraphicsPipelineStateInfo& state) const {
    if (m_shaders.vs  != nullptr) Logger::log(level, str::format("  vs  : ", m_shaders.vs ->debugName()));
    if (m_shaders.tcs != nullptr) Logger::log(level, str::format("  tcs : ", m_shaders.tcs->debugName()));
    if (m_shaders.tes != nullptr) Logger::log(level, str::format("  tes : ", m_shaders.tes->debugName()));
    if (m_shaders.gs  != nullptr) Logger::log(level, str::format("  gs  : ", m_shaders.gs ->debugName()));
    if (m_shaders.fs  != nullptr) Logger::log(level, str::format("  fs  : ", m_shaders.fs ->debugName()));

    for (uint32_t i = 0; i < state.il.attributeCount(); i++) {
      const auto& attr = state.ilAttributes[i];
      Logger::log(level, str::format("  attr ", i, " : location ", attr.location(), ", binding ", attr.binding(), ", format ", attr.format(), ", offset ", attr.offset()));
    }
    for (uint32_t i = 0; i < state.il.bindingCount(); i++) {
      const auto& bind = state.ilBindings[i];
      Logger::log(level, str::format("  binding ", i, " : binding ", bind.binding(), ", stride ", bind.stride(), ", rate ", bind.inputRate(), ", divisor ", bind.divisor()));
    }
  }

}
