/* Replaces dxvk_sdl2_exts.cpp of DXVK. Android needs the same two extensions on every phone. Asking SDL for them would
 * load the system libvulkan.so next to the driver our own Vulkan loader has chosen. */
#include "dxvk_platform_exts.h"

namespace dxvk {

  DxvkPlatformExts DxvkPlatformExts::s_instance;

  std::string_view DxvkPlatformExts::getName() {
    return "SDL2 WSI";
  }

  DxvkNameSet DxvkPlatformExts::getInstanceExtensions() {
    DxvkNameSet names;
    names.add(VK_KHR_SURFACE_EXTENSION_NAME);
    names.add("VK_KHR_android_surface");
    return names;
  }

  DxvkNameSet DxvkPlatformExts::getDeviceExtensions(uint32_t) {
    return DxvkNameSet();
  }

  void DxvkPlatformExts::initInstanceExtensions() { }

  void DxvkPlatformExts::initDeviceExtensions(const DxvkInstance*) { }

}
