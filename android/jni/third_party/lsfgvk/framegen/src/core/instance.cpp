#include <volk.h>
#include <vulkan/vulkan_core.h>

#include "core/instance.hpp"
#include "common/exception.hpp"

#include <cstdint>
#include <memory>
#include <vector>

#ifdef __ANDROID__ // Route volk through our unified Vulkan loader (custom Turnip/PanVK or System Vulkan)
#include <dlfcn.h>
extern "C" void* ff13_vk_get_instance_proc_addr();
extern "C" uint32_t ff13_vk_select_api_version(void* gipa_fn);
#endif

using namespace LSFG::Core;

const std::vector<const char*> requiredExtensions = {

};

Instance::Instance() {
    uint32_t targetApi = VK_API_VERSION_1_3;
#ifdef __ANDROID__
    if (void* gipaRaw = ff13_vk_get_instance_proc_addr()) {
        auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(gipaRaw);
        volkInitializeCustom(gipa);
        targetApi = ff13_vk_select_api_version(gipaRaw);
    } else {
        volkInitialize();
        uint32_t queried = volkGetInstanceVersion();
        if (queried >= VK_API_VERSION_1_3) targetApi = VK_API_VERSION_1_3;
        else if (queried >= VK_API_VERSION_1_2) targetApi = VK_API_VERSION_1_2;
        else targetApi = VK_API_VERSION_1_1;
    }
#else
    volkInitialize();
    uint32_t queried = volkGetInstanceVersion();
    if (queried > 0 && queried < targetApi) {
        targetApi = (queried >= VK_API_VERSION_1_2) ? VK_API_VERSION_1_2 : VK_API_VERSION_1_1;
    }
#endif

    // create Vulkan instance with dynamically negotiated 1.1..1.3 API version
    VkApplicationInfo appInfo{
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "lsfg-vk-base",
        .applicationVersion = VK_MAKE_VERSION(0, 0, 1),
        .pEngineName = "lsfg-vk-base",
        .engineVersion = VK_MAKE_VERSION(0, 0, 1),
        .apiVersion = targetApi
    };
    const VkInstanceCreateInfo createInfo{
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &appInfo,
        .enabledExtensionCount = static_cast<uint32_t>(requiredExtensions.size()),
        .ppEnabledExtensionNames = requiredExtensions.data()
    };
    VkInstance instanceHandle{};
    auto res = vkCreateInstance(&createInfo, nullptr, &instanceHandle);
    if (res != VK_SUCCESS && appInfo.apiVersion > VK_API_VERSION_1_1) {
        appInfo.apiVersion = VK_API_VERSION_1_1;
        res = vkCreateInstance(&createInfo, nullptr, &instanceHandle);
    }
    if (res != VK_SUCCESS)
        throw LSFG::vulkan_error(res, "Failed to create Vulkan instance");

    volkLoadInstance(instanceHandle);

    // store in shared ptr
    this->instance = std::shared_ptr<VkInstance>(
        new VkInstance(instanceHandle),
        [](VkInstance* instance) {
            vkDestroyInstance(*instance, nullptr);
            delete instance;
        }
    );
}
