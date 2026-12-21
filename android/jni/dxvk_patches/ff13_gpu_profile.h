/* Unified non-overlapping mobile GPU/driver profile classifier for ff13-recomp DXVK.
 *
 * Classifies the active Vulkan physical device from measured driver properties & features
 * so Mali Legacy (G52/G57), Mali Modern (Valhall Gen 3-4 / 5th-Gen G610/G615/G710/G715/G720/Immortalis),
 * Mesa PanVK, Qualcomm Adreno Stock (6xx & 7xx+), Qualcomm Turnip, and Generic mobile GPUs
 * (Xclipse/PowerVR/Maleoon) each receive their own exact, verified, conflict-free settings.
 */
#ifndef FF13_GPU_PROFILE_H
#define FF13_GPU_PROFILE_H

#include <cstdint>
#include <cstring>

namespace ff13 {

enum GpuProfileId : int {
  GPU_PROFILE_GENERIC_MOBILE     = 0,
  GPU_PROFILE_ADRENO_TURNIP      = 1,
  GPU_PROFILE_ADRENO_STOCK_6XX   = 2,
  GPU_PROFILE_ADRENO_STOCK_7XX   = 3,
  GPU_PROFILE_MALI_LEGACY_PROP   = 4, /* Bifrost / Valhall Gen 1-2: G52, G57, G68, G76, G77 */
  GPU_PROFILE_MALI_MODERN_PROP   = 5, /* Valhall Gen 3-4 / 5th-Gen: G610, G615, G710, G715, G720, Immortalis */
  GPU_PROFILE_MALI_PANVK         = 6, /* Mesa PanVK on ARM Mali */
};

struct GpuProfileInput {
  uint32_t    vendorId;
  uint32_t    driverId;        /* VkDriverId (18=Turnip, 20=PanVK, 9=ARM proprietary, etc.) */
  uint32_t    apiVersion;      /* VK_MAKE_VERSION(major, minor, patch) */
  bool        shaderClipDist;  /* VkPhysicalDeviceFeatures::shaderClipDistance */
  const char* deviceName;
  const char* driverName;
};

struct GpuProfileConfig {
  GpuProfileId id;
  const char*  name;
  bool         isProprietaryMali;
  bool         isPanVk;
  bool         disableRobustness2;    /* ARM proprietary VBO sub-alloc zero-clamping guard */
  bool         allowGpl;              /* Allow VK_EXT_graphics_pipeline_library if fastLinking=1 */
  bool         preferEtc2OverBc;      /* Force hardware BC->ETC2/EAC over software-emulated BC (PanVK) */
  bool         maliLegacyStrictD3d9;  /* strictPow=1, floatEmu=1, lenientClear=0, invPos=1, samplerSpec=1 */
  bool         maliModernFastD3d9;    /* Fast Mali Valhall/5th-Gen: lenientClear=1, floatEmu=0, strictPow=0 */
  bool         disableSamplerSpec;    /* Qualcomm Adreno proprietary QGLCCompileToIRShader crash guard */
};

inline bool str_contains(const char* haystack, const char* needle) {
  return (haystack && needle && std::strstr(haystack, needle) != nullptr);
}

inline bool is_legacy_mali_name(const char* devName) {
  if (!devName) return false;
  /* Legacy Bifrost / Valhall Gen 1-2 models that benefit from the proven G99-stable strict preset */
  static const char* const kLegacyTokens[] = {
    "Mali-G31", "Mali-G51", "Mali-G52", "Mali-G57", "Mali-G68",
    "Mali-G71", "Mali-G72", "Mali-G76", "Mali-G77", "Mali-G78",
    "Mali-T7",  "Mali-T8"
  };
  for (const char* tok : kLegacyTokens) {
    if (std::strstr(devName, tok) != nullptr)
      return true;
  }
  return false;
}

inline bool is_adreno_7xx_or_newer(const char* devName) {
  if (!devName) return false;
  const char* p = std::strstr(devName, "Adreno");
  if (!p) return false;
  while (*p && (*p < '0' || *p > '9')) ++p;
  if (*p >= '7' && *p <= '9') return true;
  return false;
}

inline GpuProfileConfig classify_gpu_profile(const GpuProfileInput& in) {
  constexpr uint32_t kVendorArm      = 0x13B5u;
  constexpr uint32_t kVendorQualcomm = 0x5143u;
  constexpr uint32_t kDrvArmProp     = 9u;  /* VK_DRIVER_ID_ARM_PROPRIETARY */
  constexpr uint32_t kDrvMesaTurnip  = 18u; /* VK_DRIVER_ID_MESA_TURNIP */
  constexpr uint32_t kDrvMesaPanvk   = 20u; /* VK_DRIVER_ID_MESA_PANVK */
  constexpr uint32_t kVk13           = (1u << 22) | (3u << 12);

  GpuProfileConfig out{};
  out.id       = GPU_PROFILE_GENERIC_MOBILE;
  out.name     = "Generic-Mobile";
  out.allowGpl = true;

  const bool isPanVk =
    (in.driverId == kDrvMesaPanvk) ||
    str_contains(in.deviceName, "PanVK") ||
    str_contains(in.deviceName, "panvk") ||
    str_contains(in.deviceName, "Panfrost") ||
    str_contains(in.driverName, "panvk") ||
    str_contains(in.driverName, "PanVK") ||
    str_contains(in.driverName, "panfrost");

  const bool isTurnip =
    (in.driverId == kDrvMesaTurnip) ||
    str_contains(in.deviceName, "Turnip") ||
    str_contains(in.driverName, "turnip") ||
    str_contains(in.driverName, "Turnip") ||
    (in.vendorId == kVendorQualcomm && str_contains(in.driverName, "Mesa"));

  if (isPanVk) {
    out.id               = GPU_PROFILE_MALI_PANVK;
    out.name             = "Mali-PanVK";
    out.isPanVk          = true;
    out.allowGpl         = false; /* PanVK 4-part GPL causes blackscreen & RAM bloat */
    out.preferEtc2OverBc = true;  /* Skip PanVK software BC emulation; use hardware ETC2/EAC (-1 GB RAM) */
    return out;
  }

  if (isTurnip) {
    out.id       = GPU_PROFILE_ADRENO_TURNIP;
    out.name     = "Adreno-Turnip";
    out.allowGpl = true;
    return out;
  }

  if (in.vendorId == kVendorQualcomm) {
    const bool is7xx = is_adreno_7xx_or_newer(in.deviceName);
    out.id                 = is7xx ? GPU_PROFILE_ADRENO_STOCK_7XX : GPU_PROFILE_ADRENO_STOCK_6XX;
    out.name               = is7xx ? "Adreno-Stock-7xx" : "Adreno-Stock-6xx";
    out.allowGpl           = true; /* Dynamically gated on fastLinking=1 */
    out.disableSamplerSpec = true; /* Prevent QGLCCompileToIRShader SIGSEGV */
    return out;
  }

  const bool isPropMali =
    (in.driverId == kDrvArmProp) ||
    (in.vendorId == kVendorArm && !isPanVk && !isTurnip && !str_contains(in.driverName, "Mesa"));

  if (isPropMali) {
    out.isProprietaryMali  = true;
    out.disableRobustness2 = true; /* Prevent ARM VBO zero-clamping on sub-allocated slices */
    out.allowGpl           = false;

    const bool legacy =
      !in.shaderClipDist ||
      (in.apiVersion < kVk13) ||
      is_legacy_mali_name(in.deviceName);

    if (legacy) {
      out.id                   = GPU_PROFILE_MALI_LEGACY_PROP;
      out.name                 = "Mali-Legacy-Proprietary";
      out.maliLegacyStrictD3d9 = true;
    } else {
      out.id                 = GPU_PROFILE_MALI_MODERN_PROP;
      out.name               = "Mali-Modern-Proprietary";
      out.maliModernFastD3d9 = true;
    }
    return out;
  }

  return out;
}

} // namespace ff13

#endif /* FF13_GPU_PROFILE_H */
