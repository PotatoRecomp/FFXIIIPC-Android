#pragma once

#include "core/device.hpp"

#include <vulkan/vulkan_core.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace LSFG::Core {

    /// Upper bound for a GPU wait. A job that needs longer than this is treated as hung.
    inline constexpr uint64_t WAIT_TIMEOUT_NS = 3'000'000'000ULL;

    ///
    /// C++ wrapper class for a Vulkan fence.
    ///
    /// This class manages the lifetime of a Vulkan fence.
    ///
    class Fence {
    public:
        Fence() noexcept = default;

        ///
        /// Create the fence.
        ///
        /// @param device Vulkan device
        ///
        /// @throws LSFG::vulkan_error if object creation fails.
        ///
        Fence(const Core::Device& device);

        ///
        /// Reset the fence to an unsignaled state.
        ///
        /// @param device Vulkan device
        ///
        /// @throws LSFG::vulkan_error if resetting fails.
        ///
        void reset(const Core::Device& device) const;

        ///
        /// Wait for the fence
        ///
        /// @param device Vulkan device
        /// @param timeout The timeout in nanoseconds.
        /// @returns true if the fence signaled, false if it timed out.
        ///
        /// @throws LSFG::vulkan_error if waiting fails.
        ///
        [[nodiscard]] bool wait(const Core::Device& device, uint64_t timeout = WAIT_TIMEOUT_NS) const;

        ///
        /// Wait for all given fences with one shared timeout
        ///
        /// @param device Vulkan device
        /// @param fences Fences that were all handed to a successful submit
        /// @param timeout The timeout in nanoseconds.
        /// @returns true if every fence signaled, false on a timeout.
        ///
        /// @throws LSFG::vulkan_error if waiting fails.
        ///
        [[nodiscard]] static bool waitAll(const Core::Device& device,
            const std::vector<Fence>& fences, uint64_t timeout);

        /// Get the Vulkan handle.
        [[nodiscard]] auto handle() const { return *this->fence; }

        // Trivially copyable, moveable and destructible
        Fence(const Fence&) noexcept = default;
        Fence& operator=(const Fence&) noexcept = default;
        Fence(Fence&&) noexcept = default;
        Fence& operator=(Fence&&) noexcept = default;
        ~Fence() = default;
    private:
        std::shared_ptr<VkFence> fence;
    };

}
