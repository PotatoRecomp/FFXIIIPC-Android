#include "dxvk_device.h"
#include "dxvk_gpl_cache.h"
#include "dxvk_pipemanager.h"
#include "dxvk_state_cache.h"
#include "ff13_gpu_profile.h"
#include "ff13_pipeline_form.h"

#include "../d3d9/d3d9_spec_constants.h"
#include "../dxso/dxso_util.h"

#include <chrono>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>

#ifdef __ANDROID__
#include <android/log.h>
#include <chrono>
#include <cstdio>
#include <sched.h>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>
#include "android_cpu_topology.h"
#endif

namespace {
  std::atomic<uint32_t> g_ff13_sc_pending{0};
  std::atomic<uint32_t> g_ff13_sc_compiled{0};
  std::atomic<bool>     g_ff13_sc_silent_warm{false};
  std::atomic<int32_t>  g_ff13_sc_workers{-1}; /* -1 = no DxvkStateCache created yet */

  /* Loading-only gameplay workers (GpuProfileConfig::warmWorkersLoadingOnly): they compile only while
   * the game is creating shaders (zone loads, new battle effects) plus a short tail, and sleep otherwise. */
  constexpr int64_t     kWarmGateWindowMs = 1500;
  std::atomic<bool>     g_ff13_sc_gate_enabled{false};
  std::atomic<int64_t>  g_ff13_sc_last_register_ms{0};

  int64_t sc_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  }

  /* Pipeline each state-cache worker is compiling (":precompile" only), reported when the
   * pre-compile watchdog sees no progress, so driver hangs can be pinned to shader keys. */
  constexpr uint32_t    kMaxTrackedWorkers = 8u;
  std::mutex            g_ff13_inflight_mtx;
  std::string           g_ff13_inflight[kMaxTrackedWorkers];
  std::atomic<uint32_t> g_ff13_worker_slots{0};
  thread_local int32_t  t_ff13_worker_slot = -1;

  bool sc_in_precompile() {
    static const bool s_in = []() {
      const char* e = std::getenv("FF13_PRECOMPILE_MODE");
      return e != nullptr && e[0] == '1';
    }();
    return s_in;
  }

  void sc_set_inflight(const std::string& what) {
    if (t_ff13_worker_slot < 0 || !sc_in_precompile())
      return;
    std::lock_guard<std::mutex> lk(g_ff13_inflight_mtx);
    g_ff13_inflight[t_ff13_worker_slot] = what;
  }

  struct NeededShaderKey {
    uint32_t stage;
    uint32_t d[5];
    bool operator==(const NeededShaderKey& o) const {
      return stage == o.stage &&
             d[0] == o.d[0] && d[1] == o.d[1] && d[2] == o.d[2] &&
             d[3] == o.d[3] && d[4] == o.d[4];
    }
  };
  struct NeededShaderKeyHash {
    size_t operator()(const NeededShaderKey& k) const {
      size_t h = size_t(k.stage) * 16777619u;
      for (int i = 0; i < 5; ++i)
        h = (h ^ size_t(k.d[i])) * 16777619u;
      return h;
    }
  };
  std::mutex g_ff13_needed_mtx;
  std::unordered_set<NeededShaderKey, NeededShaderKeyHash> g_ff13_needed_shaders;
  std::atomic<bool> g_ff13_needed_ready{false};

  struct SessionSha1Hasher {
    size_t operator()(const dxvk::Sha1Hash& h) const {
      size_t v = 2166136261u;
      for (uint32_t i = 0; i < 5u; ++i)
        v = (v ^ size_t(h.dword(i))) * 16777619u;
      return v;
    }
  };
  std::mutex g_ff13_written_mtx;
  std::unordered_set<dxvk::Sha1Hash, SessionSha1Hasher> g_ff13_written_hashes;

#ifdef __ANDROID__
  bool detect_cpu_split(cpu_set_t *little_out) {
    static std::once_flag s_once;
    static cpu_set_t s_little;
    static int s_has_split = 0;
    std::call_once(s_once, []() {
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
    if (little_out && s_has_split) *little_out = s_little;
    return s_has_split != 0;
  }

  void pin_compiler_thread_little(int nice_val) {
    // During standalone :precompile (no active game threads), let all CPU cores compile
    // shaders at normal background priority for ~2x faster 1x setup.
    const char *preMode = std::getenv("FF13_PRECOMPILE_MODE");
    if (preMode && preMode[0] == '1') {
      setpriority(PRIO_PROCESS, 0, 2);
      return;
    }
    cpu_set_t little;
    if (detect_cpu_split(&little)) {
      setpriority(PRIO_PROCESS, 0, nice_val);
      (void)sched_setaffinity(0, sizeof(little), &little);
    } else {
      // Uniform-clock CPU (no big/LITTLE split): drop priority further so background
      // state-cache workers never preempt T1 or DxvkCsThread on the same cores.
      setpriority(PRIO_PROCESS, 0, nice_val < 15 ? 15 : nice_val);
    }
  }
#endif
}

extern "C" void ff13_dxvk_flush_pipeline_cache(void);

extern "C" __attribute__((visibility("default"))) void ff13_dxvk_get_shader_compile_status(uint32_t *pending, uint32_t *compiled) {
  if (pending)  *pending  = g_ff13_sc_pending.load(std::memory_order_relaxed);
  if (compiled) *compiled = g_ff13_sc_compiled.load(std::memory_order_relaxed);
}

extern "C" __attribute__((visibility("default"))) int32_t ff13_dxvk_get_state_cache_workers(void) {
  return g_ff13_sc_workers.load(std::memory_order_relaxed);
}

/* 1 when gameplay state-cache workers only run right after shader creation; d3d9_bridge then never
 * blocks T1 waiting for them. */
extern "C" __attribute__((visibility("default"))) int ff13_dxvk_state_cache_loading_only(void) {
  return g_ff13_sc_gate_enabled.load(std::memory_order_relaxed) ? 1 : 0;
}

/* Logs every pipeline a :precompile worker is still compiling; returns how many there were. */
extern "C" uint32_t ff13_dxvk_report_inflight_state_cache(void) {
  std::lock_guard<std::mutex> lk(g_ff13_inflight_mtx);
  uint32_t n = 0;
  for (uint32_t i = 0; i < kMaxTrackedWorkers; ++i) {
    if (g_ff13_inflight[i].empty())
      continue;
    dxvk::Logger::err(dxvk::str::format("DXVK: pre-compile worker ", i,
      " made no progress, still in vkCreateGraphicsPipelines for ", g_ff13_inflight[i]));
    ++n;
  }
  return n;
}

extern "C" __attribute__((visibility("default"))) uint32_t ff13_dxvk_get_hud_shader_pending(void) {
  if (g_ff13_sc_silent_warm.load(std::memory_order_relaxed))
    return 0u;
  return g_ff13_sc_pending.load(std::memory_order_relaxed);
}

extern "C" int ff13_dxvk_state_cache_needs_shader(
    uint32_t vk_stage,
    uint32_t d0, uint32_t d1, uint32_t d2, uint32_t d3, uint32_t d4) {
  if (!g_ff13_needed_ready.load(std::memory_order_acquire))
    return 1; // Conservative fallback if called outside precompile
  NeededShaderKey k{ vk_stage, { d0, d1, d2, d3, d4 } };
  std::lock_guard<std::mutex> lock(g_ff13_needed_mtx);
  return g_ff13_needed_shaders.find(k) != g_ff13_needed_shaders.end() ? 1 : 0;
}

extern "C" void ff13_dxvk_state_cache_clear_needed_shaders(void) {
  std::lock_guard<std::mutex> lock(g_ff13_needed_mtx);
  g_ff13_needed_shaders.clear();
  g_ff13_needed_shaders.rehash(0);
  g_ff13_needed_ready.store(false, std::memory_order_release);
}

extern "C" void ff13_dxvk_wait_shader_prewarm(uint32_t max_ms) {
#ifdef __ANDROID__
  uint32_t startPending = g_ff13_sc_pending.load(std::memory_order_acquire);
  if (startPending == 0 || max_ms == 0) return;
  auto t0 = std::chrono::steady_clock::now();
  uint32_t startCompiled = g_ff13_sc_compiled.load(std::memory_order_relaxed);
  while (g_ff13_sc_pending.load(std::memory_order_acquire) > 0) {
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - t0).count();
    if (elapsed >= (int64_t)max_ms) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
    std::chrono::steady_clock::now() - t0).count();
  uint32_t endCompiled = g_ff13_sc_compiled.load(std::memory_order_relaxed);
  uint32_t endPending  = g_ff13_sc_pending.load(std::memory_order_relaxed);
  __android_log_print(ANDROID_LOG_INFO, "FF13Shader",
    "Prewarmed %u pipelines in %lld ms (remaining=%u, total_compiled=%u)",
    endCompiled - startCompiled, (long long)elapsed, endPending, endCompiled);
#else
  (void)max_ms;
#endif
}

namespace dxvk {

#ifdef __ANDROID__
  extern ff13::GpuProfileConfig g_dxvkGpuProfile;
#endif

  void ff13SetSpeculativeStateCacheCompile(bool active);

  struct SpeculativeStateCacheScope {
    SpeculativeStateCacheScope()  { ff13SetSpeculativeStateCacheCompile(g_dxvkGpuProfile.compactMemory); }
    ~SpeculativeStateCacheScope() { ff13SetSpeculativeStateCacheCompile(false); }
  };

  static const Sha1Hash       g_nullHash      = Sha1Hash::compute(nullptr, 0);
  static const DxvkShaderKey  g_nullShaderKey = DxvkShaderKey();


  /**
   * \brief Packed entry header
   */
  struct DxvkStateCacheEntryHeader {
    uint32_t stageMask : 8;
    uint32_t entrySize : 24;
  };

  
  /**
   * \brief State cache entry data
   *
   * Stores data for a single cache entry and
   * provides convenience methods to access it.
   */
  class DxvkStateCacheEntryData {
    constexpr static size_t MaxSize = 1024;
  public:

    size_t size() const {
      return m_size;
    }

    const char* data() const {
      return m_data;
    }

    Sha1Hash computeHash() const {
      return Sha1Hash::compute(m_data, m_size);
    }

    template<typename T>
    bool read(T& data, uint32_t version) {
      return read(data);
    }

    bool read(DxvkBindingMask& data, uint32_t version) {
      if (version < 9) {
        DxvkBindingMaskV8 v8;

        if (!read(v8))
          return false;

        data = v8.convert();
        return true;
      }

      return read(data);
    }

    bool read(DxvkIlBinding& data, uint32_t version) {
      if (version < 10) {
        DxvkIlBindingV9 v9;

        if (!read(v9))
          return false;

        data = v9.convert();
        return true;
      }

      return read(data);
    }

    template<typename T>
    bool write(const T& data) {
      if (m_size + sizeof(T) > MaxSize)
        return false;
      
      std::memcpy(&m_data[m_size], &data, sizeof(T));
      m_size += sizeof(T);
      return true;
    }

    bool readFromStream(std::istream& stream, size_t size) {
      if (size > MaxSize)
        return false;

      if (!stream.read(m_data, size))
        return false;

      m_size = size;
      m_read = 0;
      return true;
    }

  private:

    size_t m_size = 0;
    size_t m_read = 0;
    char   m_data[MaxSize];

    template<typename T>
    bool read(T& data) {
      if (m_read + sizeof(T) > m_size)
        return false;

      std::memcpy(&data, &m_data[m_read], sizeof(T));
      m_read += sizeof(T);
      return true;
    }

  };


  template<typename T>
  bool readCacheEntryTyped(std::istream& stream, T& entry) {
    auto data = reinterpret_cast<char*>(&entry);
    auto size = sizeof(entry);

    if (!stream.read(data, size))
      return false;
    
    Sha1Hash expectedHash = std::exchange(entry.hash, g_nullHash);
    Sha1Hash computedHash = Sha1Hash::compute(entry);
    return expectedHash == computedHash;
  }


  static uint8_t packLayout(VkImageLayout layout) {
    switch (layout) {
      case VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL: return 0x80;
      case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL: return 0x81;
      default: return uint8_t(layout);
    }
  }


  /** The bytes of an entry as they stand in the file. Returns its shader stages. */
  static VkShaderStageFlags packEntry(
    const DxvkStateCacheEntry&      entry,
          DxvkStateCacheEntryData&  data) {
    VkShaderStageFlags stageMask = 0;

    // Write shader hashes
    auto keys = &entry.shaders.vs;

    for (uint32_t i = 0; i < 6; i++) {
      if (!keys[i].eq(g_nullShaderKey)) {
        stageMask |= VkShaderStageFlagBits(1 << i);
        data.write(keys[i]);
      }
    }

    if (stageMask & VK_SHADER_STAGE_COMPUTE_BIT) {
      // Nothing else here to write out
      data.write(entry.cpState.bsBindingMask);
    } else {
      // Pack render pass format
      data.write(uint8_t(entry.format.sampleCount));
      data.write(uint8_t(entry.format.depth.format));
      data.write(packLayout(entry.format.depth.layout));

      for (uint32_t i = 0; i < MaxNumRenderTargets; i++) {
        data.write(uint8_t(entry.format.color[i].format));
        data.write(packLayout(entry.format.color[i].layout));
      }

      // Write out common pipeline state
      data.write(entry.gpState.bsBindingMask);
      data.write(entry.gpState.ia);
      data.write(entry.gpState.il);
      data.write(entry.gpState.rs);
      data.write(entry.gpState.ms);
      data.write(entry.gpState.ds);
      data.write(entry.gpState.om);
      data.write(entry.gpState.dsFront);
      data.write(entry.gpState.dsBack);

      // Write out render target swizzles and blend info
      for (uint32_t i = 0; i < MaxNumRenderTargets; i++)
        data.write(entry.gpState.omSwizzle[i]);

      for (uint32_t i = 0; i < MaxNumRenderTargets; i++)
        data.write(entry.gpState.omBlend[i]);

      // Write out input layout for defined attributes
      for (uint32_t i = 0; i < entry.gpState.il.attributeCount(); i++)
        data.write(entry.gpState.ilAttributes[i]);

      for (uint32_t i = 0; i < entry.gpState.il.bindingCount(); i++)
        data.write(entry.gpState.ilBindings[i]);
    }

    // Write out all non-zero spec constants
    auto& sc = (stageMask & VK_SHADER_STAGE_COMPUTE_BIT)
      ? entry.cpState.sc
      : entry.gpState.sc;

    uint32_t specConstantMask = 0;

    for (uint32_t i = 0; i < MaxNumSpecConstants; i++)
      specConstantMask |= sc.specConstants[i] ? (1 << i) : 0;

    data.write(specConstantMask);

    for (uint32_t i = 0; i < MaxNumSpecConstants; i++) {
      if (specConstantMask & (1 << i))
        data.write(sc.specConstants[i]);
    }

    return stageMask;
  }


  /* Cache files hold pipelines for both kinds of drivers, see ff13_pipeline_form.h. */
  namespace {
    bool g_samplerTypes = false;

    // Needed again only when the file is rewritten: entries of the other kind, and which of m_entries had the mark.
    std::vector<DxvkStateCacheEntry> g_otherDrivers;
    std::vector<bool>                g_marked;

    uint32_t& samplerTypesOf(DxvkGraphicsPipelineStateInfo& state) {
      return state.sc.specConstants[D3D9SpecConstantId::SamplerType];
    }

    /** Brings an entry into the form the game asks for. False when this driver never asks for it. */
    bool useCurrentForm(DxvkStateCacheEntry& entry, bool& marked) {
      marked = false;

      if (!entry.shaders.cs.eq(g_nullShaderKey))
        return true;

      clearIgnoredBlendState(entry.gpState);

      uint32_t& types = samplerTypesOf(entry.gpState);
      marked = types == SamplerTypesNotUsed;

      if (marked ? g_samplerTypes : (types != 0u && !g_samplerTypes))
        return false;

      if (marked)
        types = 0u;
      return true;
    }

    /** The two bits of every sampler the pixel shader declares. */
    uint32_t usedSamplerTypeBits(const DxvkDescriptorSlotMapping& slots) {
      uint32_t used = 0u;
      for (uint32_t i = 0; i < 16; i++) {
        if (slots.getBindingId(computeResourceSlotId(DxsoProgramType::PixelShader, DxsoBindingType::Image, i)) < MaxNumActiveBindings)
          used |= 1u << i;
      }
      return samplerTypeBits(used);
    }
  }


  bool DxvkStateCacheKey::eq(const DxvkStateCacheKey& key) const {
    return this->vs.eq(key.vs)
        && this->tcs.eq(key.tcs)
        && this->tes.eq(key.tes)
        && this->gs.eq(key.gs)
        && this->fs.eq(key.fs)
        && this->cs.eq(key.cs);
  }


  size_t DxvkStateCacheKey::hash() const {
    DxvkHashState hash;
    hash.add(this->vs.hash());
    hash.add(this->tcs.hash());
    hash.add(this->tes.hash());
    hash.add(this->gs.hash());
    hash.add(this->fs.hash());
    hash.add(this->cs.hash());
    return hash;
  }


  DxvkStateCache::DxvkStateCache(
    const DxvkDevice*           device,
          DxvkPipelineManager*  pipeManager,
          DxvkRenderPassPool*   passManager)
  : m_pipeManager(pipeManager),
    m_passManager(passManager) {
    // When VK_EXT_graphics_pipeline_library fast-linking is active (Turnip / PanVK),
    // all built-in shaders are already compiled in vk_pipeline_cache_<driver>.bin and
    // linked in <0.5 ms via dxvk_gpl_cache. Bypass DxvkStateCache completely so in-game
    // zone loads never re-queue thousands of old monolithic entries or show SHADERS <N>.
    if (g_dxvkHasGpl && g_dxvkHasGplFastLink) {
      m_stopThreads.store(true);
      Logger::info("DXVK: State cache bypassed (GPL Fast-Link active)");
      return;
    }

    g_samplerTypes = usesSamplerTypeConstants(device->instance()->config());

    bool newFile = !readCacheFile();
    {
      std::lock_guard<std::mutex> wlk(g_ff13_written_mtx);
      g_ff13_written_hashes.clear();
    }

    if (newFile) {
      Logger::warn("DXVK: Creating new state cache file");

      // Start with an empty file
      std::ofstream file(getCacheFileName().c_str(),
        std::ios_base::binary |
        std::ios_base::trunc);

      if (!file && env::createDirectory(getCacheDir())) {
        file = std::ofstream(getCacheFileName().c_str(),
          std::ios_base::binary |
          std::ios_base::trunc);
      }

      // Write header with the current version number
      DxvkStateCacheHeader header;

      auto data = reinterpret_cast<const char*>(&header);
      auto size = sizeof(header);

      file.write(data, size);

      // Write all valid entries to the cache file in
      // case we're recovering a corrupted cache file
      for (size_t i = 0; i < m_entries.size(); i++) {
        DxvkStateCacheEntry e = m_entries[i];
        if (g_marked[i])
          samplerTypesOf(e.gpState) = SamplerTypesNotUsed;
        writeCacheEntry(file, e);
      }

      for (auto& e : g_otherDrivers)
        writeCacheEntry(file, e);
    }

    g_otherDrivers = { };
    g_marked = { };

    // Use half the available CPU cores for pipeline compilation
    uint32_t numCpuCores = dxvk::thread::hardware_concurrency();
    uint32_t numWorkers  = ((std::max(1u, numCpuCores) - 1) * 5) / 7;

    if (numWorkers <  1) numWorkers =  1;
    if (device->config().numCompilerThreads > 0)
      numWorkers = device->config().numCompilerThreads;

#ifdef __ANDROID__
    // During standalone :precompile allow up to 6 compiler workers across all cores (2 on low-RAM).
    // During gameplay with a warm Hybrid VkPipelineCache (FF13_HYBRID_PREWARMED=1) the number of
    // silent materialization workers is a per-driver-path policy (GpuProfileConfig::gameplayWarmWorkers):
    // 0 on every path except Stock Adreno (1). Eager workers compete with T1/DxvkCsThread for the
    // CPU on 2+6-core Mali/Unisoc SoCs (Beta 16: 30.8 -> ~10 FPS), so low-RAM devices always get 0.
    // FF13_SC_WARM_WORKERS=0..3 overrides the policy for field A/B tests.
    const char *preMode = std::getenv("FF13_PRECOMPILE_MODE");
    const bool inPrecompile = (preMode && preMode[0] == '1');
    const char *hybWarm = std::getenv("FF13_HYBRID_PREWARMED");
    const bool hybridPrewarmed = !inPrecompile && (hybWarm && hybWarm[0] == '1');
    const char *lowRamEnv = std::getenv("FF13_PRECOMPILE_LOW_RAM");
    const bool lowRam = (lowRamEnv && lowRamEnv[0] == '1');
    if (hybridPrewarmed) {
      uint32_t warmWorkers = lowRam ? 0u : g_dxvkGpuProfile.gameplayWarmWorkers;
      const char *warmEnv = std::getenv("FF13_SC_WARM_WORKERS");
      const bool warmOverride = (warmEnv && warmEnv[0] >= '0' && warmEnv[0] <= '3' && warmEnv[1] == '\0');
      if (warmOverride)
        warmWorkers = uint32_t(warmEnv[0] - '0');
      numWorkers = warmWorkers;
      g_ff13_sc_silent_warm.store(numWorkers > 0u, std::memory_order_relaxed);
      bool loadingOnly = g_dxvkGpuProfile.warmWorkersLoadingOnly;
      const char *gateEnv = std::getenv("FF13_SC_WARM_GATE");
      if (gateEnv && (gateEnv[0] == '0' || gateEnv[0] == '1') && gateEnv[1] == '\0')
        loadingOnly = (gateEnv[0] == '1');
      g_ff13_sc_gate_enabled.store(numWorkers > 0u && loadingOnly, std::memory_order_relaxed);
      Logger::info(str::format("DXVK: Hybrid VkPipelineCache prewarmed — ", numWorkers,
        " silent gameplay worker(s) [profile=", g_dxvkGpuProfile.name ? g_dxvkGpuProfile.name : "?",
        warmOverride ? ", FF13_SC_WARM_WORKERS override" : (lowRam ? ", low-RAM" : ""),
        g_ff13_sc_gate_enabled.load(std::memory_order_relaxed) ? ", loading-only" : "", "]"));
    } else {
      g_ff13_sc_silent_warm.store(false, std::memory_order_relaxed);
      if (!inPrecompile && g_dxvkGpuProfile.skipMandatoryPrecompile) {
        // On-demand profiles (Stock-PowerVR): the seed would queue thousands of ~264 ms compiles
        // that are never drawn and starve the async compiler that builds the visible ones.
        numWorkers = 0u;
      } else if (inPrecompile) {
        // Standalone :precompile (no active game threads): ignore dxvk.conf's gameplay
        // numCompilerThreads cap and use up to 6 cores on normal devices (2 on low-RAM <=4.5 GB)
        // so 16K+ Hybrid seed pipelines compile ~1.5x faster without risking LMK.
        uint32_t preWorkers = lowRam
          ? 2u
          : std::max(2u, std::min(6u, numCpuCores > 2u ? numCpuCores - 2u : 2u));
        if (g_dxvkGpuProfile.precompileMaxWorkers > 0u)
          preWorkers = std::min(preWorkers, g_dxvkGpuProfile.precompileMaxWorkers);
        numWorkers = preWorkers;
      } else {
        const uint32_t maxMobileWorkers = (detect_cpu_split(nullptr) && !lowRam) ? 3u : 2u;
        if (numWorkers > maxMobileWorkers) numWorkers = maxMobileWorkers;
      }
      Logger::info(str::format("DXVK: Using ", numWorkers, " compiler threads",
        inPrecompile ? (lowRam ? " (precompile low-RAM)" : " (precompile multi-core)")
                     : (lowRam ? " (low-RAM mode)" : "")));
    }
#else
    if (numWorkers > 32) numWorkers = 32;
    Logger::info(str::format("DXVK: Using ", numWorkers, " compiler threads"));
#endif
    
    // Start the worker threads and the file writer
    g_ff13_sc_workers.store(int32_t(numWorkers), std::memory_order_relaxed);
    m_workerBusy.store(numWorkers);

    for (uint32_t i = 0; i < numWorkers; i++) {
      m_workerThreads.emplace_back([this] () { workerFunc(); });

      // TODO: better solution for this.
#ifndef DXVK_NATIVE
      m_workerThreads[i].set_priority(ThreadPriority::Lowest);
#endif
    }
    
    m_writerThread = dxvk::thread([this] () { writerFunc(); });
  }
  

  DxvkStateCache::~DxvkStateCache() {
    this->stopWorkerThreads();
  }


  void DxvkStateCache::addGraphicsPipeline(
    const DxvkStateCacheKey&              shaders,
    const DxvkGraphicsPipelineStateInfo&  state,
    const DxvkRenderPassFormat&           format) {
    if (m_stopThreads.load(std::memory_order_relaxed))
      return;
    if (shaders.vs.eq(g_nullShaderKey))
      return;
    
    // Do not add an entry that is already in the startup cache (m_entries/m_entryMap stay
    // immutable after startup so workerFunc() reads them lock-free with zero reallocation risk).
    auto entries = m_entryMap.equal_range(shaders);

    for (auto e = entries.first; e != entries.second; e++) {
      const DxvkStateCacheEntry& entry = m_entries[e->second];

      if (entry.format.eq(format) && entry.gpState == state)
        return;
    }

    // Queue a job to write this pipeline to the cache (writerFunc deduplicates exact SHA-1
    // hashes across the session so repeated draws never append duplicate copies to disk).
    std::unique_lock<dxvk::mutex> lock(m_writerLock);

    m_writerQueue.push({ shaders, state,
      DxvkComputePipelineStateInfo(),
      format, g_nullHash });
    m_writerCond.notify_one();
  }


  void DxvkStateCache::addComputePipeline(
    const DxvkStateCacheKey&              shaders,
    const DxvkComputePipelineStateInfo&   state) {
    if (m_stopThreads.load(std::memory_order_relaxed))
      return;
    if (shaders.cs.eq(g_nullShaderKey))
      return;

    // Do not add an entry that is already in the startup cache
    auto entries = m_entryMap.equal_range(shaders);

    for (auto e = entries.first; e != entries.second; e++) {
      if (m_entries[e->second].cpState == state)
        return;
    }

    // Queue a job to write this pipeline to the cache
    std::unique_lock<dxvk::mutex> lock(m_writerLock);

    m_writerQueue.push({ shaders,
      DxvkGraphicsPipelineStateInfo(), state,
      DxvkRenderPassFormat(), g_nullHash });
    m_writerCond.notify_one();
  }


  void DxvkStateCache::registerShader(const Rc<DxvkShader>& shader) {
    if (m_stopThreads.load(std::memory_order_relaxed) || m_workerThreads.empty())
      return;
    g_ff13_sc_last_register_ms.store(sc_now_ms(), std::memory_order_relaxed);
    DxvkShaderKey key = shader->getShaderKey();

    if (key.eq(g_nullShaderKey))
      return;
    
    // Add the shader so we can look it up by its key; ignore duplicate registrations
    // so multi-threaded precompile/runtime calls never re-queue pipelines for the same shader.
    std::unique_lock<dxvk::mutex> entryLock(m_entryLock);
    if (!m_shaderMap.insert({ key, shader }).second)
      return;

    // Deferred lock, don't stall workers unless we have to
    std::unique_lock<dxvk::mutex> workerLock;

    auto pipelines = m_pipelineMap.equal_range(key);

    for (auto p = pipelines.first; p != pipelines.second; p++) {
      WorkerItem item;

      if (!getShaderByKey(p->second.vs,  item.gp.vs)
       || !getShaderByKey(p->second.tcs, item.gp.tcs)
       || !getShaderByKey(p->second.tes, item.gp.tes)
       || !getShaderByKey(p->second.gs,  item.gp.gs)
       || !getShaderByKey(p->second.fs,  item.gp.fs)
       || !getShaderByKey(p->second.cs,  item.cp.cs))
        continue;

      uint32_t entryCount = 0u;
      auto entries = m_entryMap.equal_range(p->second);
      for (auto e = entries.first; e != entries.second; ++e)
        entryCount += 1u;
      if (entryCount == 0u)
        continue;
      
      if (!workerLock)
        workerLock = std::unique_lock<dxvk::mutex>(m_workerLock);
      
      m_workerQueue.push(item);
      g_ff13_sc_pending.fetch_add(entryCount, std::memory_order_release);
    }

    if (workerLock)
      m_workerCond.notify_all();
  }


  void DxvkStateCache::stopWorkerThreads() {
    { std::lock_guard<dxvk::mutex> workerLock(m_workerLock);
      std::lock_guard<dxvk::mutex> writerLock(m_writerLock);

      if (m_stopThreads.exchange(true))
        return;

      m_workerCond.notify_all();
      m_writerCond.notify_all();
    }

    for (auto& worker : m_workerThreads)
      worker.join();
    
    m_writerThread.join();
  }


  DxvkShaderKey DxvkStateCache::getShaderKey(const Rc<DxvkShader>& shader) const {
    return shader != nullptr ? shader->getShaderKey() : g_nullShaderKey;
  }


  bool DxvkStateCache::getShaderByKey(
    const DxvkShaderKey&            key,
          Rc<DxvkShader>&           shader) const {
    if (key.eq(g_nullShaderKey))
      return true;
    
    auto entry = m_shaderMap.find(key);
    if (entry == m_shaderMap.end())
      return false;

    shader = entry->second;
    return true;
  }


  void DxvkStateCache::mapPipelineToEntry(
    const DxvkStateCacheKey&        key,
          size_t                    entryId) {
    m_entryMap.insert({ key, entryId });
  }

  
  void DxvkStateCache::mapShaderToPipeline(
    const DxvkShaderKey&            shader,
    const DxvkStateCacheKey&        key) {
    if (!shader.eq(g_nullShaderKey))
      m_pipelineMap.insert({ shader, key });
  }


  void DxvkStateCache::compilePipelines(const WorkerItem& item) {
    DxvkStateCacheKey key;
    key.vs  = getShaderKey(item.gp.vs);
    key.tcs = getShaderKey(item.gp.tcs);
    key.tes = getShaderKey(item.gp.tes);
    key.gs  = getShaderKey(item.gp.gs);
    key.fs  = getShaderKey(item.gp.fs);
    key.cs  = getShaderKey(item.cp.cs);

    auto markEntryDone = []() {
      static const bool s_inPrecompile = []() {
        const char* e = std::getenv("FF13_PRECOMPILE_MODE");
        return (e != nullptr && e[0] == '1');
      }();
      uint32_t doneCount = g_ff13_sc_compiled.fetch_add(1u, std::memory_order_relaxed) + 1u;
      uint32_t prev = g_ff13_sc_pending.load(std::memory_order_relaxed);
      while (prev > 0 && !g_ff13_sc_pending.compare_exchange_weak(
               prev, prev - 1u, std::memory_order_release, std::memory_order_relaxed)) {}
      if (s_inPrecompile) {
        if ((prev == 1u && doneCount >= 32u) || (doneCount % 4096u == 0u)) {
          ff13_dxvk_flush_pipeline_cache();
        }
      } else if (prev == 1u && doneCount >= 32u) {
        // Non-blocking background save with 60s cooldown (never stalls gameplay or workers).
        ff13_dxvk_flush_pipeline_cache();
      }
    };

    if (item.cp.cs == nullptr) {
      auto pipeline = m_pipeManager->createGraphicsPipeline(item.gp);
      auto entries = m_entryMap.equal_range(key);

      DxvkDescriptorSlotMapping slots;
      if (item.gp.vs != nullptr) item.gp.vs->defineResourceSlots(slots);
      if (item.gp.fs != nullptr) item.gp.fs->defineResourceSlots(slots);

      const uint32_t clipPlanes = clipPlaneBinding(slots);
      const uint32_t typeBits   = g_samplerTypes ? usedSamplerTypeBits(slots) : 0u;

      SpeculativeStateCacheScope specScope;
      for (auto e = entries.first; e != entries.second; e++) {
        if (m_stopThreads.load(std::memory_order_relaxed))
          break;
        const auto& entry = m_entries[e->second];

        DxvkGraphicsPipelineStateInfo state = entry.gpState;
        samplerTypesOf(state) &= typeBits;
        addClipPlaneBinding(state.bsBindingMask, clipPlanes);

        auto rp = m_passManager->getRenderPass(entry.format);
        if (sc_in_precompile())
          sc_set_inflight(str::format("vs=", key.vs.toString(), " fs=", key.fs.toString()));
        pipeline->compilePipeline(state, rp);
        markEntryDone();
      }
      sc_set_inflight(std::string());
    } else {
      auto pipeline = m_pipeManager->createComputePipeline(item.cp);
      auto entries = m_entryMap.equal_range(key);

      for (auto e = entries.first; e != entries.second; e++) {
        if (m_stopThreads.load(std::memory_order_relaxed))
          break;
        const auto& entry = m_entries[e->second];
        pipeline->compilePipeline(entry.cpState);
        markEntryDone();
      }
    }
  }


  bool DxvkStateCache::readCacheFile() {
    // Open state file and just fail if it doesn't exist
    std::ifstream ifile(getCacheFileName().c_str(), std::ios_base::binary);

    if (!ifile) {
      Logger::warn("DXVK: No state cache file found");
      return false;
    }

    // The header stores the state cache version,
    // we need to regenerate it if it's outdated
    DxvkStateCacheHeader newHeader;
    DxvkStateCacheHeader curHeader;

    if (!readCacheHeader(ifile, curHeader)) {
      Logger::warn("DXVK: Failed to read state cache header");
      return false;
    }

    // Struct size hasn't changed between v2 and v4
    size_t expectedSize = newHeader.entrySize;

    if (curHeader.version <= 4)
      expectedSize = sizeof(DxvkStateCacheEntryV4);
    else if (curHeader.version <= 5)
      expectedSize = sizeof(DxvkStateCacheEntryV5);
    else if (curHeader.version <= 6)
      expectedSize = sizeof(DxvkStateCacheEntryV6);
    else if (curHeader.version <= 7)
      expectedSize = sizeof(DxvkStateCacheEntry);

    if (curHeader.entrySize != expectedSize) {
      Logger::warn("DXVK: State cache entry size changed");
      return false;
    }

    // Discard caches of unsupported versions
    if (curHeader.version < 2 || curHeader.version > newHeader.version) {
      Logger::warn("DXVK: State cache version not supported");
      return false;
    }

    // Notify user about format conversion
    if (curHeader.version != newHeader.version)
      Logger::warn(str::format("DXVK: Updating state cache version to v", newHeader.version));

    // Read actual cache entries from the file, deduplicating identical hashes on load
    // so bloated append-only caches never compile the same pipeline twice.
    uint32_t numInvalidEntries = 0;
    uint32_t numDuplicateEntries = 0;
    struct Sha1HashHasher {
      size_t operator()(const Sha1Hash& h) const {
        size_t v = 2166136261u;
        for (uint32_t i = 0; i < 5u; ++i)
          v = (v ^ size_t(h.dword(i))) * 16777619u;
        return v;
      }
    };
    std::unordered_set<Sha1Hash, Sha1HashHasher> seenEntryHashes;

    const char* preModeEnv = std::getenv("FF13_PRECOMPILE_MODE");
    const bool recordNeeded = (preModeEnv && preModeEnv[0] == '1');
    std::unordered_set<NeededShaderKey, NeededShaderKeyHash> localNeeded;
    auto recordKey = [&](const DxvkShaderKey& sk) {
      if (!recordNeeded || sk.eq(g_nullShaderKey)) return;
      const Sha1Hash& sh = sk.sha1();
      localNeeded.insert(NeededShaderKey{
        uint32_t(sk.type()),
        { sh.dword(0), sh.dword(1), sh.dword(2), sh.dword(3), sh.dword(4) }
      });
    };

    while (ifile) {
      DxvkStateCacheEntry entry;

      if (readCacheEntry(curHeader.version, ifile, entry)) {
        bool marked = false;
        const bool usable = useCurrentForm(entry, marked);

        DxvkStateCacheEntryData packed;
        packEntry(entry, packed);
        entry.hash = packed.computeHash();

        if (!seenEntryHashes.insert(entry.hash).second) {
          numDuplicateEntries += 1;
          continue;
        }
        if (!usable) {
          g_otherDrivers.push_back(entry);
          continue;
        }
        size_t entryId = m_entries.size();
        m_entries.push_back(entry);
        g_marked.push_back(marked);

        /* Map each unique (VS, FS, ...) shader combination into m_pipelineMap ONLY ONCE.
         * Previously mapping every entry inserted c copies of the same shader pair into
         * m_pipelineMap, causing O(c^2) duplicate WorkerItems (>1,000,000 redundant lookups). */
        const bool isNewShaderCombo = (m_entryMap.find(entry.shaders) == m_entryMap.end());
        mapPipelineToEntry(entry.shaders, entryId);

        if (isNewShaderCombo) {
          mapShaderToPipeline(entry.shaders.vs,  entry.shaders);
          mapShaderToPipeline(entry.shaders.tcs, entry.shaders);
          mapShaderToPipeline(entry.shaders.tes, entry.shaders);
          mapShaderToPipeline(entry.shaders.gs,  entry.shaders);
          mapShaderToPipeline(entry.shaders.fs,  entry.shaders);
          mapShaderToPipeline(entry.shaders.cs,  entry.shaders);
        }

        recordKey(entry.shaders.vs);
        recordKey(entry.shaders.tcs);
        recordKey(entry.shaders.tes);
        recordKey(entry.shaders.gs);
        recordKey(entry.shaders.fs);
        recordKey(entry.shaders.cs);
      } else if (ifile) {
        numInvalidEntries += 1;
      }
    }

    if (recordNeeded) {
      std::lock_guard<std::mutex> lock(g_ff13_needed_mtx);
      g_ff13_needed_shaders = std::move(localNeeded);
      g_ff13_needed_ready.store(true, std::memory_order_release);
    }

    Logger::info(str::format(
      "DXVK: Read ", m_entries.size(),
      " valid state cache entries",
      numDuplicateEntries ? str::format(" (deduped ", numDuplicateEntries, " duplicates)") : std::string(),
      g_otherDrivers.empty() ? std::string() : str::format(" (", g_otherDrivers.size(), " for other drivers)")));

    if (numInvalidEntries) {
      Logger::warn(str::format(
        "DXVK: Skipped ", numInvalidEntries,
        " invalid state cache entries"));
      return false;
    }

    // Auto-compact bloated append-only caches once on normal startup so old duplicate-heavy
    // files (e.g. 12 MB with 30K duplicates) shrink back to their compact unique size.
    if (!recordNeeded && numDuplicateEntries > 512u) {
      Logger::info(str::format(
        "DXVK: Compacting state cache on disk (removing ", numDuplicateEntries, " duplicate entries)"));
      return false;
    }
    
    // Rewrite entire state cache if it is outdated
    return curHeader.version == newHeader.version;
  }


  bool DxvkStateCache::readCacheHeader(
          std::istream&             stream,
          DxvkStateCacheHeader&     header) const {
    DxvkStateCacheHeader expected;

    auto data = reinterpret_cast<char*>(&header);
    auto size = sizeof(header);

    if (!stream.read(data, size))
      return false;
    
    for (uint32_t i = 0; i < 4; i++) {
      if (expected.magic[i] != header.magic[i])
        return false;
    }
    
    return true;
  }


  bool DxvkStateCache::readCacheEntryV7(
          uint32_t                  version,
          std::istream&             stream, 
          DxvkStateCacheEntry&      entry) const {
    if (version <= 6) {
      DxvkStateCacheEntryV6 v6;

      if (version <= 4) {
        DxvkStateCacheEntryV4 v4;

        if (!readCacheEntryTyped(stream, v4))
          return false;

        if (version == 2)
          convertEntryV2(v4);

        if (!convertEntryV4(v4, v6))
          return false;
      } else if (version <= 5) {
        DxvkStateCacheEntryV5 v5;

        if (!readCacheEntryTyped(stream, v5))
          return false;

        if (!convertEntryV5(v5, v6))
          return false;
      } else {
        if (!readCacheEntryTyped(stream, v6))
          return false;
      }

      return convertEntryV6(v6, entry);
    } else {
      return readCacheEntryTyped(stream, entry);
    }
  }


  bool DxvkStateCache::readCacheEntry(
          uint32_t                  version,
          std::istream&             stream, 
          DxvkStateCacheEntry&      entry) const {
    if (version < 8)
      return readCacheEntryV7(version, stream, entry);

    // Read entry metadata and actual data
    DxvkStateCacheEntryHeader header;
    DxvkStateCacheEntryData data;
    Sha1Hash hash;
  
    if (!stream.read(reinterpret_cast<char*>(&header), sizeof(header))
     || !stream.read(reinterpret_cast<char*>(&hash), sizeof(hash))
     || !data.readFromStream(stream, header.entrySize))
      return false;

    // Validate hash, skip entry if invalid
    if (hash != data.computeHash())
      return false;

    entry.hash = hash;

    // Read shader hashes
    VkShaderStageFlags stageMask = VkShaderStageFlags(header.stageMask);
    auto keys = &entry.shaders.vs;

    for (uint32_t i = 0; i < 6; i++) {
      if (stageMask & VkShaderStageFlagBits(1 << i))
        data.read(keys[i], version);
      else
        keys[i] = g_nullShaderKey;
    }

    if (stageMask & VK_SHADER_STAGE_COMPUTE_BIT) {
      if (!data.read(entry.cpState.bsBindingMask, version))
        return false;
    } else {
      // Read packed render pass format
      uint8_t sampleCount = 0;
      uint8_t imageFormat = 0;
      uint8_t imageLayout = 0;

      if (!data.read(sampleCount, version)
       || !data.read(imageFormat, version)
       || !data.read(imageLayout, version))
        return false;

      entry.format.sampleCount = VkSampleCountFlagBits(sampleCount);
      entry.format.depth.format = VkFormat(imageFormat);
      entry.format.depth.layout = unpackImageLayout(imageLayout);

      for (uint32_t i = 0; i < MaxNumRenderTargets; i++) {
        if (!data.read(imageFormat, version)
         || !data.read(imageLayout, version))
          return false;

        entry.format.color[i].format = VkFormat(imageFormat);
        entry.format.color[i].layout = unpackImageLayout(imageLayout);
      }

      if (!validateRenderPassFormat(entry.format))
        return false;

      // Read common pipeline state
      if (!data.read(entry.gpState.bsBindingMask, version)
       || !data.read(entry.gpState.ia, version)
       || !data.read(entry.gpState.il, version)
       || !data.read(entry.gpState.rs, version)
       || !data.read(entry.gpState.ms, version)
       || !data.read(entry.gpState.ds, version)
       || !data.read(entry.gpState.om, version)
       || !data.read(entry.gpState.dsFront, version)
       || !data.read(entry.gpState.dsBack, version))
        return false;

      if (entry.gpState.il.attributeCount() > MaxNumVertexAttributes
       || entry.gpState.il.bindingCount() > MaxNumVertexBindings)
        return false;

      // Read render target swizzles
      for (uint32_t i = 0; i < MaxNumRenderTargets; i++) {
        if (!data.read(entry.gpState.omSwizzle[i], version))
          return false;
      }

      // Read render target blend info
      for (uint32_t i = 0; i < MaxNumRenderTargets; i++) {
        if (!data.read(entry.gpState.omBlend[i], version))
          return false;
      }

      // Read defined vertex attributes
      for (uint32_t i = 0; i < entry.gpState.il.attributeCount(); i++) {
        if (!data.read(entry.gpState.ilAttributes[i], version))
          return false;
      }

      // Read defined vertex bindings
      for (uint32_t i = 0; i < entry.gpState.il.bindingCount(); i++) {
        if (!data.read(entry.gpState.ilBindings[i], version))
          return false;
      }
    }

    // Read non-zero spec constants
    auto& sc = (stageMask & VK_SHADER_STAGE_COMPUTE_BIT)
      ? entry.cpState.sc
      : entry.gpState.sc;

    uint32_t specConstantMask = 0;

    if (!data.read(specConstantMask, version))
      return false;

    for (uint32_t i = 0; i < MaxNumSpecConstants; i++) {
      if (specConstantMask & (1 << i)) {
        if (!data.read(sc.specConstants[i], version))
          return false;
      }
    }

    return true;
  }


  void DxvkStateCache::writeCacheEntry(
          std::ostream&             stream, 
          DxvkStateCacheEntry&      entry) const {
    DxvkStateCacheEntryData data;
    const VkShaderStageFlags stageMask = packEntry(entry, data);

    // General layout: header -> hash -> data
    DxvkStateCacheEntryHeader header;
    header.stageMask = uint8_t(stageMask);
    header.entrySize = data.size();

    Sha1Hash hash = data.computeHash();

    // Skip writing if an identical entry was already appended during this session.
    {
      std::lock_guard<std::mutex> wlk(g_ff13_written_mtx);
      if (!g_ff13_written_hashes.insert(hash).second)
        return;
    }

    stream.write(reinterpret_cast<char*>(&header), sizeof(header));
    stream.write(reinterpret_cast<char*>(&hash), sizeof(hash));
    stream.write(data.data(), data.size());
    stream.flush();
  }


  bool DxvkStateCache::convertEntryV2(
          DxvkStateCacheEntryV4&    entry) const {
    // Semantics changed:
    // v2: rsDepthClampEnable
    // v3: rsDepthClipEnable
    entry.gpState.rsDepthClipEnable = !entry.gpState.rsDepthClipEnable;

    // Frontend changed: Depth bias
    // will typically be disabled
    entry.gpState.rsDepthBiasEnable = VK_FALSE;
    return true;
  }


  bool DxvkStateCache::convertEntryV4(
    const DxvkStateCacheEntryV4&    in,
          DxvkStateCacheEntryV6&    out) const {
    out.shaders = in.shaders;
    out.format  = in.format;
    out.hash    = in.hash;

    out.cpState.bsBindingMask           = in.cpState.bsBindingMask;
    out.gpState.bsBindingMask           = in.gpState.bsBindingMask;
    
    out.gpState.iaPrimitiveTopology     = in.gpState.iaPrimitiveTopology;
    out.gpState.iaPrimitiveRestart      = in.gpState.iaPrimitiveRestart;
    out.gpState.iaPatchVertexCount      = in.gpState.iaPatchVertexCount;
    
    out.gpState.ilAttributeCount        = in.gpState.ilAttributeCount;
    out.gpState.ilBindingCount          = in.gpState.ilBindingCount;

    for (uint32_t i = 0; i < in.gpState.ilAttributeCount; i++)
      out.gpState.ilAttributes[i]       = in.gpState.ilAttributes[i];

    for (uint32_t i = 0; i < in.gpState.ilBindingCount; i++) {
      out.gpState.ilBindings[i]         = in.gpState.ilBindings[i];
      out.gpState.ilDivisors[i]         = in.gpState.ilDivisors[i];
    }
    
    out.gpState.rsDepthClipEnable       = in.gpState.rsDepthClipEnable;
    out.gpState.rsDepthBiasEnable       = in.gpState.rsDepthBiasEnable;
    out.gpState.rsPolygonMode           = in.gpState.rsPolygonMode;
    out.gpState.rsCullMode              = in.gpState.rsCullMode;
    out.gpState.rsFrontFace             = in.gpState.rsFrontFace;
    out.gpState.rsViewportCount         = in.gpState.rsViewportCount;
    out.gpState.rsSampleCount           = in.gpState.rsSampleCount;
    
    out.gpState.msSampleCount           = in.gpState.msSampleCount;
    out.gpState.msSampleMask            = in.gpState.msSampleMask;
    out.gpState.msEnableAlphaToCoverage = in.gpState.msEnableAlphaToCoverage;
    
    out.gpState.dsEnableDepthTest       = in.gpState.dsEnableDepthTest;
    out.gpState.dsEnableDepthWrite      = in.gpState.dsEnableDepthWrite;
    out.gpState.dsEnableStencilTest     = in.gpState.dsEnableStencilTest;
    out.gpState.dsDepthCompareOp        = in.gpState.dsDepthCompareOp;
    out.gpState.dsStencilOpFront        = in.gpState.dsStencilOpFront;
    out.gpState.dsStencilOpBack         = in.gpState.dsStencilOpBack;
    
    out.gpState.omEnableLogicOp         = in.gpState.omEnableLogicOp;
    out.gpState.omLogicOp               = in.gpState.omLogicOp;

    for (uint32_t i = 0; i < 8; i++) {
      out.gpState.omBlendAttachments[i] = in.gpState.omBlendAttachments[i];
      out.gpState.omComponentMapping[i] = in.gpState.omComponentMapping[i];
    }

    return true;
  }


  bool DxvkStateCache::convertEntryV5(
    const DxvkStateCacheEntryV5&    in,
          DxvkStateCacheEntryV6&    out) const {
    out.shaders = in.shaders;
    out.gpState = in.gpState;
    out.format  = in.format;
    out.hash    = in.hash;

    out.cpState.bsBindingMask = in.cpState.bsBindingMask;
    return true;
  }


  bool DxvkStateCache::convertEntryV6(
    const DxvkStateCacheEntryV6&    in,
          DxvkStateCacheEntry&      out) const {
    out.shaders = in.shaders;
    out.format  = in.format;
    out.hash    = in.hash;

    if (in.shaders.cs.eq(g_nullShaderKey)) {
      // Binding mask
      out.gpState.bsBindingMask = in.gpState.bsBindingMask.convert();

      // Graphics state
      out.gpState.ia = DxvkIaInfo(
        in.gpState.iaPrimitiveTopology,
        in.gpState.iaPrimitiveRestart,
        in.gpState.iaPatchVertexCount);
      
      out.gpState.il = DxvkIlInfo(
        in.gpState.ilAttributeCount,
        in.gpState.ilBindingCount);
      
      for (uint32_t i = 0; i < in.gpState.ilAttributeCount; i++) {
        out.gpState.ilAttributes[i] = DxvkIlAttribute(
          in.gpState.ilAttributes[i].location,
          in.gpState.ilAttributes[i].binding,
          in.gpState.ilAttributes[i].format,
          in.gpState.ilAttributes[i].offset);
      }
      
      for (uint32_t i = 0; i < in.gpState.ilBindingCount; i++) {
        out.gpState.ilBindings[i] = DxvkIlBinding(
          in.gpState.ilBindings[i].binding,
          in.gpState.ilBindings[i].stride,
          in.gpState.ilBindings[i].inputRate,
          in.gpState.ilDivisors[i]);
      }
      
      out.gpState.rs = DxvkRsInfo(
        in.gpState.rsDepthClipEnable,
        in.gpState.rsDepthBiasEnable,
        in.gpState.rsPolygonMode,
        in.gpState.rsCullMode,
        in.gpState.rsFrontFace,
        in.gpState.rsViewportCount,
        in.gpState.rsSampleCount,
        VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT);

      out.gpState.ms = DxvkMsInfo(
        in.gpState.msSampleCount,
        in.gpState.msSampleMask,
        in.gpState.msEnableAlphaToCoverage);
      
      out.gpState.ds = DxvkDsInfo(
        in.gpState.dsEnableDepthTest,
        in.gpState.dsEnableDepthWrite,
        in.gpState.dsEnableDepthBoundsTest,
        in.gpState.dsEnableStencilTest,
        in.gpState.dsDepthCompareOp);
      
      out.gpState.dsFront = DxvkDsStencilOp(in.gpState.dsStencilOpFront);
      out.gpState.dsBack  = DxvkDsStencilOp(in.gpState.dsStencilOpBack);

      out.gpState.om = DxvkOmInfo(
        in.gpState.omEnableLogicOp,
        in.gpState.omLogicOp);
      
      for (uint32_t i = 0; i < 8 && i < MaxNumRenderTargets; i++) {
        out.gpState.omBlend[i] = DxvkOmAttachmentBlend(
          in.gpState.omBlendAttachments[i].blendEnable,
          in.gpState.omBlendAttachments[i].srcColorBlendFactor,
          in.gpState.omBlendAttachments[i].dstColorBlendFactor,
          in.gpState.omBlendAttachments[i].colorBlendOp,
          in.gpState.omBlendAttachments[i].srcAlphaBlendFactor,
          in.gpState.omBlendAttachments[i].dstAlphaBlendFactor,
          in.gpState.omBlendAttachments[i].alphaBlendOp,
          in.gpState.omBlendAttachments[i].colorWriteMask);
        
        out.gpState.omSwizzle[i] = DxvkOmAttachmentSwizzle(
          in.gpState.omComponentMapping[i]);
      }

      // Specialization constants
      for (uint32_t i = 0; i < 8 && i < MaxNumSpecConstants; i++)
        out.cpState.sc.specConstants[i] = in.cpState.scSpecConstants[i];
    } else {
      // Binding mask
      out.cpState.bsBindingMask = in.cpState.bsBindingMask.convert();

      for (uint32_t i = 0; i < 8 && i < MaxNumSpecConstants; i++)
        out.gpState.sc.specConstants[i] = in.gpState.scSpecConstants[i];
    }

    return true;
  }


  void DxvkStateCache::workerFunc() {
    env::setThreadName("dxvk-shader");
#ifdef __ANDROID__
    // Speculative state-cache workers must stay below the async pipeline workers (nice +8 in
    // dxvk_graphics_async.cpp), which compile what the current frame is waiting for.
    pin_compiler_thread_little(12);
#endif
    const uint32_t slot = g_ff13_worker_slots.fetch_add(1u, std::memory_order_relaxed);
    if (slot < kMaxTrackedWorkers)
      t_ff13_worker_slot = int32_t(slot);

    while (!m_stopThreads.load()) {
      if (g_ff13_sc_gate_enabled.load(std::memory_order_relaxed) &&
          sc_now_ms() - g_ff13_sc_last_register_ms.load(std::memory_order_relaxed) > kWarmGateWindowMs) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        continue;
      }

      WorkerItem item;

      { std::unique_lock<dxvk::mutex> lock(m_workerLock);

        if (m_workerQueue.empty()) {
          m_workerBusy -= 1;
          m_workerCond.wait(lock, [this] () {
            return m_workerQueue.size()
                || m_stopThreads.load();
          });

          if (!m_workerQueue.empty())
            m_workerBusy += 1;
        }

        if (m_workerQueue.empty())
          break;
        
        item = m_workerQueue.front();
        m_workerQueue.pop();
      }

      compilePipelines(item);
    }
  }


  void DxvkStateCache::writerFunc() {
    env::setThreadName("dxvk-writer");
#ifdef __ANDROID__
    pin_compiler_thread_little(12);
#endif

    std::ofstream file;

    while (!m_stopThreads.load()) {
      DxvkStateCacheEntry entry;

      { std::unique_lock<dxvk::mutex> lock(m_writerLock);

        m_writerCond.wait(lock, [this] () {
          return m_writerQueue.size()
              || m_stopThreads.load();
        });

        if (m_writerQueue.size() == 0)
          break;

        entry = m_writerQueue.front();
        m_writerQueue.pop();
      }

      // Not "!file": a stream that was never opened has no error, and the first entry of every session was lost.
      if (!file.is_open()) {
        file = std::ofstream(getCacheFileName().c_str(),
          std::ios_base::binary |
          std::ios_base::app);
      }

      writeCacheEntry(file, entry);
    }
  }

#ifdef _WIN32
  std::wstring DxvkStateCache::getCacheFileName() const {
#else
  std::string DxvkStateCache::getCacheFileName() const {
#endif
    std::string path = getCacheDir();

    if (!path.empty() && *path.rbegin() != '/')
      path += '/';
    
    std::string exeName = env::getExeBaseName();
    path += exeName + ".dxvk-cache";

#ifdef _WIN32
    return str::tows(path.c_str());
#else
    return path;
#endif
  }


  std::string DxvkStateCache::getCacheDir() const {
    return env::getEnvVar("DXVK_STATE_CACHE_PATH");
  }


  uint8_t DxvkStateCache::packImageLayout(
          VkImageLayout             layout) {
    return packLayout(layout);
  }


  VkImageLayout DxvkStateCache::unpackImageLayout(
          uint8_t                   layout) {
    switch (layout) {
      case 0x80: return VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL;
      case 0x81: return VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL;
      default: return VkImageLayout(layout);
    }
  }


  bool DxvkStateCache::validateRenderPassFormat(
    const DxvkRenderPassFormat&     format) {
    bool valid = true;

    if (format.depth.format) {
      valid &= format.depth.layout == VK_IMAGE_LAYOUT_GENERAL
            || format.depth.layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
            || format.depth.layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
            || format.depth.layout == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL
            || format.depth.layout == VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL;
    }

    for (uint32_t i = 0; i < MaxNumRenderTargets && valid; i++) {
      if (format.color[i].format) {
        valid &= format.color[i].layout == VK_IMAGE_LAYOUT_GENERAL
              || format.color[i].layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      }
    }

    return valid;
  }

}
