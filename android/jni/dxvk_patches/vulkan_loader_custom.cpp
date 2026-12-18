/* Out-of-tree DXVK vulkan_loader.cpp replacement (refs/ stays read-only).
 * Routes vkGetInstanceProcAddr through libadrenotools custom Vulkan driver when armed,
 * falling back transparently to the system libvulkan.so loader when inactive.
 */
#include "vulkan_loader.h"

#ifdef __ANDROID__
#include <dlfcn.h>
#include "../ff13_gpu_driver.h"
#endif

namespace dxvk::vk {

  static PFN_vkGetInstanceProcAddr resolveGetInstanceProcAddr() {
#ifdef __ANDROID__
    ff13_gpu_driver_begin();
    if (void *custom = ff13_custom_vulkan_loader()) {
      auto fn = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(custom, "vkGetInstanceProcAddr"));
      if (fn)
        return fn;
    }
#endif
    return vkGetInstanceProcAddr;
  }

  PFN_vkVoidFunction LibraryLoader::sym(const char* name) const {
    return resolveGetInstanceProcAddr()(nullptr, name);
  }

  InstanceLoader::InstanceLoader(bool owned, VkInstance instance)
  : m_instance(instance), m_owned(owned) { }

  PFN_vkVoidFunction InstanceLoader::sym(const char* name) const {
    return resolveGetInstanceProcAddr()(m_instance, name);
  }

  DeviceLoader::DeviceLoader(bool owned, VkInstance instance, VkDevice device)
  : m_getDeviceProcAddr(reinterpret_cast<PFN_vkGetDeviceProcAddr>(
      resolveGetInstanceProcAddr()(instance, "vkGetDeviceProcAddr"))),
    m_device(device), m_owned(owned) { }

  PFN_vkVoidFunction DeviceLoader::sym(const char* name) const {
    return m_getDeviceProcAddr(m_device, name);
  }

  LibraryFn::LibraryFn() { }
  LibraryFn::~LibraryFn() { }

  InstanceFn::InstanceFn(bool owned, VkInstance instance)
  : InstanceLoader(owned, instance) { }
  InstanceFn::~InstanceFn() {
    if (m_owned)
      this->vkDestroyInstance(m_instance, nullptr);
  }

  DeviceFn::DeviceFn(bool owned, VkInstance instance, VkDevice device)
  : DeviceLoader(owned, instance, device) { }
  DeviceFn::~DeviceFn() {
    if (m_owned)
      this->vkDestroyDevice(m_device, nullptr);
  }

}
