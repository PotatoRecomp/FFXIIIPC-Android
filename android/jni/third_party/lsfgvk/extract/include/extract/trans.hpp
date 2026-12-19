#pragma once

#include <cstdint>
#include <vector>

namespace Extract {

    ///
    /// Translate DXBC bytecode to SPIR-V bytecode.
    ///
    /// @param bytecode The DXBC bytecode to translate.
    /// @param spirvVersion Target SPIR-V version (0 = 1.6, 0x00010300 = 1.3 for Vulkan 1.1).
    /// @param useVulkanMemoryModel True for VulkanMemoryModel, false for Logical GLSL450.
    /// @return The translated SPIR-V bytecode.
    ///
    std::vector<uint8_t> translateShader(std::vector<uint8_t> bytecode,
                                         uint32_t spirvVersion = 0,
                                         bool useVulkanMemoryModel = true);

}
