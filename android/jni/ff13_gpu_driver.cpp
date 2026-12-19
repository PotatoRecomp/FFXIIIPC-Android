/* Custom Android Vulkan GPU driver loader (Turnip / adrenotools) for ff13-recomp.
 *
 * Reads environment variables armed by GpuDrivers.java before DXVK initializes:
 *   FF13_GPU_DRIVER         - absolute path to driver .so in app-private storage
 *   FF13_GPU_HOOK_DIR       - directory containing libadrenotools hook .so files
 *   FF13_GPU_DRIVER_MARKER  - crash-guard marker deleted after 20s of healthy runtime
 *
 * Probes the loaded driver once and writes caps.txt beside it so SettingsDialog can display
 * hardware BC1-BC5 and VK_EXT_robustness2/AHB (LSFG) capability status.
 */
#include "ff13_gpu_driver.h"

#ifdef __ANDROID__
#include <adrenotools/driver.h>
#include <android/log.h>
#include <android_linker_ns.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#define DRV_LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "FF13GpuDriver", __VA_ARGS__)
#define DRV_LOGW(...) __android_log_print(ANDROID_LOG_WARN,  "FF13GpuDriver", __VA_ARGS__)

namespace {

std::atomic<void *> g_loader{nullptr};
std::atomic<bool>   g_tried{false};
std::mutex          g_meta_mutex;
std::string         g_marker;
std::string         g_driver_display_name = "System Vulkan";

void write_text_file(const std::string &path, const std::string &text) {
    FILE *f = std::fopen(path.c_str(), "wb");
    if (f) {
        std::fwrite(text.data(), 1, text.size(), f);
        std::fclose(f);
    }
}

void write_caps(const std::string &caps_path, const std::map<std::string, std::string> &caps) {
    if (caps_path.empty()) return;
    std::string out;
    for (const auto &kv : caps) {
        out += kv.first + "=" + kv.second + "\n";
    }
    std::string tmp = caps_path + ".tmp";
    write_text_file(tmp, out);
    std::rename(tmp.c_str(), caps_path.c_str());
}

std::string vk_ver_str(uint32_t v) {
    return std::to_string(VK_API_VERSION_MAJOR(v)) + "."
         + std::to_string(VK_API_VERSION_MINOR(v)) + "."
         + std::to_string(VK_API_VERSION_PATCH(v));
}

void fail_driver(const std::string &reason) {
    DRV_LOGW("Custom Vulkan driver disabled (%s); falling back to System Vulkan", reason.c_str());
    g_loader.store(nullptr, std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_meta_mutex);
    g_driver_display_name = "System Vulkan";
    if (!g_marker.empty()) {
        write_text_file(g_marker + ".failed", reason + "\n");
        ::unlink(g_marker.c_str());
    }
}

static uint32_t select_vk_api_version(PFN_vkGetInstanceProcAddr gipa) {
    uint32_t instVer = VK_API_VERSION_1_1;
    if (gipa) {
        auto enumVer = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
            gipa(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
        if (enumVer) {
            uint32_t queried = 0;
            if (enumVer(&queried) == VK_SUCCESS && queried >= VK_API_VERSION_1_1) {
                instVer = queried;
            }
        }
    }
    if (instVer >= VK_API_VERSION_1_3) return VK_API_VERSION_1_3;
    if (instVer >= VK_API_VERSION_1_2) return VK_API_VERSION_1_2;
    return VK_API_VERSION_1_1;
}

static void *resolve_system_libvulkan() {
    static void *s_sys_vk = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    return s_sys_vk;
}

void probe_driver(void *loader, const std::string &caps_path, bool is_custom) {
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
    if (!gipa) return;
    auto createInst = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!createInst) return;

    uint32_t reqApi = select_vk_api_version(gipa);

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "ff13-driver-probe";
    app.apiVersion = reqApi;

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;

    VkInstance inst = VK_NULL_HANDLE;
    if (createInst(&ici, nullptr, &inst) != VK_SUCCESS && reqApi > VK_API_VERSION_1_1) {
        app.apiVersion = VK_API_VERSION_1_1;
        createInst(&ici, nullptr, &inst);
    }
    if (inst == VK_NULL_HANDLE) {
        if (is_custom) write_caps(caps_path, {{"probe", "no_instance"}});
        return;
    }

#define PFN_LOAD(fn) auto fn = reinterpret_cast<PFN_##fn>(gipa(inst, #fn))
    PFN_LOAD(vkDestroyInstance);
    PFN_LOAD(vkEnumeratePhysicalDevices);
    PFN_LOAD(vkGetPhysicalDeviceProperties);
    PFN_LOAD(vkGetPhysicalDeviceProperties2);
    PFN_LOAD(vkGetPhysicalDeviceFeatures);
    PFN_LOAD(vkGetPhysicalDeviceFeatures2);
    PFN_LOAD(vkEnumerateDeviceExtensionProperties);
#undef PFN_LOAD

    uint32_t count = 1;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    VkResult lr = vkEnumeratePhysicalDevices ? vkEnumeratePhysicalDevices(inst, &count, &gpu) : VK_ERROR_INITIALIZATION_FAILED;
    if ((lr != VK_SUCCESS && lr != VK_INCOMPLETE) || count == 0 || gpu == VK_NULL_HANDLE) {
        if (is_custom) write_caps(caps_path, {{"probe", "no_gpu"}});
        if (vkDestroyInstance) vkDestroyInstance(inst, nullptr);
        return;
    }

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(gpu, &props);
    std::string drvText = vk_ver_str(props.driverVersion);

    std::unordered_set<std::string> exts;
    if (vkEnumerateDeviceExtensionProperties) {
        uint32_t ec = 0;
        vkEnumerateDeviceExtensionProperties(gpu, nullptr, &ec, nullptr);
        std::vector<VkExtensionProperties> ev(ec);
        if (ec > 0) {
            vkEnumerateDeviceExtensionProperties(gpu, nullptr, &ec, ev.data());
            for (const auto &e : ev) exts.insert(e.extensionName);
        }
    }
    auto hasExt = [&](const char *n) { return exts.find(n) != exts.end(); };

    if (vkGetPhysicalDeviceProperties2 &&
        ((app.apiVersion >= VK_API_VERSION_1_2 && props.apiVersion >= VK_API_VERSION_1_2) ||
         hasExt(VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME))) {
        VkPhysicalDeviceDriverProperties dp{};
        dp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
        VkPhysicalDeviceProperties2 p2{};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &dp;
        vkGetPhysicalDeviceProperties2(gpu, &p2);
        if (dp.driverName[0]) {
            drvText = std::string(dp.driverName) + " " + std::string(dp.driverInfo);
        }
    }

    VkPhysicalDeviceFeatures f{};
    vkGetPhysicalDeviceFeatures(gpu, &f);

    bool hasRob2 = hasExt(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
    bool hasAhb  = hasExt(VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME);
    bool hasGplExts = hasExt(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)
                   && hasExt(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);

    VkPhysicalDeviceRobustness2FeaturesEXT rob2{};
    rob2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
    if (hasRob2 && vkGetPhysicalDeviceFeatures2) {
        VkPhysicalDeviceFeatures2 f2{};
        f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        f2.pNext = &rob2;
        vkGetPhysicalDeviceFeatures2(gpu, &f2);
    }

    bool hasGpl = false;
    bool hasGplFastLink = false;
    if (hasGplExts && vkGetPhysicalDeviceFeatures2 && vkGetPhysicalDeviceProperties2) {
        VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gplF{};
        gplF.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT;
        VkPhysicalDeviceFeatures2 f2{};
        f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        f2.pNext = &gplF;
        vkGetPhysicalDeviceFeatures2(gpu, &f2);

        VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT gplP{};
        gplP.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT;
        VkPhysicalDeviceProperties2 p2{};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &gplP;
        vkGetPhysicalDeviceProperties2(gpu, &p2);

        hasGpl = (gplF.graphicsPipelineLibrary == VK_TRUE);
        hasGplFastLink = hasGpl && (gplP.graphicsPipelineLibraryFastLinking == VK_TRUE);
    }

    if (!caps_path.empty()) {
        std::map<std::string, std::string> caps;
        caps["probe"]           = "ok";
        caps["device"]          = props.deviceName;
        caps["driver"]          = drvText;
        caps["api"]             = vk_ver_str(props.apiVersion);
        caps["bc"]              = f.textureCompressionBC ? "1" : "0";
        caps["etc2"]            = f.textureCompressionETC2 ? "1" : "0";
        caps["robustness2"]     = hasRob2 ? "1" : "0";
        caps["null_descriptor"] = (hasRob2 && rob2.nullDescriptor) ? "1" : "0";
        caps["ahb"]             = hasAhb ? "1" : "0";
        caps["gpl"]             = hasGpl ? "1" : "0";
        caps["gpl_fastlink"]    = hasGplFastLink ? "1" : "0";
        write_caps(caps_path, caps);
    }

    {
        std::lock_guard<std::mutex> lk(g_meta_mutex);
        if (is_custom) {
            g_driver_display_name = drvText.empty() ? std::string(props.deviceName) : drvText;
        } else {
            g_driver_display_name = std::string("System Vulkan (") + props.deviceName + ")";
        }
    }

    DRV_LOGI("Active %s Vulkan driver: %s | %s | instApi=%s devApi=%s | HW_BC=%d | HW_ETC2=%d | Rob2(nullDesc)=%d | AHB=%d | GPL=%d(fast=%d)",
             is_custom ? "custom" : "system",
             props.deviceName, drvText.c_str(),
             vk_ver_str(app.apiVersion).c_str(), vk_ver_str(props.apiVersion).c_str(),
             f.textureCompressionBC ? 1 : 0, f.textureCompressionETC2 ? 1 : 0,
             (hasRob2 && rob2.nullDescriptor) ? 1 : 0, hasAhb ? 1 : 0,
             hasGpl ? 1 : 0, hasGplFastLink ? 1 : 0);

    if (vkDestroyInstance) vkDestroyInstance(inst, nullptr);
}

} // namespace

extern "C" {

int ff13_gpu_driver_begin(void) {
    bool expected = false;
    if (!g_tried.compare_exchange_strong(expected, true)) {
        return g_loader.load(std::memory_order_acquire) != nullptr ? 1 : 0;
    }

    const char *driver = std::getenv("FF13_GPU_DRIVER");
    const char *hooks  = std::getenv("FF13_GPU_HOOK_DIR");
    const char *marker = std::getenv("FF13_GPU_DRIVER_MARKER");
    if (marker && *marker) {
        std::lock_guard<std::mutex> lk(g_meta_mutex);
        g_marker = marker;
    }
    if (!driver || !*driver) {
        const char *sysCaps = std::getenv("FF13_SYS_GPU_CAPS");
        if (void *sys = resolve_system_libvulkan()) {
            probe_driver(sys, (sysCaps && *sysCaps) ? std::string(sysCaps) : std::string(), false);
        }
        return 0;
    }
    if (!hooks || !*hooks) {
        fail_driver("missing hook directory");
        if (void *sys = resolve_system_libvulkan()) probe_driver(sys, "", false);
        return 0;
    }

    std::string path(driver);
    size_t slash = path.rfind('/');
    if (slash == std::string::npos) {
        fail_driver("driver path is not absolute");
        if (void *sys = resolve_system_libvulkan()) probe_driver(sys, "", false);
        return 0;
    }
    std::string dir = path.substr(0, slash + 1);
    std::string libName = path.substr(slash + 1);
    std::string hookDir(hooks);
    if (!hookDir.empty() && hookDir.back() != '/') hookDir += '/';

    std::string redirect = dir + "redirect/";
    ::mkdir(redirect.c_str(), 0700);

    void *loader = adrenotools_open_libvulkan(
        RTLD_NOW | RTLD_LOCAL,
        ADRENOTOOLS_DRIVER_CUSTOM | ADRENOTOOLS_DRIVER_FILE_REDIRECT,
        nullptr,
        hookDir.c_str(),
        dir.c_str(),
        libName.c_str(),
        redirect.c_str(),
        nullptr
    );
    if (!loader || !dlsym(loader, "vkGetInstanceProcAddr")) {
        fail_driver("adrenotools_open_libvulkan failed for " + libName);
        if (void *sys = resolve_system_libvulkan()) probe_driver(sys, "", false);
        return 0;
    }

    g_loader.store(loader, std::memory_order_release);
    DRV_LOGI("Loaded custom Vulkan driver via adrenotools: %s (hooks=%s)", path.c_str(), hookDir.c_str());
    probe_driver(loader, dir + "caps.txt", true);
    return 1;
}

void ff13_gpu_driver_start_watchdog(void) {
    if (!g_loader.load(std::memory_order_acquire)) return;
    std::string markerCopy;
    {
        std::lock_guard<std::mutex> lk(g_meta_mutex);
        markerCopy = g_marker;
    }
    if (markerCopy.empty()) return;
    std::thread([markerCopy]() {
        std::this_thread::sleep_for(std::chrono::seconds(20));
        ::unlink(markerCopy.c_str());
        DRV_LOGI("Custom Vulkan driver ran cleanly for 20s; crash-guard marker cleared.");
    }).detach();
}

void *ff13_custom_vulkan_loader(void) {
    return g_loader.load(std::memory_order_acquire);
}

/* Symbol shared with vendored lsfg-vk-android framegen/src/core/instance.cpp. */
void *aurora_custom_vulkan_loader(void) {
    return g_loader.load(std::memory_order_acquire);
}

void *ff13_vk_get_instance_proc_addr(void) {
    ff13_gpu_driver_begin();
    if (void *custom = g_loader.load(std::memory_order_acquire)) {
        if (void *fn = dlsym(custom, "vkGetInstanceProcAddr")) {
            return fn;
        }
    }
    if (void *sys = resolve_system_libvulkan()) {
        if (void *fn = dlsym(sys, "vkGetInstanceProcAddr")) {
            return fn;
        }
    }
    return dlsym(RTLD_DEFAULT, "vkGetInstanceProcAddr");
}

uint32_t ff13_vk_select_api_version(void *gipa_fn) {
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        gipa_fn ? gipa_fn : ff13_vk_get_instance_proc_addr());
    return select_vk_api_version(gipa);
}

const char *ff13_gpu_driver_get_name(void) {
    static thread_local char tls_buf[128];
    std::lock_guard<std::mutex> lk(g_meta_mutex);
    std::snprintf(tls_buf, sizeof(tls_buf), "%s", g_driver_display_name.c_str());
    return tls_buf;
}

} // extern "C"

#else

extern "C" {
int ff13_gpu_driver_begin(void) { return 0; }
void ff13_gpu_driver_start_watchdog(void) {}
void *ff13_custom_vulkan_loader(void) { return nullptr; }
void *aurora_custom_vulkan_loader(void) { return nullptr; }
void *ff13_vk_get_instance_proc_addr(void) { return nullptr; }
uint32_t ff13_vk_select_api_version(void *) { return 0; }
const char *ff13_gpu_driver_get_name(void) { return "System Vulkan"; }
}

#endif
