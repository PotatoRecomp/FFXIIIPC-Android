/* Out-of-tree VK_EXT_graphics_pipeline_library (GPL) 4-part fast-linking cache
 * for DXVK 1.9.2b on Android ARM64 (refs/Skyrim_Android stays strictly read-only).
 *
 * Splits D3D9 graphics pipelines into 4 independent Vulkan pipeline libraries:
 *   1. VERTEX_INPUT_INTERFACE    (IA + VI — globally shared across all shaders)
 *   2. PRE_RASTERIZATION_SHADERS (VS + Viewport + Rasterization — shared per VS/RS/RP)
 *   3. FRAGMENT_SHADER           (FS + DepthStencil — shared across all VS paired with same FS!)
 *   4. FRAGMENT_OUTPUT_INTERFACE (Blend + MSAA — globally shared across all shaders)
 *
 * Because offline 1x White_Data pre-compilation builds standalone FRAGMENT_SHADER and
 * PRE_RASTERIZATION_SHADERS libraries with the exact same D3D9 layout signature into
 * vk_pipeline_cache_<driver>.bin (+ MESA_SHADER_CACHE_DIR), first-time runtime draws
 * hit pre-compiled GPU machine code and link in < 0.5 ms with zero .dxvk-cache recording.
 */
#include "dxvk_gpl_cache.h"
#include "dxvk_spec_const.h"

#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace dxvk {

namespace {

inline uint64_t fnv1a_bytes(uint64_t h, const void* data, size_t len) {
  const uint8_t* p = reinterpret_cast<const uint8_t*>(data);
  for (size_t i = 0; i < len; ++i) {
    h ^= static_cast<uint64_t>(p[i]);
    h *= 1099511628211ULL;
  }
  return h;
}

template<typename T>
inline uint64_t fnv1a_pod(uint64_t h, const T& v) {
  return fnv1a_bytes(h, &v, sizeof(T));
}

struct ViKey {
  VkDevice  device;
  uint32_t  topology;
  uint32_t  primitiveRestart;
  uint32_t  bindingCount;
  uint32_t  attribCount;
  uint32_t  divisorCount;
  std::array<VkVertexInputBindingDescription,             MaxNumVertexBindings>   bindings;
  std::array<VkVertexInputAttributeDescription,           MaxNumVertexAttributes> attribs;
  std::array<VkVertexInputBindingDivisorDescriptionEXT,   MaxNumVertexBindings>   divisors;

  bool operator==(const ViKey& o) const {
    if (device != o.device || topology != o.topology || primitiveRestart != o.primitiveRestart ||
        bindingCount != o.bindingCount || attribCount != o.attribCount || divisorCount != o.divisorCount)
      return false;
    if (bindingCount && std::memcmp(bindings.data(), o.bindings.data(), bindingCount * sizeof(bindings[0])) != 0)
      return false;
    if (attribCount && std::memcmp(attribs.data(), o.attribs.data(), attribCount * sizeof(attribs[0])) != 0)
      return false;
    if (divisorCount && std::memcmp(divisors.data(), o.divisors.data(), divisorCount * sizeof(divisors[0])) != 0)
      return false;
    return true;
  }
};

struct ViKeyHash {
  size_t operator()(const ViKey& k) const {
    uint64_t h = 14695981039346656037ULL;
    h = fnv1a_pod(h, k.device);
    h = fnv1a_pod(h, k.topology);
    h = fnv1a_pod(h, k.primitiveRestart);
    h = fnv1a_pod(h, k.bindingCount);
    h = fnv1a_pod(h, k.attribCount);
    h = fnv1a_pod(h, k.divisorCount);
    if (k.bindingCount) h = fnv1a_bytes(h, k.bindings.data(), k.bindingCount * sizeof(k.bindings[0]));
    if (k.attribCount)  h = fnv1a_bytes(h, k.attribs.data(),  k.attribCount  * sizeof(k.attribs[0]));
    if (k.divisorCount) h = fnv1a_bytes(h, k.divisors.data(), k.divisorCount * sizeof(k.divisors[0]));
    return static_cast<size_t>(h);
  }
};

struct PreRastKey {
  VkDevice      device;
  DxvkShaderKey vsKey;
  uint64_t      layoutSig;
  VkRenderPass  renderPass;
  uint64_t      specHash;
  uint32_t      undefinedInputs;
  uint32_t      viewportCount;
  uint32_t      polygonMode;
  uint32_t      cullMode;
  uint32_t      frontFace;
  uint32_t      conservativeMode;
  uint8_t       depthBiasEnable;
  uint8_t       depthClipEnable;
  uint8_t       dynDepthBias;
  uint8_t       pad;

  bool operator==(const PreRastKey& o) const {
    return device == o.device && vsKey.eq(o.vsKey) && layoutSig == o.layoutSig &&
           renderPass == o.renderPass && specHash == o.specHash &&
           undefinedInputs == o.undefinedInputs && viewportCount == o.viewportCount &&
           polygonMode == o.polygonMode && cullMode == o.cullMode && frontFace == o.frontFace &&
           conservativeMode == o.conservativeMode && depthBiasEnable == o.depthBiasEnable &&
           depthClipEnable == o.depthClipEnable && dynDepthBias == o.dynDepthBias;
  }
};

struct PreRastKeyHash {
  size_t operator()(const PreRastKey& k) const {
    uint64_t h = 14695981039346656037ULL;
    h = fnv1a_pod(h, k.device);
    h = fnv1a_pod(h, k.vsKey.hash());
    h = fnv1a_pod(h, k.layoutSig);
    h = fnv1a_pod(h, k.renderPass);
    h = fnv1a_pod(h, k.specHash);
    h = fnv1a_pod(h, k.undefinedInputs);
    h = fnv1a_pod(h, k.viewportCount);
    h = fnv1a_pod(h, k.polygonMode);
    h = fnv1a_pod(h, k.cullMode);
    h = fnv1a_pod(h, k.frontFace);
    h = fnv1a_pod(h, k.conservativeMode);
    h = fnv1a_pod(h, k.depthBiasEnable);
    h = fnv1a_pod(h, k.depthClipEnable);
    h = fnv1a_pod(h, k.dynDepthBias);
    return static_cast<size_t>(h);
  }
};

struct FragKey {
  VkDevice         device;
  DxvkShaderKey    fsKey;
  uint64_t         layoutSig;
  VkRenderPass     renderPass;
  uint64_t         specHash;
  uint32_t         undefinedInputs;
  uint32_t         sampleCount;
  uint32_t         sampleMask;
  uint32_t         depthCompareOp;
  VkStencilOpState front;
  VkStencilOpState back;
  uint8_t          depthTestEnable;
  uint8_t          depthWriteEnable;
  uint8_t          depthBoundsTestEnable;
  uint8_t          stencilTestEnable;
  uint8_t          dynDepthBounds;
  uint8_t          dynStencilRef;
  uint8_t          sampleShadingEnable;
  uint8_t          alphaToCoverage;
  uint8_t          fsDualSrcBlend;
  uint8_t          pad[3];

  bool operator==(const FragKey& o) const {
    return device == o.device && fsKey.eq(o.fsKey) && layoutSig == o.layoutSig &&
           renderPass == o.renderPass && specHash == o.specHash &&
           undefinedInputs == o.undefinedInputs && sampleCount == o.sampleCount &&
           sampleMask == o.sampleMask && depthCompareOp == o.depthCompareOp &&
           std::memcmp(&front, &o.front, sizeof(front)) == 0 &&
           std::memcmp(&back,  &o.back,  sizeof(back))  == 0 &&
           depthTestEnable == o.depthTestEnable && depthWriteEnable == o.depthWriteEnable &&
           depthBoundsTestEnable == o.depthBoundsTestEnable && stencilTestEnable == o.stencilTestEnable &&
           dynDepthBounds == o.dynDepthBounds && dynStencilRef == o.dynStencilRef &&
           sampleShadingEnable == o.sampleShadingEnable && alphaToCoverage == o.alphaToCoverage &&
           fsDualSrcBlend == o.fsDualSrcBlend;
  }
};

struct FragKeyHash {
  size_t operator()(const FragKey& k) const {
    uint64_t h = 14695981039346656037ULL;
    h = fnv1a_pod(h, k.device);
    h = fnv1a_pod(h, k.fsKey.hash());
    h = fnv1a_pod(h, k.layoutSig);
    h = fnv1a_pod(h, k.renderPass);
    h = fnv1a_pod(h, k.specHash);
    h = fnv1a_pod(h, k.undefinedInputs);
    h = fnv1a_pod(h, k.sampleCount);
    h = fnv1a_pod(h, k.sampleMask);
    h = fnv1a_pod(h, k.depthCompareOp);
    h = fnv1a_pod(h, k.front);
    h = fnv1a_pod(h, k.back);
    h = fnv1a_pod(h, k.depthTestEnable);
    h = fnv1a_pod(h, k.depthWriteEnable);
    h = fnv1a_pod(h, k.depthBoundsTestEnable);
    h = fnv1a_pod(h, k.stencilTestEnable);
    h = fnv1a_pod(h, k.dynDepthBounds);
    h = fnv1a_pod(h, k.dynStencilRef);
    h = fnv1a_pod(h, k.sampleShadingEnable);
    h = fnv1a_pod(h, k.alphaToCoverage);
    h = fnv1a_pod(h, k.fsDualSrcBlend);
    return static_cast<size_t>(h);
  }
};

struct FoKey {
  VkDevice      device;
  VkRenderPass  renderPass;
  uint32_t      sampleCount;
  uint32_t      sampleMask;
  uint32_t      logicOp;
  uint8_t       logicOpEnable;
  uint8_t       sampleShadingEnable;
  uint8_t       alphaToCoverage;
  uint8_t       dynBlendConstants;
  std::array<VkPipelineColorBlendAttachmentState, MaxNumRenderTargets> attachments;

  bool operator==(const FoKey& o) const {
    return device == o.device && renderPass == o.renderPass &&
           sampleCount == o.sampleCount && sampleMask == o.sampleMask &&
           logicOp == o.logicOp && logicOpEnable == o.logicOpEnable &&
           sampleShadingEnable == o.sampleShadingEnable &&
           alphaToCoverage == o.alphaToCoverage &&
           dynBlendConstants == o.dynBlendConstants &&
           std::memcmp(attachments.data(), o.attachments.data(), sizeof(attachments)) == 0;
  }
};

struct FoKeyHash {
  size_t operator()(const FoKey& k) const {
    uint64_t h = 14695981039346656037ULL;
    h = fnv1a_pod(h, k.device);
    h = fnv1a_pod(h, k.renderPass);
    h = fnv1a_pod(h, k.sampleCount);
    h = fnv1a_pod(h, k.sampleMask);
    h = fnv1a_pod(h, k.logicOp);
    h = fnv1a_pod(h, k.logicOpEnable);
    h = fnv1a_pod(h, k.sampleShadingEnable);
    h = fnv1a_pod(h, k.alphaToCoverage);
    h = fnv1a_pod(h, k.dynBlendConstants);
    h = fnv1a_bytes(h, k.attachments.data(), sizeof(k.attachments));
    return static_cast<size_t>(h);
  }
};

struct GplCacheState {
  std::mutex mtx;
  std::unordered_map<ViKey,      VkPipeline, ViKeyHash>      viLibs;
  std::unordered_map<PreRastKey, VkPipeline, PreRastKeyHash> preLibs;
  std::unordered_map<FragKey,    VkPipeline, FragKeyHash>    fsLibs;
  std::unordered_map<FoKey,      VkPipeline, FoKeyHash>      foLibs;
  std::unordered_set<uint64_t>                               cachedFsKeys;
  std::vector<Rc<DxvkPipelineLayout>>                        retainedLayouts;
  std::unordered_set<const DxvkPipelineLayout*>              retainedSet;
  std::atomic<uint32_t>                                      linkedCount{0};
  std::atomic<uint32_t>                                      fsLibHits{0};
  std::atomic<uint32_t>                                      fsLibMisses{0};
  std::atomic<uint32_t>                                      fallbackCount{0};
};

GplCacheState& gplState() {
  static GplCacheState s;
  return s;
}

void noteGplFailure(GplCacheState& st) {
  uint32_t fails = st.fallbackCount.fetch_add(1, std::memory_order_relaxed) + 1u;
  if (fails >= 8u && g_dxvkHasGpl) {
    g_dxvkHasGpl         = false;
    g_dxvkHasGplFastLink = false;
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_WARN, "FF13Gpl",
      "GPL runtime circuit-breaker tripped after %u failures -> switched to monolithic Hybrid path",
      fails);
#endif
  }
}

uint64_t hashShaderKeyForDevice(VkDevice dev, const DxvkShaderKey& key) {
  uint64_t h = 14695981039346656037ULL;
  h = fnv1a_pod(h, dev);
  h = fnv1a_pod(h, key.hash());
  return h;
}

uint64_t hashSpecInfo(const VkSpecializationInfo& spec) {
  uint64_t h = 14695981039346656037ULL;
  h = fnv1a_pod(h, spec.mapEntryCount);
  h = fnv1a_pod(h, spec.dataSize);
  if (spec.mapEntryCount && spec.pMapEntries)
    h = fnv1a_bytes(h, spec.pMapEntries, spec.mapEntryCount * sizeof(VkSpecializationMapEntry));
  if (spec.dataSize && spec.pData)
    h = fnv1a_bytes(h, spec.pData, spec.dataSize);
  return h;
}

} // namespace

uint64_t gplComputeLayoutSignature(const DxvkPipelineLayout* layout) {
  uint64_t h = 14695981039346656037ULL;
  if (!layout) return h;
  uint32_t cnt = layout->bindingCount();
  h = fnv1a_pod(h, cnt);
  for (uint32_t i = 0; i < cnt; ++i) {
    const auto& b = layout->binding(i);
    uint32_t ty = static_cast<uint32_t>(b.type);
    uint32_t st = static_cast<uint32_t>(b.stages);
    h = fnv1a_pod(h, ty);
    h = fnv1a_pod(h, st);
  }
  const auto& pc = layout->pushConstRange();
  h = fnv1a_pod(h, pc.stageFlags);
  h = fnv1a_pod(h, pc.offset);
  h = fnv1a_pod(h, pc.size);
  return h;
}

bool gplIsEligiblePipeline(
  const DxvkGraphicsPipelineShaders&   shaders,
  const DxvkGraphicsPipelineFlags&     flags,
  const DxvkGraphicsPipelineStateInfo& state) {
  if (!g_dxvkHasGpl || !g_dxvkHasGplFastLink)
    return false;
  if (shaders.vs == nullptr || shaders.fs == nullptr)
    return false;
  if (shaders.vs->getShaderKey().type() != VK_SHADER_STAGE_VERTEX_BIT ||
      shaders.fs->getShaderKey().type() != VK_SHADER_STAGE_FRAGMENT_BIT)
    return false;
  if (shaders.tcs != nullptr || shaders.tes != nullptr || shaders.gs != nullptr)
    return false;
  if (flags.test(DxvkGraphicsPipelineFlag::HasTransformFeedback))
    return false;
  if (state.ia.patchVertexCount() != 0)
    return false;
  return true;
}

bool gplHasCachedFragmentShader(VkDevice device, const DxvkShaderKey& fsKey) {
  auto& st = gplState();
  std::lock_guard<std::mutex> lk(st.mtx);
  return st.cachedFsKeys.find(hashShaderKeyForDevice(device, fsKey)) != st.cachedFsKeys.end();
}

bool gplHasExactFragmentLibrary(
        VkDevice                       device,
  const Rc<DxvkPipelineLayout>&        layout,
  const DxvkGraphicsPipelineShaders&   shaders,
  const DxvkGraphicsPipelineStateInfo& state,
  const DxvkRenderPass*                renderPass,
        uint32_t                       fsOutMask,
        bool                           sampleShadingEnable) {
  if (shaders.vs == nullptr || shaders.fs == nullptr || renderPass == nullptr || layout == nullptr)
    return false;

  VkSampleCountFlagBits sampleCount = VK_SAMPLE_COUNT_1_BIT;
  if (state.ms.sampleCount())
    sampleCount = VkSampleCountFlagBits(state.ms.sampleCount());
  else if (state.rs.sampleCount())
    sampleCount = VkSampleCountFlagBits(state.rs.sampleCount());

  DxvkSpecConstants specData;
  specData.set(uint32_t(DxvkSpecConstantId::RasterizerSampleCount), sampleCount, VK_SAMPLE_COUNT_1_BIT);
  for (uint32_t i = 0; i < layout->bindingCount(); i++)
    specData.set(i, state.bsBindingMask.test(i), true);
  for (uint32_t i = 0; i < MaxNumRenderTargets; i++) {
    if ((fsOutMask & (1u << i)) != 0) {
      specData.set(uint32_t(DxvkSpecConstantId::ColorComponentMappings) + i,
        state.omSwizzle[i].rIndex() << 0 | state.omSwizzle[i].gIndex() << 4 |
        state.omSwizzle[i].bIndex() << 8 | state.omSwizzle[i].aIndex() << 12, 0x3210u);
    }
  }
  for (uint32_t i = 0; i < MaxNumSpecConstants; i++)
    specData.set(getSpecId(i), state.sc.specConstants[i], 0u);
  VkSpecializationInfo specInfo = specData.getSpecInfo();

  DxvkRenderPassFormat passFormat = renderPass->format();
  uint32_t fsConsumed = shaders.fs->interfaceSlots().inputSlots;
  uint32_t fsProvided = shaders.vs->interfaceSlots().outputSlots;
  uint32_t fsUndefined = (fsProvided & fsConsumed) ^ fsConsumed;

  bool fsDualSrc = state.omBlend[0].blendEnable() && (
    util::isDualSourceBlendFactor(state.omBlend[0].srcColorBlendFactor()) ||
    util::isDualSourceBlendFactor(state.omBlend[0].dstColorBlendFactor()) ||
    util::isDualSourceBlendFactor(state.omBlend[0].srcAlphaBlendFactor()) ||
    util::isDualSourceBlendFactor(state.omBlend[0].dstAlphaBlendFactor()));

  bool depthWrite = state.ds.enableDepthWrite() && !util::isDepthReadOnlyLayout(passFormat.depth.layout);

  FragKey fsKey{};
  fsKey.device                = device;
  fsKey.fsKey                 = shaders.fs->getShaderKey();
  fsKey.layoutSig             = gplComputeLayoutSignature(layout.ptr());
  fsKey.renderPass            = renderPass->getDefaultHandle();
  fsKey.specHash              = hashSpecInfo(specInfo);
  fsKey.undefinedInputs       = fsUndefined;
  fsKey.sampleCount           = static_cast<uint32_t>(sampleCount);
  fsKey.sampleMask            = state.ms.sampleMask();
  fsKey.depthCompareOp        = static_cast<uint32_t>(state.ds.depthCompareOp());
  fsKey.front                 = state.dsFront.state();
  fsKey.back                  = state.dsBack.state();
  fsKey.depthTestEnable       = state.ds.enableDepthTest() ? 1 : 0;
  fsKey.depthWriteEnable      = depthWrite ? 1 : 0;
  fsKey.depthBoundsTestEnable = state.ds.enableDepthBoundsTest() ? 1 : 0;
  fsKey.stencilTestEnable     = state.ds.enableStencilTest() ? 1 : 0;
  fsKey.dynDepthBounds        = state.useDynamicDepthBounds() ? 1 : 0;
  fsKey.dynStencilRef         = state.useDynamicStencilRef() ? 1 : 0;
  fsKey.sampleShadingEnable   = sampleShadingEnable ? 1 : 0;
  fsKey.alphaToCoverage       = state.ms.enableAlphaToCoverage() ? 1 : 0;
  fsKey.fsDualSrcBlend        = fsDualSrc ? 1 : 0;

  auto& st = gplState();
  std::lock_guard<std::mutex> lk(st.mtx);
  return st.fsLibs.find(fsKey) != st.fsLibs.end();
}

VkPipeline gplCreateOrLinkPipeline(
  const Rc<vk::DeviceFn>&              vkd,
        VkPipelineCache                pipeCache,
  const Rc<DxvkPipelineLayout>&        layout,
  const DxvkDescriptorSlotMapping&     slotMapping,
  const DxvkGraphicsPipelineShaders&   shaders,
  const DxvkGraphicsPipelineStateInfo& state,
  const DxvkRenderPass*                renderPass,
        uint32_t                       fsOutMask,
        bool                           sampleShadingEnable,
        float                          sampleShadingFactor,
        bool                           depthClampFeature,
        bool                           depthClipEnableFeature,
        bool                           vertexDivisorFeature) {
  auto& st = gplState();
  VkDevice dev = vkd->device();
  VkRenderPass rpHandle = renderPass->getDefaultHandle();
  DxvkRenderPassFormat passFormat = renderPass->format();
  uint64_t layoutSig = gplComputeLayoutSignature(layout.ptr());

  // Retain layout so any cached library referencing layout->pipelineLayout() stays valid until device shutdown.
  {
    std::lock_guard<std::mutex> lk(st.mtx);
    if (st.retainedSet.insert(layout.ptr()).second) {
      st.retainedLayouts.push_back(layout);
    }
  }

  // ---- Shared Spec Constants & Sample Count ----
  VkSampleCountFlagBits sampleCount = VK_SAMPLE_COUNT_1_BIT;
  if (state.ms.sampleCount())
    sampleCount = VkSampleCountFlagBits(state.ms.sampleCount());
  else if (state.rs.sampleCount())
    sampleCount = VkSampleCountFlagBits(state.rs.sampleCount());

  DxvkSpecConstants specData;
  specData.set(uint32_t(DxvkSpecConstantId::RasterizerSampleCount), sampleCount, VK_SAMPLE_COUNT_1_BIT);
  for (uint32_t i = 0; i < layout->bindingCount(); i++)
    specData.set(i, state.bsBindingMask.test(i), true);
  for (uint32_t i = 0; i < MaxNumRenderTargets; i++) {
    if ((fsOutMask & (1u << i)) != 0) {
      specData.set(uint32_t(DxvkSpecConstantId::ColorComponentMappings) + i,
        state.omSwizzle[i].rIndex() << 0 | state.omSwizzle[i].gIndex() << 4 |
        state.omSwizzle[i].bIndex() << 8 | state.omSwizzle[i].aIndex() << 12, 0x3210u);
    }
  }
  for (uint32_t i = 0; i < MaxNumSpecConstants; i++)
    specData.set(getSpecId(i), state.sc.specConstants[i], 0u);
  VkSpecializationInfo specInfo = specData.getSpecInfo();
  uint64_t specHash = hashSpecInfo(specInfo);

  // ---- 1. VERTEX INPUT INTERFACE LIBRARY ----
  ViKey viKey{};
  viKey.device           = dev;
  viKey.topology         = static_cast<uint32_t>(state.ia.primitiveTopology());
  viKey.primitiveRestart = static_cast<uint32_t>(state.ia.primitiveRestart());
  viKey.bindingCount     = state.il.bindingCount();
  viKey.attribCount      = state.il.attributeCount();

  std::array<uint32_t, MaxNumVertexBindings> viBindingMap = {};
  for (uint32_t i = 0; i < state.il.bindingCount(); i++) {
    viKey.bindings[i] = state.ilBindings[i].description();
    viKey.bindings[i].binding = i;
    viBindingMap[state.ilBindings[i].binding()] = i;
    if (vertexDivisorFeature &&
        state.ilBindings[i].inputRate() == VK_VERTEX_INPUT_RATE_INSTANCE &&
        state.ilBindings[i].divisor() != 1) {
      uint32_t id = viKey.divisorCount++;
      viKey.divisors[id].binding = i;
      viKey.divisors[id].divisor = state.ilBindings[i].divisor();
    }
  }
  for (uint32_t i = 0; i < state.il.attributeCount(); i++) {
    viKey.attribs[i] = state.ilAttributes[i].description();
    viKey.attribs[i].binding = viBindingMap[state.ilAttributes[i].binding()];
  }

  VkPipeline viLib = VK_NULL_HANDLE;
  {
    std::lock_guard<std::mutex> lk(st.mtx);
    auto it = st.viLibs.find(viKey);
    if (it != st.viLibs.end()) viLib = it->second;
  }
  if (viLib == VK_NULL_HANDLE) {
    VkPipelineVertexInputDivisorStateCreateInfoEXT viDivisorInfo{};
    viDivisorInfo.sType                     = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT;
    viDivisorInfo.vertexBindingDivisorCount = viKey.divisorCount;
    viDivisorInfo.pVertexBindingDivisors    = viKey.divisors.data();

    VkPipelineVertexInputStateCreateInfo viInfo{};
    viInfo.sType                           = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    viInfo.pNext                           = (viKey.divisorCount > 0) ? &viDivisorInfo : nullptr;
    viInfo.vertexBindingDescriptionCount   = viKey.bindingCount;
    viInfo.pVertexBindingDescriptions      = viKey.bindings.data();
    viInfo.vertexAttributeDescriptionCount = viKey.attribCount;
    viInfo.pVertexAttributeDescriptions    = viKey.attribs.data();

    VkPipelineInputAssemblyStateCreateInfo iaInfo{};
    iaInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    iaInfo.topology               = state.ia.primitiveTopology();
    iaInfo.primitiveRestartEnable = state.ia.primitiveRestart();

    VkGraphicsPipelineLibraryCreateInfoEXT libInfo{};
    libInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT;
    libInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT;

    VkGraphicsPipelineCreateInfo pci{};
    pci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pci.pNext               = &libInfo;
    pci.flags               = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    pci.pVertexInputState   = &viInfo;
    pci.pInputAssemblyState = &iaInfo;

    VkPipeline created = VK_NULL_HANDLE;
    if (vkd->vkCreateGraphicsPipelines(dev, pipeCache, 1, &pci, nullptr, &created) != VK_SUCCESS ||
        created == VK_NULL_HANDLE) {
      noteGplFailure(st);
      return VK_NULL_HANDLE;
    }
    std::lock_guard<std::mutex> lk(st.mtx);
    auto [it, inserted] = st.viLibs.emplace(viKey, created);
    if (inserted) {
      viLib = created;
    } else {
      viLib = it->second;
      vkd->vkDestroyPipeline(dev, created, nullptr);
    }
  }

  // ---- 2. PRE-RASTERIZATION SHADERS LIBRARY (VS) ----
  uint32_t vsProvided = 0;
  for (uint32_t i = 0; i < state.il.attributeCount(); i++)
    vsProvided |= 1u << state.ilAttributes[i].location();
  uint32_t vsConsumed = shaders.vs->interfaceSlots().inputSlots;
  uint32_t vsUndefined = (vsProvided & vsConsumed) ^ vsConsumed;

  PreRastKey preKey{};
  preKey.device           = dev;
  preKey.vsKey            = shaders.vs->getShaderKey();
  preKey.layoutSig        = layoutSig;
  preKey.renderPass       = rpHandle;
  preKey.specHash         = specHash;
  preKey.undefinedInputs  = vsUndefined;
  preKey.viewportCount    = state.rs.viewportCount();
  preKey.polygonMode      = static_cast<uint32_t>(state.rs.polygonMode());
  preKey.cullMode         = static_cast<uint32_t>(state.rs.cullMode());
  preKey.frontFace        = static_cast<uint32_t>(state.rs.frontFace());
  preKey.conservativeMode = static_cast<uint32_t>(state.rs.conservativeMode());
  preKey.depthBiasEnable  = state.rs.depthBiasEnable() ? 1 : 0;
  preKey.depthClipEnable  = state.rs.depthClipEnable() ? 1 : 0;
  preKey.dynDepthBias     = state.useDynamicDepthBias() ? 1 : 0;

  VkPipeline preLib = VK_NULL_HANDLE;
  {
    std::lock_guard<std::mutex> lk(st.mtx);
    auto it = st.preLibs.find(preKey);
    if (it != st.preLibs.end()) preLib = it->second;
  }
  if (preLib == VK_NULL_HANDLE) {
    DxvkShaderModuleCreateInfo vsModInfo{};
    vsModInfo.undefinedInputs = vsUndefined;
    auto vsm = shaders.vs->createShaderModule(vkd, slotMapping, vsModInfo);
    VkPipelineShaderStageCreateInfo vsStage = vsm.stageInfo(&specInfo);

    VkPipelineViewportStateCreateInfo vpInfo{};
    vpInfo.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vpInfo.viewportCount = state.rs.viewportCount();
    vpInfo.scissorCount  = state.rs.viewportCount();

    VkPipelineRasterizationConservativeStateCreateInfoEXT conservativeInfo{};
    conservativeInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT;
    conservativeInfo.conservativeRasterizationMode = state.rs.conservativeMode();

    VkPipelineRasterizationDepthClipStateCreateInfoEXT rsDepthClipInfo{};
    rsDepthClipInfo.sType           = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT;
    rsDepthClipInfo.depthClipEnable = state.rs.depthClipEnable();

    VkPipelineRasterizationStateCreateInfo rsInfo{};
    rsInfo.sType            = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rsInfo.depthClampEnable = depthClampFeature;
    rsInfo.polygonMode      = state.rs.polygonMode();
    rsInfo.cullMode         = state.rs.cullMode();
    rsInfo.frontFace        = state.rs.frontFace();
    rsInfo.depthBiasEnable  = state.rs.depthBiasEnable();
    rsInfo.lineWidth        = 1.0f;

    if (conservativeInfo.conservativeRasterizationMode != VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT)
      conservativeInfo.pNext = std::exchange(rsInfo.pNext, &conservativeInfo);
    if (depthClipEnableFeature)
      rsDepthClipInfo.pNext = std::exchange(rsInfo.pNext, &rsDepthClipInfo);
    else
      rsInfo.depthClampEnable = !state.rs.depthClipEnable() && depthClampFeature;

    std::array<VkDynamicState, 3> preDynStates;
    uint32_t preDynCount = 0;
    preDynStates[preDynCount++] = VK_DYNAMIC_STATE_VIEWPORT;
    preDynStates[preDynCount++] = VK_DYNAMIC_STATE_SCISSOR;
    if (state.useDynamicDepthBias())
      preDynStates[preDynCount++] = VK_DYNAMIC_STATE_DEPTH_BIAS;

    VkPipelineDynamicStateCreateInfo preDynInfo{};
    preDynInfo.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    preDynInfo.dynamicStateCount = preDynCount;
    preDynInfo.pDynamicStates    = preDynStates.data();

    VkGraphicsPipelineLibraryCreateInfoEXT libInfo{};
    libInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT;
    libInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT;

    VkGraphicsPipelineCreateInfo pci{};
    pci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pci.pNext               = &libInfo;
    pci.flags               = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    pci.stageCount          = 1;
    pci.pStages             = &vsStage;
    pci.pViewportState      = &vpInfo;
    pci.pRasterizationState = &rsInfo;
    pci.pDynamicState       = &preDynInfo;
    pci.layout              = layout->pipelineLayout();
    pci.renderPass          = rpHandle;
    pci.subpass             = 0;

    VkPipeline created = VK_NULL_HANDLE;
    if (vkd->vkCreateGraphicsPipelines(dev, pipeCache, 1, &pci, nullptr, &created) != VK_SUCCESS ||
        created == VK_NULL_HANDLE) {
      noteGplFailure(st);
      return VK_NULL_HANDLE;
    }
    std::lock_guard<std::mutex> lk(st.mtx);
    auto [it, inserted] = st.preLibs.emplace(preKey, created);
    if (inserted) {
      preLib = created;
    } else {
      preLib = it->second;
      vkd->vkDestroyPipeline(dev, created, nullptr);
    }
  }

  // ---- 3. FRAGMENT SHADER LIBRARY (FS) ----
  uint32_t sampleMask = state.ms.sampleMask();
  uint32_t fsConsumed = shaders.fs->interfaceSlots().inputSlots;
  uint32_t fsProvided = shaders.vs->interfaceSlots().outputSlots;
  uint32_t fsUndefined = (fsProvided & fsConsumed) ^ fsConsumed;

  bool fsDualSrc = state.omBlend[0].blendEnable() && (
    util::isDualSourceBlendFactor(state.omBlend[0].srcColorBlendFactor()) ||
    util::isDualSourceBlendFactor(state.omBlend[0].dstColorBlendFactor()) ||
    util::isDualSourceBlendFactor(state.omBlend[0].srcAlphaBlendFactor()) ||
    util::isDualSourceBlendFactor(state.omBlend[0].dstAlphaBlendFactor()));

  bool depthWrite = state.ds.enableDepthWrite() && !util::isDepthReadOnlyLayout(passFormat.depth.layout);

  FragKey fsKey{};
  fsKey.device                = dev;
  fsKey.fsKey                 = shaders.fs->getShaderKey();
  fsKey.layoutSig             = layoutSig;
  fsKey.renderPass            = rpHandle;
  fsKey.specHash              = specHash;
  fsKey.undefinedInputs       = fsUndefined;
  fsKey.sampleCount           = static_cast<uint32_t>(sampleCount);
  fsKey.sampleMask            = sampleMask;
  fsKey.depthCompareOp        = static_cast<uint32_t>(state.ds.depthCompareOp());
  fsKey.front                 = state.dsFront.state();
  fsKey.back                  = state.dsBack.state();
  fsKey.depthTestEnable       = state.ds.enableDepthTest() ? 1 : 0;
  fsKey.depthWriteEnable      = depthWrite ? 1 : 0;
  fsKey.depthBoundsTestEnable = state.ds.enableDepthBoundsTest() ? 1 : 0;
  fsKey.stencilTestEnable     = state.ds.enableStencilTest() ? 1 : 0;
  fsKey.dynDepthBounds        = state.useDynamicDepthBounds() ? 1 : 0;
  fsKey.dynStencilRef         = state.useDynamicStencilRef() ? 1 : 0;
  fsKey.sampleShadingEnable   = sampleShadingEnable ? 1 : 0;
  fsKey.alphaToCoverage       = state.ms.enableAlphaToCoverage() ? 1 : 0;
  fsKey.fsDualSrcBlend        = fsDualSrc ? 1 : 0;

  VkPipeline fsLib = VK_NULL_HANDLE;
  {
    std::lock_guard<std::mutex> lk(st.mtx);
    auto it = st.fsLibs.find(fsKey);
    if (it != st.fsLibs.end()) {
      fsLib = it->second;
      st.fsLibHits.fetch_add(1, std::memory_order_relaxed);
    }
  }
  if (fsLib == VK_NULL_HANDLE) {
    st.fsLibMisses.fetch_add(1, std::memory_order_relaxed);
    DxvkShaderModuleCreateInfo fsModInfo{};
    fsModInfo.fsDualSrcBlend  = fsDualSrc;
    fsModInfo.undefinedInputs = fsUndefined;
    auto fsm = shaders.fs->createShaderModule(vkd, slotMapping, fsModInfo);
    VkPipelineShaderStageCreateInfo fsStage = fsm.stageInfo(&specInfo);

    VkPipelineMultisampleStateCreateInfo msInfo{};
    msInfo.sType                 = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    msInfo.rasterizationSamples  = sampleCount;
    msInfo.sampleShadingEnable   = sampleShadingEnable ? VK_TRUE : VK_FALSE;
    msInfo.minSampleShading      = sampleShadingFactor;
    msInfo.pSampleMask           = &sampleMask;
    msInfo.alphaToCoverageEnable = state.ms.enableAlphaToCoverage();
    msInfo.alphaToOneEnable      = VK_FALSE;

    VkPipelineDepthStencilStateCreateInfo dsInfo{};
    dsInfo.sType                 = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    dsInfo.depthTestEnable       = state.ds.enableDepthTest();
    dsInfo.depthWriteEnable      = depthWrite ? VK_TRUE : VK_FALSE;
    dsInfo.depthCompareOp        = state.ds.depthCompareOp();
    dsInfo.depthBoundsTestEnable = state.ds.enableDepthBoundsTest();
    dsInfo.stencilTestEnable     = state.ds.enableStencilTest();
    dsInfo.front                 = fsKey.front;
    dsInfo.back                  = fsKey.back;
    dsInfo.minDepthBounds        = 0.0f;
    dsInfo.maxDepthBounds        = 1.0f;

    std::array<VkDynamicState, 2> fsDynStates;
    uint32_t fsDynCount = 0;
    if (state.useDynamicDepthBounds())
      fsDynStates[fsDynCount++] = VK_DYNAMIC_STATE_DEPTH_BOUNDS;
    if (state.useDynamicStencilRef())
      fsDynStates[fsDynCount++] = VK_DYNAMIC_STATE_STENCIL_REFERENCE;

    VkPipelineDynamicStateCreateInfo fsDynInfo{};
    fsDynInfo.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    fsDynInfo.dynamicStateCount = fsDynCount;
    fsDynInfo.pDynamicStates    = fsDynStates.data();

    VkGraphicsPipelineLibraryCreateInfoEXT libInfo{};
    libInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT;
    libInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;

    VkGraphicsPipelineCreateInfo pci{};
    pci.sType              = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pci.pNext              = &libInfo;
    pci.flags              = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    pci.stageCount         = 1;
    pci.pStages            = &fsStage;
    pci.pMultisampleState  = &msInfo;
    pci.pDepthStencilState = &dsInfo;
    pci.pDynamicState      = (fsDynCount > 0) ? &fsDynInfo : nullptr;
    pci.layout             = layout->pipelineLayout();
    pci.renderPass         = rpHandle;
    pci.subpass            = 0;

    VkPipeline created = VK_NULL_HANDLE;
    if (vkd->vkCreateGraphicsPipelines(dev, pipeCache, 1, &pci, nullptr, &created) != VK_SUCCESS ||
        created == VK_NULL_HANDLE) {
      noteGplFailure(st);
      return VK_NULL_HANDLE;
    }
    std::lock_guard<std::mutex> lk(st.mtx);
    auto [it, inserted] = st.fsLibs.emplace(fsKey, created);
    if (inserted) {
      fsLib = created;
      st.cachedFsKeys.insert(hashShaderKeyForDevice(dev, fsKey.fsKey));
    } else {
      fsLib = it->second;
      vkd->vkDestroyPipeline(dev, created, nullptr);
    }
  }

  // ---- 4. FRAGMENT OUTPUT INTERFACE LIBRARY ----
  FoKey foKey{};
  foKey.device              = dev;
  foKey.renderPass          = rpHandle;
  foKey.sampleCount         = static_cast<uint32_t>(sampleCount);
  foKey.sampleMask          = sampleMask;
  foKey.logicOp             = static_cast<uint32_t>(state.om.logicOp());
  foKey.logicOpEnable       = state.om.enableLogicOp() ? 1 : 0;
  foKey.sampleShadingEnable = sampleShadingEnable ? 1 : 0;
  foKey.alphaToCoverage     = state.ms.enableAlphaToCoverage() ? 1 : 0;
  foKey.dynBlendConstants   = state.useDynamicBlendConstants() ? 1 : 0;

  const VkColorComponentFlags fullMask
    = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
    | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  for (uint32_t i = 0; i < MaxNumRenderTargets; i++) {
    foKey.attachments[i] = state.omBlend[i].state();
    if (foKey.attachments[i].colorWriteMask != fullMask) {
      foKey.attachments[i].colorWriteMask = util::remapComponentMask(
        state.omBlend[i].colorWriteMask(), state.omSwizzle[i].mapping());
    }
    if ((fsOutMask & (1u << i)) == 0)
      foKey.attachments[i].colorWriteMask = 0;
  }

  VkPipeline foLib = VK_NULL_HANDLE;
  {
    std::lock_guard<std::mutex> lk(st.mtx);
    auto it = st.foLibs.find(foKey);
    if (it != st.foLibs.end()) foLib = it->second;
  }
  if (foLib == VK_NULL_HANDLE) {
    VkPipelineMultisampleStateCreateInfo msInfo{};
    msInfo.sType                 = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    msInfo.rasterizationSamples  = sampleCount;
    msInfo.sampleShadingEnable   = sampleShadingEnable ? VK_TRUE : VK_FALSE;
    msInfo.minSampleShading      = sampleShadingFactor;
    msInfo.pSampleMask           = &sampleMask;
    msInfo.alphaToCoverageEnable = state.ms.enableAlphaToCoverage();
    msInfo.alphaToOneEnable      = VK_FALSE;

    VkPipelineColorBlendStateCreateInfo cbInfo{};
    cbInfo.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cbInfo.logicOpEnable   = state.om.enableLogicOp();
    cbInfo.logicOp         = state.om.logicOp();
    cbInfo.attachmentCount = DxvkLimits::MaxNumRenderTargets;
    cbInfo.pAttachments    = foKey.attachments.data();

    VkDynamicState blendDyn = VK_DYNAMIC_STATE_BLEND_CONSTANTS;
    VkPipelineDynamicStateCreateInfo foDynInfo{};
    foDynInfo.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    foDynInfo.dynamicStateCount = 1;
    foDynInfo.pDynamicStates    = &blendDyn;

    VkGraphicsPipelineLibraryCreateInfoEXT libInfo{};
    libInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT;
    libInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT;

    VkGraphicsPipelineCreateInfo pci{};
    pci.sType             = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pci.pNext             = &libInfo;
    pci.flags             = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    pci.pMultisampleState = &msInfo;
    pci.pColorBlendState  = &cbInfo;
    pci.pDynamicState     = state.useDynamicBlendConstants() ? &foDynInfo : nullptr;
    pci.renderPass        = rpHandle;
    pci.subpass           = 0;

    VkPipeline created = VK_NULL_HANDLE;
    if (vkd->vkCreateGraphicsPipelines(dev, pipeCache, 1, &pci, nullptr, &created) != VK_SUCCESS ||
        created == VK_NULL_HANDLE) {
      noteGplFailure(st);
      return VK_NULL_HANDLE;
    }
    std::lock_guard<std::mutex> lk(st.mtx);
    auto [it, inserted] = st.foLibs.emplace(foKey, created);
    if (inserted) {
      foLib = created;
    } else {
      foLib = it->second;
      vkd->vkDestroyPipeline(dev, created, nullptr);
    }
  }

  // ---- 5. FAST-LINK COMPLETE PIPELINE ----
  VkPipeline libs[4] = { viLib, preLib, fsLib, foLib };
  VkPipelineLibraryCreateInfoKHR linkInfo{};
  linkInfo.sType        = VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR;
  linkInfo.libraryCount = 4;
  linkInfo.pLibraries   = libs;

  VkGraphicsPipelineCreateInfo linkPci{};
  linkPci.sType  = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  linkPci.pNext  = &linkInfo;
  linkPci.flags  = 0;
  linkPci.layout = layout->pipelineLayout();

  VkPipeline linked = VK_NULL_HANDLE;
  if (vkd->vkCreateGraphicsPipelines(dev, pipeCache, 1, &linkPci, nullptr, &linked) != VK_SUCCESS ||
      linked == VK_NULL_HANDLE) {
    st.fallbackCount.fetch_add(1, std::memory_order_relaxed);
    return VK_NULL_HANDLE;
  }

  uint32_t total = st.linkedCount.fetch_add(1, std::memory_order_relaxed) + 1;
#ifdef __ANDROID__
  if (total == 1 || (total % 250u) == 0u) {
    __android_log_print(ANDROID_LOG_INFO, "FF13Gpl",
      "Fast-linked %u graphics pipelines (fsLibHits=%u fsLibMisses=%u fallbacks=%u)",
      total,
      st.fsLibHits.load(std::memory_order_relaxed),
      st.fsLibMisses.load(std::memory_order_relaxed),
      st.fallbackCount.load(std::memory_order_relaxed));
  }
#endif
  return linked;
}

void gplCacheShutdown(const Rc<vk::DeviceFn>& vkd) {
  if (vkd == nullptr) return;
  VkDevice dev = vkd->device();
  auto& st = gplState();
  std::lock_guard<std::mutex> lk(st.mtx);

  for (auto it = st.viLibs.begin(); it != st.viLibs.end(); ) {
    if (it->first.device == dev) {
      vkd->vkDestroyPipeline(dev, it->second, nullptr);
      it = st.viLibs.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = st.preLibs.begin(); it != st.preLibs.end(); ) {
    if (it->first.device == dev) {
      vkd->vkDestroyPipeline(dev, it->second, nullptr);
      it = st.preLibs.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = st.fsLibs.begin(); it != st.fsLibs.end(); ) {
    if (it->first.device == dev) {
      vkd->vkDestroyPipeline(dev, it->second, nullptr);
      it = st.fsLibs.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = st.foLibs.begin(); it != st.foLibs.end(); ) {
    if (it->first.device == dev) {
      vkd->vkDestroyPipeline(dev, it->second, nullptr);
      it = st.foLibs.erase(it);
    } else {
      ++it;
    }
  }
  st.cachedFsKeys.clear();
  st.retainedLayouts.clear();
  st.retainedSet.clear();
}

} // namespace dxvk
