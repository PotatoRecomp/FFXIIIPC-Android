/* Out-of-tree 1x Built-In SM3.0 Shader Pre-Compiler for ff13-recomp (refs/ stays read-only).
 *
 * Scans the user's own legal FF13 White_Data/ archives using ff13_shader_scanner, translates
 * every unique D3D9 SM3.0 shader (vs_3_0 / ps_3_0) through DXVK's exact DxsoModule compiler,
 * and compiles standalone VK_EXT_graphics_pipeline_library (GPL) PRE_RASTERIZATION_SHADERS /
 * FRAGMENT_SHADER libraries directly into the persistent per-driver VkPipelineCache
 * (vk_pipeline_cache_<driver>.bin) and MESA_SHADER_CACHE_DIR.
 *
 * On drivers that lack VK_EXT_graphics_pipeline_library fast-linking (e.g., Stock Vulkan
 * 1.1/1.2 or older Mali without a custom Vulkan 1.3 driver), returns status 2 immediately so
 * the app stays on the proven Hybrid Fallback (persistent VkPipelineCache + seed cache).
 */
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef __ANDROID__
#include <android/log.h>
#include <jni.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>
#include "../ff13_gpu_driver.h"
#endif

#include "dxvk_adapter.h"
#include "dxvk_device.h"
#include "dxvk_gpl_cache.h"
#include "dxvk_instance.h"
#include "dxvk_pipelayout.h"
#include "dxvk_spec_const.h"
#include "ff13_gpu_profile.h"

#include "../d3d9/d3d9_caps.h"
#include "../d3d9/d3d9_constant_layout.h"
#include "../d3d9/d3d9_device.h"
#include "../d3d9/d3d9_options.h"
#include "../d3d9/d3d9_state.h"

#include "../dxso/dxso_module.h"
#include "../dxso/dxso_modinfo.h"
#include "../dxso/dxso_options.h"
#include "../dxso/dxso_reader.h"
#include "../dxso/dxso_util.h"

#include "ff13_shader_scanner.h"

extern "C" VkPipelineCache ff13_dxvk_get_pipeline_cache_handle(void);
extern "C" void            ff13_dxvk_flush_pipeline_cache(void);
extern "C" void            ff13_dxvk_force_flush_pipeline_cache(void);
extern "C" uint32_t        ff13_dxvk_report_inflight_state_cache(void);
extern "C" void            ff13_dxvk_get_shader_compile_status(uint32_t *pending, uint32_t *compiled);
extern "C" int             ff13_dxvk_state_cache_needs_shader(
    uint32_t vk_stage,
    uint32_t d0, uint32_t d1, uint32_t d2, uint32_t d3, uint32_t d4);
extern "C" void            ff13_dxvk_state_cache_clear_needed_shaders(void);

#ifdef __ANDROID__
namespace dxvk {
  extern bool g_dxvkHasShaderClipDistance;
}
#endif

typedef void (*FF13PrecompileProgressFn)(
    uint32_t    stage,       /* 0=probing, 1=scanning, 2=compiling, 3=saving, 4=done */
    uint32_t    current,
    uint32_t    total,
    uint32_t    vs_compiled,
    uint32_t    ps_compiled,
    uint32_t    failed,
    const char *status_text,
    void       *user);

namespace {

std::atomic<int> g_jniCancelFlag{0};

struct RawShaderItem {
  FF13ShaderStage       stage;
  uint64_t              codeHash;
  std::vector<uint32_t> bytecode;
};

struct PrecompileRenderPasses {
  VkRenderPass depthOnly = VK_NULL_HANDLE; /* 0 color + depth */
  VkRenderPass color1    = VK_NULL_HANDLE; /* 1 color + depth */
  VkRenderPass color2    = VK_NULL_HANDLE; /* 2 color + depth */
  VkRenderPass color3    = VK_NULL_HANDLE; /* 3 color + depth */
};

VkRenderPass createCanonicalRenderPass(
    const dxvk::Rc<dxvk::vk::DeviceFn>& vkd,
    uint32_t                            numColor,
    VkFormat                            colorFmt,
    VkFormat                            depthFmt) {
  std::vector<VkAttachmentDescription> descs;
  std::vector<VkAttachmentReference>   colorRefs;
  descs.reserve(numColor + 1u);
  colorRefs.reserve(numColor);

  for (uint32_t i = 0; i < numColor; ++i) {
    VkAttachmentDescription c{};
    c.format         = colorFmt;
    c.samples        = VK_SAMPLE_COUNT_1_BIT;
    c.loadOp         = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    c.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    c.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    c.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    c.initialLayout  = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    c.finalLayout    = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    descs.push_back(c);

    VkAttachmentReference ref{};
    ref.attachment = i;
    ref.layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colorRefs.push_back(ref);
  }

  VkAttachmentDescription d{};
  d.format         = depthFmt;
  d.samples        = VK_SAMPLE_COUNT_1_BIT;
  d.loadOp         = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  d.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
  d.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  d.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  d.initialLayout  = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  d.finalLayout    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  descs.push_back(d);

  VkAttachmentReference depthRef{};
  depthRef.attachment = numColor;
  depthRef.layout     = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

  VkSubpassDescription subpass{};
  subpass.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
  subpass.colorAttachmentCount    = numColor;
  subpass.pColorAttachments       = numColor > 0 ? colorRefs.data() : nullptr;
  subpass.pDepthStencilAttachment = &depthRef;

  VkRenderPassCreateInfo rpInfo{};
  rpInfo.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  rpInfo.attachmentCount = static_cast<uint32_t>(descs.size());
  rpInfo.pAttachments    = descs.data();
  rpInfo.subpassCount    = 1;
  rpInfo.pSubpasses      = &subpass;

  VkRenderPass rp = VK_NULL_HANDLE;
  if (vkd->vkCreateRenderPass(vkd->device(), &rpInfo, nullptr, &rp) != VK_SUCCESS)
    return VK_NULL_HANDLE;
  return rp;
}

void destroyRenderPasses(const dxvk::Rc<dxvk::vk::DeviceFn>& vkd, PrecompileRenderPasses& rps) {
  VkDevice dev = vkd->device();
  if (rps.depthOnly) vkd->vkDestroyRenderPass(dev, rps.depthOnly, nullptr);
  if (rps.color1)    vkd->vkDestroyRenderPass(dev, rps.color1,    nullptr);
  if (rps.color2)    vkd->vkDestroyRenderPass(dev, rps.color2,    nullptr);
  if (rps.color3)    vkd->vkDestroyRenderPass(dev, rps.color3,    nullptr);
  rps = {};
}

dxvk::DxsoOptions buildStandaloneDxsoOptions(
    const dxvk::Rc<dxvk::DxvkDevice>& device,
    const dxvk::D3D9Options&          options,
    const dxvk::D3D9ConstantLayout&   vsLayout) {
  dxvk::DxsoOptions out{};
  const auto adapter     = device->adapter();
  const auto& devFeat    = device->features();
  const auto& devInfo    = adapter->devicePropertiesExt();

  out.useDemoteToHelperInvocation =
    (devFeat.extShaderDemoteToHelperInvocation.shaderDemoteToHelperInvocation != VK_FALSE);
  out.useSubgroupOpsForEarlyDiscard =
    (devInfo.coreSubgroup.subgroupSize >= 4) &&
    ((devInfo.coreSubgroup.supportedStages & VK_SHADER_STAGE_FRAGMENT_BIT) != 0) &&
    ((devInfo.coreSubgroup.supportedOperations & VK_SUBGROUP_FEATURE_BALLOT_BIT) != 0);
  if (adapter->matchesDriver(dxvk::DxvkGpuVendor::Nvidia, VK_DRIVER_ID_NVIDIA_PROPRIETARY_KHR, 0, 0))
    out.useSubgroupOpsForEarlyDiscard = false;

  out.strictConstantCopies          = options.strictConstantCopies;
  out.strictPow                     = options.strictPow;
  out.d3d9FloatEmulation            = options.d3d9FloatEmulation;
  out.shaderModel                   = static_cast<uint32_t>(options.shaderModel);
  out.invariantPosition             = options.invariantPosition;
  out.forceSamplerTypeSpecConstants = options.forceSamplerTypeSpecConstants;
  out.vertexConstantBufferAsSSBO    = vsLayout.totalSize() > devInfo.core.properties.limits.maxUniformBufferRange;
  out.longMad                       = options.longMad;
  out.alphaTestWiggleRoom           = options.alphaTestWiggleRoom;
  return out;
}

bool compileStandaloneGplShader(
    const dxvk::Rc<dxvk::DxvkDevice>& device,
    VkPipelineCache                   pipeCache,
    const PrecompileRenderPasses&     rps,
    const dxvk::DxsoModuleInfo&       dxsoInfo,
    const dxvk::D3D9ConstantLayout&   vsLayout,
    const dxvk::D3D9ConstantLayout&   psLayout,
    const RawShaderItem&              item) {
  try {
    dxvk::DxsoReader reader(reinterpret_cast<const char*>(item.bytecode.data()));
    dxvk::DxsoModule mod(reader);
    dxvk::DxsoAnalysisInfo analysis = mod.analyze();

    const bool isVs = (item.stage == FF13_SHADER_STAGE_VS);
    const VkShaderStageFlagBits vkStage = isVs
      ? VK_SHADER_STAGE_VERTEX_BIT
      : VK_SHADER_STAGE_FRAGMENT_BIT;
    if (mod.info().shaderStage() != vkStage)
      return false;

    dxvk::DxvkShaderKey key(
      vkStage,
      dxvk::Sha1Hash::compute(item.bytecode.data(), analysis.bytecodeByteLength));

    const auto& constLayout = isVs ? vsLayout : psLayout;
    auto perms = mod.compile(dxsoInfo, key.toString(), analysis, constLayout);
    dxvk::Rc<dxvk::DxvkShader> shader = perms[0];
    if (shader == nullptr)
      return false;
    shader->setShaderKey(key);

    // Build exact runtime-matching D3D9 descriptor slot mapping:
    //   VS prefix: slot 0 (VSConstantBuffer) + slot 1 (VSClipPlanes)
    //   PS suffix: shader's own slots (PSConstantBuffer, PSShared, declared samplers)
    //   Push constants: offset 0, size 40 (D3D9RenderStateInfo), VERTEX | FRAGMENT
    dxvk::DxvkDescriptorSlotMapping slotMap;
    if (!isVs) {
      dxvk::DxvkResourceSlot vsCb{};
      vsCb.slot   = dxvk::computeResourceSlotId(dxvk::DxsoProgramType::VertexShader,
                                                dxvk::DxsoBindingType::ConstantBuffer,
                                                dxvk::DxsoConstantBuffers::VSConstantBuffer);
      vsCb.type   = dxsoInfo.options.vertexConstantBufferAsSSBO
        ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
        : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      vsCb.view   = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
      vsCb.access = VK_ACCESS_UNIFORM_READ_BIT;
      slotMap.defineSlot(VK_SHADER_STAGE_VERTEX_BIT, vsCb);

#ifdef __ANDROID__
      if (dxvk::g_dxvkHasShaderClipDistance)
#endif
      {
        dxvk::DxvkResourceSlot vsClip{};
        vsClip.slot   = dxvk::computeResourceSlotId(dxvk::DxsoProgramType::VertexShader,
                                                    dxvk::DxsoBindingType::ConstantBuffer,
                                                    dxvk::DxsoConstantBuffers::VSClipPlanes);
        vsClip.type   = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        vsClip.view   = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        vsClip.access = VK_ACCESS_UNIFORM_READ_BIT;
        slotMap.defineSlot(VK_SHADER_STAGE_VERTEX_BIT, vsClip);
      }
    }

    shader->defineResourceSlots(slotMap);

    // Match combined VS+FS SM3.0 push constant range (offset 0, size 40 = pointSize+12)
    slotMap.definePushConstRange(
      VK_SHADER_STAGE_VERTEX_BIT,
      offsetof(dxvk::D3D9RenderStateInfo, pointSize),
      sizeof(float) * 3u);
    slotMap.definePushConstRange(
      VK_SHADER_STAGE_FRAGMENT_BIT,
      offsetof(dxvk::D3D9RenderStateInfo, alphaRef),
      sizeof(float));

    const auto devOpts = device->options();
    slotMap.makeDescriptorsDynamic(
      devOpts.maxNumDynamicUniformBuffers,
      devOpts.maxNumDynamicStorageBuffers);

    const auto vkd = device->vkd();
    dxvk::Rc<dxvk::DxvkPipelineLayout> pipeLayout =
      new dxvk::DxvkPipelineLayout(vkd, slotMap, VK_PIPELINE_BIND_POINT_GRAPHICS);

    dxvk::DxvkShaderModuleCreateInfo modInfo{};
    dxvk::DxvkShaderModule shMod = shader->createShaderModule(vkd, slotMap, modInfo);

    // Default runtime specialization constants (sampleCount=1, all bindings active, identity swizzle)
    dxvk::DxvkSpecConstants specData;
    specData.set(uint32_t(dxvk::DxvkSpecConstantId::RasterizerSampleCount),
                 VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_1_BIT);
    for (uint32_t i = 0; i < pipeLayout->bindingCount(); ++i)
      specData.set(i, true, true);
    if (!isVs) {
      uint32_t fsOut = shader->interfaceSlots().outputSlots;
      for (uint32_t i = 0; i < dxvk::MaxNumRenderTargets; ++i) {
        if ((fsOut & (1u << i)) != 0)
          specData.set(uint32_t(dxvk::DxvkSpecConstantId::ColorComponentMappings) + i, 0x3210u, 0x3210u);
      }
    }
    for (uint32_t i = 0; i < dxvk::MaxNumSpecConstants; ++i)
      specData.set(dxvk::getSpecId(i), 0u, 0u);
    VkSpecializationInfo specInfo = specData.getSpecInfo();
    VkPipelineShaderStageCreateInfo stageInfo = shMod.stageInfo(&specInfo);

    VkPipeline pipe = VK_NULL_HANDLE;
    VkResult vr = VK_ERROR_UNKNOWN;

    if (isVs) {
      VkPipelineViewportStateCreateInfo vpInfo{};
      vpInfo.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
      vpInfo.viewportCount = 1;
      vpInfo.scissorCount  = 1;

      VkPipelineRasterizationDepthClipStateCreateInfoEXT depthClipInfo{};
      depthClipInfo.sType           = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT;
      depthClipInfo.depthClipEnable = VK_TRUE;

      const auto& devFeat = device->features();
      VkPipelineRasterizationStateCreateInfo rsInfo{};
      rsInfo.sType            = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
      rsInfo.depthClampEnable = devFeat.core.features.depthClamp;
      rsInfo.polygonMode      = VK_POLYGON_MODE_FILL;
      rsInfo.cullMode         = VK_CULL_MODE_BACK_BIT;
      rsInfo.frontFace        = VK_FRONT_FACE_COUNTER_CLOCKWISE;
      rsInfo.lineWidth        = 1.0f;
      if (devFeat.extDepthClipEnable.depthClipEnable)
        rsInfo.pNext = &depthClipInfo;
      else
        rsInfo.depthClampEnable = VK_FALSE;

      std::array<VkDynamicState, 2> dynStates = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
      VkPipelineDynamicStateCreateInfo dynInfo{};
      dynInfo.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
      dynInfo.dynamicStateCount = static_cast<uint32_t>(dynStates.size());
      dynInfo.pDynamicStates    = dynStates.data();

      VkGraphicsPipelineLibraryCreateInfoEXT libInfo{};
      libInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT;
      libInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT;

      VkGraphicsPipelineCreateInfo pci{};
      pci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
      pci.pNext               = &libInfo;
      pci.flags               = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
      pci.stageCount          = 1;
      pci.pStages             = &stageInfo;
      pci.pViewportState      = &vpInfo;
      pci.pRasterizationState = &rsInfo;
      pci.pDynamicState       = &dynInfo;
      pci.layout              = pipeLayout->pipelineLayout();
      pci.renderPass          = rps.color1;
      pci.subpass             = 0;

      vr = vkd->vkCreateGraphicsPipelines(vkd->device(), pipeCache, 1, &pci, nullptr, &pipe);
    } else {
      uint32_t rtMask = mod.usedRTs();
      VkRenderPass rp = rps.color1;
      if (rtMask == 0u)        rp = rps.depthOnly;
      else if (rtMask >= 4u)   rp = rps.color3;
      else if (rtMask >= 2u)   rp = rps.color2;

      uint32_t sampleMask = 0xFFFFFFFFu;
      VkPipelineMultisampleStateCreateInfo msInfo{};
      msInfo.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
      msInfo.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
      msInfo.sampleShadingEnable  = shader->flags().test(dxvk::DxvkShaderFlag::HasSampleRateShading) ? VK_TRUE : VK_FALSE;
      msInfo.minSampleShading     = 1.0f;
      msInfo.pSampleMask          = &sampleMask;

      VkPipelineDepthStencilStateCreateInfo dsInfo{};
      dsInfo.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
      dsInfo.depthTestEnable  = VK_TRUE;
      dsInfo.depthWriteEnable = VK_TRUE;
      dsInfo.depthCompareOp   = VK_COMPARE_OP_LESS_OR_EQUAL;
      dsInfo.minDepthBounds   = 0.0f;
      dsInfo.maxDepthBounds   = 1.0f;

      VkGraphicsPipelineLibraryCreateInfoEXT libInfo{};
      libInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT;
      libInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;

      VkGraphicsPipelineCreateInfo pci{};
      pci.sType              = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
      pci.pNext              = &libInfo;
      pci.flags              = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
      pci.stageCount         = 1;
      pci.pStages            = &stageInfo;
      pci.pMultisampleState  = &msInfo;
      pci.pDepthStencilState = &dsInfo;
      pci.layout             = pipeLayout->pipelineLayout();
      pci.renderPass         = rp;
      pci.subpass            = 0;

      vr = vkd->vkCreateGraphicsPipelines(vkd->device(), pipeCache, 1, &pci, nullptr, &pipe);
    }

    if (pipe != VK_NULL_HANDLE) {
      vkd->vkDestroyPipeline(vkd->device(), pipe, nullptr);
    }
    return (vr == VK_SUCCESS);
  } catch (...) {
    return false;
  }
}

} // namespace

extern "C" __attribute__((visibility("default")))
int ff13_dxvk_probe_gpl_support(char *driver_name_out, size_t driver_name_cap) {
#ifdef __ANDROID__
  ff13_gpu_driver_begin();
#endif
  try {
    dxvk::Rc<dxvk::DxvkInstance> inst = new dxvk::DxvkInstance();
    dxvk::Rc<dxvk::DxvkAdapter> adapter = inst->enumAdapters(0);
    if (adapter == nullptr) {
      if (driver_name_out && driver_name_cap > 0)
        std::snprintf(driver_name_out, driver_name_cap, "No Vulkan Adapter");
      return -1;
    }

    const auto& props = adapter->deviceProperties();
    const auto& drvProps = adapter->devicePropertiesExt().khrDeviceDriverProperties;
    if (driver_name_out && driver_name_cap > 0) {
      if (drvProps.driverName[0]) {
        std::snprintf(driver_name_out, driver_name_cap, "%s (%s · Vk %u.%u)",
          props.deviceName, drvProps.driverName,
          VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion));
      } else {
        std::snprintf(driver_name_out, driver_name_cap, "%s (Vk %u.%u)",
          props.deviceName,
          VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion));
      }
    }

    const char* envGpl = std::getenv("FF13_DXVK_GPL");
    if (envGpl && envGpl[0] == '0')
      return 0;

    // Mirror unified Stock vs. Custom profile GPL gate from ff13_gpu_profile.h.
    const char* envGplForce = std::getenv("FF13_DXVK_GPL_FORCE");
    const bool forceGpl = (envGplForce && envGplForce[0] == '1');
    const char* envCustomDrv = std::getenv("FF13_GPU_DRIVER");
    ff13::GpuProfileInput profIn{};
    profIn.vendorId          = props.vendorID;
    profIn.driverId          = static_cast<uint32_t>(drvProps.driverID);
    profIn.apiVersion        = props.apiVersion;
    profIn.shaderClipDist    = (adapter->features().core.features.shaderClipDistance == VK_TRUE);
    profIn.isCustomDriver    = (envCustomDrv != nullptr && envCustomDrv[0] != '\0');
    profIn.deviceName        = props.deviceName;
    profIn.driverName        = drvProps.driverName;
    profIn.driverInfo        = drvProps.driverInfo;
    profIn.customKindHint    = std::getenv("FF13_GPU_DRIVER_KIND");
    profIn.customMetaName    = std::getenv("FF13_GPU_DRIVER_META_NAME");
    profIn.customMetaAuthor  = std::getenv("FF13_GPU_DRIVER_META_AUTHOR");
    profIn.customMetaVersion = std::getenv("FF13_GPU_DRIVER_META_VER");
    profIn.customLibName     = std::getenv("FF13_GPU_DRIVER_LIB_NAME");
    const ff13::GpuProfileConfig gpuProf = ff13::classify_gpu_profile(profIn);
    if (!gpuProf.allowGpl && !forceGpl)
      return 0;

    auto exts = dxvk::DxvkNameSet::enumDeviceExtensions(adapter->vki(), adapter->handle());
    if (!exts.supports(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME) ||
        !exts.supports(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME))
      return 0;

    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gplFeat{};
    gplFeat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT;
    VkPhysicalDeviceFeatures2 f2{};
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &gplFeat;
    adapter->vki()->vkGetPhysicalDeviceFeatures2(adapter->handle(), &f2);

    VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT gplProps{};
    gplProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &gplProps;
    adapter->vki()->vkGetPhysicalDeviceProperties2(adapter->handle(), &p2);

    return (gplFeat.graphicsPipelineLibrary == VK_TRUE &&
            gplProps.graphicsPipelineLibraryFastLinking == VK_TRUE) ? 1 : 0;
  } catch (const dxvk::DxvkError& e) {
    if (driver_name_out && driver_name_cap > 0)
      std::snprintf(driver_name_out, driver_name_cap, "%s", e.message().c_str());
    return -2;
  } catch (...) {
    return -3;
  }
}

/* Returns 0 = GPL complete, 1 = cancelled (partial cache saved), 2 = Hybrid complete,
 * 3 = GPL aborted -> Hybrid, 4 = Hybrid finished by the no-progress watchdog (cache saved,
 * the driver never returned for the remaining pipelines), 5 = skipped by GPU profile policy
 * (e.g. Stock-PowerVR on-demand async mode), < 0 = error. */
extern "C" __attribute__((visibility("default")))
int ff13_dxvk_precompile_white_data(
    const char              *white_data_dir,
    uint32_t                 scan_flags,
    FF13PrecompileProgressFn progress_cb,
    void                    *user,
    volatile int            *cancel_flag) {
  if (!white_data_dir || !white_data_dir[0]) return -1;

#ifdef __ANDROID__
  ff13_gpu_driver_begin();
  setenv("FF13_PRECOMPILE_MODE", "1", 1);
  // Start fresh :precompile with an empty VkPipelineCache so Turnip/Adreno/Mali drivers
  // never concatenate duplicate entries onto an older blob (preventing 112 MB -> 224 MB bloat).
  // Exception: FF13_PRECOMPILE_DELTA=1 (set by ShaderPrecompileActivity only when the existing
  // Hybrid cache was built for identical shaders) keeps the warm blob so a seed bump only
  // compiles the new pipelines; the old ones are driver cache hits.
  const char *deltaEnv = std::getenv("FF13_PRECOMPILE_DELTA");
  const bool deltaPrecompile = (deltaEnv && deltaEnv[0] == '1');
  setenv("FF13_PRECOMPILE_RESET_CACHE", deltaPrecompile ? "0" : "1", 1);
  __android_log_print(ANDROID_LOG_INFO, "FF13Shader", "Pre-compile mode: %s",
    deltaPrecompile ? "delta (keep warm VkPipelineCache)" : "clean (reset VkPipelineCache)");
  // Decide up front whether to enable DxvkStateCache (Hybrid Seed pre-warm for non-GPL drivers)
  // or disable it (pure standalone GPL library compilation for Vulkan 1.3 GPL drivers).
  const int probeMode = ff13_dxvk_probe_gpl_support(nullptr, 0);
  if (probeMode == 1) {
    setenv("DXVK_STATE_CACHE", "0", 1);
  } else {
    setenv("DXVK_STATE_CACHE", "1", 1);
  }
#endif

  auto emitProg = [&](uint32_t st, uint32_t cur, uint32_t tot,
                      uint32_t vs, uint32_t ps, uint32_t fail, const char *txt) {
    if (progress_cb) progress_cb(st, cur, tot, vs, ps, fail, txt ? txt : "", user);
  };

  emitProg(0, 0, 0, 0, 0, 0, "Initializing Vulkan driver...");

  try {
    dxvk::Rc<dxvk::DxvkInstance> inst = new dxvk::DxvkInstance();
    dxvk::Rc<dxvk::DxvkAdapter> adapter = inst->enumAdapters(0);
    if (adapter == nullptr) return -2;

    // Evaluate GPU profile BEFORE creating DxvkDevice or resetting VkPipelineCache so GPUs
    // that bypass 16K upfront pre-compile (e.g. Stock-PowerVR) exit immediately without
    // wiping an existing warm gameplay vk_pipeline_cache_<driver>.bin on disk.
    {
      const auto& props    = adapter->deviceProperties();
      const auto& drvProps = adapter->devicePropertiesExt().khrDeviceDriverProperties;
      const char* envCustomDrv = std::getenv("FF13_GPU_DRIVER");
      ff13::GpuProfileInput profIn{};
      profIn.vendorId          = props.vendorID;
      profIn.driverId          = static_cast<uint32_t>(drvProps.driverID);
      profIn.apiVersion        = props.apiVersion;
      profIn.shaderClipDist    = (adapter->features().core.features.shaderClipDistance == VK_TRUE);
      profIn.isCustomDriver    = (envCustomDrv != nullptr && envCustomDrv[0] != '\0');
      profIn.deviceName        = props.deviceName;
      profIn.driverName        = drvProps.driverName;
      profIn.driverInfo        = drvProps.driverInfo;
      profIn.customKindHint    = std::getenv("FF13_GPU_DRIVER_KIND");
      profIn.customMetaName    = std::getenv("FF13_GPU_DRIVER_META_NAME");
      profIn.customMetaAuthor  = std::getenv("FF13_GPU_DRIVER_META_AUTHOR");
      profIn.customMetaVersion = std::getenv("FF13_GPU_DRIVER_META_VER");
      profIn.customLibName     = std::getenv("FF13_GPU_DRIVER_LIB_NAME");
      const ff13::GpuProfileConfig gpuProf = ff13::classify_gpu_profile(profIn);
      const char *forcePreEnv = std::getenv("FF13_PRECOMPILE_FORCE");
      const bool forcePrecompile = (forcePreEnv && forcePreEnv[0] == '1');
      if (gpuProf.skipMandatoryPrecompile && !forcePrecompile) {
#ifdef __ANDROID__
        __android_log_print(ANDROID_LOG_INFO, "FF13Precompile",
          "Profile %s requests skipMandatoryPrecompile=1; using on-demand async + persistent VkPipelineCache",
          gpuProf.name ? gpuProf.name : "?");
#endif
        emitProg(4, 1, 1, 0, 0, 0, "On-demand async shader cache enabled.");
        return 5;
      }
    }

    dxvk::Rc<dxvk::DxvkDevice> device = adapter->createDevice(
      inst, dxvk::D3D9DeviceEx::GetDeviceFeatures(adapter));
    if (device == nullptr) return -3;

    const bool useGpl = (dxvk::g_dxvkHasGpl && dxvk::g_dxvkHasGplFastLink);

    VkPipelineCache pipeCache = ff13_dxvk_get_pipeline_cache_handle();
    if (pipeCache == VK_NULL_HANDLE) return -4;

    dxvk::D3D9Options d3d9Opts(device, inst->config());
    dxvk::D3D9ConstantLayout vsLayout{};
    vsLayout.floatCount   = dxvk::caps::MaxFloatConstantsVS;
    vsLayout.intCount     = dxvk::caps::MaxOtherConstants;
    vsLayout.boolCount    = dxvk::caps::MaxOtherConstants;
    vsLayout.bitmaskCount = 1u;

    dxvk::D3D9ConstantLayout psLayout{};
    psLayout.floatCount   = dxvk::caps::MaxFloatConstantsPS;
    psLayout.intCount     = dxvk::caps::MaxOtherConstants;
    psLayout.boolCount    = dxvk::caps::MaxOtherConstants;
    psLayout.bitmaskCount = 1u;

    dxvk::DxsoModuleInfo dxsoInfo{};
    dxsoInfo.options = buildStandaloneDxsoOptions(device, d3d9Opts, vsLayout);
#ifdef __ANDROID__
    {
      const char *cfgFile = std::getenv("DXVK_CONFIG_FILE");
      __android_log_print(ANDROID_LOG_INFO, "FF13Precompile",
        "Precompile DxsoOptions: cfg=%s strictPow=%d floatEmu=%d forceSamplerSpec=%d invPos=%d clipDist=%d gpl=%d",
        (cfgFile && cfgFile[0]) ? cfgFile : "<none>",
        dxsoInfo.options.strictPow ? 1 : 0,
        dxsoInfo.options.d3d9FloatEmulation ? 1 : 0,
        dxsoInfo.options.forceSamplerTypeSpecConstants ? 1 : 0,
        dxsoInfo.options.invariantPosition ? 1 : 0,
        dxvk::g_dxvkHasShaderClipDistance ? 1 : 0,
        useGpl ? 1 : 0);
    }
#endif

    // ---- Phase 1: Always scan ALL White_Data/ archives (Full 13-chapter coverage, no quick shortcut) ----
    uint32_t effectiveFlags = FF13_SCAN_ALL | FF13_SCAN_MULTITHREAD;

    emitProg(1, 0, 1, 0, 0, 0, useGpl
      ? "Scanning all White_Data/ built-in shaders..."
      : "Scanning all White_Data/ shaders for Hybrid Cache...");
    std::mutex collectMtx;
    std::vector<RawShaderItem> items;
    items.reserve(useGpl ? 22528u : 1536u);
    std::atomic<uint32_t> scanSkippedUnused{0};

    struct ScanBridge {
      std::mutex                *mtx;
      std::vector<RawShaderItem>*items;
      FF13PrecompileProgressFn   cb;
      void                      *user;
      bool                       hybridFilter;
      std::atomic<uint32_t>     *skippedUnused;
    } bridge{ &collectMtx, &items, progress_cb, user, !useGpl, &scanSkippedUnused };

    auto onFound = [](FF13ShaderStage stage, uint32_t, const uint32_t *bc,
                      size_t sz, uint64_t hash, const char *, void *u) -> int {
      auto *b = static_cast<ScanBridge*>(u);
      // On the Hybrid (non-GPL) path, filter shaders against DxvkStateCache's needed-shader
      // set immediately while streaming so we retain only ~900 needed shaders (~3 MB) instead
      // of buffering all ~21,500 shaders (~75 MB) in RAM on 3-4 GB Android Go phones.
      if (b->hybridFilter) {
        const bool isVs = (stage == FF13_SHADER_STAGE_VS);
        const uint32_t vkStage = isVs
          ? uint32_t(VK_SHADER_STAGE_VERTEX_BIT) : uint32_t(VK_SHADER_STAGE_FRAGMENT_BIT);
        dxvk::Sha1Hash sha1 = dxvk::Sha1Hash::compute(
          reinterpret_cast<const uint8_t*>(bc), sz);
        const int needMain = ff13_dxvk_state_cache_needs_shader(
          vkStage, sha1.dword(0), sha1.dword(1), sha1.dword(2), sha1.dword(3), sha1.dword(4));
        const int needTcs = isVs ? ff13_dxvk_state_cache_needs_shader(
          uint32_t(VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT),
          sha1.dword(0), sha1.dword(1), sha1.dword(2), sha1.dword(3), sha1.dword(4)) : 0;
        if (!needMain && !needTcs) {
          b->skippedUnused->fetch_add(1, std::memory_order_relaxed);
          return 0;
        }
      }
      RawShaderItem it{};
      it.stage    = stage;
      it.codeHash = hash;
      it.bytecode.assign(bc, bc + (sz / 4u));
      std::lock_guard<std::mutex> lk(*b->mtx);
      b->items->push_back(std::move(it));
      return 0;
    };

    auto onScanProg = [](const FF13ShaderScanStats *st, const char *curFile, void *u) {
      auto *b = static_cast<ScanBridge*>(u);
      if (!b->cb || !st) return;
      char msg[192];
      std::snprintf(msg, sizeof(msg), "Scanning %s (%u VS, %u PS)",
                    curFile ? curFile : "", st->unique_vs, st->unique_ps);
      b->cb(1, st->files_scanned, st->files_total, st->unique_vs, st->unique_ps, 0, msg, b->user);
    };

    FF13ShaderScanStats scanStats{};
    int scanRc = ff13_scan_white_data_shaders(
      white_data_dir, effectiveFlags, onFound, onScanProg, &bridge, cancel_flag, &scanStats);

    if (scanRc < 0) return -6;
    if (scanRc == 1 || (cancel_flag && *cancel_flag)) return 1;

    // ---- Universal Non-GPL Path: Hybrid Seed Pre-Warm via DxvkStateCache ----
    if (!useGpl) {
      const uint32_t totalShaders = static_cast<uint32_t>(items.size());
#ifdef __ANDROID__
      __android_log_print(ANDROID_LOG_INFO, "FF13Precompile",
        "Hybrid Seed pre-warm: registering %u built-in shaders (%u VS + %u PS) with DxvkStateCache...",
        totalShaders, scanStats.unique_vs, scanStats.unique_ps);
#endif
      emitProg(2, 0, totalShaders, 0, 0, 0, "Registering shaders for Hybrid Cache...");

      std::atomic<uint32_t> regIdx{0};
      std::atomic<uint32_t> regVs{0};
      std::atomic<uint32_t> regPs{0};
      std::atomic<uint32_t> skippedUnused{0};
      unsigned int hc = std::thread::hardware_concurrency();
      if (hc == 0u) hc = 4u;
      const char *lowRamEnv = std::getenv("FF13_PRECOMPILE_LOW_RAM");
      const unsigned int maxReg = (lowRamEnv && lowRamEnv[0] == '1') ? 2u : 4u;
      unsigned int regWorkers = std::max(2u, std::min(maxReg, hc > 2u ? hc - 2u : 2u));

      auto regFn = [&]() {
        while (!cancel_flag || !(*cancel_flag)) {
          uint32_t idx = regIdx.fetch_add(1, std::memory_order_relaxed);
          if (idx >= totalShaders) break;
          const auto& item = items[idx];
          try {
            dxvk::DxsoReader reader(reinterpret_cast<const char*>(item.bytecode.data()));
            dxvk::DxsoModule mod(reader);
            dxvk::DxsoAnalysisInfo analysis = mod.analyze();
            const bool isVs = (item.stage == FF13_SHADER_STAGE_VS);
            const VkShaderStageFlagBits vkStage = isVs
              ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
            if (mod.info().shaderStage() != vkStage) continue;
            dxvk::Sha1Hash sha1 = dxvk::Sha1Hash::compute(
              item.bytecode.data(), analysis.bytecodeByteLength);
            // Only compile & retain shaders actually referenced by DxvkStateCache so Hybrid
            // :precompile avoids compiling/holding ~10,000+ unused SPIR-V shaders in RAM.
            const int needMain = ff13_dxvk_state_cache_needs_shader(
              uint32_t(vkStage),
              sha1.dword(0), sha1.dword(1), sha1.dword(2), sha1.dword(3), sha1.dword(4));
            const int needTcs = isVs ? ff13_dxvk_state_cache_needs_shader(
              uint32_t(VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT),
              sha1.dword(0), sha1.dword(1), sha1.dword(2), sha1.dword(3), sha1.dword(4)) : 0;
            if (!needMain && !needTcs) {
              skippedUnused.fetch_add(1, std::memory_order_relaxed);
              continue;
            }
            dxvk::DxvkShaderKey key(vkStage, sha1);
            auto perms = mod.compile(dxsoInfo, key.toString(), analysis, isVs ? vsLayout : psLayout);
            if (needMain && perms[0] != nullptr) {
              perms[0]->setShaderKey(key);
              device->registerShader(perms[0]);
              if (isVs) regVs.fetch_add(1, std::memory_order_relaxed);
              else      regPs.fetch_add(1, std::memory_order_relaxed);
            }
            if (needTcs && perms[1] != nullptr) {
              perms[1]->setShaderKey({ VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, key.sha1() });
              device->registerShader(perms[1]);
            }
          } catch (...) {}
        }
      };

      std::vector<std::thread> regPool;
      regPool.reserve(regWorkers);
      for (unsigned int w = 0; w < regWorkers; ++w) regPool.emplace_back(regFn);
      for (auto& t : regPool) t.join();

      // Release ~50 MB of scanned SM3.0 bytecodes & shader-key filter set immediately before
      // waiting for Vulkan pipeline compilation workers (keeps peak RSS low on 4 GB phones).
      items.clear();
      items.shrink_to_fit();
      ff13_dxvk_state_cache_clear_needed_shaders();
#ifdef __ANDROID__
      __android_log_print(ANDROID_LOG_INFO, "FF13Precompile",
        "Hybrid shader filter: registered VS=%u PS=%u, skipped unused=%u (stream=%u reg=%u)",
        regVs.load(), regPs.load(),
        scanSkippedUnused.load() + skippedUnused.load(),
        scanSkippedUnused.load(), skippedUnused.load());
#endif

      // Wait for DxvkStateCache multi-core workers to compile all matched seed pipelines
      // directly into vk_pipeline_cache_<driver>.bin.
      // Watchdog: a driver that never returns from vkCreateGraphicsPipelines (PowerVR BXM-8-256
      // stopped at 16,175 / 16,321 on every run, and Cancel then hung joining the workers) must not
      // keep the mandatory pre-compile on screen forever. FF13_PRECOMPILE_STALL_MS overrides 60 s.
      uint32_t stallLimitMs = 60000u;
      if (const char *stallEnv = std::getenv("FF13_PRECOMPILE_STALL_MS")) {
        const long v = std::strtol(stallEnv, nullptr, 10);
        if (v >= 5000 && v <= 3600000) stallLimitMs = static_cast<uint32_t>(v);
      }
      uint32_t peakTotal = 0;
      uint32_t lastCompiled = 0;
      uint32_t idleTicks = 0;
      uint32_t stalledPending = 0;
      auto lastProgress = std::chrono::steady_clock::now();
      while (!cancel_flag || !(*cancel_flag)) {
        uint32_t pending = 0, compiled = 0;
        ff13_dxvk_get_shader_compile_status(&pending, &compiled);
        uint32_t estTotal = pending + compiled;
        if (estTotal > peakTotal) peakTotal = estTotal;
        if (peakTotal > 0) {
          char msg[160];
          std::snprintf(msg, sizeof(msg), "Pre-warming Hybrid Cache: %u / %u pipelines",
                        compiled, peakTotal);
          emitProg(2, compiled, peakTotal, compiled, 0, 0, msg);
        }
        if (pending == 0) {
          if (++idleTicks >= 5u) break;
        } else {
          idleTicks = 0u;
        }
        const auto now = std::chrono::steady_clock::now();
        if (compiled != lastCompiled || pending == 0) {
          lastProgress = now;
        } else if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastProgress).count()
                   >= static_cast<long long>(stallLimitMs)) {
          stalledPending = pending;
          const uint32_t stuckWorkers = ff13_dxvk_report_inflight_state_cache();
          dxvk::Logger::err(dxvk::str::format("Pre-compile: no progress for ", stallLimitMs / 1000u,
            " s at ", compiled, " / ", peakTotal, " (", pending, " pending, ", stuckWorkers,
            " worker(s) inside the driver); finishing with the pipelines compiled so far"));
#ifdef __ANDROID__
          __android_log_print(ANDROID_LOG_WARN, "FF13Precompile",
            "Hybrid pre-warm STALLED: compiled=%u pending=%u stuck_workers=%u", compiled, pending, stuckWorkers);
#endif
          break;
        }
        lastCompiled = compiled;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }

      emitProg(3, lastCompiled, std::max(peakTotal, 1u), lastCompiled, 0, 0,
               "Saving Hybrid GPU pipeline cache...");
      ff13_dxvk_force_flush_pipeline_cache();
      const bool wasCancelled = (cancel_flag && *cancel_flag != 0) && stalledPending == 0u;
      uint32_t pendingAtExit = 0, compiledAtExit = 0;
      ff13_dxvk_get_shader_compile_status(&pendingAtExit, &compiledAtExit);
      if (stalledPending > 0u || pendingAtExit > 0u) {
        // Destroying the device joins the state-cache workers, and a worker stuck in the driver
        // never returns (Cancel hung on "Launching game..."). Keep the device alive instead: the
        // :precompile process is killed by ShaderPrecompileActivity right after this returns.
        static dxvk::Rc<dxvk::DxvkDevice>* s_keepAlive = nullptr;
        if (s_keepAlive == nullptr)
          s_keepAlive = new dxvk::Rc<dxvk::DxvkDevice>(device);
      }
#ifdef __ANDROID__
      __android_log_print(ANDROID_LOG_INFO, "FF13Precompile",
        "Hybrid Seed pre-warm %s: compiled=%u pipelines (registered VS=%u PS=%u, pending=%u)",
        stalledPending ? "STALLED (cache saved)" : (wasCancelled ? "CANCELLED (partial saved)" : "COMPLETE"),
        lastCompiled, regVs.load(), regPs.load(), pendingAtExit);
#endif
      if (stalledPending > 0u) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "Hybrid GPU cache ready (%u pipelines skipped: driver stopped responding).",
                      stalledPending);
        emitProg(4, lastCompiled, std::max(peakTotal, 1u), lastCompiled, 0, stalledPending, msg);
        return 4;
      }
      emitProg(4, lastCompiled, std::max(peakTotal, 1u), lastCompiled, 0, 0,
               wasCancelled ? "Partial Hybrid cache saved." : "Hybrid GPU cache ready!");
      return wasCancelled ? 1 : 2;
    }

    // ---- GPL Fast-Link Path (Vulkan 1.3 / Custom Turnip) ----
    // Choose matching depth-stencil format supported by this GPU
    VkFormat depthFmt = VK_FORMAT_D24_UNORM_S8_UINT;
    if (!(adapter->formatProperties(depthFmt).optimalTilingFeatures &
          VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
      depthFmt = VK_FORMAT_D32_SFLOAT_S8_UINT;
    }
    const VkFormat colorFmt = VK_FORMAT_B8G8R8A8_UNORM;

    PrecompileRenderPasses rps{};
    rps.depthOnly = createCanonicalRenderPass(device->vkd(), 0, colorFmt, depthFmt);
    rps.color1    = createCanonicalRenderPass(device->vkd(), 1, colorFmt, depthFmt);
    rps.color2    = createCanonicalRenderPass(device->vkd(), 2, colorFmt, depthFmt);
    rps.color3    = createCanonicalRenderPass(device->vkd(), 3, colorFmt, depthFmt);
    if (!rps.depthOnly || !rps.color1 || !rps.color2 || !rps.color3) {
      destroyRenderPasses(device->vkd(), rps);
      return -5;
    }

    // Compile all Vertex Shaders first (fast), then Pixel Shaders.
    std::stable_sort(items.begin(), items.end(), [](const RawShaderItem& a, const RawShaderItem& b) {
      return static_cast<int>(a.stage) < static_cast<int>(b.stage);
    });

    const uint32_t totalShaders = static_cast<uint32_t>(items.size());
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "FF13Precompile",
      "Scanned %u unique SM3.0 shaders (%u VS + %u PS) from %u archives; starting GPL compilation...",
      totalShaders, scanStats.unique_vs, scanStats.unique_ps, scanStats.files_scanned);
#endif
    emitProg(2, 0, totalShaders, 0, 0, 0, "Compiling GPU shaders...");

    // ---- Phase 2: Parallel GPL Library Compilation into VkPipelineCache ----
    std::atomic<uint32_t> nextIdx{0};
    std::atomic<uint32_t> doneCount{0};
    std::atomic<uint32_t> vsDone{0};
    std::atomic<uint32_t> psDone{0};
    std::atomic<uint32_t> failCount{0};
    std::atomic<uint32_t> lastFlushed{0};
    std::atomic<bool>     gplAborted{false};
    std::mutex            progMtx;
    auto                  lastProgTime = std::chrono::steady_clock::now();

    unsigned int hc = std::thread::hardware_concurrency();
    if (hc == 0u) hc = 4u;
    const char *lowRamEnv = std::getenv("FF13_PRECOMPILE_LOW_RAM");
    const unsigned int maxGplWorkers = (lowRamEnv && lowRamEnv[0] == '1') ? 2u : 6u;
    unsigned int workers = std::max(2u, std::min(maxGplWorkers, hc > 2u ? hc - 2u : 2u));

    auto workerFn = [&]() {
#ifdef __ANDROID__
      setpriority(PRIO_PROCESS, 0, 2);
#endif
      while ((!cancel_flag || !(*cancel_flag)) && !gplAborted.load(std::memory_order_relaxed)) {
        uint32_t idx = nextIdx.fetch_add(1, std::memory_order_relaxed);
        if (idx >= totalShaders) break;

        bool ok = compileStandaloneGplShader(
          device, pipeCache, rps, dxsoInfo, vsLayout, psLayout, items[idx]);
        // Release raw bytecode immediately after compilation to keep peak RAM low across all 14K shaders.
        std::vector<uint32_t>().swap(items[idx].bytecode);

        if (ok) {
          if (items[idx].stage == FF13_SHADER_STAGE_VS) vsDone.fetch_add(1, std::memory_order_relaxed);
          else                                          psDone.fetch_add(1, std::memory_order_relaxed);
        } else {
          uint32_t fails = failCount.fetch_add(1, std::memory_order_relaxed) + 1u;
          uint32_t seen  = doneCount.load(std::memory_order_relaxed) + 1u;
          if (seen <= 32u && fails > 8u) {
            gplAborted.store(true, std::memory_order_relaxed);
          }
        }

        uint32_t done = doneCount.fetch_add(1, std::memory_order_relaxed) + 1u;

        // Periodic disk checkpoint every 2,000 shaders so Skip/Cancel keeps work done so far.
        uint32_t prevFlush = lastFlushed.load(std::memory_order_relaxed);
        if (done >= prevFlush + 2000u &&
            lastFlushed.compare_exchange_strong(prevFlush, done, std::memory_order_relaxed)) {
          ff13_dxvk_flush_pipeline_cache();
        }

        // Throttle UI progress callbacks to ~5 Hz or final item.
        if (progress_cb && ((done & 31u) == 0u || done == totalShaders)) {
          std::lock_guard<std::mutex> lk(progMtx);
          auto now = std::chrono::steady_clock::now();
          if (done == totalShaders ||
              std::chrono::duration_cast<std::chrono::milliseconds>(now - lastProgTime).count() >= 200) {
            lastProgTime = now;
            char msg[160];
            std::snprintf(msg, sizeof(msg), "Compiled %u / %u shaders (VS %u · PS %u)",
                          done, totalShaders,
                          vsDone.load(std::memory_order_relaxed),
                          psDone.load(std::memory_order_relaxed));
            progress_cb(2, done, totalShaders,
                        vsDone.load(std::memory_order_relaxed),
                        psDone.load(std::memory_order_relaxed),
                        failCount.load(std::memory_order_relaxed),
                        msg, user);
          }
        }
      }
    };

    std::vector<std::thread> pool;
    pool.reserve(workers);
    for (unsigned int w = 0; w < workers; ++w) pool.emplace_back(workerFn);
    for (auto& t : pool) t.join();

    // ---- Phase 3: Flush persistent VkPipelineCache to disk ----
    emitProg(3, doneCount.load(), totalShaders, vsDone.load(), psDone.load(), failCount.load(),
             "Saving GPU shader cache...");
    ff13_dxvk_force_flush_pipeline_cache();
    destroyRenderPasses(device->vkd(), rps);

    const bool wasCancelled = (cancel_flag && *cancel_flag != 0);
    const bool wasAborted   = gplAborted.load(std::memory_order_relaxed);
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "FF13Precompile",
      "Pre-compile %s: done=%u/%u (vs=%u ps=%u fail=%u)",
      wasAborted ? "GPL_ABORTED (high failure rate -> Hybrid)" :
      (wasCancelled ? "CANCELLED (partial saved)" : "COMPLETE"),
      doneCount.load(), totalShaders, vsDone.load(), psDone.load(), failCount.load());
#endif
    emitProg(4, doneCount.load(), totalShaders, vsDone.load(), psDone.load(), failCount.load(),
             wasAborted ? "Driver GPL unstable — using Hybrid cache." :
             (wasCancelled ? "Partial shader cache saved." : "All built-in shaders ready!"));
    if (wasAborted) return 3;
    return wasCancelled ? 1 : 0;
  } catch (const dxvk::DxvkError& e) {
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_ERROR, "FF13Precompile", "DxvkError: %s", e.message().c_str());
#endif
    return -7;
  } catch (...) {
    return -8;
  }
}

#ifdef __ANDROID__
namespace {

struct JniProgressCtx {
  JavaVM   *vm  = nullptr;
  jobject   cb  = nullptr;
  jmethodID mid = nullptr;
};

void jniPrecompileProgressThunk(
    uint32_t    stage,
    uint32_t    current,
    uint32_t    total,
    uint32_t    vs_compiled,
    uint32_t    ps_compiled,
    uint32_t    failed,
    const char *status_text,
    void       *user) {
  auto *ctx = static_cast<JniProgressCtx*>(user);
  if (!ctx || !ctx->vm || !ctx->cb || !ctx->mid) return;

  JNIEnv *env = nullptr;
  bool attached = false;
  jint res = ctx->vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
  if (res == JNI_EDETACHED) {
    if (ctx->vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) return;
    attached = true;
  } else if (res != JNI_OK || !env) {
    return;
  }

  jstring jtxt = env->NewStringUTF(status_text ? status_text : "");
  env->CallVoidMethod(ctx->cb, ctx->mid,
                      static_cast<jint>(stage),
                      static_cast<jint>(current),
                      static_cast<jint>(total),
                      static_cast<jint>(vs_compiled),
                      static_cast<jint>(ps_compiled),
                      static_cast<jint>(failed),
                      jtxt);
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (jtxt) env->DeleteLocalRef(jtxt);

  if (attached) ctx->vm->DetachCurrentThread();
}

} // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_com_shiinobu_ff13_ShaderPrecompileActivity_nativeProbeGplSupport(JNIEnv *env, jclass) {
  char drvName[256] = {0};
  int rc = ff13_dxvk_probe_gpl_support(drvName, sizeof(drvName));
  char out[320];
  std::snprintf(out, sizeof(out), "%d|%s", rc, drvName[0] ? drvName : "Unknown GPU");
  return env->NewStringUTF(out);
}

extern "C" JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_ShaderPrecompileActivity_nativeCancelPrecompile(JNIEnv *, jclass) {
  g_jniCancelFlag.store(1, std::memory_order_release);
}

extern "C" JNIEXPORT jint JNICALL
Java_com_shiinobu_ff13_ShaderPrecompileActivity_nativePrecompileWhiteData(
    JNIEnv *env, jclass, jstring jWhiteDataDir, jint mode, jobject jCallback) {
  if (!jWhiteDataDir) return -1;
  g_jniCancelFlag.store(0, std::memory_order_release);

  const char *cDir = env->GetStringUTFChars(jWhiteDataDir, nullptr);
  if (!cDir) return -1;
  std::string dir(cDir);
  env->ReleaseStringUTFChars(jWhiteDataDir, cDir);

  JniProgressCtx jctx{};
  env->GetJavaVM(&jctx.vm);
  if (jCallback) {
    jctx.cb = env->NewGlobalRef(jCallback);
    jclass cls = env->GetObjectClass(jCallback);
    if (cls) {
      jctx.mid = env->GetMethodID(cls, "onProgress", "(IIIIIILjava/lang/String;)V");
      env->DeleteLocalRef(cls);
    }
  }

  // Always run Full 13-chapter scan (mandatory full pre-compile; no quick shortcut).
  (void)mode;
  uint32_t flags = FF13_SCAN_ALL | FF13_SCAN_MULTITHREAD;

  // Use a plain volatile bridge synchronized via atomic cancel flag.
  volatile int cancelBridge = 0;
  std::atomic<bool> pollerStop{false};
  std::thread cancelPoller([&]() {
    while (!pollerStop.load(std::memory_order_relaxed)) {
      if (g_jniCancelFlag.load(std::memory_order_acquire) != 0) {
        cancelBridge = 1;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  });

  int rc = ff13_dxvk_precompile_white_data(
    dir.c_str(),
    flags,
    jctx.mid ? jniPrecompileProgressThunk : nullptr,
    &jctx,
    &cancelBridge);

  pollerStop.store(true, std::memory_order_relaxed);
  cancelPoller.join();

  if (jctx.cb) env->DeleteGlobalRef(jctx.cb);
  return static_cast<jint>(rc);
}
#endif
