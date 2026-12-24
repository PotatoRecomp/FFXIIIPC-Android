/* Out-of-tree DXVK d3d9_options.cpp replacement (refs/ stays read-only).
 * Applies per-GPU auto-detected D3D9 shader/clear presets via ff13_gpu_profile.h:
 *   - Mali-Legacy-Proprietary (G52/G57/etc.): proven G99-stable safe preset.
 *   - Mali-Modern-Proprietary (Valhall Gen 3-4 / 5th-Gen G610/G615/G715/G720/Immortalis):
 *       fast native D3D9 path (no forced floatEmulation/strictPow/lenientClear=0 slowdown).
 *   - Mali-PanVK: clean fast path (BC->ETC2 handled at D3D9 bridge).
 *   - Adreno-Stock (6xx/7xx): forces forceSamplerTypeSpecConstants=0 (QGLC crash guard).
 *   - Adreno-Turnip & Generic: fast native path untouched.
 */
#include "d3d9_options.h"

#include "d3d9_caps.h"
#include "d3d9_config.h"
#include "ff13_gpu_profile.h"
#include "ff13_pipeline_form.h"

#ifdef __ANDROID__
#include <android/log.h>
#include <cstdlib>
#endif

namespace dxvk {

#ifdef __ANDROID__
  extern ff13::GpuProfileConfig g_dxvkGpuProfile;
#endif

  bool usesSamplerTypeConstants(const Config& config) {
    bool result = config.getOption<bool>("d3d9.forceSamplerTypeSpecConstants", false);

#ifdef __ANDROID__
    const char* safePreset = std::getenv("FF13_MALI_SAFE_PRESET");
    const char  safe       = safePreset ? safePreset[0] : 0;

    if ((g_dxvkGpuProfile.maliLegacyStrictD3d9 && safe != '0')
     || (g_dxvkGpuProfile.isProprietaryMali && safe == '1'))
      result = true;
    else if (g_dxvkGpuProfile.maliModernFastD3d9)
      result = false;

    // The Qualcomm compiler crashes on such shaders (QGLCCompileToIRShader).
    if (g_dxvkGpuProfile.disableSamplerSpec)
      result = false;
#endif

    return result;
  }


  static int32_t parsePciId(const std::string& str) {
    if (str.size() != 4)
      return -1;

    int32_t id = 0;

    for (size_t i = 0; i < str.size(); i++) {
      id *= 16;

      if (str[i] >= '0' && str[i] <= '9')
        id += str[i] - '0';
      else if (str[i] >= 'A' && str[i] <= 'F')
        id += str[i] - 'A' + 10;
      else if (str[i] >= 'a' && str[i] <= 'f')
        id += str[i] - 'a' + 10;
      else
        return -1;
    }

    return id;
  }


  D3D9Options::D3D9Options(const Rc<DxvkDevice>& device, const Config& config) {
    const Rc<DxvkAdapter> adapter = device != nullptr ? device->adapter() : nullptr;

    // Fetch these as a string representing a hexadecimal number and parse it.
    this->customVendorId        = parsePciId(config.getOption<std::string>("d3d9.customVendorId"));
    this->customDeviceId        = parsePciId(config.getOption<std::string>("d3d9.customDeviceId"));
    this->customDeviceDesc      =            config.getOption<std::string>("d3d9.customDeviceDesc");

    const int32_t vendorId = this->customDeviceId != -1
      ? this->customDeviceId
      : (adapter != nullptr ? adapter->deviceProperties().vendorID : 0);

    this->maxFrameLatency               = config.getOption<int32_t>     ("d3d9.maxFrameLatency",               0);
    this->maxFrameRate                  = config.getOption<int32_t>     ("d3d9.maxFrameRate",                  0);
    this->presentInterval               = config.getOption<int32_t>     ("d3d9.presentInterval",               -1);
    this->shaderModel                   = config.getOption<int32_t>     ("d3d9.shaderModel",                   3);
#ifdef __ANDROID__
    /* Per-profile: dropping the staging copy halves texture RAM, but a later re-lock then waits for a
     * GPU readback ([perf-mem] relock_ms). Still overridable in dxvk.conf. */
    this->evictManagedOnUnlock          = config.getOption<bool>        ("d3d9.evictManagedOnUnlock",          g_dxvkGpuProfile.compactMemory);
#else
    this->evictManagedOnUnlock          = config.getOption<bool>        ("d3d9.evictManagedOnUnlock",          false);
#endif
    this->dpiAware                      = config.getOption<bool>        ("d3d9.dpiAware",                      true);
    this->strictConstantCopies          = config.getOption<bool>        ("d3d9.strictConstantCopies",          false);
    this->strictPow                     = config.getOption<bool>        ("d3d9.strictPow",                     true);
    this->lenientClear                  = config.getOption<bool>        ("d3d9.lenientClear",                  false);
    this->numBackBuffers                = config.getOption<int32_t>     ("d3d9.numBackBuffers",                0);
    this->noExplicitFrontBuffer         = config.getOption<bool>        ("d3d9.noExplicitFrontBuffer",         false);
    this->deferSurfaceCreation          = config.getOption<bool>        ("d3d9.deferSurfaceCreation",          false);
    this->samplerAnisotropy             = config.getOption<int32_t>     ("d3d9.samplerAnisotropy",             -1);
    this->maxAvailableMemory            = config.getOption<int32_t>     ("d3d9.maxAvailableMemory",            4096);
    this->supportDFFormats              = config.getOption<bool>        ("d3d9.supportDFFormats",              true);
    this->supportX4R4G4B4               = config.getOption<bool>        ("d3d9.supportX4R4G4B4",               true);
    this->supportD32                    = config.getOption<bool>        ("d3d9.supportD32",                    true);
    this->swvpFloatCount                = config.getOption<int32_t>     ("d3d9.swvpFloatCount",                caps::MaxFloatConstantsSoftware);
    this->swvpIntCount                  = config.getOption<int32_t>     ("d3d9.swvpIntCount",                  caps::MaxOtherConstantsSoftware);
    this->swvpBoolCount                 = config.getOption<int32_t>     ("d3d9.swvpBoolCount",                 caps::MaxOtherConstantsSoftware);
    this->disableA8RT                   = config.getOption<bool>        ("d3d9.disableA8RT",                   false);
    this->invariantPosition             = config.getOption<bool>        ("d3d9.invariantPosition",             false);
    this->memoryTrackTest               = config.getOption<bool>        ("d3d9.memoryTrackTest",               false);
    this->supportVCache                 = config.getOption<bool>        ("d3d9.supportVCache",                 vendorId == 0x10de);
    this->enableDialogMode              = config.getOption<bool>        ("d3d9.enableDialogMode",              false);
    this->forceSamplerTypeSpecConstants = config.getOption<bool>        ("d3d9.forceSamplerTypeSpecConstants", false);
    this->forceSwapchainMSAA            = config.getOption<int32_t>     ("d3d9.forceSwapchainMSAA",            -1);
    this->forceAspectRatio              = config.getOption<std::string> ("d3d9.forceAspectRatio",              "");
    this->allowDoNotWait                = config.getOption<bool>        ("d3d9.allowDoNotWait",                true);
    this->allowDiscard                  = config.getOption<bool>        ("d3d9.allowDiscard",                  true);
    this->enumerateByDisplays           = config.getOption<bool>        ("d3d9.enumerateByDisplays",           true);
    this->longMad                       = config.getOption<bool>        ("d3d9.longMad",                       false);
    this->tearFree                      = config.getOption<Tristate>    ("d3d9.tearFree",                      Tristate::Auto);
    this->alphaTestWiggleRoom           = config.getOption<bool>        ("d3d9.alphaTestWiggleRoom",           false);
    this->apitraceMode                  = config.getOption<bool>        ("d3d9.apitraceMode",                  false);
    this->deviceLocalConstantBuffers    = config.getOption<bool>        ("d3d9.deviceLocalConstantBuffers",    false);

    // If we are not Nvidia, enable general hazards.
    this->generalHazards = adapter != nullptr
                        && !adapter->matchesDriver(
                            DxvkGpuVendor::Nvidia,
                            VK_DRIVER_ID_NVIDIA_PROPRIETARY_KHR,
                            0, 0);
    applyTristate(this->generalHazards, config.getOption<Tristate>("d3d9.generalHazards", Tristate::Auto));

    this->d3d9FloatEmulation = config::FloatEmulationByDefault;
    applyTristate(this->d3d9FloatEmulation, config.getOption<Tristate>("d3d9.floatEmulation", Tristate::Auto));

#ifdef __ANDROID__
    const char* envMaliSafe = std::getenv("FF13_MALI_SAFE_PRESET");
    const bool forceMaliSafeOff = (envMaliSafe && envMaliSafe[0] == '0');
    const bool forceMaliSafeOn  = (envMaliSafe && envMaliSafe[0] == '1');

    if ((g_dxvkGpuProfile.maliLegacyStrictD3d9 && !forceMaliSafeOff) ||
        (g_dxvkGpuProfile.isProprietaryMali && forceMaliSafeOn)) {
      this->strictPow                     = true;
      this->d3d9FloatEmulation            = true;
      this->lenientClear                  = false;
      this->invariantPosition             = true;
      if (this->maxFrameLatency == 0 || this->maxFrameLatency > 2)
        this->maxFrameLatency = 2;
      Logger::info("D3D9Options: Mali-Legacy-Proprietary profile — applied G99-stable safe preset "
                   "(strictPow=1, floatEmulation=1, lenientClear=0, forceSamplerTypeSpecConstants=1, maxFrameLatency=2, invariantPosition=1)");
      __android_log_print(ANDROID_LOG_INFO, "FF13Vk",
        "D3D9Options [%s]: strictPow=1 floatEmulation=1 lenientClear=0 samplerSpec=1 maxLat=2 invPos=1",
        g_dxvkGpuProfile.name ? g_dxvkGpuProfile.name : "Mali-Legacy");
    } else if (g_dxvkGpuProfile.maliModernFastD3d9) {
      /* Modern Valhall Gen 3-4 / 5th-Gen Mali (G610/G615/G710/G715/G720/Immortalis, Vulkan 1.3+,
       * shaderClipDistance=1): avoid Mali-G57 floatEmulation/strictPow/lenientClear=0 ALU & TBDR penalty. */
      if (this->maxFrameLatency == 0 || this->maxFrameLatency > 2)
        this->maxFrameLatency = 2;
      Logger::info(str::format("D3D9Options: Mali-Modern-Proprietary profile — fast Valhall/5th-Gen path "
                   "(strictPow=", this->strictPow ? 1 : 0,
                   ", floatEmulation=", this->d3d9FloatEmulation ? 1 : 0,
                   ", lenientClear=", this->lenientClear ? 1 : 0,
                   ", maxFrameLatency=", this->maxFrameLatency, ")"));
      __android_log_print(ANDROID_LOG_INFO, "FF13Vk",
        "D3D9Options [Mali-Modern-Proprietary]: fast path (strictPow=%d floatEmu=%d lenientClear=%d maxLat=%d)",
        this->strictPow ? 1 : 0, this->d3d9FloatEmulation ? 1 : 0,
        this->lenientClear ? 1 : 0, this->maxFrameLatency);
    }

    /* Guard Qualcomm Adreno proprietary Vulkan 1.1/1.3/1.4 (both Stock and Custom AdPkg:
     * libllvm-glnext.so / notllvm-glnext.so QGLCCompileToIRShader SIGSEGV at 0x30 when
     * d3d9.forceSamplerTypeSpecConstants=True). */
    if (g_dxvkGpuProfile.disableSamplerSpec && this->forceSamplerTypeSpecConstants) {
      Logger::info(str::format("D3D9Options: ",
        g_dxvkGpuProfile.name ? g_dxvkGpuProfile.name : "Adreno",
        " profile — forced forceSamplerTypeSpecConstants=0 to prevent QGLCCompileToIRShader crash"));
    }
#endif

    this->forceSamplerTypeSpecConstants = usesSamplerTypeConstants(config);
  }

}
