// SPDX-License-Identifier: MIT
// BULLY: adapted from lsfg-vk-android b55b182 src/extract/extract.cpp (explicit dllPath, validation helper).
#include "extract/extract.hpp"

#include <pe-parse/parse.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

using namespace Extract;

namespace {

const std::unordered_map<std::string, uint32_t> nameIdxTable = {{
    { "mipmaps", 255 },
    { "alpha[0]", 267 },
    { "alpha[1]", 268 },
    { "alpha[2]", 269 },
    { "alpha[3]", 270 },
    { "beta[0]", 275 },
    { "beta[1]", 276 },
    { "beta[2]", 277 },
    { "beta[3]", 278 },
    { "beta[4]", 279 },
    { "gamma[0]", 257 },
    { "gamma[1]", 259 },
    { "gamma[2]", 260 },
    { "gamma[3]", 261 },
    { "gamma[4]", 262 },
    { "delta[0]", 257 },
    { "delta[1]", 263 },
    { "delta[2]", 264 },
    { "delta[3]", 265 },
    { "delta[4]", 266 },
    { "delta[5]", 258 },
    { "delta[6]", 271 },
    { "delta[7]", 272 },
    { "delta[8]", 273 },
    { "delta[9]", 274 },
    { "generate", 256 },
    { "p_mipmaps", 255 },
    { "p_alpha[0]", 290 },
    { "p_alpha[1]", 291 },
    { "p_alpha[2]", 292 },
    { "p_alpha[3]", 293 },
    { "p_beta[0]", 298 },
    { "p_beta[1]", 299 },
    { "p_beta[2]", 300 },
    { "p_beta[3]", 301 },
    { "p_beta[4]", 302 },
    { "p_gamma[0]", 280 },
    { "p_gamma[1]", 282 },
    { "p_gamma[2]", 283 },
    { "p_gamma[3]", 284 },
    { "p_gamma[4]", 285 },
    { "p_delta[0]", 280 },
    { "p_delta[1]", 286 },
    { "p_delta[2]", 287 },
    { "p_delta[3]", 288 },
    { "p_delta[4]", 289 },
    { "p_delta[5]", 281 },
    { "p_delta[6]", 294 },
    { "p_delta[7]", 295 },
    { "p_delta[8]", 296 },
    { "p_delta[9]", 297 },
    { "p_generate", 256 },
}};

std::mutex g_mutex;
std::string g_loadedPath;
std::unordered_map<uint32_t, std::vector<uint8_t>> g_shaders;

struct CollectState {
    std::unordered_map<uint32_t, std::vector<uint8_t>>* out = nullptr;
};

int on_resource(void* ctx, const peparse::resource& res) {
    if (res.type != peparse::RT_RCDATA || res.buf == nullptr || res.buf->bufLen <= 0)
        return 0;
    auto* state = static_cast<CollectState*>(ctx);
    std::vector<uint8_t> resource_data(res.buf->bufLen);
    std::copy_n(res.buf->buf, res.buf->bufLen, resource_data.data());
    (*state->out)[res.name] = std::move(resource_data);
    return 0;
}

bool is_dxbc(const std::vector<uint8_t>& blob) {
    return blob.size() >= 32 && std::memcmp(blob.data(), "DXBC", 4) == 0;
}

} // namespace

void Extract::clearShaders() {
    std::lock_guard lock(g_mutex);
    g_shaders.clear();
    g_loadedPath.clear();
}

bool Extract::validateDll(const std::string& dllPath, std::string& reason) {
    if (dllPath.empty() || !std::filesystem::exists(dllPath)) {
        reason = "Lossless.dll not found";
        return false;
    }
    peparse::parsed_pe* dll = peparse::ParsePEFromFile(dllPath.c_str());
    if (!dll) {
        reason = "Unable to read Lossless.dll";
        return false;
    }
    std::unordered_map<uint32_t, std::vector<uint8_t>> found;
    CollectState st{&found};
    peparse::IterRsrc(dll, on_resource, &st);
    peparse::DestructParsedPE(dll);

    for (const auto& [name, idx] : nameIdxTable) {
        auto it = found.find(idx);
        if (it == found.end() || !is_dxbc(it->second)) {
            reason = "DLL lacks the frame generation shaders";
            return false;
        }
    }
    reason = "ready";
    return true;
}

void Extract::extractShaders(const std::string& dllPath) {
    std::lock_guard lock(g_mutex);
    if (!g_shaders.empty() && g_loadedPath == dllPath)
        return;

    if (dllPath.empty() || !std::filesystem::exists(dllPath))
        throw std::runtime_error("Lossless.dll not found");

    peparse::parsed_pe* dll = peparse::ParsePEFromFile(dllPath.c_str());
    if (!dll)
        throw std::runtime_error("Unable to read Lossless.dll");

    std::unordered_map<uint32_t, std::vector<uint8_t>> parsed;
    CollectState st{&parsed};
    peparse::IterRsrc(dll, on_resource, &st);
    peparse::DestructParsedPE(dll);

    for (const auto& [name, idx] : nameIdxTable) {
        auto it = parsed.find(idx);
        if (it == parsed.end() || !is_dxbc(it->second))
            throw std::runtime_error("DLL lacks the frame generation shaders");
    }

    g_shaders = std::move(parsed);
    g_loadedPath = dllPath;
}

std::vector<uint8_t> Extract::getShader(const std::string& name) {
    std::lock_guard lock(g_mutex);
    if (g_shaders.empty())
        throw std::runtime_error("Shaders are not loaded.");

    auto hit = nameIdxTable.find(name);
    if (hit == nameIdxTable.end())
        throw std::runtime_error("Shader name not found: " + name);

    auto sit = g_shaders.find(hit->second);
    if (sit == g_shaders.end())
        throw std::runtime_error("Shader not found: " + name);

    return sit->second;
}
