#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

__attribute__((visibility("default"))) int         ff13_gpu_driver_begin(void);
__attribute__((visibility("default"))) void        ff13_gpu_driver_start_watchdog(void);
__attribute__((visibility("default"))) void       *ff13_custom_vulkan_loader(void);
__attribute__((visibility("default"))) void       *aurora_custom_vulkan_loader(void);
__attribute__((visibility("default"))) void       *ff13_vk_get_instance_proc_addr(void);
__attribute__((visibility("default"))) uint32_t    ff13_vk_select_api_version(void *gipa_fn);
__attribute__((visibility("default"))) const char *ff13_gpu_driver_get_name(void);

#ifdef __cplusplus
}
#endif
