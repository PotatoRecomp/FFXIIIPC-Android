/* Out-of-tree patched DxvkRenderPass for ff13-recomp Android ARM64 TBDR GPUs (M7.1 + M7.11).
 *
 * Optimizes Vulkan render pass attachment load/store operations and subpass barriers
 * for tile-based GPUs (Adreno GMEM / Mali TBDR) without modifying read-only refs/Skyrim_Android:
 *   1. Uses VK_ATTACHMENT_STORE_OP_NONE on read-only depth/stencil passes when
 *      VK_EXT_load_store_op_none / VK_KHR_load_store_op_none is supported (Turnip).
 *   2. Uses DONT_CARE for stencil load/store when the depth format has no stencil aspect,
 *      and converts stale stencil LOAD -> DONT_CARE when depth is cleared on the same pass
 *      (eliminates Adreno/Mali GMEM unresolve on D24S8 shadow/main passes).
 *   3. Omits unnecessary 0->0 color-feedback self-dependencies and narrows outgoing
 *      subpass barriers on depth-only passes (shadow maps).
 *   4. Fixes upstream DXVK 1.9.2b loadAspects overwrite bug (|= instead of =).
 *
 * Toggleable via FF13_DXVK_TBDR=0/1 (default 1).
 */
#include <algorithm>
#include <atomic>
#include <cstdlib>

#include "dxvk_device.h"
#include "dxvk_renderpass.h"
#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace dxvk {

#ifdef __ANDROID__
  extern bool g_dxvkHasLoadStoreOpNone;
#endif

  namespace {

    constexpr VkAttachmentStoreOp kStoreOpNone =
      static_cast<VkAttachmentStoreOp>(1000301000);

    bool isTbdrOptEnabled() {
      static int cached = -1;
      if (cached < 0) {
        const char* env = std::getenv("FF13_DXVK_TBDR");
        cached = (env && env[0] == '0') ? 0 : 1;
        Logger::info(str::format("TBDR render-pass opt: ", cached ? "ON" : "OFF"));
      }
      return cached != 0;
    }

  } // namespace

  bool DxvkRenderPassFormat::eq(const DxvkRenderPassFormat& fmt) const {
    bool eq = sampleCount == fmt.sampleCount;

    for (uint32_t i = 0; i < MaxNumRenderTargets && eq; i++) {
      eq &= color[i].format == fmt.color[i].format
         && color[i].layout == fmt.color[i].layout;
    }

    eq &= depth.format == fmt.depth.format
       && depth.layout == fmt.depth.layout;

    return eq;
  }


  size_t DxvkRenderPassFormat::hash() const {
    DxvkHashState state;
    state.add(uint32_t(sampleCount));

    for (uint32_t i = 0; i < MaxNumRenderTargets; i++) {
      state.add(uint32_t(color[i].format));
      state.add(uint32_t(color[i].layout));
    }

    state.add(uint32_t(depth.format));
    state.add(uint32_t(depth.layout));
    return state;
  }


  DxvkRenderPass::DxvkRenderPass(
    const Rc<vk::DeviceFn>&       vkd,
    const DxvkRenderPassFormat&   fmt)
  : m_vkd(vkd), m_format(fmt),
    m_default(createRenderPass(DxvkRenderPassOps())) {

  }


  DxvkRenderPass::~DxvkRenderPass() {
    m_vkd->vkDestroyRenderPass(m_vkd->device(), m_default, nullptr);

    for (const auto& i : m_instances) {
      m_vkd->vkDestroyRenderPass(
        m_vkd->device(), i.handle, nullptr);
    }
  }


  bool DxvkRenderPass::hasCompatibleFormat(const DxvkRenderPassFormat& fmt) const {
    return m_format.eq(fmt);
  }


  VkRenderPass DxvkRenderPass::getHandle(const DxvkRenderPassOps& ops) {
    std::lock_guard<sync::Spinlock> lock(m_mutex);

    for (const auto& i : m_instances) {
      if (compareOps(i.ops, ops))
        return i.handle;
    }

    VkRenderPass handle = this->createRenderPass(ops);
    m_instances.push_back({ ops, handle });
    return handle;
  }


  VkRenderPass DxvkRenderPass::createRenderPass(const DxvkRenderPassOps& ops) {
    const bool tbdr = isTbdrOptEnabled();
#ifdef __ANDROID__
    const bool canStoreNone = tbdr && g_dxvkHasLoadStoreOpNone;
#else
    const bool canStoreNone = false;
#endif

    std::vector<VkAttachmentDescription> attachments;

    VkAttachmentReference                                  depthRef;
    std::array<VkAttachmentReference, MaxNumRenderTargets> colorRef;
    uint32_t                                               colorCount = 0;

    for (uint32_t i = 0; i < MaxNumRenderTargets; i++) {
      if (m_format.color[i].format != VK_FORMAT_UNDEFINED) {
        colorCount++;
        VkAttachmentDescription desc;
        desc.flags            = 0;
        desc.format           = m_format.color[i].format;
        desc.samples          = m_format.sampleCount;
        desc.loadOp           = ops.colorOps[i].loadOp;
        desc.storeOp          = VK_ATTACHMENT_STORE_OP_STORE;
        desc.stencilLoadOp    = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        desc.stencilStoreOp   = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        desc.initialLayout    = ops.colorOps[i].loadLayout;
        desc.finalLayout      = ops.colorOps[i].storeLayout;

        colorRef[i].attachment = attachments.size();
        colorRef[i].layout     = m_format.color[i].layout;

        attachments.push_back(desc);
      } else {
        colorRef[i].attachment = VK_ATTACHMENT_UNUSED;
        colorRef[i].layout     = VK_IMAGE_LAYOUT_UNDEFINED;
      }
    }

    if (m_format.depth.format != VK_FORMAT_UNDEFINED) {
      const VkImageAspectFlags depthAspects = imageFormatInfo(m_format.depth.format)->aspectMask;
      const bool hasStencil = (depthAspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
      const bool readOnlyDepth =
        (m_format.depth.layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);

      VkAttachmentLoadOp effStencilLoad = ops.depthOps.loadOpS;
      if (tbdr) {
        if (!hasStencil) {
          effStencilLoad = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        } else if (ops.depthOps.loadOpD == VK_ATTACHMENT_LOAD_OP_CLEAR &&
                   effStencilLoad == VK_ATTACHMENT_LOAD_OP_LOAD) {
          // Depth cleared without clearing stencil on D24S8: avoid GMEM unresolve of stale stencil.
          effStencilLoad = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        }
      }

      VkAttachmentDescription desc;
      desc.flags          = 0;
      desc.format         = m_format.depth.format;
      desc.samples        = m_format.sampleCount;
      desc.loadOp         = ops.depthOps.loadOpD;
      desc.storeOp        = (canStoreNone && readOnlyDepth)
                              ? kStoreOpNone
                              : VK_ATTACHMENT_STORE_OP_STORE;
      desc.stencilLoadOp  = effStencilLoad;
      desc.stencilStoreOp = (tbdr && !hasStencil)
                              ? VK_ATTACHMENT_STORE_OP_DONT_CARE
                              : ((canStoreNone && readOnlyDepth)
                                  ? kStoreOpNone
                                  : VK_ATTACHMENT_STORE_OP_STORE);
      desc.initialLayout  = (tbdr &&
                             ops.depthOps.loadOpD == VK_ATTACHMENT_LOAD_OP_CLEAR &&
                             effStencilLoad != VK_ATTACHMENT_LOAD_OP_LOAD)
                              ? VK_IMAGE_LAYOUT_UNDEFINED
                              : ops.depthOps.loadLayout;
      desc.finalLayout    = ops.depthOps.storeLayout;

      if (canStoreNone && readOnlyDepth) {
        static std::atomic<uint32_t> s_noneCount{0};
        uint32_t n = s_noneCount.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n == 1 || n == 16) {
          Logger::info(str::format("TBDR: applied STORE_OP_NONE on read-only depth pass (#", n, ")"));
#ifdef __ANDROID__
          __android_log_print(ANDROID_LOG_INFO, "FF13Tbdr", "Applied STORE_OP_NONE on read-only depth pass (#%u)", n);
#endif
        }
      }

      depthRef.attachment = attachments.size();
      depthRef.layout     = m_format.depth.layout;

      attachments.push_back(desc);
    } else {
      depthRef.attachment = VK_ATTACHMENT_UNUSED;
      depthRef.layout     = VK_IMAGE_LAYOUT_UNDEFINED;
    }

    VkSubpassDescription subpass;
    subpass.flags                     = 0;
    subpass.pipelineBindPoint         = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.inputAttachmentCount      = 0;
    subpass.pInputAttachments         = nullptr;
    subpass.colorAttachmentCount      = colorRef.size();
    subpass.pColorAttachments         = colorRef.data();
    subpass.pResolveAttachments       = nullptr;
    subpass.pDepthStencilAttachment   = &depthRef;
    subpass.preserveAttachmentCount   = 0;
    subpass.pPreserveAttachments      = nullptr;

    if (m_format.depth.format == VK_FORMAT_UNDEFINED)
      subpass.pDepthStencilAttachment = nullptr;

    std::array<VkSubpassDependency, 3> subpassDeps;
    uint32_t                           subpassDepCount = 0;

    VkPipelineStageFlags renderStages = 0;
    VkAccessFlags        renderAccess = 0;

    if (m_format.depth.format) {
      renderStages |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                   |  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;

      VkImageAspectFlags loadAspects = 0;

      if (ops.depthOps.loadOpD == VK_ATTACHMENT_LOAD_OP_LOAD)
        loadAspects |= VK_IMAGE_ASPECT_DEPTH_BIT;
      if (ops.depthOps.loadOpS == VK_ATTACHMENT_LOAD_OP_LOAD)
        loadAspects |= VK_IMAGE_ASPECT_STENCIL_BIT;

      if (loadAspects & imageFormatInfo(m_format.depth.format)->aspectMask)
        renderAccess |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;

      if (m_format.depth.layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL)
        renderAccess |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

      if (m_format.depth.layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) {
        renderStages |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        renderAccess |= VK_ACCESS_SHADER_READ_BIT;
      }
    }

    for (uint32_t i = 0; i < MaxNumRenderTargets; i++) {
      if (!m_format.color[i].format)
        continue;

      renderStages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      renderAccess |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

      if (ops.colorOps[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD)
        renderAccess |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
    }

    if (renderStages) {
      subpassDeps[subpassDepCount++] = {
        VK_SUBPASS_EXTERNAL, 0,
        renderStages, renderStages,
        0, renderAccess };
    }

    if ((!tbdr || colorCount > 0) &&
        (ops.barrier.srcStages & (
          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
          VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT |
          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT))) {
      subpassDeps[subpassDepCount++] = { 0, 0,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT,
        VK_DEPENDENCY_BY_REGION_BIT };
    }

    if (ops.barrier.srcStages && ops.barrier.dstStages) {
      VkPipelineStageFlags srcStages = ops.barrier.srcStages;
      VkPipelineStageFlags dstStages = ops.barrier.dstStages;
      if (tbdr && colorCount == 0 && m_format.depth.format != VK_FORMAT_UNDEFINED) {
        // Depth-only pass (shadow map): narrow outgoing stages so TBDR avoids full-pipeline stalls.
        srcStages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                  | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        if (dstStages == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT) {
          dstStages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                    | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                    | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
                    | VK_PIPELINE_STAGE_TRANSFER_BIT;
        }
      }
      subpassDeps[subpassDepCount++] = {
        0, VK_SUBPASS_EXTERNAL,
        srcStages,
        dstStages,
        ops.barrier.srcAccess,
        ops.barrier.dstAccess, 0 };
    }

    VkRenderPassCreateInfo info;
    info.sType                        = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.pNext                        = nullptr;
    info.flags                        = 0;
    info.attachmentCount              = attachments.size();
    info.pAttachments                 = attachments.data();
    info.subpassCount                 = 1;
    info.pSubpasses                   = &subpass;
    info.dependencyCount              = subpassDepCount;
    info.pDependencies                = subpassDepCount ? subpassDeps.data() : nullptr;

    VkRenderPass renderPass = VK_NULL_HANDLE;

    if (m_vkd->vkCreateRenderPass(m_vkd->device(), &info, nullptr, &renderPass) != VK_SUCCESS) {
      Logger::err("DxvkRenderPass: Failed to create render pass object");
      return VK_NULL_HANDLE;
    }

    return renderPass;
  }


  bool DxvkRenderPass::compareOps(
    const DxvkRenderPassOps& a,
    const DxvkRenderPassOps& b) {
    bool eq = a.barrier.srcStages == b.barrier.srcStages
           && a.barrier.srcAccess == b.barrier.srcAccess
           && a.barrier.dstStages == b.barrier.dstStages
           && a.barrier.dstAccess == b.barrier.dstAccess;

    if (eq) {
      eq &= a.depthOps.loadOpD     == b.depthOps.loadOpD
         && a.depthOps.loadOpS     == b.depthOps.loadOpS
         && a.depthOps.loadLayout  == b.depthOps.loadLayout
         && a.depthOps.storeLayout == b.depthOps.storeLayout;
    }

    for (uint32_t i = 0; i < MaxNumRenderTargets && eq; i++) {
      eq &= a.colorOps[i].loadOp      == b.colorOps[i].loadOp
         && a.colorOps[i].loadLayout  == b.colorOps[i].loadLayout
         && a.colorOps[i].storeLayout == b.colorOps[i].storeLayout;
    }

    return eq;
  }


  DxvkRenderPassPool::DxvkRenderPassPool(const DxvkDevice* device)
  : m_vkd(device->vkd()) {

  }


  DxvkRenderPassPool::~DxvkRenderPassPool() {

  }


  DxvkRenderPass* DxvkRenderPassPool::getRenderPass(const DxvkRenderPassFormat& fmt) {
    std::lock_guard<dxvk::mutex> lock(m_mutex);

    auto entry = m_renderPasses.find(fmt);
    if (entry != m_renderPasses.end())
      return &entry->second;

    auto result = m_renderPasses.emplace(std::piecewise_construct,
      std::tuple(fmt),
      std::tuple(m_vkd, fmt));
    return &result.first->second;
  }

}
