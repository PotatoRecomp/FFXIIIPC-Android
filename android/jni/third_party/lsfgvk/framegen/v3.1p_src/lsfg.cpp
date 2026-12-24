#include <volk.h>
#include <vulkan/vulkan_core.h>

#include "lsfg_3_1p.hpp"
#include "v3_1p/context.hpp"
#include "core/commandpool.hpp"
#include "core/descriptorpool.hpp"
#include "core/instance.hpp"
#include "pool/shaderpool.hpp"
#include "common/exception.hpp"
#include "common/utils.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace LSFG;
using namespace LSFG_3_1P;

namespace {
    // no_destroy: a thread stuck in the driver may still use these while the process exits
    [[clang::no_destroy]] std::optional<Core::Instance> instance;
    [[clang::no_destroy]] std::optional<Vulkan> device;
    [[clang::no_destroy]] std::unordered_map<int32_t, Context> contexts;
}

void LSFG_3_1P::initialize(uint64_t deviceUUID,
        bool isHdr, float flowScale, uint64_t generationCount,
        const std::function<std::vector<uint8_t>(const std::string&)>& loader) {
    if (instance.has_value() && device.has_value())
        return;
    if (instance.has_value() || device.has_value())
        LSFG_3_1P::finalize();

    try {
        instance.emplace();
        device.emplace(Vulkan {
            .device{*instance, deviceUUID},
            .generationCount = generationCount,
            .flowScale = flowScale,
            .isHdr = isHdr
        });
        contexts = std::unordered_map<int32_t, Context>();

        device->commandPool = Core::CommandPool(device->device);
        device->descriptorPool = Core::DescriptorPool(device->device);

        device->resources = Pool::ResourcePool(device->isHdr, device->flowScale);
        device->shaders = Pool::ShaderPool(loader);

        std::srand(static_cast<uint32_t>(std::time(nullptr)));
    } catch (...) {
        contexts.clear();
        device.reset();
        instance.reset();
        throw;
    }
}

int32_t LSFG_3_1P::createContext(
        int in0, int in1, const std::vector<int>& outN,
        VkExtent2D extent, VkFormat format) {
    if (!instance.has_value() || !device.has_value())
        throw LSFG::vulkan_error(VK_ERROR_INITIALIZATION_FAILED, "LSFG not initialized");

    const int32_t id = std::rand();
    contexts.emplace(id, Context(*device, in0, in1, outN, extent, format));
    return id;
}

void LSFG_3_1P::presentContext(int32_t id, int inSem, const std::vector<int>& outSem, uint64_t count) {
    if (!instance.has_value() || !device.has_value())
        throw LSFG::vulkan_error(VK_ERROR_INITIALIZATION_FAILED, "LSFG not initialized");

    auto it = contexts.find(id);
    if (it == contexts.end())
        throw LSFG::vulkan_error(VK_ERROR_UNKNOWN, "Context not found");

    count = std::min(count, device->generationCount);
    device->resources.placeFrames(device->device, device->generationCount, count);
    it->second.present(*device, inSem, outSem, count);
}

void LSFG_3_1P::deleteContext(int32_t id) {
    if (!instance.has_value() || !device.has_value())
        throw LSFG::vulkan_error(VK_ERROR_INITIALIZATION_FAILED, "LSFG not initialized");

    auto it = contexts.find(id);
    if (it == contexts.end())
        throw LSFG::vulkan_error(VK_ERROR_DEVICE_LOST, "No such context");

    vkDeviceWaitIdle(device->device.handle());
    contexts.erase(it);
}

void LSFG_3_1P::finalize() {
    if (device.has_value())
        vkDeviceWaitIdle(device->device.handle());
    contexts.clear();
    device.reset();
    instance.reset();
}

void LSFG_3_1P::abandon() {
    // leaked on purpose: destroying objects the GPU still uses is invalid and can block in the driver
    new std::unordered_map<int32_t, Context>(std::move(contexts));
    new std::optional<Vulkan>(std::move(device));
    new std::optional<Core::Instance>(std::move(instance));
    contexts.clear();
    device.reset();
    instance.reset();
}

#ifdef __ANDROID__

#include <android/hardware_buffer.h>

int32_t LSFG_3_1P::createContextFromAHB(
        AHardwareBuffer* in0, AHardwareBuffer* in1,
        const std::vector<AHardwareBuffer*>& outN,
        VkExtent2D extent, VkFormat format) {
    if (!instance.has_value() || !device.has_value())
        throw LSFG::vulkan_error(VK_ERROR_INITIALIZATION_FAILED, "LSFG not initialized");

    const int32_t id = std::rand();
    contexts.emplace(id, Context(*device, in0, in1, outN, extent, format));
    return id;
}

#endif // __ANDROID__

#ifdef __ANDROID__
bool LSFG_3_1P::waitIdle(uint64_t timeout) {
    if (!device.has_value()) return true;
    for (const auto& [id, context] : contexts)
        if (!context.waitIdle(*device, timeout)) return false;
    return true;
}
#endif
