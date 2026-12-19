/* AMD FidelityFX FSR 1.0 (EASU + RCAS) Vulkan Fragment Presenter Upscaler for ff13-recomp Android (M7.1).
 *
 * Renders fullscreen triangle fragment passes directly into swapchain VkImageViews
 * (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT), working on 100% of Android Vulkan drivers
 * (Turnip & System Stock) without requiring VK_IMAGE_USAGE_STORAGE_BIT on swapchains.
 */
#include "ff13_fsr.h"
#include "ff13_fsr_spv.h"

#ifdef __ANDROID__
#include <android/log.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#define FSR_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "FF13Fsr", __VA_ARGS__)
#define FSR_LOGW(...) __android_log_print(ANDROID_LOG_WARN, "FF13Fsr", __VA_ARGS__)

namespace {

std::atomic<int> g_fsr_mode{0};       /* 0=Off, 1=RCAS, 2=EASU+RCAS */
std::atomic<int> g_fsr_sharpness{75}; /* 0..100 */

struct FsrPushConsts {
    float con0[4]; /* srcW, srcH, 1/srcW, 1/srcH */
    float con1[4]; /* sharpness, 0, 0, 0 */
};

struct FsrDevFns {
    PFN_vkCreateShaderModule              createShader = nullptr;
    PFN_vkDestroyShaderModule             destroyShader = nullptr;
    PFN_vkCreateSampler                   createSampler = nullptr;
    PFN_vkDestroySampler                  destroySampler = nullptr;
    PFN_vkCreateDescriptorSetLayout       createDsl = nullptr;
    PFN_vkDestroyDescriptorSetLayout      destroyDsl = nullptr;
    PFN_vkCreatePipelineLayout            createPipeLayout = nullptr;
    PFN_vkDestroyPipelineLayout           destroyPipeLayout = nullptr;
    PFN_vkCreateRenderPass                createRp = nullptr;
    PFN_vkDestroyRenderPass               destroyRp = nullptr;
    PFN_vkCreateGraphicsPipelines         createGfxPipes = nullptr;
    PFN_vkDestroyPipeline                 destroyPipe = nullptr;
    PFN_vkCreateDescriptorPool            createDescPool = nullptr;
    PFN_vkDestroyDescriptorPool           destroyDescPool = nullptr;
    PFN_vkAllocateDescriptorSets          allocDescSets = nullptr;
    PFN_vkUpdateDescriptorSets            updateDescSets = nullptr;
    PFN_vkCreateFramebuffer               createFb = nullptr;
    PFN_vkDestroyFramebuffer              destroyFb = nullptr;
    PFN_vkCreateImage                     createImage = nullptr;
    PFN_vkDestroyImage                    destroyImage = nullptr;
    PFN_vkGetImageMemoryRequirements      getImgMemReq = nullptr;
    PFN_vkAllocateMemory                  allocMem = nullptr;
    PFN_vkFreeMemory                      freeMem = nullptr;
    PFN_vkBindImageMemory                 bindImgMem = nullptr;
    PFN_vkCreateImageView                 createImgView = nullptr;
    PFN_vkDestroyImageView                destroyImgView = nullptr;
    PFN_vkCreateCommandPool               createCmdPool = nullptr;
    PFN_vkDestroyCommandPool              destroyCmdPool = nullptr;
    PFN_vkAllocateCommandBuffers          allocCmdBufs = nullptr;
    PFN_vkResetCommandBuffer              resetCmdBuf = nullptr;
    PFN_vkBeginCommandBuffer              beginCmdBuf = nullptr;
    PFN_vkEndCommandBuffer                endCmdBuf = nullptr;
    PFN_vkCmdPipelineBarrier              cmdBarrier = nullptr;
    PFN_vkCmdBlitImage                    cmdBlit = nullptr;
    PFN_vkCmdCopyImage                    cmdCopy = nullptr;
    PFN_vkCmdBeginRenderPass              cmdBeginRp = nullptr;
    PFN_vkCmdEndRenderPass                cmdEndRp = nullptr;
    PFN_vkCmdBindPipeline                 cmdBindPipe = nullptr;
    PFN_vkCmdBindDescriptorSets           cmdBindDesc = nullptr;
    PFN_vkCmdPushConstants                cmdPushConst = nullptr;
    PFN_vkCmdSetViewport                  cmdSetVp = nullptr;
    PFN_vkCmdSetScissor                   cmdSetScissor = nullptr;
    PFN_vkCmdDraw                         cmdDraw = nullptr;
    PFN_vkCreateFence                     createFence = nullptr;
    PFN_vkDestroyFence                    destroyFence = nullptr;
    PFN_vkWaitForFences                   waitFences = nullptr;
    PFN_vkResetFences                     resetFences = nullptr;
    PFN_vkCreateSemaphore                 createSem = nullptr;
    PFN_vkDestroySemaphore                destroySem = nullptr;
    PFN_vkQueueSubmit                     queueSubmit = nullptr;
    PFN_vkQueuePresentKHR                 queuePresent = nullptr;
    PFN_vkDeviceWaitIdle                  devWaitIdle = nullptr;

    bool load(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa) {
#define FFN(field, name) field = reinterpret_cast<decltype(field)>(gdpa(dev, #name))
        FFN(createShader,      vkCreateShaderModule);
        FFN(destroyShader,     vkDestroyShaderModule);
        FFN(createSampler,     vkCreateSampler);
        FFN(destroySampler,    vkDestroySampler);
        FFN(createDsl,         vkCreateDescriptorSetLayout);
        FFN(destroyDsl,        vkDestroyDescriptorSetLayout);
        FFN(createPipeLayout,  vkCreatePipelineLayout);
        FFN(destroyPipeLayout, vkDestroyPipelineLayout);
        FFN(createRp,          vkCreateRenderPass);
        FFN(destroyRp,         vkDestroyRenderPass);
        FFN(createGfxPipes,    vkCreateGraphicsPipelines);
        FFN(destroyPipe,       vkDestroyPipeline);
        FFN(createDescPool,    vkCreateDescriptorPool);
        FFN(destroyDescPool,   vkDestroyDescriptorPool);
        FFN(allocDescSets,     vkAllocateDescriptorSets);
        FFN(updateDescSets,    vkUpdateDescriptorSets);
        FFN(createFb,          vkCreateFramebuffer);
        FFN(destroyFb,         vkDestroyFramebuffer);
        FFN(createImage,       vkCreateImage);
        FFN(destroyImage,      vkDestroyImage);
        FFN(getImgMemReq,      vkGetImageMemoryRequirements);
        FFN(allocMem,          vkAllocateMemory);
        FFN(freeMem,           vkFreeMemory);
        FFN(bindImgMem,        vkBindImageMemory);
        FFN(createImgView,     vkCreateImageView);
        FFN(destroyImgView,    vkDestroyImageView);
        FFN(createCmdPool,     vkCreateCommandPool);
        FFN(destroyCmdPool,    vkDestroyCommandPool);
        FFN(allocCmdBufs,      vkAllocateCommandBuffers);
        FFN(resetCmdBuf,       vkResetCommandBuffer);
        FFN(beginCmdBuf,       vkBeginCommandBuffer);
        FFN(endCmdBuf,         vkEndCommandBuffer);
        FFN(cmdBarrier,        vkCmdPipelineBarrier);
        FFN(cmdBlit,           vkCmdBlitImage);
        FFN(cmdCopy,           vkCmdCopyImage);
        FFN(cmdBeginRp,        vkCmdBeginRenderPass);
        FFN(cmdEndRp,          vkCmdEndRenderPass);
        FFN(cmdBindPipe,       vkCmdBindPipeline);
        FFN(cmdBindDesc,       vkCmdBindDescriptorSets);
        FFN(cmdPushConst,      vkCmdPushConstants);
        FFN(cmdSetVp,          vkCmdSetViewport);
        FFN(cmdSetScissor,     vkCmdSetScissor);
        FFN(cmdDraw,           vkCmdDraw);
        FFN(createFence,       vkCreateFence);
        FFN(destroyFence,      vkDestroyFence);
        FFN(waitFences,        vkWaitForFences);
        FFN(resetFences,       vkResetFences);
        FFN(createSem,         vkCreateSemaphore);
        FFN(destroySem,        vkDestroySemaphore);
        FFN(queueSubmit,       vkQueueSubmit);
        FFN(queuePresent,      vkQueuePresentKHR);
        FFN(devWaitIdle,       vkDeviceWaitIdle);
#undef FFN
        return createShader && createSampler && createDsl && createPipeLayout && createRp &&
               createGfxPipes && createDescPool && allocDescSets && updateDescSets && createFb &&
               createImage && getImgMemReq && allocMem && bindImgMem && createImgView &&
               createCmdPool && allocCmdBufs && cmdBarrier && cmdBlit && cmdCopy &&
               cmdBeginRp && cmdEndRp && cmdBindPipe && cmdBindDesc && cmdPushConst &&
               cmdSetVp && cmdSetScissor && cmdDraw && createFence && createSem &&
               queueSubmit && queuePresent;
    }
};

struct WorkImage {
    VkImage        image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView    view = VK_NULL_HANDLE;
    VkFramebuffer  fb = VK_NULL_HANDLE;
    uint32_t       w = 0, h = 0;
};

constexpr size_t kStandaloneSlots = 4;
struct StandaloneSlot {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence         fence = VK_NULL_HANDLE;
    VkSemaphore     doneSem = VK_NULL_HANDLE;
    bool            submitted = false;
};

constexpr size_t kDescRingSize = 32;

struct FsrState {
    std::mutex mtx;
    bool       ready = false;
    bool       failed = false;

    VkDevice         dev = VK_NULL_HANDLE;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    VkFormat         format = VK_FORMAT_UNDEFINED;
    uint32_t         swapW = 0, swapH = 0;
    uint32_t         swapCount = 0;
    uint64_t         swapchain = 0;
    FsrDevFns        fn{};

    VkSampler             sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout      pipeLayout = VK_NULL_HANDLE;
    VkRenderPass          rpPresent = VK_NULL_HANDLE; /* finalLayout = PRESENT_SRC_KHR */
    VkRenderPass          rpMid = VK_NULL_HANDLE;     /* finalLayout = SHADER_READ_ONLY_OPTIMAL */
    VkPipeline            pipeEasuMid = VK_NULL_HANDLE;
    VkPipeline            pipeEasuPresent = VK_NULL_HANDLE;
    VkPipeline            pipeRcasPresent = VK_NULL_HANDLE;

    VkDescriptorPool             descPool = VK_NULL_HANDLE;
    VkDescriptorSet              descRing[kDescRingSize]{};
    size_t                       descCursor = 0;
    std::vector<VkFramebuffer>   swapFbs;

    WorkImage midImg{};        /* swapW x swapH intermediate (EASU -> RCAS) */
    WorkImage standaloneSrc{}; /* input copy for LSFG-Off standalone FSR */

    VkCommandPool  cmdPool = VK_NULL_HANDLE;
    StandaloneSlot slots[kStandaloneSlots]{};
    size_t         slotCursor = 0;
};

FsrState F;

uint32_t find_mem_type(VkInstance inst, VkPhysicalDevice pd, PFN_vkGetInstanceProcAddr gipa, uint32_t bits) {
    auto getMemProps = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        gipa(inst, "vkGetPhysicalDeviceMemoryProperties"));
    if (!getMemProps) return UINT32_MAX;
    VkPhysicalDeviceMemoryProperties mp{};
    getMemProps(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            return i;
    }
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if (bits & (1u << i)) return i;
    }
    return UINT32_MAX;
}

void destroy_work_image(WorkImage &wi) {
    if (F.dev != VK_NULL_HANDLE) {
        if (wi.fb && F.fn.destroyFb)         F.fn.destroyFb(F.dev, wi.fb, nullptr);
        if (wi.view && F.fn.destroyImgView)  F.fn.destroyImgView(F.dev, wi.view, nullptr);
        if (wi.image && F.fn.destroyImage)   F.fn.destroyImage(F.dev, wi.image, nullptr);
        if (wi.memory && F.fn.freeMem)       F.fn.freeMem(F.dev, wi.memory, nullptr);
    }
    wi = WorkImage{};
}

bool create_work_image(const FF13LsfgPresentArgs *args, WorkImage &wi, uint32_t w, uint32_t h,
                       VkFormat fmt, VkRenderPass rpForFb) {
    destroy_work_image(wi);
    VkImageCreateInfo ici{};
    ici.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType     = VK_IMAGE_TYPE_2D;
    ici.format        = fmt;
    ici.extent        = { w, h, 1 };
    ici.mipLevels     = 1;
    ici.arrayLayers   = 1;
    ici.samples       = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ici.usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                        (rpForFb ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0u);
    ici.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (F.fn.createImage(F.dev, &ici, nullptr, &wi.image) != VK_SUCCESS) return false;

    VkMemoryRequirements mr{};
    F.fn.getImgMemReq(F.dev, wi.image, &mr);
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(args->fnGetInstProcAddr);
    uint32_t mt = find_mem_type(reinterpret_cast<VkInstance>(args->instance),
                                reinterpret_cast<VkPhysicalDevice>(args->physicalDevice),
                                gipa, mr.memoryTypeBits);
    if (mt == UINT32_MAX) { destroy_work_image(wi); return false; }

    VkMemoryAllocateInfo mai{};
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = mr.size;
    mai.memoryTypeIndex = mt;
    if (F.fn.allocMem(F.dev, &mai, nullptr, &wi.memory) != VK_SUCCESS) { destroy_work_image(wi); return false; }
    if (F.fn.bindImgMem(F.dev, wi.image, wi.memory, 0) != VK_SUCCESS) { destroy_work_image(wi); return false; }

    VkImageViewCreateInfo ivci{};
    ivci.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image            = wi.image;
    ivci.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format           = fmt;
    ivci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    if (F.fn.createImgView(F.dev, &ivci, nullptr, &wi.view) != VK_SUCCESS) { destroy_work_image(wi); return false; }

    if (rpForFb != VK_NULL_HANDLE) {
        VkFramebufferCreateInfo fbci{};
        fbci.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbci.renderPass      = rpForFb;
        fbci.attachmentCount = 1;
        fbci.pAttachments    = &wi.view;
        fbci.width           = w;
        fbci.height          = h;
        fbci.layers          = 1;
        if (F.fn.createFb(F.dev, &fbci, nullptr, &wi.fb) != VK_SUCCESS) { destroy_work_image(wi); return false; }
    }
    wi.w = w;
    wi.h = h;
    return true;
}

void teardown_locked() {
    if (F.dev != VK_NULL_HANDLE) {
        if (F.fn.devWaitIdle) F.fn.devWaitIdle(F.dev);
        destroy_work_image(F.midImg);
        destroy_work_image(F.standaloneSrc);
        for (VkFramebuffer fb : F.swapFbs) {
            if (fb && F.fn.destroyFb) F.fn.destroyFb(F.dev, fb, nullptr);
        }
        F.swapFbs.clear();
        for (auto &sl : F.slots) {
            if (sl.fence && F.fn.destroyFence) F.fn.destroyFence(F.dev, sl.fence, nullptr);
            if (sl.doneSem && F.fn.destroySem) F.fn.destroySem(F.dev, sl.doneSem, nullptr);
            sl = StandaloneSlot{};
        }
        if (F.cmdPool && F.fn.destroyCmdPool)      F.fn.destroyCmdPool(F.dev, F.cmdPool, nullptr);
        if (F.descPool && F.fn.destroyDescPool)    F.fn.destroyDescPool(F.dev, F.descPool, nullptr);
        if (F.pipeEasuMid && F.fn.destroyPipe)     F.fn.destroyPipe(F.dev, F.pipeEasuMid, nullptr);
        if (F.pipeEasuPresent && F.fn.destroyPipe) F.fn.destroyPipe(F.dev, F.pipeEasuPresent, nullptr);
        if (F.pipeRcasPresent && F.fn.destroyPipe) F.fn.destroyPipe(F.dev, F.pipeRcasPresent, nullptr);
        if (F.rpPresent && F.fn.destroyRp)         F.fn.destroyRp(F.dev, F.rpPresent, nullptr);
        if (F.rpMid && F.fn.destroyRp)             F.fn.destroyRp(F.dev, F.rpMid, nullptr);
        if (F.pipeLayout && F.fn.destroyPipeLayout)F.fn.destroyPipeLayout(F.dev, F.pipeLayout, nullptr);
        if (F.dsl && F.fn.destroyDsl)              F.fn.destroyDsl(F.dev, F.dsl, nullptr);
        if (F.sampler && F.fn.destroySampler)      F.fn.destroySampler(F.dev, F.sampler, nullptr);
    }
    F.ready = false;
    F.failed = false;
    F.dev = VK_NULL_HANDLE;
    F.pd = VK_NULL_HANDLE;
    F.format = VK_FORMAT_UNDEFINED;
    F.swapW = F.swapH = F.swapCount = 0;
    F.swapchain = 0;
    F.sampler = VK_NULL_HANDLE;
    F.dsl = VK_NULL_HANDLE;
    F.pipeLayout = VK_NULL_HANDLE;
    F.rpPresent = VK_NULL_HANDLE;
    F.rpMid = VK_NULL_HANDLE;
    F.pipeEasuMid = VK_NULL_HANDLE;
    F.pipeEasuPresent = VK_NULL_HANDLE;
    F.pipeRcasPresent = VK_NULL_HANDLE;
    F.descPool = VK_NULL_HANDLE;
    F.cmdPool = VK_NULL_HANDLE;
    F.descCursor = 0;
    F.slotCursor = 0;
    std::memset(F.descRing, 0, sizeof(F.descRing));
}

VkRenderPass create_rp(VkFormat fmt, VkImageLayout finalLayout) {
    VkAttachmentDescription att{};
    att.format         = fmt;
    att.samples        = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp         = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout    = finalLayout;

    VkAttachmentReference cref{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp{};
    sp.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1;
    sp.pColorAttachments    = &cref;

    VkSubpassDependency dep{};
    dep.srcSubpass    = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass    = 0;
    dep.srcStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo rpci{};
    rpci.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1;
    rpci.pAttachments    = &att;
    rpci.subpassCount    = 1;
    rpci.pSubpasses      = &sp;
    rpci.dependencyCount = 1;
    rpci.pDependencies   = &dep;

    VkRenderPass rp = VK_NULL_HANDLE;
    if (F.fn.createRp(F.dev, &rpci, nullptr, &rp) != VK_SUCCESS) return VK_NULL_HANDLE;
    return rp;
}

VkPipeline create_fsr_pipeline(VkShaderModule vert, VkShaderModule frag, VkRenderPass rp) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName  = "main";
    stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName  = "main";

    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount  = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode    = VK_CULL_MODE_NONE;
    rs.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth   = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments    = &cba;

    VkDynamicState dynStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates    = dynStates;

    VkGraphicsPipelineCreateInfo pci{};
    pci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pci.stageCount          = 2;
    pci.pStages             = stages;
    pci.pVertexInputState   = &vi;
    pci.pInputAssemblyState = &ia;
    pci.pViewportState      = &vp;
    pci.pRasterizationState = &rs;
    pci.pMultisampleState   = &ms;
    pci.pColorBlendState    = &cb;
    pci.pDynamicState       = &dyn;
    pci.layout              = F.pipeLayout;
    pci.renderPass          = rp;
    pci.subpass             = 0;

    VkPipeline pipe = VK_NULL_HANDLE;
    if (F.fn.createGfxPipes(F.dev, VK_NULL_HANDLE, 1, &pci, nullptr, &pipe) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return pipe;
}

bool ensure_init_locked(const FF13LsfgPresentArgs *args) {
    VkDevice dev = reinterpret_cast<VkDevice>(args->device);
    VkFormat fmt = static_cast<VkFormat>(args->vkFormat);
    if (F.ready && F.dev == dev && F.swapchain == args->swapchain &&
        F.swapW == args->width && F.swapH == args->height && F.format == fmt &&
        F.swapCount == args->swapImageCount) {
        return true;
    }
    if (F.failed && F.dev == dev && F.swapchain == args->swapchain) return false;
    teardown_locked();

    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(args->fnGetDevProcAddr);
    if (!dev || !gdpa || !args->swapImageViews || args->swapImageCount == 0 ||
        args->width < 64 || args->height < 64) {
        F.failed = true;
        return false;
    }
    if (!F.fn.load(dev, gdpa)) {
        FSR_LOGW("FSR unavailable: missing Vulkan device functions");
        F.failed = true;
        return false;
    }
    F.dev       = dev;
    F.pd        = reinterpret_cast<VkPhysicalDevice>(args->physicalDevice);
    F.format    = fmt;
    F.swapW     = args->width;
    F.swapH     = args->height;
    F.swapCount = args->swapImageCount;
    F.swapchain = args->swapchain;

    VkSamplerCreateInfo sci{};
    sci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter    = VK_FILTER_LINEAR;
    sci.minFilter    = VK_FILTER_LINEAR;
    sci.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (F.fn.createSampler(dev, &sci, nullptr, &F.sampler) != VK_SUCCESS) goto fail;

    {
        VkDescriptorSetLayoutBinding b{};
        b.binding         = 0;
        b.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b.descriptorCount = 1;
        b.stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo dlci{};
        dlci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dlci.bindingCount = 1;
        dlci.pBindings    = &b;
        if (F.fn.createDsl(dev, &dlci, nullptr, &F.dsl) != VK_SUCCESS) goto fail;
    }

    {
        VkPushConstantRange pcr{};
        pcr.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        pcr.offset     = 0;
        pcr.size       = sizeof(FsrPushConsts);
        VkPipelineLayoutCreateInfo plci{};
        plci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plci.setLayoutCount         = 1;
        plci.pSetLayouts            = &F.dsl;
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges    = &pcr;
        if (F.fn.createPipeLayout(dev, &plci, nullptr, &F.pipeLayout) != VK_SUCCESS) goto fail;
    }

    F.rpPresent = create_rp(fmt, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    F.rpMid     = create_rp(fmt, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (!F.rpPresent || !F.rpMid) goto fail;

    {
        VkShaderModule vs = VK_NULL_HANDLE, fsEasu = VK_NULL_HANDLE, fsRcas = VK_NULL_HANDLE;
        VkShaderModuleCreateInfo sm{};
        sm.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;

        sm.codeSize = sizeof(kFsrFullscreenVertSpv);
        sm.pCode    = kFsrFullscreenVertSpv;
        if (F.fn.createShader(dev, &sm, nullptr, &vs) != VK_SUCCESS) goto fail;

        sm.codeSize = sizeof(kFsrEasuFragSpv);
        sm.pCode    = kFsrEasuFragSpv;
        if (F.fn.createShader(dev, &sm, nullptr, &fsEasu) != VK_SUCCESS) {
            F.fn.destroyShader(dev, vs, nullptr);
            goto fail;
        }

        sm.codeSize = sizeof(kFsrRcasFragSpv);
        sm.pCode    = kFsrRcasFragSpv;
        if (F.fn.createShader(dev, &sm, nullptr, &fsRcas) != VK_SUCCESS) {
            F.fn.destroyShader(dev, vs, nullptr);
            F.fn.destroyShader(dev, fsEasu, nullptr);
            goto fail;
        }

        F.pipeEasuMid     = create_fsr_pipeline(vs, fsEasu, F.rpMid);
        F.pipeEasuPresent = create_fsr_pipeline(vs, fsEasu, F.rpPresent);
        F.pipeRcasPresent = create_fsr_pipeline(vs, fsRcas, F.rpPresent);

        F.fn.destroyShader(dev, vs, nullptr);
        F.fn.destroyShader(dev, fsEasu, nullptr);
        F.fn.destroyShader(dev, fsRcas, nullptr);
        if (!F.pipeEasuMid || !F.pipeEasuPresent || !F.pipeRcasPresent) goto fail;
    }

    {
        VkDescriptorPoolSize ps{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, (uint32_t)kDescRingSize };
        VkDescriptorPoolCreateInfo dpci{};
        dpci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpci.maxSets       = (uint32_t)kDescRingSize;
        dpci.poolSizeCount = 1;
        dpci.pPoolSizes    = &ps;
        if (F.fn.createDescPool(dev, &dpci, nullptr, &F.descPool) != VK_SUCCESS) goto fail;

        VkDescriptorSetLayout layouts[kDescRingSize];
        for (size_t i = 0; i < kDescRingSize; ++i) layouts[i] = F.dsl;
        VkDescriptorSetAllocateInfo dsai{};
        dsai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dsai.descriptorPool     = F.descPool;
        dsai.descriptorSetCount = (uint32_t)kDescRingSize;
        dsai.pSetLayouts        = layouts;
        if (F.fn.allocDescSets(dev, &dsai, F.descRing) != VK_SUCCESS) goto fail;
    }

    F.swapFbs.resize(args->swapImageCount, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < args->swapImageCount; ++i) {
        VkImageView iv = reinterpret_cast<VkImageView>(args->swapImageViews[i]);
        VkFramebufferCreateInfo fbci{};
        fbci.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbci.renderPass      = F.rpPresent;
        fbci.attachmentCount = 1;
        fbci.pAttachments    = &iv;
        fbci.width           = args->width;
        fbci.height          = args->height;
        fbci.layers          = 1;
        if (F.fn.createFb(dev, &fbci, nullptr, &F.swapFbs[i]) != VK_SUCCESS) goto fail;
    }

    {
        VkCommandPoolCreateInfo cpci{};
        cpci.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpci.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = args->queueFamily;
        if (F.fn.createCmdPool(dev, &cpci, nullptr, &F.cmdPool) != VK_SUCCESS) goto fail;

        VkCommandBuffer cbs[kStandaloneSlots]{};
        VkCommandBufferAllocateInfo cbai{};
        cbai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool        = F.cmdPool;
        cbai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = (uint32_t)kStandaloneSlots;
        if (F.fn.allocCmdBufs(dev, &cbai, cbs) != VK_SUCCESS) goto fail;

        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        VkSemaphoreCreateInfo semci{};
        semci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        for (size_t i = 0; i < kStandaloneSlots; ++i) {
            F.slots[i].cmd = cbs[i];
            if (F.fn.createFence(dev, &fci, nullptr, &F.slots[i].fence) != VK_SUCCESS ||
                F.fn.createSem(dev, &semci, nullptr, &F.slots[i].doneSem) != VK_SUCCESS) goto fail;
        }
    }

    F.ready = true;
    FSR_LOGI("FSR 1.0 pipelines ready (swap=%ux%u fmt=%u imgs=%u)",
             args->width, args->height, (unsigned)fmt, args->swapImageCount);
    return true;

fail:
    FSR_LOGW("FSR 1.0 init failed; falling back to linear blit");
    teardown_locked();
    F.dev = dev;
    F.swapchain = args->swapchain;
    F.failed = true;
    return false;
}

VkDescriptorSet bind_view_locked(VkImageView view) {
    VkDescriptorSet ds = F.descRing[F.descCursor];
    F.descCursor = (F.descCursor + 1u) % kDescRingSize;

    VkDescriptorImageInfo dii{};
    dii.sampler     = F.sampler;
    dii.imageView   = view;
    dii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet w{};
    w.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet          = ds;
    w.dstBinding      = 0;
    w.descriptorCount = 1;
    w.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo      = &dii;
    F.fn.updateDescSets(F.dev, 1, &w, 0, nullptr);
    return ds;
}

void draw_pass_locked(VkCommandBuffer cmd, VkRenderPass rp, VkFramebuffer fb, VkPipeline pipe,
                      VkDescriptorSet ds, uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH,
                      float sharpness) {
    VkRenderPassBeginInfo rpbi{};
    rpbi.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass      = rp;
    rpbi.framebuffer     = fb;
    rpbi.renderArea      = { { 0, 0 }, { dstW, dstH } };
    F.fn.cmdBeginRp(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp{ 0.0f, 0.0f, (float)dstW, (float)dstH, 0.0f, 1.0f };
    VkRect2D   sc{ { 0, 0 }, { dstW, dstH } };
    F.fn.cmdSetVp(cmd, 0, 1, &vp);
    F.fn.cmdSetScissor(cmd, 0, 1, &sc);
    F.fn.cmdBindPipe(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    F.fn.cmdBindDesc(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, F.pipeLayout, 0, 1, &ds, 0, nullptr);

    FsrPushConsts pc{};
    pc.con0[0] = (float)srcW;
    pc.con0[1] = (float)srcH;
    pc.con0[2] = 1.0f / (float)srcW;
    pc.con0[3] = 1.0f / (float)srcH;
    pc.con1[0] = sharpness;
    F.fn.cmdPushConst(cmd, F.pipeLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
    F.fn.cmdDraw(cmd, 3, 1, 0, 0);
    F.fn.cmdEndRp(cmd);
}

} // namespace

namespace ff13fsr {

bool record_upscale_to_swap(
    const FF13LsfgPresentArgs *args,
    VkCommandBuffer cmd,
    VkImageView srcView,
    uint32_t srcW,
    uint32_t srcH,
    uint32_t swapIdx) {
    int mode = g_fsr_mode.load(std::memory_order_relaxed);
    if (mode <= 0 || !args || !srcView || swapIdx >= args->swapImageCount) return false;

    std::lock_guard<std::mutex> lk(F.mtx);
    if (!ensure_init_locked(args)) return false;

    float sharp = std::clamp(g_fsr_sharpness.load(std::memory_order_relaxed), 0, 100) / 100.0f;
    bool needEasu = (mode >= 2) && (srcW < F.swapW || srcH < F.swapH);

    /* On mobile TBDR GPUs (Adreno 618 / Mali), running 12-tap EASU at full 1920x1080 into an
     * intermediate RT and then RCAS at 1920x1080 costs ~15 ms/frame. Cap EASU intermediate
     * height to 720p (when srcH < 720 && swapH > 720) so EASU shades -56% fewer pixels/bandwidth
     * and RCAS sharpens + hardware-upscales 720p -> swapchain directly in 1 pass. */
    uint32_t midW = F.swapW, midH = F.swapH;
    if (srcH < 720u && F.swapH > 720u) {
        midH = 720u;
        midW = std::max(64u, (uint32_t)(((uint64_t)F.swapW * midH + F.swapH / 2u) / F.swapH));
        midW = (midW + 1u) & ~1u;
    }

    if (needEasu && sharp > 0.01f) {
        if (F.midImg.image == VK_NULL_HANDLE || F.midImg.w != midW || F.midImg.h != midH) {
            if (!create_work_image(args, F.midImg, midW, midH, F.format, F.rpMid)) return false;
        }
        VkDescriptorSet ds1 = bind_view_locked(srcView);
        draw_pass_locked(cmd, F.rpMid, F.midImg.fb, F.pipeEasuMid, ds1, srcW, srcH, midW, midH, 0.0f);

        VkDescriptorSet ds2 = bind_view_locked(F.midImg.view);
        draw_pass_locked(cmd, F.rpPresent, F.swapFbs[swapIdx], F.pipeRcasPresent, ds2,
                         midW, midH, F.swapW, F.swapH, sharp);
    } else if (needEasu) {
        VkDescriptorSet ds1 = bind_view_locked(srcView);
        draw_pass_locked(cmd, F.rpPresent, F.swapFbs[swapIdx], F.pipeEasuPresent, ds1,
                         srcW, srcH, F.swapW, F.swapH, 0.0f);
    } else {
        VkDescriptorSet ds1 = bind_view_locked(srcView);
        draw_pass_locked(cmd, F.rpPresent, F.swapFbs[swapIdx], F.pipeRcasPresent, ds1,
                         srcW, srcH, F.swapW, F.swapH, sharp);
    }
    return true;
}

int present_standalone(const FF13LsfgPresentArgs *args) {
    int mode = g_fsr_mode.load(std::memory_order_relaxed);
    if (mode <= 0 || !args || args->curImageIndex >= args->swapImageCount) return 0;
    if ((args->swapImageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == 0) return 0;

    std::lock_guard<std::mutex> lk(F.mtx);
    if (!ensure_init_locked(args)) return 0;

    /* Determine source resolution for EASU vs RCAS */
    uint32_t srcW = F.swapW, srcH = F.swapH;
    if (mode >= 2) {
        const char *ew = std::getenv("FF13_WIDTH");
        const char *eh = std::getenv("FF13_HEIGHT");
        if (ew && eh) {
            int gw = std::atoi(ew), gh = std::atoi(eh);
            if (gw >= 320 && gh >= 180 && (uint32_t)gw < F.swapW && (uint32_t)gh < F.swapH) {
                srcW = (uint32_t)gw;
                srcH = (uint32_t)gh;
            }
        }
    }

    if (F.standaloneSrc.image == VK_NULL_HANDLE || F.standaloneSrc.w != srcW || F.standaloneSrc.h != srcH) {
        if (!create_work_image(args, F.standaloneSrc, srcW, srcH, F.format, VK_NULL_HANDLE)) return 0;
    }

    StandaloneSlot &sl = F.slots[F.slotCursor];
    F.slotCursor = (F.slotCursor + 1u) % kStandaloneSlots;
    if (sl.submitted) {
        F.fn.waitFences(F.dev, 1, &sl.fence, VK_TRUE, 2000000000ull);
        sl.submitted = false;
    }

    F.fn.resetCmdBuf(sl.cmd, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (F.fn.beginCmdBuf(sl.cmd, &bi) != VK_SUCCESS) return 0;

    VkImage swapImg = reinterpret_cast<VkImage>(args->swapImages[args->curImageIndex]);

    VkImageMemoryBarrier pre[2]{};
    pre[0].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    pre[0].srcAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    pre[0].dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
    pre[0].oldLayout           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    pre[0].newLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    pre[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[0].image               = swapImg;
    pre[0].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

    pre[1].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    pre[1].srcAccessMask       = 0;
    pre[1].dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
    pre[1].oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
    pre[1].newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    pre[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[1].image               = F.standaloneSrc.image;
    pre[1].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

    F.fn.cmdBarrier(sl.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    0, 0, nullptr, 0, nullptr, 2, pre);

    if (srcW == F.swapW && srcH == F.swapH) {
        VkImageCopy cp{};
        cp.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        cp.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        cp.extent         = { srcW, srcH, 1 };
        F.fn.cmdCopy(sl.cmd, swapImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     F.standaloneSrc.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    } else {
        VkImageBlit bl{};
        bl.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        bl.srcOffsets[1]  = { (int32_t)F.swapW, (int32_t)F.swapH, 1 };
        bl.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        bl.dstOffsets[1]  = { (int32_t)srcW, (int32_t)srcH, 1 };
        F.fn.cmdBlit(sl.cmd, swapImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     F.standaloneSrc.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_LINEAR);
    }

    VkImageMemoryBarrier toSample{};
    toSample.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toSample.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
    toSample.dstAccessMask       = VK_ACCESS_SHADER_READ_BIT;
    toSample.oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toSample.newLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    toSample.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toSample.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toSample.image               = F.standaloneSrc.image;
    toSample.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    F.fn.cmdBarrier(sl.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                    0, 0, nullptr, 0, nullptr, 1, &toSample);

    float sharp = std::clamp(g_fsr_sharpness.load(std::memory_order_relaxed), 0, 100) / 100.0f;
    bool needEasu = (mode >= 2) && (srcW < F.swapW || srcH < F.swapH);

    uint32_t midW = F.swapW, midH = F.swapH;
    if (srcH < 720u && F.swapH > 720u) {
        midH = 720u;
        midW = std::max(64u, (uint32_t)(((uint64_t)F.swapW * midH + F.swapH / 2u) / F.swapH));
        midW = (midW + 1u) & ~1u;
    }

    if (needEasu && sharp > 0.01f) {
        if (F.midImg.image == VK_NULL_HANDLE || F.midImg.w != midW || F.midImg.h != midH) {
            if (!create_work_image(args, F.midImg, midW, midH, F.format, F.rpMid)) return 0;
        }
        VkDescriptorSet ds1 = bind_view_locked(F.standaloneSrc.view);
        draw_pass_locked(sl.cmd, F.rpMid, F.midImg.fb, F.pipeEasuMid, ds1, srcW, srcH, midW, midH, 0.0f);
        VkDescriptorSet ds2 = bind_view_locked(F.midImg.view);
        draw_pass_locked(sl.cmd, F.rpPresent, F.swapFbs[args->curImageIndex], F.pipeRcasPresent, ds2,
                         midW, midH, F.swapW, F.swapH, sharp);
    } else if (needEasu) {
        VkDescriptorSet ds1 = bind_view_locked(F.standaloneSrc.view);
        draw_pass_locked(sl.cmd, F.rpPresent, F.swapFbs[args->curImageIndex], F.pipeEasuPresent, ds1,
                         srcW, srcH, F.swapW, F.swapH, 0.0f);
    } else {
        VkDescriptorSet ds1 = bind_view_locked(F.standaloneSrc.view);
        draw_pass_locked(sl.cmd, F.rpPresent, F.swapFbs[args->curImageIndex], F.pipeRcasPresent, ds1,
                         srcW, srcH, F.swapW, F.swapH, sharp);
    }

    if (F.fn.endCmdBuf(sl.cmd) != VK_SUCCESS) return 0;

    F.fn.resetFences(F.dev, 1, &sl.fence);
    VkSemaphore waitSem = reinterpret_cast<VkSemaphore>(args->waitPresentSem);
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{};
    si.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount   = waitSem != VK_NULL_HANDLE ? 1u : 0u;
    si.pWaitSemaphores      = waitSem != VK_NULL_HANDLE ? &waitSem : nullptr;
    si.pWaitDstStageMask    = waitSem != VK_NULL_HANDLE ? &waitStage : nullptr;
    si.commandBufferCount   = 1;
    si.pCommandBuffers      = &sl.cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores    = &sl.doneSem;

    VkQueue queue = reinterpret_cast<VkQueue>(args->queue);
    VkResult sr = F.fn.queueSubmit(queue, 1, &si, sl.fence);
    if (sr != VK_SUCCESS) return -1;
    sl.submitted = true;

    VkSwapchainKHR sc = reinterpret_cast<VkSwapchainKHR>(args->swapchain);
    uint32_t idx = args->curImageIndex;
    VkPresentInfoKHR pi{};
    pi.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores    = &sl.doneSem;
    pi.swapchainCount     = 1;
    pi.pSwapchains        = &sc;
    pi.pImageIndices      = &idx;
    VkResult pr = F.fn.queuePresent(queue, &pi);
    return (pr == VK_SUCCESS || pr == VK_SUBOPTIMAL_KHR) ? 1 : -1;
}

void on_swapchain_destroy() {
    std::lock_guard<std::mutex> lk(F.mtx);
    teardown_locked();
}

} // namespace ff13fsr

extern "C" {

void ff13_fsr_init_from_env(void) {
    const char *m = std::getenv("FF13_FSR_MODE");
    const char *s = std::getenv("FF13_FSR_SHARPNESS");
    if (m && *m) g_fsr_mode.store(std::clamp(std::atoi(m), 0, 2), std::memory_order_relaxed);
    if (s && *s) g_fsr_sharpness.store(std::clamp(std::atoi(s), 0, 100), std::memory_order_relaxed);
    FSR_LOGI("FSR config from env: mode=%d sharpness=%d%%",
             g_fsr_mode.load(std::memory_order_relaxed),
             g_fsr_sharpness.load(std::memory_order_relaxed));
}

void ff13_fsr_set_config(int mode, int sharpness_pct) {
    g_fsr_mode.store(std::clamp(mode, 0, 2), std::memory_order_relaxed);
    g_fsr_sharpness.store(std::clamp(sharpness_pct, 0, 100), std::memory_order_relaxed);
}

int ff13_fsr_get_mode(void) {
    return g_fsr_mode.load(std::memory_order_relaxed);
}

} // extern "C"

#else

extern "C" {
void ff13_fsr_init_from_env(void) {}
void ff13_fsr_set_config(int, int) {}
int  ff13_fsr_get_mode(void) { return 0; }
}

#endif
