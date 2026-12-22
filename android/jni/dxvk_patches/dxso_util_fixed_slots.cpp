/* Out-of-tree DXVK dxso_util.cpp replacement (refs/ stays read-only).
 *
 * Upstream numbers the VS -> PS varyings (SPIR-V Location) in the order shaders first use them, per
 * process. The multi-threaded :precompile process and the game compile shaders in different orders, so
 * the same shader got different SPIR-V in each and the pre-built VkPipelineCache entries never matched
 * (Redmi Adreno 618: 0 of 47 shaders identical). A fixed table makes the SPIR-V the same everywhere.
 *
 * Hybrid path only. GPL Fast-Link (Turnip) keeps the upstream order: its existing caches stay valid, and
 * on the same phone the fixed table made the first z016u entry worse (4,968 ms of compiles vs 224 ms).
 *
 * Changing the table changes every Hybrid shader: bump HYBRID_MARKER_BASE in AppSettings.java.
 */
#include "dxso/dxso_util.h"

#include "dxso/dxso_include.h"


namespace dxvk {

  extern bool g_dxvkHasGpl;
  extern bool g_dxvkHasGplFastLink;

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
    constexpr uint32_t FixedSlotCount = 16;
  }

  uint32_t RegisterLinkerSlot(DxsoSemantic semantic) {
    // Lock, because games could be trying
    // to make multiple shaders at a time.
    std::lock_guard<dxvk::mutex> lock(g_linkerSlotMutex);

    // Decided once, at the first shader: the GPL circuit breaker may clear the flags later.
    static const bool useFixedSlots = !(g_dxvkHasGpl && g_dxvkHasGplFastLink);
    static uint32_t linkerSlotCount = [] {
      Logger::info(useFixedSlots ? "Varying locations: fixed table" : "Varying locations: first use (GPL)");
      return useFixedSlots ? FixedSlotCount : 0u;
    }();

    for (uint32_t i = 0; i < linkerSlotCount; i++) {
      if (g_linkerSlots[i] == semantic)
        return i;
    }

    if (linkerSlotCount == g_linkerSlots.size())
      throw DxvkError("RegisterLinkerSlot: out of varying slots");

    // Order-dependent again from here on; log it so the table can be extended.
    if (useFixedSlots) {
      Logger::warn(str::format("RegisterLinkerSlot: usage ", uint32_t(semantic.usage), " index ",
        semantic.usageIndex, " is not in the fixed table -> location ", linkerSlotCount));
    }

    g_linkerSlots[linkerSlotCount] = semantic;
    return linkerSlotCount++;
  }

}
