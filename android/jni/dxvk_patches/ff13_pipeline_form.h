#pragma once

/* One pipeline per picture, and one form for all phones in the cache file.
 *
 * DXVK compares pipelines by their whole state. FF13 leaves values behind that the GPU ignores, and every
 * combination became a pipeline of its own. These two rules change no pixel:
 *
 *   - Blending off: Vulkan ignores factors and operations. They become the pair most seed entries already had.
 *   - Sampler types: the shader reads the two bits of a slot only if it declares a sampler there.
 *
 * The state also depends on the phone. Vertex shaders have a clip plane buffer only where the GPU supports
 * shaderClipDistance (Adreno, PowerVR, Mesa; not the ARM Mali drivers). It moves all later bits of the binding mask by
 * one, so a pipeline recorded on one kind of phone never matched on the other, and most of the seed was compiled for
 * nothing. Cache files now leave that bit out. It is always set when it exists.
 *
 * tools/build/merge_shader_seed.py applies the same rules to the seed.
 */
#include "dxvk_constant_state.h"
#include "dxvk_graphics_state.h"
#include "dxvk_pipelayout.h"

#include "../dxso/dxso_util.h"

#include "../util/config/config.h"

namespace dxvk {

  /** True when pixel shaders pick the texture type with a constant (Stock-Mali-Legacy). d3d9_options_custom.cpp */
  bool usesSamplerTypeConstants(const Config& config);

  /** In a cache file: this pipeline is only for drivers where usesSamplerTypeConstants() is false. */
  constexpr uint32_t SamplerTypesNotUsed = 0xffffffffu;

  /** Two bits per slot, both set for every slot in the mask. */
  constexpr uint32_t samplerTypeBits(uint32_t slots) {
    slots &= 0xffffu;
    slots = (slots | (slots << 8)) & 0x00ff00ffu;
    slots = (slots | (slots << 4)) & 0x0f0f0f0fu;
    slots = (slots | (slots << 2)) & 0x33333333u;
    slots = (slots | (slots << 1)) & 0x55555555u;
    return slots * 3u;
  }

  static_assert(samplerTypeBits(0x8005u) == 0xc0000033u);

  inline void clearIgnoredBlendState(DxvkBlendMode& mode) {
    if (mode.enableBlending)
      return;

    mode.colorSrcFactor = mode.alphaSrcFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    mode.colorDstFactor = mode.alphaDstFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    mode.colorBlendOp   = mode.alphaBlendOp   = VK_BLEND_OP_ADD;
  }

  /** The same for a state read from a cache file. Direct3D 9 sets the first four targets only. */
  inline void clearIgnoredBlendState(DxvkGraphicsPipelineStateInfo& state) {
    for (uint32_t i = 0; i < 4; i++) {
      if (!state.omBlend[i].blendEnable()) {
        state.omBlend[i] = DxvkOmAttachmentBlend(VK_FALSE,
          VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD,
          VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD,
          state.omBlend[i].colorWriteMask());
      }
    }
  }

  /** Bit of the clip plane buffer in the binding mask, or InvalidBinding when the vertex shader has none. */
  inline uint32_t clipPlaneBinding(const DxvkDescriptorSlotMapping& slots) {
    return slots.getBindingId(computeResourceSlotId(
      DxsoProgramType::VertexShader, DxsoBindingType::ConstantBuffer, DxsoConstantBuffers::VSClipPlanes));
  }

  /** Cache file -> this phone. */
  inline void addClipPlaneBinding(DxvkBindingMask& mask, uint32_t binding) {
    if (binding >= MaxNumActiveBindings)
      return;

    for (uint32_t i = MaxNumActiveBindings - 1; i > binding; i--)
      mask.set(i, mask.test(i - 1));
    mask.set(binding, true);
  }

  /** This phone -> cache file. */
  inline void removeClipPlaneBinding(DxvkBindingMask& mask, uint32_t binding) {
    if (binding >= MaxNumActiveBindings)
      return;

    for (uint32_t i = binding; i < MaxNumActiveBindings - 1; i++)
      mask.set(i, mask.test(i + 1));
    mask.set(MaxNumActiveBindings - 1, false);
  }

}
