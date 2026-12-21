/* Out-of-tree VK_EXT_graphics_pipeline_library (GPL) 4-part fast-linking cache
 * for DXVK 1.9.2b on Android ARM64 (refs/Skyrim_Android stays strictly read-only).
 */
#pragma once

#include "dxvk_graphics.h"
#include "dxvk_pipelayout.h"
#include "dxvk_renderpass.h"
#include "dxvk_shader.h"

/* DXVK 1.9.2b bundles Vulkan 1.2 headers which include VK_KHR_pipeline_library
 * but predate VK_EXT_graphics_pipeline_library. Provide exact Khronos ABI
 * definitions (verified verbatim against Android NDK r28c vulkan_core.h). */
#ifndef VK_EXT_graphics_pipeline_library
#define VK_EXT_graphics_pipeline_library 1
#define VK_EXT_GRAPHICS_PIPELINE_LIBRARY_SPEC_VERSION 1
#define VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME "VK_EXT_graphics_pipeline_library"

static constexpr VkStructureType VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT =
    static_cast<VkStructureType>(1000320000);
static constexpr VkStructureType VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT =
    static_cast<VkStructureType>(1000320001);
static constexpr VkStructureType VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT =
    static_cast<VkStructureType>(1000320002);

typedef enum VkGraphicsPipelineLibraryFlagBitsEXT {
    VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT    = 0x00000001,
    VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT = 0x00000002,
    VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT           = 0x00000004,
    VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT = 0x00000008,
    VK_GRAPHICS_PIPELINE_LIBRARY_FLAG_BITS_MAX_ENUM_EXT            = 0x7FFFFFFF
} VkGraphicsPipelineLibraryFlagBitsEXT;
typedef VkFlags VkGraphicsPipelineLibraryFlagsEXT;

typedef struct VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT {
    VkStructureType sType;
    void*           pNext;
    VkBool32        graphicsPipelineLibrary;
} VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT;

typedef struct VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT {
    VkStructureType sType;
    void*           pNext;
    VkBool32        graphicsPipelineLibraryFastLinking;
    VkBool32        graphicsPipelineLibraryIndependentInterpolationDecoration;
} VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT;

typedef struct VkGraphicsPipelineLibraryCreateInfoEXT {
    VkStructureType                   sType;
    const void*                       pNext;
    VkGraphicsPipelineLibraryFlagsEXT flags;
} VkGraphicsPipelineLibraryCreateInfoEXT;
#endif

namespace dxvk {

  extern bool g_dxvkHasGpl;
  extern bool g_dxvkHasGplFastLink;

  /* Returns true when this (VS, FS) pair is eligible for GPL 4-library fast linking. */
  bool gplIsEligiblePipeline(
    const DxvkGraphicsPipelineShaders&   shaders,
    const DxvkGraphicsPipelineFlags&     flags,
    const DxvkGraphicsPipelineStateInfo& state);

  /* Returns true when the exact fragment shader GPL library variant (matching renderPass,
   * depth/stencil, sampleCount, spec constants & layout signature) is already resident in RAM,
   * guaranteeing a sub-millisecond fast-link with zero synchronous shader/library compilation. */
  bool gplHasExactFragmentLibrary(
          VkDevice                       device,
    const Rc<DxvkPipelineLayout>&        layout,
    const DxvkGraphicsPipelineShaders&   shaders,
    const DxvkGraphicsPipelineStateInfo& state,
    const DxvkRenderPass*                renderPass,
          uint32_t                       fsOutMask,
          bool                           sampleShadingEnable);

  /* Returns true when the fragment shader already has at least one compiled GPL library
   * handle resident in memory for this device. */
  bool gplHasCachedFragmentShader(
          VkDevice                       device,
    const DxvkShaderKey&                 fsKey);

  /* Link a complete VkPipeline from 4 cached GPL sub-libraries
   * (VI + PreRaster + FragmentShader + FragmentOutput).
   * Returns VK_NULL_HANDLE on any error so caller can fall back to monolithic creation. */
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
          bool                           vertexDivisorFeature);

  /* Destroy all cached GPL sub-libraries owned by this VkDevice before vkDestroyDevice. */
  void gplCacheShutdown(
    const Rc<vk::DeviceFn>&              vkd);

  /* Compute a stable 64-bit signature for a DxvkPipelineLayout's binding & push-constant layout. */
  uint64_t gplComputeLayoutSignature(
    const DxvkPipelineLayout*            layout);

} // namespace dxvk
