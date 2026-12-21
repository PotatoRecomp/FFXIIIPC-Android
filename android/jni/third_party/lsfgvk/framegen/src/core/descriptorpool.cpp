#include <volk.h>
#include <vulkan/vulkan_core.h>

#include "core/descriptorpool.hpp"
#include "core/device.hpp"
#include "common/exception.hpp"

#include <array>
#include <cstdint>
#include <memory>

using namespace LSFG::Core;

DescriptorPool::DescriptorPool(const Core::Device& device) {
    // LSFG 3.1 / 3.1P at 2x..4x allocates ~170..400 descriptor sets and up to ~2,000
    // SAMPLED_IMAGE descriptors (3.1P 4x needs ~1,117; 3.1 3x/4x needs ~1,400..2,000).
    // Size with 2x headroom for 4x while staying 16x smaller than upstream's 16,384 sets.
    const std::array<VkDescriptorPoolSize, 4> pools{{
        { .type = VK_DESCRIPTOR_TYPE_SAMPLER, .descriptorCount = 2048 },
        { .type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .descriptorCount = 4096 },
        { .type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 2048 },
        { .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = 1024 }
    }};
    const VkDescriptorPoolCreateInfo desc{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
        .maxSets = 1024,
        .poolSizeCount = static_cast<uint32_t>(pools.size()),
        .pPoolSizes = pools.data()
    };
    VkDescriptorPool poolHandle{};
    auto res = vkCreateDescriptorPool(device.handle(), &desc, nullptr, &poolHandle);
    if (res != VK_SUCCESS || poolHandle == VK_NULL_HANDLE)
        throw LSFG::vulkan_error(res, "Unable to create descriptor pool");

    // store pool in shared ptr
    this->descriptorPool = std::shared_ptr<VkDescriptorPool>(
        new VkDescriptorPool(poolHandle),
        [dev = device.handle()](VkDescriptorPool* poolHandle) {
            vkDestroyDescriptorPool(dev, *poolHandle, nullptr);
            delete poolHandle;
        }
    );
}
