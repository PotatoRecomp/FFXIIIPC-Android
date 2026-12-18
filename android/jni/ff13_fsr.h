#pragma once

#include "ff13_lsfg.h"

#ifdef __ANDROID__
#include <vulkan/vulkan.h>

namespace ff13fsr {

/* Record FSR 1.0 (RCAS or EASU+RCAS) from a sampled VkImageView into swapchain image `swapIdx`.
 * Expects `srcImage` to be in `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL` and leaves `swapImg`
 * in `VK_IMAGE_LAYOUT_PRESENT_SRC_KHR`. Returns true on success (false -> fallback to linear blit).
 */
bool record_upscale_to_swap(
    const FF13LsfgPresentArgs *args,
    VkCommandBuffer cmd,
    VkImageView srcView,
    uint32_t srcW,
    uint32_t srcH,
    uint32_t swapIdx);

/* Standalone FSR post-process on current swapchain image when LSFG is inactive or bypassed.
 * Returns: 1 = handled & presented, 0 = FSR off/unavailable (caller should standard-present), -1 = error.
 */
int present_standalone(const FF13LsfgPresentArgs *args);

void on_swapchain_destroy();

} // namespace ff13fsr
#endif
