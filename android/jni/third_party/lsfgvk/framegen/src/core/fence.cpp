#include <volk.h>
#include <vulkan/vulkan_core.h>

#include "core/fence.hpp"
#include "core/device.hpp"
#include "common/exception.hpp"

#include <memory>
#include <cstdint>
#include <vector>

using namespace LSFG::Core;

Fence::Fence(const Core::Device& device) {
     // create fence
    const VkFenceCreateInfo desc{
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO
    };
    VkFence fenceHandle{};
    auto res = vkCreateFence(device.handle(), &desc, nullptr, &fenceHandle);
    if (res != VK_SUCCESS || fenceHandle == VK_NULL_HANDLE)
        throw LSFG::vulkan_error(res, "Unable to create fence");

    // store fence in shared ptr
    this->fence = std::shared_ptr<VkFence>(
        new VkFence(fenceHandle),
        [dev = device.handle()](VkFence* fenceHandle) {
            vkDestroyFence(dev, *fenceHandle, nullptr);
            delete fenceHandle;
        }
    );
}

void Fence::reset(const Core::Device& device) const {
    VkFence fenceHandle = this->handle();
    auto res = vkResetFences(device.handle(), 1, &fenceHandle);
    if (res != VK_SUCCESS)
        throw LSFG::vulkan_error(res, "Unable to reset fence");
}

bool Fence::wait(const Core::Device& device, uint64_t timeout) const {
    VkFence fenceHandle = this->handle();
    auto res = vkWaitForFences(device.handle(), 1, &fenceHandle, VK_TRUE, timeout);
    if (res != VK_SUCCESS && res != VK_TIMEOUT)
        throw LSFG::vulkan_error(res, "Unable to wait for fence");

    return res == VK_SUCCESS;
}

bool Fence::waitAll(const Core::Device& device, const std::vector<Fence>& fences, uint64_t timeout) {
    if (fences.empty())
        return true;

    std::vector<VkFence> handles;
    handles.reserve(fences.size());
    for (const auto& fence : fences)
        handles.push_back(fence.handle());

    auto res = vkWaitForFences(device.handle(),
        static_cast<uint32_t>(handles.size()), handles.data(), VK_TRUE, timeout);
    if (res != VK_SUCCESS && res != VK_TIMEOUT)
        throw LSFG::vulkan_error(res, "GPU job failed");

    return res == VK_SUCCESS;
}
