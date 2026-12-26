/* Unified non-overlapping Stock vs. Custom Android GPU/driver classifier for ff13-recomp DXVK.
 *
 * Strictly separates System Stock Vulkan drivers from Custom AdrenoTools drivers and maps
 * each major custom driver family individually (verified directly against real release packages):
 *   - Stock paths (DRIVER_ORIGIN_STOCK):
 *       Stock-Adreno-6xx, Stock-Adreno-7xx, Stock-Mali-Legacy, Stock-Mali-Modern,
 *       Stock-PowerVR, Stock-Generic
 *   - Custom paths (DRIVER_ORIGIN_CUSTOM):
 *       Custom-Qualcomm-AdPkg     (K11MCH1 Qualcomm proprietary v800..v840, QGLC notllvm-glnext)
 *       Custom-Turnip-Kimchi      (K11MCH1 Mesa Turnip regular / a8xx, vulkan.ad07xx.so)
 *       Custom-Turnip-Kimchi-GMEM (K11MCH1 _Gmem hard-baked GMEM)
 *       Custom-Turnip-Kimchi-SYSMEM (K11MCH1 _Sysmem hard-baked SYSMEM)
 *       Custom-Turnip-MrPurple    (MrPurple666 purple-turnip, vulkan.purple.so / PurpleVK)
 *       Custom-Turnip-WeabChan    (Weab-chan freedreno_turnip-CI, vulkan.ad07XX.so)
 *       Custom-Turnip-Whitebelyash (whitebelyash mainline/gen8 Turnip, libvulkan_freedreno.so)
 *       Custom-Turnip-Nihui       (nihui mesa-turnip-android-driver, libvulkan_freedreno.so)
 *       Custom-Turnip-Generic     (any other Mesa Turnip build)
 *       Custom-PanVK-FristOneRR   (FristOneRR PanVK: v4.0+ Kraid GPU BC->ASTC/EAC vs <4.0 ETC2)
 *       Custom-PanVK-Zenithblue   (zenithblue panvk-kbase: v26.3+/lowmem AFBC/AFRC BC vs older)
 *       Custom-PanVK-JimVulkan    (JimVulkan mali-panvk: upstream Mesa -> hardware BC->ETC2/EAC)
 *       Custom-PanVK-Generic      (any other Mesa PanVK -> safe hardware BC->ETC2/EAC)
 *       Custom-Unknown            (unrecognized custom ICD)
 */
#ifndef FF13_GPU_PROFILE_H
#define FF13_GPU_PROFILE_H

#include <cctype>
#include <cstdint>
#include <cstring>

namespace ff13 {

enum GpuDriverOrigin : int {
  DRIVER_ORIGIN_STOCK  = 0,
  DRIVER_ORIGIN_CUSTOM = 1,
};

enum CustomDriverKind : int {
  CUSTOM_DRIVER_NONE                = 0,
  CUSTOM_DRIVER_QUALCOMM_ADPKG      = 1,
  CUSTOM_DRIVER_TURNIP_KIMCHI       = 2,
  CUSTOM_DRIVER_TURNIP_KIMCHI_GMEM  = 3,
  CUSTOM_DRIVER_TURNIP_KIMCHI_SYSMEM= 4,
  CUSTOM_DRIVER_TURNIP_MRPURPLE     = 5,
  CUSTOM_DRIVER_TURNIP_WEABCHAN     = 6,
  CUSTOM_DRIVER_TURNIP_WHITEBELYASH = 7,
  CUSTOM_DRIVER_TURNIP_NIHUI        = 8,
  CUSTOM_DRIVER_TURNIP_GENERIC      = 9,
  CUSTOM_DRIVER_PANVK_FRISTONERR    = 10,
  CUSTOM_DRIVER_PANVK_ZENITHBLUE    = 11,
  CUSTOM_DRIVER_PANVK_JIMVULKAN     = 12,
  CUSTOM_DRIVER_PANVK_GENERIC       = 13,
  CUSTOM_DRIVER_UNKNOWN             = 14,
};

enum GpuProfileId : int {
  /* Stock System Vulkan profiles */
  GPU_PROFILE_STOCK_GENERIC               = 0,
  GPU_PROFILE_STOCK_ADRENO_6XX            = 1,
  GPU_PROFILE_STOCK_ADRENO_7XX            = 2,
  GPU_PROFILE_STOCK_MALI_LEGACY           = 3, /* Bifrost / Valhall Gen 1-2: G52, G57, G68, G76, G77 */
  GPU_PROFILE_STOCK_MALI_MODERN           = 4, /* Valhall Gen 3-4 / 5th-Gen: G610, G615, G710, G715, G720, Immortalis */
  GPU_PROFILE_STOCK_POWERVR               = 5, /* Imagination PowerVR B-Series / Rogue (e.g. BXM-8-256 / Dimensity 7025) */
  /* Custom AdrenoTools Vulkan driver profiles */
  GPU_PROFILE_CUSTOM_QUALCOMM_ADPKG       = 10,
  GPU_PROFILE_CUSTOM_TURNIP_KIMCHI        = 11,
  GPU_PROFILE_CUSTOM_TURNIP_KIMCHI_GMEM   = 12,
  GPU_PROFILE_CUSTOM_TURNIP_KIMCHI_SYSMEM = 13,
  GPU_PROFILE_CUSTOM_TURNIP_MRPURPLE      = 14,
  GPU_PROFILE_CUSTOM_TURNIP_WEABCHAN      = 15,
  GPU_PROFILE_CUSTOM_TURNIP_WHITEBELYASH  = 16,
  GPU_PROFILE_CUSTOM_TURNIP_NIHUI         = 17,
  GPU_PROFILE_CUSTOM_TURNIP_GENERIC       = 18,
  GPU_PROFILE_CUSTOM_PANVK_FRISTONERR     = 19,
  GPU_PROFILE_CUSTOM_PANVK_ZENITHBLUE     = 20,
  GPU_PROFILE_CUSTOM_PANVK_JIMVULKAN      = 21,
  GPU_PROFILE_CUSTOM_PANVK_GENERIC        = 22,
  GPU_PROFILE_CUSTOM_UNKNOWN              = 23,
};

struct GpuProfileInput {
  uint32_t    vendorId;
  uint32_t    driverId;         /* VkDriverId (8=Qualcomm, 9=ARM, 18=Turnip, 20=PanVK) */
  uint32_t    apiVersion;       /* VK_MAKE_VERSION(major, minor, patch) */
  bool        shaderClipDist;   /* VkPhysicalDeviceFeatures::shaderClipDistance */
  bool        isCustomDriver;   /* true when loaded via libadrenotools (FF13_GPU_DRIVER) */
  const char* deviceName;
  const char* driverName;
  const char* driverInfo;       /* VkPhysicalDeviceDriverProperties::driverInfo */
  const char* customKindHint;   /* FF13_GPU_DRIVER_KIND from GpuDrivers.java */
  const char* customMetaName;   /* FF13_GPU_DRIVER_META_NAME */
  const char* customMetaAuthor; /* FF13_GPU_DRIVER_META_AUTHOR */
  const char* customMetaVersion;/* FF13_GPU_DRIVER_META_VER */
  const char* customLibName;    /* FF13_GPU_DRIVER_LIB_NAME */
};

struct GpuProfileConfig {
  GpuProfileId     id;
  GpuDriverOrigin  origin;
  CustomDriverKind customKind;
  const char*      name;
  const char*      originName;
  bool             isProprietaryMali;
  bool             isPanVk;
  bool             isTurnip;
  bool             isQualcommProprietary;
  bool             disableRobustness2;    /* ARM proprietary VBO sub-alloc zero-clamping guard */
  /* Allow VK_EXT_graphics_pipeline_library if fastLinking=1. Off for Turnip: its pre-compile builds each shader with
   * all specialization constants 0, which none of the 12,679 pipelines of the seed use, so every pipeline was compiled
   * during the game (400-1,150 per session, 7-20 ms each) and never recorded. The Hybrid path uses the seed. */
  bool             allowGpl;
  bool             preferEtc2OverBc;      /* Force hardware BC->ETC2/EAC over uncompressed SW BC */
  bool             maliLegacyStrictD3d9;  /* strictPow=1, floatEmu=1, lenientClear=0, invPos=1, samplerSpec=1 */
  bool             maliModernFastD3d9;    /* Fast Mali Valhall/5th-Gen: lenientClear=1, floatEmu=0, strictPow=0 */
  bool             disableSamplerSpec;    /* Qualcomm QGLCCompileToIRShader SIGSEGV guard (Stock & AdPkg) */
  bool             useMesaShaderCache;    /* Mesa Turnip / PanVK disk shader cache */
  bool             preferZeroStutterAsync;/* Prefer Full 3D Async (non-UI) for non-GPL drivers */
  bool             tuDebugHardcoded;      /* Turnip build has hard-baked GMEM/SYSMEM binning */
  uint32_t         gameplayWarmWorkers;   /* Silent state-cache workers during Hybrid-prewarmed gameplay */
  /* Per-path runtime policies. A zero-initialised field means the Beta 14 behaviour, which is the
   * last build measured stable on Helio G99 / Mali-G57 (Infinix X6837: 36-41 FPS at 720p). */
  uint32_t         bufferLockPolicy;      /* BufferLockPolicy: VB/IB placement and Lock() flag upgrades */
  bool             csThreadBigCorePin;    /* Keep DxvkCsThread on big cores (SoCs with >= 3 big cores only) */
  bool             warmWorkersLoadingOnly;/* Gameplay state-cache workers run only right after shader creation */
  uint32_t         precompileMaxWorkers;  /* :precompile state-cache worker cap; 0 = generic policy (6, low-RAM 2) */
  bool             skipMandatoryPrecompile;/* Skip 16K upfront :precompile when driver OOMs/stalls (compile on-demand async) */
  bool             volatilePipelineCache; /* Gameplay VkPipelineCache stays in memory: never loaded from or saved to disk */
  bool             compactMemory;         /* Beta 24 memory policy: evictManagedOnUnlock, 32 MiB chunks + empty-chunk
                                           * reclaim, speculative pipelines destroyed after warming the cache */
  bool             uiRangeUpload;         /* 2D batcher locks upload only the appended vertices, not all 358,400 bytes
                                           * (runtime/graphics/d3d9_bridge.cpp); ignored by the split buffer policy */
  bool             asyncVisibleFirst;     /* Async compiler takes pipelines that are still being drawn before older
                                           * requests, so characters appear sooner (no upfront pre-compile) */
};

/* Vertex/index buffer policy applied by runtime/graphics/d3d9_bridge.cpp. */
enum BufferLockPolicy : uint32_t {
  /* Beta 14: every MANAGED/DEFAULT (non-SWVP) buffer is DYNAMIC|WRITEONLY (DXVK DIRECT map mode) and
   * whole-buffer write locks become DISCARD. FF13's 358,400-byte 2D/HUD vertex buffer, locked before
   * every 2D element, is renamed instead of copied (same as FF13Fix's DYNAMIC + DiscardUIVertexBuffer). */
  BUFFER_LOCK_POLICY_DIRECT = 0,
  /* Beta 15-17: buffers > 256 KiB that the guest did not create DYNAMIC use DXVK BUFFER map mode, so each
   * lock is a staging copy + copyBuffer (ends the render pass); partial <= 256 KiB locks become full DISCARD. */
  BUFFER_LOCK_POLICY_SPLIT  = 1,
  /* Beta 14 placement (no staging copies) + Beta 15 full-DISCARD upgrade of partial <= 256 KiB locks. */
  BUFFER_LOCK_POLICY_HYBRID = 2,
  BUFFER_LOCK_POLICY_COUNT
};

inline const char* buffer_lock_policy_name(uint32_t policy) {
  switch (policy) {
    case BUFFER_LOCK_POLICY_DIRECT: return "direct";
    case BUFFER_LOCK_POLICY_SPLIT:  return "split";
    case BUFFER_LOCK_POLICY_HYBRID: return "hybrid";
    default:                        return "?";
  }
}

inline bool str_contains_ci(const char* haystack, const char* needle) {
  if (!haystack || !needle || !needle[0]) return false;
  const size_t nlen = std::strlen(needle);
  for (const char* p = haystack; *p; ++p) {
    size_t i = 0;
    while (i < nlen && p[i] != '\0' &&
           std::tolower(static_cast<unsigned char>(p[i])) ==
           std::tolower(static_cast<unsigned char>(needle[i]))) {
      ++i;
    }
    if (i == nlen) return true;
  }
  return false;
}

inline bool str_eq_ci(const char* a, const char* b) {
  if (!a || !b) return false;
  while (*a && *b) {
    if (std::tolower(static_cast<unsigned char>(*a)) !=
        std::tolower(static_cast<unsigned char>(*b)))
      return false;
    ++a;
    ++b;
  }
  return *a == '\0' && *b == '\0';
}

/* Case-insensitive search for a model token that is not followed by another digit
 * ("Mali-G71" matches "Mali-G71 MP8" but not "Mali-G710 MC10"). */
inline bool str_contains_model_token_ci(const char* haystack, const char* token) {
  if (!haystack || !token || !token[0]) return false;
  const size_t tlen = std::strlen(token);
  for (const char* p = haystack; *p; ++p) {
    size_t i = 0;
    while (i < tlen && p[i] != '\0' &&
           std::tolower(static_cast<unsigned char>(p[i])) ==
           std::tolower(static_cast<unsigned char>(token[i]))) {
      ++i;
    }
    if (i == tlen && !(p[i] >= '0' && p[i] <= '9'))
      return true;
  }
  return false;
}

inline bool is_legacy_mali_name(const char* devName) {
  if (!devName) return false;
  /* Bifrost / Valhall Gen 1-2 models; G310/G510/G710/G720 (Valhall Gen 3+) must not match. */
  static const char* const kLegacyModelTokens[] = {
    "Mali-G31", "Mali-G51", "Mali-G52", "Mali-G57", "Mali-G68",
    "Mali-G71", "Mali-G72", "Mali-G76", "Mali-G77", "Mali-G78"
  };
  for (const char* tok : kLegacyModelTokens) {
    if (str_contains_model_token_ci(devName, tok))
      return true;
  }
  /* Midgard families (T7xx / T8xx) are matched by prefix on purpose. */
  return str_contains_ci(devName, "Mali-T7") || str_contains_ci(devName, "Mali-T8");
}

inline bool is_adreno_7xx_or_newer(const char* devName) {
  if (!devName) return false;
  const char* p = std::strstr(devName, "Adreno");
  if (!p) return false;
  while (*p && (*p < '0' || *p > '9')) ++p;
  return (*p >= '7' && *p <= '9');
}

/* Extracts major version integer after 'v'/'V' (e.g., "v4.0.1" -> 4, "V.3.5" -> 3),
 * ignoring Vulkan strings like "vk1.4" / "Vulkan 1.4". Returns -1 if not found. */
inline int parse_major_version_v(const char* s) {
  if (!s) return -1;
  for (const char* p = s; *p; ++p) {
    char c = static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
    if (c != 'v') continue;
    if (p > s && std::isalpha(static_cast<unsigned char>(p[-1]))) continue;
    const char* q = p + 1;
    if (*q == 'k' || *q == 'K' || *q == 'u' || *q == 'U') continue;
    if (*q == '.') ++q;
    if (*q >= '0' && *q <= '9') {
      int val = 0;
      while (*q >= '0' && *q <= '9') {
        val = val * 10 + (*q - '0');
        ++q;
      }
      return val;
    }
  }
  return -1;
}

inline bool fristonerr_has_compressed_bc(const GpuProfileInput& in) {
  /* FristOneRR PanVK v4.0.0+ introduces the Kraid compiler and GPU-side BC->ASTC/EAC
   * compressed texture conversion (README explicitly advises not to double-emulate BC). */
  if (str_contains_ci(in.driverInfo, "kraid") || str_contains_ci(in.customMetaName, "kraid"))
    return true;
  int maj = parse_major_version_v(in.customMetaVersion);
  if (maj >= 4) return true;
  maj = parse_major_version_v(in.customMetaName);
  if (maj >= 4) return true;
  maj = parse_major_version_v(in.driverInfo);
  if (maj >= 4) return true;
  return false;
}

inline bool zenithblue_has_compressed_bc(const GpuProfileInput& in) {
  /* Only zenithblue-oss/panvk-kbase-android explicit lowmem / beta.18 AFBC/AFRC builds
   * decode BC into compact GPU shadow images. Do NOT match generic Mesa "26.3"/"27."
   * strings (e.g. PanVK faux123 universal 26.3.0-devel), which lack lowmem BC and bloat
   * RAM to >2.0 GB unless hardware BC->ETC2/EAC transcoding stays enabled. */
  const char* fields[4] = {
    in.customMetaVersion, in.customMetaName, in.driverInfo, in.customKindHint
  };
  for (const char* f : fields) {
    if (!f) continue;
    if (str_contains_ci(f, "lowmem") ||
        str_contains_ci(f, "beta.18")) {
      return true;
    }
  }
  return false;
}

inline CustomDriverKind resolve_custom_kind(const GpuProfileInput& in,
                                            bool isPanVk,
                                            bool isTurnip,
                                            bool isQualcommProp) {
  /* 1. Explicit hint from GpuDrivers.java (derived from meta.json + zip contents) */
  if (in.customKindHint && in.customKindHint[0]) {
    if (str_eq_ci(in.customKindHint, "qualcomm_adpkg"))       return CUSTOM_DRIVER_QUALCOMM_ADPKG;
    if (str_eq_ci(in.customKindHint, "turnip_kimchi_gmem"))   return CUSTOM_DRIVER_TURNIP_KIMCHI_GMEM;
    if (str_eq_ci(in.customKindHint, "turnip_kimchi_sysmem")) return CUSTOM_DRIVER_TURNIP_KIMCHI_SYSMEM;
    if (str_eq_ci(in.customKindHint, "turnip_kimchi"))        return CUSTOM_DRIVER_TURNIP_KIMCHI;
    if (str_eq_ci(in.customKindHint, "turnip_mrpurple"))      return CUSTOM_DRIVER_TURNIP_MRPURPLE;
    if (str_eq_ci(in.customKindHint, "turnip_weabchan"))      return CUSTOM_DRIVER_TURNIP_WEABCHAN;
    if (str_eq_ci(in.customKindHint, "turnip_whitebelyash"))  return CUSTOM_DRIVER_TURNIP_WHITEBELYASH;
    if (str_eq_ci(in.customKindHint, "turnip_nihui"))         return CUSTOM_DRIVER_TURNIP_NIHUI;
    if (str_eq_ci(in.customKindHint, "turnip_generic"))       return CUSTOM_DRIVER_TURNIP_GENERIC;
    if (str_eq_ci(in.customKindHint, "panvk_fristonerr"))     return CUSTOM_DRIVER_PANVK_FRISTONERR;
    if (str_eq_ci(in.customKindHint, "panvk_zenithblue"))     return CUSTOM_DRIVER_PANVK_ZENITHBLUE;
    if (str_eq_ci(in.customKindHint, "panvk_jimvulkan"))      return CUSTOM_DRIVER_PANVK_JIMVULKAN;
    if (str_eq_ci(in.customKindHint, "panvk_generic"))        return CUSTOM_DRIVER_PANVK_GENERIC;
  }

  /* 2. Runtime Vulkan properties + meta.json / .so fallback */
  if (isPanVk) {
    if (str_contains_ci(in.customMetaName, "faux123") ||
        str_contains_ci(in.customMetaAuthor, "faux123"))
      return CUSTOM_DRIVER_PANVK_GENERIC;
    if (str_contains_ci(in.customMetaAuthor, "FristOneRR") ||
        str_contains_ci(in.customMetaName, "FristOneRR") ||
        str_contains_ci(in.driverInfo, "FristOneRR"))
      return CUSTOM_DRIVER_PANVK_FRISTONERR;
    if (str_contains_ci(in.customMetaAuthor, "panvk-kbase") ||
        str_contains_ci(in.customMetaAuthor, "zenithblue") ||
        str_contains_ci(in.customMetaName, "panvk-kbase") ||
        str_contains_ci(in.driverInfo, "PanVK-kbase") ||
        str_contains_ci(in.customMetaVersion, "p01"))
      return CUSTOM_DRIVER_PANVK_ZENITHBLUE;
    if (str_contains_ci(in.customMetaAuthor, "JimVulkan") ||
        str_contains_ci(in.customMetaName, "Bifrost and Valhall"))
      return CUSTOM_DRIVER_PANVK_JIMVULKAN;
    return CUSTOM_DRIVER_PANVK_GENERIC;
  }

  if (isTurnip) {
    if (str_contains_ci(in.customLibName, "purple") ||
        str_contains_ci(in.customMetaAuthor, "purple") ||
        str_contains_ci(in.customMetaName, "purple") ||
        str_contains_ci(in.driverInfo, "Purple"))
      return CUSTOM_DRIVER_TURNIP_MRPURPLE;
    if (str_contains_ci(in.customMetaAuthor, "whitebelyash") ||
        str_contains_ci(in.customMetaName, "Mainline Turnip") ||
        str_contains_ci(in.customMetaName, "Stable Turnip"))
      return CUSTOM_DRIVER_TURNIP_WHITEBELYASH;
    if (str_contains_ci(in.customMetaAuthor, "KIMCHI") ||
        str_contains_ci(in.customMetaName, "KIMCHI") ||
        (in.customLibName && std::strcmp(in.customLibName, "vulkan.ad07xx.so") == 0)) {
      if (str_contains_ci(in.customMetaName, "GMEM"))   return CUSTOM_DRIVER_TURNIP_KIMCHI_GMEM;
      if (str_contains_ci(in.customMetaName, "SYSMEM")) return CUSTOM_DRIVER_TURNIP_KIMCHI_SYSMEM;
      return CUSTOM_DRIVER_TURNIP_KIMCHI;
    }
    if ((in.customLibName && std::strcmp(in.customLibName, "vulkan.ad07XX.so") == 0) ||
        str_contains_ci(in.customMetaAuthor, "weab"))
      return CUSTOM_DRIVER_TURNIP_WEABCHAN;
    if (str_contains_ci(in.customMetaAuthor, "nihui") ||
        str_contains_ci(in.customMetaName, "mesa-turnip-android"))
      return CUSTOM_DRIVER_TURNIP_NIHUI;
    return CUSTOM_DRIVER_TURNIP_GENERIC;
  }

  if (isQualcommProp || str_contains_ci(in.customLibName, "vulkan.adreno.so")) {
    return CUSTOM_DRIVER_QUALCOMM_ADPKG;
  }

  return CUSTOM_DRIVER_UNKNOWN;
}

inline GpuProfileConfig classify_gpu_profile(const GpuProfileInput& in) {
  constexpr uint32_t kVendorArm       = 0x13B5u;
  constexpr uint32_t kVendorQualcomm  = 0x5143u;
  constexpr uint32_t kVendorImgTec    = 0x1010u;
  constexpr uint32_t kDrvQualcommProp = 8u;  /* VK_DRIVER_ID_QUALCOMM_PROPRIETARY */
  constexpr uint32_t kDrvArmProp      = 9u;  /* VK_DRIVER_ID_ARM_PROPRIETARY */
  constexpr uint32_t kDrvMesaTurnip   = 18u; /* VK_DRIVER_ID_MESA_TURNIP */
  constexpr uint32_t kDrvMesaPanvk    = 20u; /* VK_DRIVER_ID_MESA_PANVK */
  constexpr uint32_t kVk13            = (1u << 22) | (3u << 12);

  const bool isPanVk =
    (in.driverId == kDrvMesaPanvk) ||
    str_contains_ci(in.deviceName, "PanVK") ||
    str_contains_ci(in.deviceName, "Panfrost") ||
    str_contains_ci(in.driverName, "panvk") ||
    str_contains_ci(in.driverName, "panfrost");

  const bool isTurnip =
    (in.driverId == kDrvMesaTurnip) ||
    str_contains_ci(in.deviceName, "Turnip") ||
    str_contains_ci(in.driverName, "turnip") ||
    (in.vendorId == kVendorQualcomm && str_contains_ci(in.driverName, "Mesa"));

  const bool isQualcommProp =
    !isTurnip && ((in.driverId == kDrvQualcommProp) || (in.vendorId == kVendorQualcomm));

  /* Any Turnip / PanVK ICD is always treated as Custom even if isCustomDriver flag wasn't set. */
  const bool isCustom = in.isCustomDriver || isTurnip || isPanVk;

  GpuProfileConfig out{};

  if (isCustom) {
    out.origin     = DRIVER_ORIGIN_CUSTOM;
    out.originName = "Custom";
    out.customKind = resolve_custom_kind(in, isPanVk, isTurnip, isQualcommProp);

    switch (out.customKind) {
      case CUSTOM_DRIVER_QUALCOMM_ADPKG:
        out.id                     = GPU_PROFILE_CUSTOM_QUALCOMM_ADPKG;
        out.name                   = "Custom-Qualcomm-AdPkg";
        out.isQualcommProprietary  = true;
        out.allowGpl               = true;  /* Gated on fastLinking=1 */
        out.disableSamplerSpec     = true;  /* QGLC notllvm-glnext SIGSEGV guard */
        out.useMesaShaderCache     = false; /* Proprietary QGLC, NOT Mesa */
        out.preferZeroStutterAsync = false; /* Flicker-free SAFE_VFX_SHADOW default */
        return out;

      case CUSTOM_DRIVER_TURNIP_KIMCHI:
        out.id                     = GPU_PROFILE_CUSTOM_TURNIP_KIMCHI;
        out.name                   = "Custom-Turnip-Kimchi";
        out.isTurnip               = true;
        out.allowGpl               = false; /* see allowGpl */
        out.useMesaShaderCache     = true;
        return out;

      case CUSTOM_DRIVER_TURNIP_KIMCHI_GMEM:
        out.id                     = GPU_PROFILE_CUSTOM_TURNIP_KIMCHI_GMEM;
        out.name                   = "Custom-Turnip-Kimchi-GMEM";
        out.isTurnip               = true;
        out.allowGpl               = false; /* see allowGpl */
        out.useMesaShaderCache     = true;
        out.tuDebugHardcoded       = true;
        return out;

      case CUSTOM_DRIVER_TURNIP_KIMCHI_SYSMEM:
        out.id                     = GPU_PROFILE_CUSTOM_TURNIP_KIMCHI_SYSMEM;
        out.name                   = "Custom-Turnip-Kimchi-SYSMEM";
        out.isTurnip               = true;
        out.allowGpl               = false; /* see allowGpl */
        out.useMesaShaderCache     = true;
        out.tuDebugHardcoded       = true;
        return out;

      case CUSTOM_DRIVER_TURNIP_MRPURPLE:
        out.id                     = GPU_PROFILE_CUSTOM_TURNIP_MRPURPLE;
        out.name                   = "Custom-Turnip-MrPurple";
        out.isTurnip               = true;
        out.allowGpl               = false; /* see allowGpl */
        out.useMesaShaderCache     = true;
        return out;

      case CUSTOM_DRIVER_TURNIP_WEABCHAN:
        out.id                     = GPU_PROFILE_CUSTOM_TURNIP_WEABCHAN;
        out.name                   = "Custom-Turnip-WeabChan";
        out.isTurnip               = true;
        out.allowGpl               = false; /* see allowGpl */
        out.useMesaShaderCache     = true;
        out.tuDebugHardcoded       = str_contains_ci(in.customMetaName, "experimental");
        return out;

      case CUSTOM_DRIVER_TURNIP_WHITEBELYASH:
        out.id                     = GPU_PROFILE_CUSTOM_TURNIP_WHITEBELYASH;
        out.name                   = "Custom-Turnip-Whitebelyash";
        out.isTurnip               = true;
        out.allowGpl               = false; /* see allowGpl */
        out.useMesaShaderCache     = true;
        return out;

      case CUSTOM_DRIVER_TURNIP_NIHUI:
        out.id                     = GPU_PROFILE_CUSTOM_TURNIP_NIHUI;
        out.name                   = "Custom-Turnip-Nihui";
        out.isTurnip               = true;
        out.allowGpl               = false; /* see allowGpl */
        out.useMesaShaderCache     = true;
        return out;

      case CUSTOM_DRIVER_TURNIP_GENERIC:
        out.id                     = GPU_PROFILE_CUSTOM_TURNIP_GENERIC;
        out.name                   = "Custom-Turnip-Generic";
        out.isTurnip               = true;
        out.allowGpl               = false; /* see allowGpl */
        out.useMesaShaderCache     = true;
        return out;

      case CUSTOM_DRIVER_PANVK_FRISTONERR:
        out.id                     = GPU_PROFILE_CUSTOM_PANVK_FRISTONERR;
        out.name                   = "Custom-PanVK-FristOneRR";
        out.isPanVk                = true;
        out.allowGpl               = false; /* PanVK 4-part GPL unstable on mobile Mali */
        out.preferEtc2OverBc       = !fristonerr_has_compressed_bc(in);
        out.useMesaShaderCache     = true;
        out.preferZeroStutterAsync = false;
        out.csThreadBigCorePin     = true;  /* d3d9_bridge only pins when nbig >= 3 (e.g. Dimensity 7300 4xA78; 2-big G99 stays unpinned) */
        return out;

      case CUSTOM_DRIVER_PANVK_ZENITHBLUE:
        out.id                     = GPU_PROFILE_CUSTOM_PANVK_ZENITHBLUE;
        out.name                   = "Custom-PanVK-Zenithblue";
        out.isPanVk                = true;
        out.allowGpl               = false;
        out.preferEtc2OverBc       = !zenithblue_has_compressed_bc(in);
        out.useMesaShaderCache     = true;
        out.preferZeroStutterAsync = false;
        out.csThreadBigCorePin     = true;
        return out;

      case CUSTOM_DRIVER_PANVK_JIMVULKAN:
        out.id                     = GPU_PROFILE_CUSTOM_PANVK_JIMVULKAN;
        out.name                   = "Custom-PanVK-JimVulkan";
        out.isPanVk                = true;
        out.allowGpl               = false;
        out.preferEtc2OverBc       = true;  /* Upstream Mesa PanVK lacks ASTC/AFBC lowmem BC */
        out.useMesaShaderCache     = true;
        out.preferZeroStutterAsync = false;
        out.csThreadBigCorePin     = true;
        return out;

      case CUSTOM_DRIVER_PANVK_GENERIC:
        out.id                     = GPU_PROFILE_CUSTOM_PANVK_GENERIC;
        out.name                   = "Custom-PanVK-Generic";
        out.isPanVk                = true;
        out.allowGpl               = false;
        out.preferEtc2OverBc       = true;
        out.useMesaShaderCache     = true;
        out.preferZeroStutterAsync = false;
        out.csThreadBigCorePin     = true;
        /* Helio G99, Beta 28, same phone and place: 640 MB of Vulkan memory reserved for 303 MB in use, against 288 MB
         * with the stock driver, and every 2D element still copied the whole vertex buffer. */
        out.compactMemory          = true;
        out.uiRangeUpload          = true;
        return out;

      default:
        out.id                     = GPU_PROFILE_CUSTOM_UNKNOWN;
        out.name                   = "Custom-Unknown";
        out.allowGpl               = true;
        out.preferZeroStutterAsync = false;
        return out;
    }
  }

  /* ---- System Stock Vulkan Baseline (Universal) ---- */
  out.origin                 = DRIVER_ORIGIN_STOCK;
  out.originName             = "Stock";
  out.customKind             = CUSTOM_DRIVER_NONE;
  out.useMesaShaderCache     = false;
  out.preferZeroStutterAsync = false; /* Flicker-free SAFE_VFX_SHADOW default (avoids opaque smearing) */

  if (isQualcommProp) {
    const bool is7xx = is_adreno_7xx_or_newer(in.deviceName);
    out.id                    = is7xx ? GPU_PROFILE_STOCK_ADRENO_7XX : GPU_PROFILE_STOCK_ADRENO_6XX;
    out.name                  = is7xx ? "Stock-Adreno-7xx" : "Stock-Adreno-6xx";
    out.isQualcommProprietary = true;
    out.allowGpl              = is7xx; /* Only allow GPL probe on Adreno 7xx/8xx+ (6xx Stock lacks fastLinking) */
    out.disableSamplerSpec    = true;  /* Prevent QGLCCompileToIRShader SIGSEGV */
    /* The only path with a measured gain from one gameplay materialization worker
     * (Beta 15, Redmi 2209116AG Adreno 618 Stock: 51-58 FPS). Every other path runs 0. */
    out.gameplayWarmWorkers   = 1u;
    /* realme RMX3371 (Adreno 650) Beta 17: the always-on worker trailed by 1,777-2,628 pipelines and
     * T1 waited 400 ms for it 4 times. Run it only right after the game creates shaders (zone loads,
     * new battle effects) and never block T1 for it. */
    out.warmWorkersLoadingOnly = true;
    out.uiRangeUpload          = !is7xx; /* A/B on Redmi 2209116AG (Adreno 618); 7xx has no device test yet */
    return out;
  }

  const bool isPropMali =
    (in.driverId == kDrvArmProp) ||
    (in.vendorId == kVendorArm && !str_contains_ci(in.driverName, "Mesa"));

  if (isPropMali) {
    out.isProprietaryMali  = true;
    out.disableRobustness2 = true; /* Prevent ARM VBO zero-clamping on sub-allocated slices */
    out.allowGpl           = false;

    /* Note: Modern ARM Mali Valhall Gen 4 GPUs (e.g. Mali-G615 MC2 on Dimensity 7300,
     * Driver 44.1.0, Vulkan 1.3.247) still report shaderClipDistance=0; DXSO ClipDistance
     * omission is independently gated on features.shaderClipDistance, so do NOT classify
     * Vulkan 1.3+ modern Mali GPUs as legacy just because shaderClipDist == false. */
    const bool legacy =
      (in.apiVersion < kVk13) ||
      is_legacy_mali_name(in.deviceName);

    if (legacy) {
      out.id                     = GPU_PROFILE_STOCK_MALI_LEGACY;
      out.name                   = "Stock-Mali-Legacy";
      out.maliLegacyStrictD3d9   = true;
      /* 1 LITTLE-core loading-only worker (nice +12, 1.5 s window after shader creation, T1 never
       * waits, automatically 0 on <= 4.5 GB low-RAM devices) mirrors Stock-Mali-Modern & Stock-Adreno
       * so zone/battle loads pre-materialize warm pipelines off DxvkCsThread instead of stalling
       * Helio G99 / Mali-G57 down to 4 FPS (Beta 20/21 logs: 37-51 s sync_pipes). Keeps Beta 14
       * direct VB/IB and unpinned DxvkCsThread untouched. */
      out.gameplayWarmWorkers    = 1u;
      out.warmWorkersLoadingOnly = true;
      /* Measured on this path only (Helio G99, Beta 23 -> 24: RSS+swap 2,072 -> 1,285 MB at minute 3,
       * 40.1 -> 38.6 FPS 3D avg). Other paths keep Beta 23 behaviour until they have field logs. */
      out.compactMemory          = true;
      /* Beta 26 field logs: buffer copies + locks took 11.5% of the frame on Helio G96 and 14.9% on
       * Mali-G52 (Redmi 14C), against 3.6% on Dimensity 9400. */
      out.uiRangeUpload          = true;
    } else {
      out.id                     = GPU_PROFILE_STOCK_MALI_MODERN;
      out.name                   = "Stock-Mali-Modern";
      out.maliModernFastD3d9     = true;
      /* Beta 15 introduced the partial-lock DISCARD upgrade and the big-core DxvkCsThread pin for
       * Dimensity 7300 (Mali-G615, 4x A78). Keep both here, without the staging-copy placement.
       * Run 1 loading-only LITTLE-core worker (nice +12, 1.5 s window after shader creation, T1 never
       * blocks) so zone/battle loads materialize warm VkPipelineCache entries before first draw. */
      out.gameplayWarmWorkers    = 1u;
      out.warmWorkersLoadingOnly = true;
      out.bufferLockPolicy       = BUFFER_LOCK_POLICY_HYBRID;
      out.csThreadBigCorePin     = true;
    }
    return out;
  }

  if (in.vendorId == kVendorImgTec) {
    /* Imagination PowerVR (e.g. BXM-8-256 on Dimensity 7025 / Poco M7 Pro 5G):
     * Measured on field logs: vkCreateGraphicsPipelines averages ~264 ms/pipe and retains
     * ~200 KB of driver compiler heap per pipeline, so 16K Hybrid :precompile takes ~59 min,
     * hits 2.7-3.0 GB PSS (LMK SIGKILL / EXCESSIVE_CPU), and stalls inside the driver.
     * Bypass upfront 16K :precompile and compile only live gameplay shaders on-demand with
     * Mode 2 (Full 3D Async) capped to 2 LITTLE-core workers. skipMandatoryPrecompile also keeps the
     * seed state-cache workers off, so they never queue ~8,000 undrawn pipelines ahead of them.
     * Beta 22 (driver 1.615.2347): 5/5 launches that loaded a saved gameplay cache died with SIGSEGV
     * in vulkan.mtk.so under DxvkContext::draw, 2/2 launches after clearing it ran, so the cache is
     * kept in memory only. */
    out.id                      = GPU_PROFILE_STOCK_POWERVR;
    out.name                    = "Stock-PowerVR";
    out.allowGpl                = false;
    out.preferZeroStutterAsync  = true;
    out.gameplayWarmWorkers     = 0u;
    out.precompileMaxWorkers    = 2u;
    out.skipMandatoryPrecompile = true;
    out.volatilePipelineCache   = true;
    out.asyncVisibleFirst       = true;
    return out;
  }

  out.id       = GPU_PROFILE_STOCK_GENERIC;
  out.name     = "Stock-Generic";
  out.allowGpl = true; /* Dynamically gated on fastLinking=1 (e.g. Xclipse/RDNA) */
  return out;
}

} // namespace ff13

#endif /* FF13_GPU_PROFILE_H */
