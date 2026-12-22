/* Out-of-tree DXVK dxso_util.cpp replacement (refs/ stays read-only).
 *
 * Upstream numbers the VS -> PS varyings (SPIR-V Location) in the order shaders first use them, per
 * process. The multi-threaded :precompile process and the game compile shaders in different orders, so
 * the same shader got different SPIR-V in each and the pre-built VkPipelineCache entries never matched
 * (Redmi Adreno 618: 0 of 47 shaders identical). A fixed table makes the SPIR-V the same everywhere.
 *
 * Changing the table changes every compiled shader: bump the pre-compile markers in AppSettings.java.
 */
#include "dxso/dxso_util.h"

#include "dxso/dxso_include.h"


namespace dxvk {

  namespace {
    dxvk::mutex g_linkerSlotMutex;

    /* All varyings of the 18,045 seed pipelines come first, so their locations stay below 10. */
    std::array<DxsoSemantic, 32> g_linkerSlots = {{
      { DxsoUsage::Color,    0 }, { DxsoUsage::Color,    1 },
      { DxsoUsage::Texcoord, 0 }, { DxsoUsage::Texcoord, 1 },
      { DxsoUsage::Texcoord, 2 }, { DxsoUsage::Texcoord, 3 },
      { DxsoUsage::Texcoord, 4 }, { DxsoUsage::Texcoord, 5 },
      { DxsoUsage::Texcoord, 6 }, { DxsoUsage::Texcoord, 7 },
      { DxsoUsage::Fog,      0 }, { DxsoUsage::Normal,   0 },
      { DxsoUsage::Position, 0 }, { DxsoUsage::Tangent,  0 },
      { DxsoUsage::Binormal, 0 }, { DxsoUsage::Texcoord, 8 },
    }};
    uint32_t g_linkerSlotCount = 16;
  }

  uint32_t RegisterLinkerSlot(DxsoSemantic semantic) {
    // Lock, because games could be trying
    // to make multiple shaders at a time.
    std::lock_guard<dxvk::mutex> lock(g_linkerSlotMutex);

    for (uint32_t i = 0; i < g_linkerSlotCount; i++) {
      if (g_linkerSlots[i] == semantic)
        return i;
    }

    if (g_linkerSlotCount == g_linkerSlots.size())
      throw DxvkError("RegisterLinkerSlot: out of varying slots");

    // Order-dependent again from here on; log it so the table can be extended.
    Logger::warn(str::format("RegisterLinkerSlot: usage ", uint32_t(semantic.usage), " index ",
      semantic.usageIndex, " is not in the fixed table -> location ", g_linkerSlotCount));

    g_linkerSlots[g_linkerSlotCount] = semantic;
    return g_linkerSlotCount++;
  }

}
