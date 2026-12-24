#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

__attribute__((visibility("default"))) void  ff13_lsfg_init_from_env(const char *cache_dir);
__attribute__((visibility("default"))) void  ff13_lsfg_set_config(int multiplier, int flow_scale, int perf_mode, const char *dll_path);
/* 0: always `multiplier` frames per frame of the game. Above 0: as many as it takes to reach this FPS, at most 4 in all
 * (ff13_lsfg_adaptive.h). LSFG stays off while the multiplier is 1. No mode shows more than 120 FPS. */
__attribute__((visibility("default"))) void  ff13_lsfg_set_target_fps(int fps);
__attribute__((visibility("default"))) void  ff13_lsfg_set_max_height(int max_height);
__attribute__((visibility("default"))) void  ff13_lsfg_set_bypass_fmv(int enabled);
__attribute__((visibility("default"))) void  ff13_lsfg_set_fmv_active(int active);
__attribute__((visibility("default"))) int   ff13_lsfg_validate_dll(const char *dll_path, char *err_buf, size_t err_sz);
__attribute__((visibility("default"))) void  ff13_lsfg_get_status(char *buf, size_t buf_sz);
__attribute__((visibility("default"))) float ff13_lsfg_get_output_fps(void);

/* AMD FidelityFX FSR 1.0 presenter upscaler (0=Off, 1=RCAS Sharpen, 2=EASU+RCAS). */
__attribute__((visibility("default"))) void  ff13_fsr_init_from_env(void);
__attribute__((visibility("default"))) void  ff13_fsr_set_config(int mode, int sharpness_pct);
__attribute__((visibility("default"))) int   ff13_fsr_get_mode(void);

/* Called from DXVK Presenter (vulkan_presenter_lsfg.cpp).
 * Uses opaque 64-bit / void* Vulkan handles to stay decoupled from DXVK's bundled Vulkan headers.
 * Returns:
 *   0  -> LSFG & FSR inactive; caller should execute standard vkQueuePresentKHR.
 *   1  -> LSFG and/or FSR handled presentation cleanly.
 *  -1  -> Swapchain out-of-date / error; caller should pass VK_ERROR_OUT_OF_DATE_KHR.
 */
typedef struct {
    void     *instance;          /* VkInstance */
    void     *physicalDevice;    /* VkPhysicalDevice */
    void     *device;            /* VkDevice */
    void     *queue;             /* VkQueue */
    uint32_t  queueFamily;
    uint64_t  swapchain;         /* VkSwapchainKHR */
    uint32_t  width;
    uint32_t  height;
    uint32_t  vkFormat;          /* VkFormat */
    uint32_t  swapImageUsage;    /* VkImageUsageFlags created on swapchain */
    const uint64_t *swapImages;     /* const VkImage* */
    const uint64_t *swapImageViews; /* const VkImageView* */
    uint32_t  swapImageCount;
    uint32_t  curImageIndex;
    uint64_t  waitPresentSem;    /* VkSemaphore */
    void     *fnGetInstProcAddr; /* PFN_vkGetInstanceProcAddr */
    void     *fnGetDevProcAddr;  /* PFN_vkGetDeviceProcAddr */
    uint32_t  presentMode;       /* VkPresentModeKHR */
} FF13LsfgPresentArgs;

__attribute__((visibility("default"))) int  ff13_lsfg_present(const FF13LsfgPresentArgs *args);
__attribute__((visibility("default"))) void ff13_lsfg_on_swapchain_destroy(void);

#ifdef __cplusplus
}
#endif
