/* Replaces wsi_presenter_sdl2.cpp of DXVK. The surface is made with the vkCreateAndroidSurfaceKHR of the Vulkan driver
 * DXVK runs on, which can be a Turnip driver from libadrenotools. SDL would use the system driver. */
#include "wsi/wsi_presenter.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_syswm.h>

#include <wsi/native_wsi.h>

#include <android/log.h>

#define SURFACE_LOG(level, ...) __android_log_print(ANDROID_LOG_##level, "FF13Vk", "createSurface: " __VA_ARGS__)

namespace dxvk::wsi {

  /* From VK_KHR_android_surface. The Vulkan headers of DXVK do not have it. */
  struct SurfaceInfoAndroid {
    VkStructureType type = VkStructureType(1000008000);
    const void*     next = nullptr;
    VkFlags         flags = 0;
    ANativeWindow*  window;
  };

  using CreateSurfaceFn = VkResult (VKAPI_PTR*)(
    VkInstance, const SurfaceInfoAndroid*, const VkAllocationCallbacks*, VkSurfaceKHR*);

  static ANativeWindow* currentWindow(SDL_Window* window) {
    SDL_SysWMinfo info = { };
    SDL_VERSION(&info.version);
    const bool known = window && SDL_GetWindowWMInfo(window, &info) && info.subsystem == SDL_SYSWM_ANDROID;
    return known ? info.info.android.window : nullptr;
  }

  VkResult createSurface(
          HWND                hWindow,
    const Rc<vk::InstanceFn>& vki,
          VkSurfaceKHR*       pSurface) {
    SDL_Window* window = fromHwnd(hWindow);
    SurfaceInfoAndroid info;
    info.window = currentWindow(window);

    /* When one activity replaces another (:precompile, then :game), the new window can be a few frames late. */
    for (int i = 0; i < 40 && window && !info.window; i++) {
      SDL_Delay(15);
      info.window = currentWindow(window);
    }

    if (!info.window) {
      SURFACE_LOG(WARN, "no Android window (destroyed or not there yet)");
      return VK_ERROR_SURFACE_LOST_KHR;
    }

    auto create = reinterpret_cast<CreateSurfaceFn>(vki->sym("vkCreateAndroidSurfaceKHR"));
    if (!create) {
      SURFACE_LOG(ERROR, "the driver has no vkCreateAndroidSurfaceKHR");
      return VK_ERROR_EXTENSION_NOT_PRESENT;
    }

    VkResult status = create(vki->instance(), &info, nullptr, pSurface);
    if (status != VK_SUCCESS)
      SURFACE_LOG(ERROR, "vkCreateAndroidSurfaceKHR(%p) failed: VkResult %d", info.window, int(status));
    return status;
  }

}
