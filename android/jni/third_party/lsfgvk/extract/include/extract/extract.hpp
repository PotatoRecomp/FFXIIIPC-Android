// SPDX-License-Identifier: MIT
// BULLY: adapted from lsfg-vk-android b55b182 include/extract/extract.hpp (explicit dllPath, no toml11 config).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Extract {

    /// Extract all known shaders from the given Lossless.dll path.
    /// @throws std::runtime_error if shader extraction fails.
    void extractShaders(const std::string& dllPath);

    /// Validate that dllPath is readable and contains all required LSFG 3.1 DXBC shader resources.
    bool validateDll(const std::string& dllPath, std::string& reason);

    /// Clear cached raw DXBC resources (e.g. when dllPath changes).
    void clearShaders();

    /// Get a shader by name (must call extractShaders first).
    /// @throws std::runtime_error if the shader is not found.
    std::vector<uint8_t> getShader(const std::string& name);

}
