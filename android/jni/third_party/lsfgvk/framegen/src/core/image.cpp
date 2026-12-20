#include <volk.h>
#include <vulkan/vulkan_core.h>

#include "core/image.hpp"
#include "core/device.hpp"
#include "common/exception.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#ifdef __ANDROID__
#include <android/hardware_buffer.h>
#endif

using namespace LSFG::Core;

namespace {

std::optional<uint32_t> findSafeImageMemoryType(
        const VkPhysicalDeviceMemoryProperties& memProps,
        uint32_t typeBits) {
    constexpr VkMemoryPropertyFlags kDisallowed =
        VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
    for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) == 0u) continue;
        const VkMemoryPropertyFlags flags = memProps.memoryTypes[i].propertyFlags;
        if ((flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0u && (flags & kDisallowed) == 0u)
            return i;
    }
    for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) == 0u) continue;
        const VkMemoryPropertyFlags flags = memProps.memoryTypes[i].propertyFlags;
        if ((flags & kDisallowed) == 0u)
            return i;
    }
    for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) != 0u)
            return i;
    }
    return std::nullopt;
}

/* Lightweight Vulkan slab suballocator for LSFG's 150-250 internal pyramid images.
 * Packs all internal images for a (VkDevice, memoryTypeIndex) into 1-2 VkDeviceMemory slabs
 * (16 MiB default), reducing mali_kbase / PanVK kernel BO allocations by ~99%.
 * Tracked via weak_ptr so each slab calls vkFreeMemory automatically as soon as the last
 * Image referencing it is destroyed (always strictly before vkDestroyDevice). */
struct ImageMemorySlab {
    VkDevice       dev{VK_NULL_HANDLE};
    uint32_t       memType{0};
    VkDeviceMemory memory{VK_NULL_HANDLE};
    VkDeviceSize   capacity{0};
    VkDeviceSize   cursor{0};

    ~ImageMemorySlab() {
        if (dev != VK_NULL_HANDLE && memory != VK_NULL_HANDLE)
            vkFreeMemory(dev, memory, nullptr);
    }
};

struct SlabPool {
    std::mutex mtx;
    std::vector<std::weak_ptr<ImageMemorySlab>> slabs;
};

SlabPool& imageSlabPool() {
    static SlabPool s_pool;
    return s_pool;
}

VkDeviceSize alignUpSize(VkDeviceSize value, VkDeviceSize align) {
    if (align <= 1u) return value;
    const VkDeviceSize rem = value % align;
    return rem == 0u ? value : (value + (align - rem));
}

VkResult allocFromSlabOrDedicated(
        VkDevice device,
        uint32_t memType,
        const VkMemoryRequirements& memReqs,
        std::shared_ptr<VkDeviceMemory>& outMemory,
        VkDeviceSize& outOffset) {
    const VkDeviceSize reqSize = std::max<VkDeviceSize>(memReqs.size, 1u);
    const VkDeviceSize reqAlign = std::max<VkDeviceSize>(memReqs.alignment, 4096u);

    auto& pool = imageSlabPool();
    std::lock_guard<std::mutex> lk(pool.mtx);

    // Purge expired slabs and look for an existing slab on this device & memory type with space.
    for (auto it = pool.slabs.begin(); it != pool.slabs.end(); ) {
        auto slab = it->lock();
        if (!slab) {
            it = pool.slabs.erase(it);
            continue;
        }
        if (slab->dev == device && slab->memType == memType) {
            const VkDeviceSize aligned = alignUpSize(slab->cursor, reqAlign);
            if (aligned <= slab->capacity && reqSize <= (slab->capacity - aligned)) {
                slab->cursor = aligned + reqSize;
                outOffset = aligned;
                outMemory = std::shared_ptr<VkDeviceMemory>(slab, &slab->memory);
                return VK_SUCCESS;
            }
        }
        ++it;
    }

    // Allocate a new slab (16 MiB default -> 8 MiB fallback -> exact dedicated size fallback).
    constexpr VkDeviceSize kDefaultSlab = 16u << 20;
    constexpr VkDeviceSize kSmallSlab   =  8u << 20;
    VkDeviceSize candidates[3] = {
        std::max<VkDeviceSize>(kDefaultSlab, reqSize),
        std::max<VkDeviceSize>(kSmallSlab, reqSize),
        reqSize
    };
    VkDeviceMemory memHandle = VK_NULL_HANDLE;
    VkDeviceSize   allocCap  = 0u;
    VkResult       lastRes   = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    for (int i = 0; i < 3; ++i) {
        if (i > 0 && candidates[i] == candidates[i - 1]) continue;
        const VkMemoryAllocateInfo ai{
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = candidates[i],
            .memoryTypeIndex = memType
        };
        lastRes = vkAllocateMemory(device, &ai, nullptr, &memHandle);
        if (lastRes == VK_SUCCESS && memHandle != VK_NULL_HANDLE) {
            allocCap = candidates[i];
            break;
        }
        memHandle = VK_NULL_HANDLE;
    }
    if (lastRes != VK_SUCCESS || memHandle == VK_NULL_HANDLE)
        return lastRes;

    auto slab = std::make_shared<ImageMemorySlab>();
    slab->dev      = device;
    slab->memType  = memType;
    slab->memory   = memHandle;
    slab->capacity = allocCap;
    slab->cursor   = reqSize;
    pool.slabs.push_back(slab);

    outOffset = 0u;
    outMemory = std::shared_ptr<VkDeviceMemory>(slab, &slab->memory);
    return VK_SUCCESS;
}

} // namespace

Image::Image(const Core::Device& device, VkExtent2D extent, VkFormat format,
        VkImageUsageFlags usage, VkImageAspectFlags aspectFlags)
        : extent{ std::max<uint32_t>(1u, extent.width), std::max<uint32_t>(1u, extent.height) },
          format((format == VK_FORMAT_R8_UNORM &&
                  (usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0 &&
                  !device.supportsR8StorageImage())
                 ? VK_FORMAT_R8G8B8A8_UNORM
                 : format),
          aspectFlags(aspectFlags) {
    extent = this->extent;
    format = this->format;
    // create image
    const VkImageCreateInfo desc{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {
            .width = extent.width,
            .height = extent.height,
            .depth = 1
        },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE
    };
    VkImage imageHandle{};
    auto res = vkCreateImage(device.handle(), &desc, nullptr, &imageHandle);
    if (res != VK_SUCCESS || imageHandle == VK_NULL_HANDLE)
        throw LSFG::vulkan_error(res, "Failed to create Vulkan image");

    // find memory type (excluding PROTECTED and LAZILY_ALLOCATED on mobile Mali/Adreno)
    VkPhysicalDeviceMemoryProperties memProps;
    vkGetPhysicalDeviceMemoryProperties(device.getPhysicalDevice(), &memProps);

    VkMemoryRequirements memReqs;
    vkGetImageMemoryRequirements(device.handle(), imageHandle, &memReqs);

    std::optional<uint32_t> memType = findSafeImageMemoryType(memProps, memReqs.memoryTypeBits);
    if (!memType.has_value()) {
        vkDestroyImage(device.handle(), imageHandle, nullptr);
        throw LSFG::vulkan_error(VK_ERROR_UNKNOWN, "Unable to find memory type for image");
    }

    // Suballocate from shared device slab (1-2 BOs instead of 150-250 dedicated allocations)
    std::shared_ptr<VkDeviceMemory> slabMem;
    VkDeviceSize memOffset = 0u;
    res = allocFromSlabOrDedicated(device.handle(), memType.value(), memReqs, slabMem, memOffset);
    if (res != VK_SUCCESS || !slabMem || *slabMem == VK_NULL_HANDLE) {
        vkDestroyImage(device.handle(), imageHandle, nullptr);
        throw LSFG::vulkan_error(res, "Failed to allocate memory for Vulkan image ("
            + std::to_string(extent.width) + "x" + std::to_string(extent.height)
            + " fmt=" + std::to_string(static_cast<uint32_t>(format))
            + " bytes=" + std::to_string(memReqs.size) + ")");
    }

    res = vkBindImageMemory(device.handle(), imageHandle, *slabMem, memOffset);
    if (res != VK_SUCCESS) {
        vkDestroyImage(device.handle(), imageHandle, nullptr);
        throw LSFG::vulkan_error(res, "Failed to bind memory to Vulkan image");
    }

    // create image view
    const VkImageViewCreateInfo viewDesc{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = imageHandle,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .components = {
            .r = VK_COMPONENT_SWIZZLE_IDENTITY,
            .g = VK_COMPONENT_SWIZZLE_IDENTITY,
            .b = VK_COMPONENT_SWIZZLE_IDENTITY,
            .a = VK_COMPONENT_SWIZZLE_IDENTITY
        },
        .subresourceRange = {
            .aspectMask = aspectFlags,
            .levelCount = 1,
            .layerCount = 1
        }
    };

    VkImageView viewHandle{};
    res = vkCreateImageView(device.handle(), &viewDesc, nullptr, &viewHandle);
    if (res != VK_SUCCESS || viewHandle == VK_NULL_HANDLE) {
        vkDestroyImage(device.handle(), imageHandle, nullptr);
        throw LSFG::vulkan_error(res, "Failed to create image view");
    }

    // store objects in shared ptr (LIFO order in image.hpp destroys view -> image -> memory/slab)
    this->layout = std::make_shared<VkImageLayout>(VK_IMAGE_LAYOUT_UNDEFINED);
    this->memory = std::move(slabMem);
    this->image = std::shared_ptr<VkImage>(
        new VkImage(imageHandle),
        [dev = device.handle()](VkImage* img) {
            vkDestroyImage(dev, *img, nullptr);
            delete img;
        }
    );
    this->view = std::shared_ptr<VkImageView>(
        new VkImageView(viewHandle),
        [dev = device.handle()](VkImageView* imgView) {
            vkDestroyImageView(dev, *imgView, nullptr);
            delete imgView;
        }
    );
}

// shared memory constructor

Image::Image(const Core::Device& device, VkExtent2D extent, VkFormat format,
        VkImageUsageFlags usage, VkImageAspectFlags aspectFlags, int fd)
        : extent(extent), format(format), aspectFlags(aspectFlags) {
    // create image
    const VkExternalMemoryImageCreateInfo externalInfo{
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT_KHR
    };
    const VkImageCreateInfo desc{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &externalInfo,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {
            .width = extent.width,
            .height = extent.height,
            .depth = 1
        },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE
    };
    VkImage imageHandle{};
    auto res = vkCreateImage(device.handle(), &desc, nullptr, &imageHandle);
    if (res != VK_SUCCESS || imageHandle == VK_NULL_HANDLE)
        throw LSFG::vulkan_error(res, "Failed to create Vulkan image");

    // find memory type
    VkPhysicalDeviceMemoryProperties memProps;
    vkGetPhysicalDeviceMemoryProperties(device.getPhysicalDevice(), &memProps);

    VkMemoryRequirements memReqs;
    vkGetImageMemoryRequirements(device.handle(), imageHandle, &memReqs);

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    std::optional<uint32_t> memType{};
    for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
        if ((memReqs.memoryTypeBits & (1 << i)) && // NOLINTBEGIN
            (memProps.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            memType.emplace(i);
            break;
        } // NOLINTEND
    }
    if (!memType.has_value())
        throw LSFG::vulkan_error(VK_ERROR_UNKNOWN, "Unable to find memory type for image");
#pragma clang diagnostic pop

    // ~~allocate~~ and bind memory
    const VkMemoryDedicatedAllocateInfoKHR dedicatedInfo2{
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO_KHR,
        .image = imageHandle,
    };
    const VkImportMemoryFdInfoKHR importInfo{
        .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
        .pNext = &dedicatedInfo2,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT_KHR,
        .fd = fd // closes the fd
    };
    const VkMemoryAllocateInfo allocInfo{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = fd == -1 ? nullptr : &importInfo,
        .allocationSize = memReqs.size,
        .memoryTypeIndex = memType.value()
    };
    VkDeviceMemory memoryHandle{};
    res = vkAllocateMemory(device.handle(), &allocInfo, nullptr, &memoryHandle);
    if (res != VK_SUCCESS || memoryHandle == VK_NULL_HANDLE)
        throw LSFG::vulkan_error(res, "Failed to allocate memory for Vulkan image");

    res = vkBindImageMemory(device.handle(), imageHandle, memoryHandle, 0);
    if (res != VK_SUCCESS)
        throw LSFG::vulkan_error(res, "Failed to bind memory to Vulkan image");

    // create image view
    const VkImageViewCreateInfo viewDesc{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = imageHandle,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .components = {
            .r = VK_COMPONENT_SWIZZLE_IDENTITY,
            .g = VK_COMPONENT_SWIZZLE_IDENTITY,
            .b = VK_COMPONENT_SWIZZLE_IDENTITY,
            .a = VK_COMPONENT_SWIZZLE_IDENTITY
        },
        .subresourceRange = {
            .aspectMask = aspectFlags,
            .levelCount = 1,
            .layerCount = 1
        }
    };

    VkImageView viewHandle{};
    res = vkCreateImageView(device.handle(), &viewDesc, nullptr, &viewHandle);
    if (res != VK_SUCCESS || viewHandle == VK_NULL_HANDLE)
        throw LSFG::vulkan_error(res, "Failed to create image view");

    // store objects in shared ptr
    this->layout = std::make_shared<VkImageLayout>(VK_IMAGE_LAYOUT_UNDEFINED);
    this->memory = std::shared_ptr<VkDeviceMemory>(
        new VkDeviceMemory(memoryHandle),
        [dev = device.handle()](VkDeviceMemory* mem) {
            vkFreeMemory(dev, *mem, nullptr);
            delete mem;
        }
    );
    this->image = std::shared_ptr<VkImage>(
        new VkImage(imageHandle),
        [dev = device.handle()](VkImage* img) {
            vkDestroyImage(dev, *img, nullptr);
            delete img;
        }
    );
    this->view = std::shared_ptr<VkImageView>(
        new VkImageView(viewHandle),
        [dev = device.handle()](VkImageView* imgView) {
            vkDestroyImageView(dev, *imgView, nullptr);
            delete imgView;
        }
    );
}

#ifdef __ANDROID__

// AHardwareBuffer-backed constructor. Android-specific path: opaque-FD export
// from AHB-imported memory isn't supported by Adreno/Mali, so we share via
// the AHB itself instead. Caller retains AHB ownership.
Image::Image(const Core::Device& device, VkExtent2D extent, VkFormat format,
        VkImageUsageFlags usage, VkImageAspectFlags aspectFlags,
        AHardwareBuffer* ahb)
        : extent(extent), format(format), aspectFlags(aspectFlags), externalShared(true) {
    if (ahb == nullptr)
        throw LSFG::vulkan_error(VK_ERROR_INITIALIZATION_FAILED, "AHB is null");

    VkAndroidHardwareBufferFormatPropertiesANDROID fmtProps{
        .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID,
    };
    VkAndroidHardwareBufferPropertiesANDROID ahbProps{
        .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID,
        .pNext = &fmtProps,
    };
    auto res = vkGetAndroidHardwareBufferPropertiesANDROID(device.handle(), ahb, &ahbProps);
    if (res != VK_SUCCESS)
        throw LSFG::vulkan_error(res, "vkGetAndroidHardwareBufferPropertiesANDROID failed");

    const VkExternalMemoryImageCreateInfo externalInfo{
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID,
    };
    const VkImageCreateInfo desc{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &externalInfo,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = { extent.width, extent.height, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VkImage imageHandle{};
    res = vkCreateImage(device.handle(), &desc, nullptr, &imageHandle);
    if (res != VK_SUCCESS || imageHandle == VK_NULL_HANDLE)
        throw LSFG::vulkan_error(res, "Failed to create Vulkan image (AHB)");

    VkPhysicalDeviceMemoryProperties memProps;
    vkGetPhysicalDeviceMemoryProperties(device.getPhysicalDevice(), &memProps);
    std::optional<uint32_t> memType{};
    for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
        if (ahbProps.memoryTypeBits & (1u << i)) { memType.emplace(i); break; }
    }
    if (!memType.has_value()) {
        vkDestroyImage(device.handle(), imageHandle, nullptr);
        throw LSFG::vulkan_error(VK_ERROR_UNKNOWN, "No memory type for AHB import");
    }

    const VkMemoryDedicatedAllocateInfo dedicated{
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .image = imageHandle,
    };
    const VkImportAndroidHardwareBufferInfoANDROID importInfo{
        .sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
        .pNext = &dedicated,
        .buffer = ahb,
    };
    const VkMemoryAllocateInfo allocInfo{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = &importInfo,
        .allocationSize = ahbProps.allocationSize,
        .memoryTypeIndex = memType.value(),
    };
    VkDeviceMemory memoryHandle{};
    res = vkAllocateMemory(device.handle(), &allocInfo, nullptr, &memoryHandle);
    if (res != VK_SUCCESS || memoryHandle == VK_NULL_HANDLE) {
        vkDestroyImage(device.handle(), imageHandle, nullptr);
        throw LSFG::vulkan_error(res, "Failed to import AHB into VkDeviceMemory");
    }

    res = vkBindImageMemory(device.handle(), imageHandle, memoryHandle, 0);
    if (res != VK_SUCCESS) {
        vkFreeMemory(device.handle(), memoryHandle, nullptr);
        vkDestroyImage(device.handle(), imageHandle, nullptr);
        throw LSFG::vulkan_error(res, "Failed to bind AHB memory");
    }

    const VkImageViewCreateInfo viewDescAhb{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = imageHandle,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .components = {
            .r = VK_COMPONENT_SWIZZLE_IDENTITY,
            .g = VK_COMPONENT_SWIZZLE_IDENTITY,
            .b = VK_COMPONENT_SWIZZLE_IDENTITY,
            .a = VK_COMPONENT_SWIZZLE_IDENTITY,
        },
        .subresourceRange = {
            .aspectMask = aspectFlags,
            .levelCount = 1,
            .layerCount = 1,
        },
    };
    VkImageView viewHandleAhb{};
    res = vkCreateImageView(device.handle(), &viewDescAhb, nullptr, &viewHandleAhb);
    if (res != VK_SUCCESS || viewHandleAhb == VK_NULL_HANDLE) {
        vkFreeMemory(device.handle(), memoryHandle, nullptr);
        vkDestroyImage(device.handle(), imageHandle, nullptr);
        throw LSFG::vulkan_error(res, "Failed to create AHB image view");
    }

    // The Android side hands AHB-backed images back and forth in GENERAL layout.
    // Track that here so queue-family acquire/release barriers use the same layout.
    this->layout = std::make_shared<VkImageLayout>(VK_IMAGE_LAYOUT_GENERAL);
    this->memory = std::shared_ptr<VkDeviceMemory>(
        new VkDeviceMemory(memoryHandle),
        [dev = device.handle()](VkDeviceMemory* mem) {
            vkFreeMemory(dev, *mem, nullptr);
            delete mem;
        }
    );
    this->image = std::shared_ptr<VkImage>(
        new VkImage(imageHandle),
        [dev = device.handle()](VkImage* img) {
            vkDestroyImage(dev, *img, nullptr);
            delete img;
        }
    );
    this->view = std::shared_ptr<VkImageView>(
        new VkImageView(viewHandleAhb),
        [dev = device.handle()](VkImageView* imgView) {
            vkDestroyImageView(dev, *imgView, nullptr);
            delete imgView;
        }
    );
}

#endif // __ANDROID__
