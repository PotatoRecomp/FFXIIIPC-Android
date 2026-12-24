/* Vulkan Lossless Frame Generation (LSFG 3.1 / 3.1P) bridge for ff13-recomp Android (M6 + M7).
 *
 * Shares 2 ping-pong input AHardwareBuffers and N (1..3) output AHardwareBuffers between
 * DXVK's VkDevice and lsfg-vk-android's compute VkDevice (both routed through the same
 * active Vulkan loader, e.g. Turnip via libadrenotools).
 *
 * M7 upgrades:
 *   - 4-slot pipelined command/fence/semaphore ring (removes post-present GPU fence stalls).
 *   - Zero-blit native pass-through when swapImageCount >= 3 and FSR is Off (keeps native
 *     frame untouched at full swapchain sharpness and eliminates 1 full-screen blit/frame).
 *   - Direct AMD FSR 1.0 EASU+RCAS upscale from AHB VkImageView into swapchain when FSR is On,
 *     plus standalone FSR fallback when LSFG is Off or FMV-bypassed.
 *   - Auto-bypass LSFG during native 60 FPS Bink2 FMVs (keeps chain warm for 0ms resume).
 *   - Compute-time-aware monotonic frame pacer with outlier clamping.
 */
#include "ff13_lsfg.h"
#include "ff13_lsfg_adaptive.h"
#include "ff13_fsr.h"
#include "ff13_gpu_driver.h"

#ifdef __ANDROID__
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include <extract/extract.hpp>
#include <extract/trans.hpp>
#include <lsfg_3_1.hpp>
#include <lsfg_3_1p.hpp>

namespace {

std::mutex g_lsfg_file_log_mtx;

void lsfg_log_emit(int prio, bool mirror_file, const char *fmt, ...) {
    char buf[768];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    __android_log_print(prio, "FF13Lsfg", "%s", buf);
    if (!mirror_file) return;
    const char *log_dir = std::getenv("FF13_LOG_DIR");
    if (!log_dir || !*log_dir) return;
    std::lock_guard<std::mutex> lk(g_lsfg_file_log_mtx);
    std::string path = std::string(log_dir) + "/lsfg.log";
    static bool s_lsfg_log_truncated = false;
    FILE *f = std::fopen(path.c_str(), s_lsfg_log_truncated ? "a" : "w");
    if (!f) return;
    s_lsfg_log_truncated = true;
    struct timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tmv{};
    localtime_r(&ts.tv_sec, &tmv);
    std::fprintf(f, "[%04d-%02d-%02d %02d:%02d:%02d.%03d] [lsfg%s] %s\n",
                 tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                 tmv.tm_hour, tmv.tm_min, tmv.tm_sec, (int)(ts.tv_nsec / 1000000L),
                 (prio == ANDROID_LOG_WARN) ? " WARN" : "", buf);
    std::fclose(f);
}

#define LSFG_LOGI(...) lsfg_log_emit(ANDROID_LOG_INFO, true,  __VA_ARGS__)
#define LSFG_LOGW(...) lsfg_log_emit(ANDROID_LOG_WARN, true,  __VA_ARGS__)
#define LSFG_LOGP(...) lsfg_log_emit(ANDROID_LOG_INFO, false, __VA_ARGS__)

constexpr uint32_t kSpirvMagic = 0x07230203u;
constexpr size_t   kMaxGen     = 3;
constexpr int      kMaxShownFps = 120; /* no mode shows more */
constexpr size_t   kCmdSlots   = 8;
constexpr size_t   kMaxJobFences = 6;

/* The worker waits at most kFenceTimeoutNs + kJobTimeoutNs per job, so a worker that is still busy after
 * kWorkerTimeoutMs is stuck inside a driver call. */
constexpr uint64_t kFenceTimeoutNs  = 2000000000ull; /* fences of DXVK's VkDevice */
constexpr uint64_t kJobTimeoutNs    = 3000000000ull; /* one job on LSFG's VkDevice */
constexpr int      kWorkerTimeoutMs = 6000;

std::mutex       g_cfg_mtx;
std::string      g_dll_path;
std::string      g_cache_root;
std::atomic<int> g_mult{1};
std::atomic<int> g_target_fps{0}; /* 0 = fixed multiplier */
std::atomic<int> g_flow{35};
std::atomic<int> g_max_height{480}; /* 0=Native (up to 720p), else cap LSFG compute height (e.g. 432/480/540) */
std::atomic<int> g_perf{1};
std::atomic<int> g_bypass_fmv{1};
std::atomic<int> g_fmv_active{0};

std::mutex           g_status_mtx;
std::string          g_status = "Off";
std::atomic<float>   g_out_fps{0.0f};
std::atomic<int64_t> g_out_last_ns{0};

void set_status(const std::string &s) {
    std::lock_guard<std::mutex> lk(g_status_mtx);
    g_status = s;
}

struct AhbApi {
    int  (*allocate)(const AHardwareBuffer_Desc *, AHardwareBuffer **) = nullptr;
    void (*release)(AHardwareBuffer *) = nullptr;
    bool loaded = false;
} g_ahb;

bool load_ahb_api(std::string &why) {
    if (g_ahb.loaded) return g_ahb.allocate && g_ahb.release;
    g_ahb.loaded = true;
    void *nw = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
    if (nw) {
        g_ahb.allocate = reinterpret_cast<decltype(g_ahb.allocate)>(dlsym(nw, "AHardwareBuffer_allocate"));
        g_ahb.release  = reinterpret_cast<decltype(g_ahb.release)>(dlsym(nw, "AHardwareBuffer_release"));
    }
    if (!g_ahb.allocate || !g_ahb.release) {
        why = "AHardwareBuffer API unavailable";
        return false;
    }
    return true;
}

struct SharedAhbImage {
    AHardwareBuffer *ahb = nullptr;
    VkImage          image = VK_NULL_HANDLE;
    VkImageView      view = VK_NULL_HANDLE;
    VkDeviceMemory   memory = VK_NULL_HANDLE;
    bool             initialized = false;
};

struct LocalNativeImage {
    VkImage          image = VK_NULL_HANDLE;
    VkImageView      view = VK_NULL_HANDLE;
    VkDeviceMemory   memory = VK_NULL_HANDLE;
    VkFormat         format = VK_FORMAT_UNDEFINED;
    uint32_t         width = 0;
    uint32_t         height = 0;
};

enum class WorkerJob { Compute, Release };

struct CmdSlot {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence         fence = VK_NULL_HANDLE;
    VkSemaphore     doneSem = VK_NULL_HANDLE;
    VkSemaphore     acqSem = VK_NULL_HANDLE;
    bool            submitted = false;
};

struct DevFns {
    PFN_vkGetDeviceProcAddr                            getDevProc = nullptr;
    PFN_vkCreateImage                                  createImage = nullptr;
    PFN_vkDestroyImage                                 destroyImage = nullptr;
    PFN_vkCreateImageView                              createImgView = nullptr;
    PFN_vkDestroyImageView                             destroyImgView = nullptr;
    PFN_vkAllocateMemory                               allocateMemory = nullptr;
    PFN_vkFreeMemory                                   freeMemory = nullptr;
    PFN_vkBindImageMemory                              bindImageMemory = nullptr;
    PFN_vkGetImageMemoryRequirements                   getImgMemReq = nullptr;
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID    getAhbProps = nullptr;
    PFN_vkCreateCommandPool                            createCmdPool = nullptr;
    PFN_vkDestroyCommandPool                           destroyCmdPool = nullptr;
    PFN_vkAllocateCommandBuffers                       allocCmdBufs = nullptr;
    PFN_vkFreeCommandBuffers                           freeCmdBufs = nullptr;
    PFN_vkResetCommandBuffer                           resetCmdBuf = nullptr;
    PFN_vkBeginCommandBuffer                           beginCmdBuf = nullptr;
    PFN_vkEndCommandBuffer                             endCmdBuf = nullptr;
    PFN_vkCmdPipelineBarrier                           cmdBarrier = nullptr;
    PFN_vkCmdBlitImage                                 cmdBlit = nullptr;
    PFN_vkCmdCopyImage                                 cmdCopy = nullptr;
    PFN_vkCmdClearColorImage                           cmdClear = nullptr;
    PFN_vkQueueSubmit                                  queueSubmit = nullptr;
    PFN_vkQueuePresentKHR                              queuePresent = nullptr;
    PFN_vkAcquireNextImageKHR                          acquireNext = nullptr;
    PFN_vkCreateFence                                  createFence = nullptr;
    PFN_vkDestroyFence                                 destroyFence = nullptr;
    PFN_vkWaitForFences                                waitFences = nullptr;
    PFN_vkResetFences                                  resetFences = nullptr;
    PFN_vkCreateSemaphore                              createSem = nullptr;
    PFN_vkDestroySemaphore                             destroySem = nullptr;
    PFN_vkDeviceWaitIdle                               devWaitIdle = nullptr;

    bool load(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa) {
        getDevProc = gdpa;
#define DFN(field, name) field = reinterpret_cast<decltype(field)>(gdpa(dev, #name))
        DFN(createImage,    vkCreateImage);
        DFN(destroyImage,   vkDestroyImage);
        DFN(createImgView,  vkCreateImageView);
        DFN(destroyImgView, vkDestroyImageView);
        DFN(allocateMemory, vkAllocateMemory);
        DFN(freeMemory,     vkFreeMemory);
        DFN(bindImageMemory,vkBindImageMemory);
        DFN(getImgMemReq,   vkGetImageMemoryRequirements);
        DFN(getAhbProps,    vkGetAndroidHardwareBufferPropertiesANDROID);
        DFN(createCmdPool,  vkCreateCommandPool);
        DFN(destroyCmdPool, vkDestroyCommandPool);
        DFN(allocCmdBufs,   vkAllocateCommandBuffers);
        DFN(freeCmdBufs,    vkFreeCommandBuffers);
        DFN(resetCmdBuf,    vkResetCommandBuffer);
        DFN(beginCmdBuf,    vkBeginCommandBuffer);
        DFN(endCmdBuf,      vkEndCommandBuffer);
        DFN(cmdBarrier,     vkCmdPipelineBarrier);
        DFN(cmdBlit,        vkCmdBlitImage);
        DFN(cmdCopy,        vkCmdCopyImage);
        DFN(cmdClear,       vkCmdClearColorImage);
        DFN(queueSubmit,    vkQueueSubmit);
        DFN(queuePresent,   vkQueuePresentKHR);
        DFN(acquireNext,    vkAcquireNextImageKHR);
        DFN(createFence,    vkCreateFence);
        DFN(destroyFence,   vkDestroyFence);
        DFN(waitFences,     vkWaitForFences);
        DFN(resetFences,    vkResetFences);
        DFN(createSem,      vkCreateSemaphore);
        DFN(destroySem,     vkDestroySemaphore);
        DFN(devWaitIdle,    vkDeviceWaitIdle);
#undef DFN
        return createImage && createImgView && allocateMemory && bindImageMemory && getAhbProps &&
               createCmdPool && allocCmdBufs && cmdBarrier && cmdBlit &&
               queueSubmit && queuePresent && acquireNext && createFence && createSem;
    }
};

struct ChainState {
    std::mutex  mtx;
    bool        gpuProbed = false;
    bool        gpuOk = false;
    std::string gpuWhy;
    uint64_t    deviceUuid = 0;
    uint32_t    spirvVersion = 0x00010600u;
    bool        useVmm = true;
    bool        r8StorageOk = true;

    std::string failedKey;
    std::string activeKey;
    bool        active = false;
    bool        usePerf = true;
    int32_t     ctxId = -1;
    size_t      genCount = 0;      // outputs the chain was built for
    size_t      jobGen = 0;        // frames the job on the worker generates
    size_t      readyGen = 0;      // frames in outputs[] from the job before
    ff13::AdaptiveRate rate;
    ff13::ShownFps shown;
    int64_t     rateLastNs = 0;
    bool        resting = false;   // adaptive: the game reaches the target FPS alone
    int         shownMode = 0;     // what the status text says
    uint32_t    width = 0;
    uint32_t    height = 0;
    uint32_t    nativeWidth = 0;
    uint32_t    nativeHeight = 0;
    bool        useNativeCopy = false;
    uint32_t    flip = 0;
    uint64_t    frameNo = 0;
    bool        wasFmvBypassed = false;

    VkDevice        dxvkDev = VK_NULL_HANDLE;
    DevFns          fn{};
    VkCommandPool   cmdPool = VK_NULL_HANDLE;
    VkCommandBuffer inCmd = VK_NULL_HANDLE;
    VkFence         inFence = VK_NULL_HANDLE;
    bool            inSubmitted = false;
    VkSemaphore     inCopyDoneSem = VK_NULL_HANDLE;
    CmdSlot         slots[kCmdSlots]{};
    size_t          slotCursor = 0;

    SharedAhbImage   inputs[2];
    SharedAhbImage   outputs[kMaxGen];
    LocalNativeImage nativeCopies[2];

    // Async optical-flow worker (runs LSFG_3_1P/3_1 on its own VkDevice in parallel with DXVK)
    std::thread             workerThread;
    std::mutex              workerMtx;
    std::condition_variable workerWakeCv;
    std::condition_variable workerDoneCv;
    bool                    workerStop = false;
    bool                    workerBusy = false;
    bool                    workerFailed = false;
    std::string             workerError;
    WorkerJob               workerJob = WorkerJob::Compute;
    std::atomic<const char *> workerStage{"idle"};

    // Timed-out waits. What a stuck wait may still use is leaked, never destroyed.
    bool        waitTimedOut = false; // any wait below; LSFG is not retried
    bool        workerStuck = false;  // worker thread never came back from the driver
    bool        jobStuck = false;     // last job is still running on LSFG's VkDevice
    bool        fencesStuck = false;  // LSFG work is still pending on DXVK's VkDevice
    bool        sessionOff = false;   // LSFG stays off until the game restarts
    std::string offReason;

    VkFence                 jobWaitFences[kMaxJobFences]{};
    uint32_t                jobWaitFenceCount = 0;
    double                  lastWorkerFenceMs = 0.0;
    double                  lastWorkerComputeMs = 0.0;

    // Rolling output FPS, self-regulating pacer & periodic telemetry
    int64_t  lastNativeNs = 0;
    int64_t  lastReturnNs = 0;
    double   smoothIntervalNs = 33333333.0;
    int64_t  fpsUpdateNs = 0;
    uint64_t perfSamples = 0;
    double   perfWaitWorkerSumMs = 0.0;
    double   perfPresentSumMs = 0.0;
    double   perfWorkerFenceSumMs = 0.0;
    double   perfWorkerComputeSumMs = 0.0;
};

// no_destroy: a worker stuck in the driver may still use it while the process exits
[[clang::no_destroy]] ChainState S;

int64_t now_monotonic_ns() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000ll + (int64_t)ts.tv_nsec;
}

void sleep_until_ns(int64_t target_ns) {
    int64_t now = now_monotonic_ns();
    if (target_ns <= now + 300000ll) return;
    struct timespec ts{};
    ts.tv_sec  = (time_t)(target_ns / 1000000000ll);
    ts.tv_nsec = (long)(target_ns % 1000000000ll);
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {}
}

/* Keeps LSFG off until the game restarts. The first reason is the cause, later ones are follow-ups. */
void switch_off_locked(const std::string &reason) {
    if (!S.sessionOff) {
        S.sessionOff = true;
        S.offReason  = reason;
        LSFG_LOGW("LSFG switched off until the game restarts: %s", reason.c_str());
    } else if (reason != S.offReason) {
        LSFG_LOGW("LSFG is off, follow-up: %s", reason.c_str());
    }
    set_status("Error: " + S.offReason);
}

void worker_loop() {
    while (true) {
        VkFence   waitFences[kMaxJobFences]{};
        uint32_t  waitCount = 0;
        WorkerJob job = WorkerJob::Compute;
        VkDevice  dxvkDev = VK_NULL_HANDLE;
        int32_t   ctxId = -1;
        bool      usePerf = true;
        uint64_t  gen = 0;
        {
            std::unique_lock<std::mutex> lk(S.workerMtx);
            S.workerWakeCv.wait(lk, [] { return S.workerStop || S.workerBusy; });
            if (S.workerStop) return;
            job     = S.workerJob;
            usePerf = S.usePerf;
            if (job == WorkerJob::Compute) {
                waitCount = S.jobWaitFenceCount;
                for (uint32_t i = 0; i < waitCount; ++i) waitFences[i] = S.jobWaitFences[i];
                dxvkDev = S.dxvkDev;
                ctxId   = S.ctxId;
                gen     = S.jobGen;
            }
        }

        int64_t t0 = now_monotonic_ns();
        bool failed = false;
        bool jobStuck = false;
        bool fencesStuck = false;
        std::string errMsg;

        if (waitCount > 0 && dxvkDev != VK_NULL_HANDLE && S.fn.waitFences) {
            S.workerStage = "DXVK fence wait";
            VkResult wr = S.fn.waitFences(dxvkDev, waitCount, waitFences, VK_TRUE, kFenceTimeoutNs);
            if (wr != VK_SUCCESS) {
                failed = true;
                fencesStuck = (wr == VK_TIMEOUT);
                errMsg = fencesStuck ? "DXVK fence wait timed out before the LSFG job (2 s)"
                                     : "DXVK fence wait failed before the LSFG job (error " + std::to_string((int)wr) + ")";
            }
        }
        int64_t t1 = now_monotonic_ns();

        if (!failed) {
            try {
                if (job == WorkerJob::Release) {
                    S.workerStage = "LSFG device release";
                    if (usePerf) LSFG_3_1P::finalize();
                    else         LSFG_3_1::finalize();
                } else {
                    S.workerStage = "LSFG job submit";
                    if (usePerf) LSFG_3_1P::presentContext(ctxId, -1, {}, gen);
                    else         LSFG_3_1::presentContext(ctxId, -1, {}, gen);
                    S.workerStage = "LSFG GPU job wait";
                    if (!(usePerf ? LSFG_3_1P::waitIdle(kJobTimeoutNs) : LSFG_3_1::waitIdle(kJobTimeoutNs))) {
                        failed = true;
                        jobStuck = true;
                        errMsg = "LSFG GPU job timed out (3 s)";
                    }
                }
            } catch (const std::exception &e) {
                failed = true;
                errMsg = e.what();
            }
        }
        int64_t t2 = now_monotonic_ns();

        {
            std::lock_guard<std::mutex> lk(S.workerMtx);
            S.lastWorkerFenceMs   = (double)(t1 - t0) * 1e-6;
            S.lastWorkerComputeMs = (double)(t2 - t1) * 1e-6;
            if (failed) {
                S.workerFailed = true;
                S.workerError  = errMsg;
                if (jobStuck)    S.jobStuck = true;
                if (fencesStuck) S.fencesStuck = true;
                if (jobStuck || fencesStuck) S.waitTimedOut = true;
            }
            S.workerBusy = false;
        }
        S.workerDoneCv.notify_all();
        if (job == WorkerJob::Release) return;
    }
}

void start_worker_locked() {
    if (S.workerThread.joinable()) return;
    S.workerStop = false;
    S.workerBusy = false;
    S.workerFailed = false;
    S.workerError.clear();
    S.workerThread = std::thread(worker_loop);
}

/* False when the worker is stuck in the driver. Its thread is then given up. */
bool wait_worker_idle_locked() {
    if (S.workerStuck) return false;
    std::unique_lock<std::mutex> lk(S.workerMtx);
    if (S.workerDoneCv.wait_for(lk, std::chrono::milliseconds(kWorkerTimeoutMs), [] { return !S.workerBusy; })) {
        if (S.workerFailed && S.waitTimedOut) switch_off_locked(S.workerError);
        return true;
    }
    S.workerStop   = true;
    S.workerStuck  = true;
    S.waitTimedOut = true;
    if (S.workerThread.joinable()) S.workerThread.detach();
    switch_off_locked(std::string(S.workerStage.load()) + " did not return (6 s)");
    return false;
}

void stop_worker_locked() {
    if (!S.workerThread.joinable() || !wait_worker_idle_locked()) return;
    {
        std::lock_guard<std::mutex> lk(S.workerMtx);
        S.workerStop = true;
    }
    S.workerWakeCv.notify_all();
    S.workerThread.join();
    S.workerStop = false;
}

void dispatch_worker_job_locked(const VkFence *fences, uint32_t count, size_t gen, WorkerJob job = WorkerJob::Compute) {
    std::lock_guard<std::mutex> lk(S.workerMtx);
    S.workerJob = job;
    S.jobGen = gen;
    S.jobWaitFenceCount = std::min<uint32_t>(count, (uint32_t)kMaxJobFences);
    for (uint32_t i = 0; i < S.jobWaitFenceCount; ++i) {
        S.jobWaitFences[i] = fences[i];
    }
    S.workerBusy = true;
    S.workerWakeCv.notify_one();
}

void destroy_ahb_image(SharedAhbImage &img) {
    if (S.dxvkDev != VK_NULL_HANDLE) {
        if (img.view != VK_NULL_HANDLE && S.fn.destroyImgView)  S.fn.destroyImgView(S.dxvkDev, img.view, nullptr);
        if (img.image != VK_NULL_HANDLE && S.fn.destroyImage)   S.fn.destroyImage(S.dxvkDev, img.image, nullptr);
        if (img.memory != VK_NULL_HANDLE && S.fn.freeMemory)    S.fn.freeMemory(S.dxvkDev, img.memory, nullptr);
    }
    if (img.ahb && g_ahb.release) g_ahb.release(img.ahb);
    img = SharedAhbImage{};
}

void destroy_native_image(LocalNativeImage &img) {
    if (S.dxvkDev != VK_NULL_HANDLE) {
        if (img.view != VK_NULL_HANDLE && S.fn.destroyImgView)  S.fn.destroyImgView(S.dxvkDev, img.view, nullptr);
        if (img.image != VK_NULL_HANDLE && S.fn.destroyImage)   S.fn.destroyImage(S.dxvkDev, img.image, nullptr);
        if (img.memory != VK_NULL_HANDLE && S.fn.freeMemory)    S.fn.freeMemory(S.dxvkDev, img.memory, nullptr);
    }
    img = LocalNativeImage{};
}

bool create_local_native_image(LocalNativeImage &out, uint32_t w, uint32_t h, VkFormat fmt,
                               VkInstance inst, VkPhysicalDevice pd, PFN_vkGetInstanceProcAddr gipa,
                               VkDevice dev, const DevFns &fn) {
    if (!fn.getImgMemReq) return false;
    auto getMemProps = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        gipa(inst, "vkGetPhysicalDeviceMemoryProperties"));
    if (!getMemProps) return false;

    VkImageCreateInfo ici{};
    ici.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType     = VK_IMAGE_TYPE_2D;
    ici.format        = fmt;
    ici.extent        = { w, h, 1 };
    ici.mipLevels     = 1;
    ici.arrayLayers   = 1;
    ici.samples       = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ici.usage         = VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                      | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                      | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (fn.createImage(dev, &ici, nullptr, &out.image) != VK_SUCCESS) return false;

    VkMemoryRequirements mr{};
    fn.getImgMemReq(dev, out.image, &mr);
    VkPhysicalDeviceMemoryProperties mp{};
    getMemProps(pd, &mp);
    uint32_t memIdx = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((mr.memoryTypeBits & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            memIdx = i;
            break;
        }
    }
    if (memIdx == UINT32_MAX) {
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            if (mr.memoryTypeBits & (1u << i)) { memIdx = i; break; }
        }
    }
    if (memIdx == UINT32_MAX) { destroy_native_image(out); return false; }

    VkMemoryAllocateInfo mai{};
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = mr.size;
    mai.memoryTypeIndex = memIdx;
    if (fn.allocateMemory(dev, &mai, nullptr, &out.memory) != VK_SUCCESS) { destroy_native_image(out); return false; }
    if (fn.bindImageMemory(dev, out.image, out.memory, 0) != VK_SUCCESS) { destroy_native_image(out); return false; }

    VkImageViewCreateInfo ivci{};
    ivci.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image            = out.image;
    ivci.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format           = fmt;
    ivci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    if (fn.createImgView(dev, &ivci, nullptr, &out.view) != VK_SUCCESS) { destroy_native_image(out); return false; }

    out.format = fmt;
    out.width  = w;
    out.height = h;
    return true;
}

/* Waits for everything LSFG submitted to DXVK's queue. False when some of it is still pending. */
bool drain_dxvk_fences_locked() {
    if (S.fencesStuck) return false;
    if (S.dxvkDev == VK_NULL_HANDLE || !S.fn.waitFences) return true;
    VkFence  fences[1 + kCmdSlots]{};
    uint32_t count = 0;
    if (S.inSubmitted) fences[count++] = S.inFence;
    for (auto &sl : S.slots) {
        if (sl.submitted) fences[count++] = sl.fence;
    }
    if (count == 0) return true;
    if (S.fn.waitFences(S.dxvkDev, count, fences, VK_TRUE, kFenceTimeoutNs) == VK_TIMEOUT) {
        S.fencesStuck  = true;
        S.waitTimedOut = true;
        switch_off_locked("DXVK fence wait timed out while pausing or stopping LSFG (2 s)");
        return false;
    }
    S.inSubmitted = false;
    for (auto &sl : S.slots) sl.submitted = false;
    return true;
}

/* LSFG's VkDevice is only released on the worker: vkDeviceWaitIdle and vkDestroy* have no timeout. */
void release_backend_locked() {
    if (S.jobStuck) {
        LSFG_LOGW("LSFG device leaked: its last job never finished");
        if (S.usePerf) LSFG_3_1P::abandon();
        else           LSFG_3_1::abandon();
        return;
    }
    S.workerFailed = false;
    dispatch_worker_job_locked(nullptr, 0, 0, WorkerJob::Release);
    if (S.sessionOff) {
        S.workerThread.detach(); /* nothing needs the backend again, so the game does not wait for it */
        return;
    }
    if (wait_worker_idle_locked() && S.workerFailed) {
        LSFG_LOGW("LSFG cleanup warning: %s", S.workerError.c_str());
    }
}

void teardown_locked() {
    if (S.workerThread.joinable() && wait_worker_idle_locked()) {
        if (S.active) release_backend_locked();
        stop_worker_locked();
    }
    if (S.dxvkDev != VK_NULL_HANDLE && !S.workerStuck && drain_dxvk_fences_locked()) {
        if (S.fn.devWaitIdle) S.fn.devWaitIdle(S.dxvkDev);
        for (auto &inp : S.inputs)  destroy_ahb_image(inp);
        for (auto &out : S.outputs) destroy_ahb_image(out);
        for (auto &nat : S.nativeCopies) destroy_native_image(nat);
        if (S.inFence != VK_NULL_HANDLE && S.fn.destroyFence) S.fn.destroyFence(S.dxvkDev, S.inFence, nullptr);
        if (S.inCopyDoneSem != VK_NULL_HANDLE && S.fn.destroySem) S.fn.destroySem(S.dxvkDev, S.inCopyDoneSem, nullptr);
        for (auto &sl : S.slots) {
            if (sl.fence != VK_NULL_HANDLE && S.fn.destroyFence) S.fn.destroyFence(S.dxvkDev, sl.fence, nullptr);
            if (sl.doneSem != VK_NULL_HANDLE && S.fn.destroySem) S.fn.destroySem(S.dxvkDev, sl.doneSem, nullptr);
            if (sl.acqSem != VK_NULL_HANDLE && S.fn.destroySem)  S.fn.destroySem(S.dxvkDev, sl.acqSem, nullptr);
        }
        if (S.cmdPool != VK_NULL_HANDLE && S.fn.destroyCmdPool) S.fn.destroyCmdPool(S.dxvkDev, S.cmdPool, nullptr);
    }
    /* Whatever was not destroyed above is leaked because a stuck wait may still use it. */
    for (auto &inp : S.inputs)  inp = SharedAhbImage{};
    for (auto &out : S.outputs) out = SharedAhbImage{};
    for (auto &nat : S.nativeCopies) nat = LocalNativeImage{};
    for (auto &sl : S.slots) sl = CmdSlot{};
    S.active = false;
    S.ctxId = -1;
    S.genCount = 0;
    S.jobGen = S.readyGen = 0;
    S.resting = false;
    S.shownMode = 0;
    S.width = S.height = 0;
    S.nativeWidth = S.nativeHeight = 0;
    S.useNativeCopy = false;
    S.flip = 0;
    S.frameNo = 0;
    S.wasFmvBypassed = false;
    S.dxvkDev = VK_NULL_HANDLE;
    S.cmdPool = VK_NULL_HANDLE;
    S.inCmd = VK_NULL_HANDLE;
    S.inFence = VK_NULL_HANDLE;
    S.inSubmitted = false;
    S.inCopyDoneSem = VK_NULL_HANDLE;
    S.slotCursor = 0;
    S.activeKey.clear();
    S.lastNativeNs = 0;
    S.lastReturnNs = 0;
    S.fpsUpdateNs = 0;
    S.shown.clear();
    S.perfSamples = 0;
    S.perfWaitWorkerSumMs = 0.0;
    S.perfPresentSumMs = 0.0;
    S.perfWorkerFenceSumMs = 0.0;
    S.perfWorkerComputeSumMs = 0.0;
    g_out_fps.store(0.0f, std::memory_order_relaxed);
}

bool probe_gpu_locked(VkInstance inst, VkPhysicalDevice pd, PFN_vkGetInstanceProcAddr gipa, std::string &why) {
    if (S.gpuProbed) {
        if (!S.gpuOk) why = S.gpuWhy;
        return S.gpuOk;
    }
    S.gpuProbed = true;
    S.gpuOk = false;

    auto getProps   = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(inst, "vkGetPhysicalDeviceProperties"));
    auto getFeats1  = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(gipa(inst, "vkGetPhysicalDeviceFeatures"));
    auto getFmtProps = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(gipa(inst, "vkGetPhysicalDeviceFormatProperties"));
    auto enumExts   = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(gipa(inst, "vkEnumerateDeviceExtensionProperties"));
    auto getFeats2  = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(gipa(inst, "vkGetPhysicalDeviceFeatures2"));
    if (!getFeats2) {
        getFeats2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(gipa(inst, "vkGetPhysicalDeviceFeatures2KHR"));
    }
    if (!getProps || !enumExts) {
        S.gpuWhy = why = "Vulkan instance functions missing";
        return false;
    }

    VkPhysicalDeviceProperties props{};
    getProps(pd, &props);

    uint32_t ec = 0;
    enumExts(pd, nullptr, &ec, nullptr);
    std::vector<VkExtensionProperties> extList(ec);
    if (ec > 0) enumExts(pd, nullptr, &ec, extList.data());
    std::unordered_set<std::string> exts;
    for (const auto &e : extList) exts.insert(e.extensionName);
    auto hasExt = [&](const char *n) { return exts.find(n) != exts.end(); };

    if (!hasExt(VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME)) {
        S.gpuWhy = why = "Driver lacks AHardwareBuffer sharing extension";
        return false;
    }

    VkPhysicalDeviceVulkan12Features vk12{};
    vk12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VkPhysicalDeviceTimelineSemaphoreFeaturesKHR tlExt{};
    tlExt.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES_KHR;
    VkPhysicalDeviceVulkanMemoryModelFeaturesKHR vmmExt{};
    vmmExt.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES_KHR;
    VkPhysicalDeviceFeatures2 feats2{};
    feats2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;

    const uint32_t instApi = ff13_vk_select_api_version(reinterpret_cast<void *>(gipa));
    const uint32_t effApi  = (instApi > 0 && instApi < props.apiVersion) ? instApi : props.apiVersion;
    const bool api12 = (effApi >= VK_API_VERSION_1_2);
    void **tail = &feats2.pNext;
    if (api12) {
        *tail = &vk12;
        tail = &vk12.pNext;
    } else {
        if (hasExt(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME)) { *tail = &tlExt; tail = &tlExt.pNext; }
        if (hasExt(VK_KHR_VULKAN_MEMORY_MODEL_EXTENSION_NAME)) { *tail = &vmmExt; tail = &vmmExt.pNext; }
    }
    if (getFeats2) {
        getFeats2(pd, &feats2);
    } else if (getFeats1) {
        getFeats1(pd, &feats2.features);
    }

    if (feats2.features.shaderStorageImageWriteWithoutFormat != VK_TRUE) {
        S.gpuWhy = why = "Driver lacks shaderStorageImageWriteWithoutFormat";
        return false;
    }

    bool rgba8Storage = true;
    bool rgba16fStorage = true;
    bool r8Storage = (feats2.features.shaderStorageImageExtendedFormats == VK_TRUE);
    if (getFmtProps) {
        VkFormatProperties fp{};
        getFmtProps(pd, VK_FORMAT_R8G8B8A8_UNORM, &fp);
        rgba8Storage = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
        fp = {};
        getFmtProps(pd, VK_FORMAT_R16G16B16A16_SFLOAT, &fp);
        rgba16fStorage = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
        fp = {};
        getFmtProps(pd, VK_FORMAT_R8_UNORM, &fp);
        r8Storage = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
    }
    if (!rgba8Storage || !rgba16fStorage) {
        S.gpuWhy = why = "Driver lacks RGBA8/RGBA16F storage image support";
        return false;
    }

    bool hasTimeline = api12 ? (vk12.timelineSemaphore == VK_TRUE) : (tlExt.timelineSemaphore == VK_TRUE);
    bool hasVmm      = api12 ? (vk12.vulkanMemoryModel == VK_TRUE) : (vmmExt.vulkanMemoryModel == VK_TRUE);

    if (effApi >= VK_API_VERSION_1_3) {
        S.spirvVersion = 0x00010600u; /* SPIR-V 1.6 */
    } else if (effApi >= VK_API_VERSION_1_2) {
        S.spirvVersion = 0x00010500u; /* SPIR-V 1.5 */
    } else {
        S.spirvVersion = 0x00010300u; /* SPIR-V 1.3 (Vulkan 1.1 compliant) */
    }
    /* Only emit VulkanMemoryModel when both Vulkan >= 1.2 and feature are supported;
     * otherwise emit Logical GLSL450 SPIR-V 1.3 (works on Mali Vulkan 1.1 & drivers without VMM). */
    S.useVmm      = hasVmm && (effApi >= VK_API_VERSION_1_2);
    S.r8StorageOk = r8Storage;
    S.deviceUuid  = (static_cast<uint64_t>(props.vendorID) << 32) | props.deviceID;
    S.gpuOk       = true;
    LSFG_LOGI("GPU ready for LSFG: %s (Vulkan %u.%u.%u, effApi=%u.%u, spv=%u.%u, vmm=%d, timeline=%d, r8Storage=%d, extFmt=%d, uuid=0x%016llx)",
              props.deviceName,
              VK_API_VERSION_MAJOR(props.apiVersion),
              VK_API_VERSION_MINOR(props.apiVersion),
              VK_API_VERSION_PATCH(props.apiVersion),
              VK_API_VERSION_MAJOR(effApi),
              VK_API_VERSION_MINOR(effApi),
              (S.spirvVersion >> 16) & 0xFFu,
              (S.spirvVersion >> 8) & 0xFFu,
              (int)S.useVmm,
              (int)hasTimeline,
              (int)S.r8StorageOk,
              (int)(feats2.features.shaderStorageImageExtendedFormats == VK_TRUE),
              (unsigned long long)S.deviceUuid);
    return true;
}

bool create_shared_ahb(SharedAhbImage &out, uint32_t w, uint32_t h, VkDevice dev, const DevFns &fn) {
    constexpr uint64_t kAhbUsageStorage = (1ULL << 24); /* AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER */
    AHardwareBuffer_Desc desc{};
    desc.width  = w;
    desc.height = h;
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    desc.usage  = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE
                | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT
                | kAhbUsageStorage;
    if (g_ahb.allocate(&desc, &out.ahb) != 0 || !out.ahb) {
        out.ahb = nullptr;
        desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT;
        if (g_ahb.allocate(&desc, &out.ahb) != 0 || !out.ahb) return false;
    }

    VkAndroidHardwareBufferPropertiesANDROID ahbProps{};
    ahbProps.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID;
    if (fn.getAhbProps(dev, out.ahb, &ahbProps) != VK_SUCCESS) return false;

    VkExternalMemoryImageCreateInfo extImg{};
    extImg.sType       = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    extImg.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;

    /* Include VK_IMAGE_USAGE_STORAGE_BIT on DXVK's imported VkImage so Adreno UBWC and
     * Mali AFBC disable framebuffer-only compression identically to lsfgvk's compute VkImage. */
    VkImageCreateInfo ici{};
    ici.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.pNext         = &extImg;
    ici.imageType     = VK_IMAGE_TYPE_2D;
    ici.format        = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent        = { w, h, 1 };
    ici.mipLevels     = 1;
    ici.arrayLayers   = 1;
    ici.samples       = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ici.usage         = VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                      | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                      | VK_IMAGE_USAGE_SAMPLED_BIT
                      | VK_IMAGE_USAGE_STORAGE_BIT;
    ici.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (fn.createImage(dev, &ici, nullptr, &out.image) != VK_SUCCESS) return false;

    uint32_t memIdx = UINT32_MAX;
    for (uint32_t i = 0; i < 32; ++i) {
        if (ahbProps.memoryTypeBits & (1u << i)) { memIdx = i; break; }
    }
    if (memIdx == UINT32_MAX) return false;

    VkImportAndroidHardwareBufferInfoANDROID importInfo{};
    importInfo.sType  = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID;
    importInfo.buffer = out.ahb;

    VkMemoryDedicatedAllocateInfo dedInfo{};
    dedInfo.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedInfo.pNext = &importInfo;
    dedInfo.image = out.image;

    VkMemoryAllocateInfo mai{};
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.pNext           = &dedInfo;
    mai.allocationSize  = ahbProps.allocationSize;
    mai.memoryTypeIndex = memIdx;

    if (fn.allocateMemory(dev, &mai, nullptr, &out.memory) != VK_SUCCESS) return false;
    if (fn.bindImageMemory(dev, out.image, out.memory, 0) != VK_SUCCESS) return false;

    VkImageViewCreateInfo ivci{};
    ivci.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image            = out.image;
    ivci.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format           = VK_FORMAT_R8G8B8A8_UNORM;
    ivci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    if (fn.createImgView(dev, &ivci, nullptr, &out.view) != VK_SUCCESS) return false;

    out.initialized = false;
    return true;
}

bool compute_dll_key(const std::string &path, std::string &keyOut) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    uint64_t hash = 14695981039346656037ull;
    uint64_t total = 0;
    char buf[65536];
    while (f.read(buf, sizeof(buf)) || f.gcount() > 0) {
        size_t n = (size_t)f.gcount();
        total += n;
        for (size_t i = 0; i < n; ++i) {
            hash ^= (uint8_t)buf[i];
            hash *= 1099511628211ull;
        }
    }
    if (total == 0) return false;
    char hex[64];
    std::snprintf(hex, sizeof(hex), "%llu_%016llx", (unsigned long long)total, (unsigned long long)hash);
    keyOut = hex;
    return true;
}

std::string sanitize_shader_name(const std::string &name) {
    std::string out;
    out.reserve(name.size() + 4);
    for (char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') out.push_back(c);
        else if (c == '[') out.push_back('_');
    }
    out += ".spv";
    return out;
}

bool read_spv_file(const std::filesystem::path &p, std::vector<uint8_t> &out) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) return false;
    auto sz = f.tellg();
    if (sz < 20 || (sz % 4) != 0) return false;
    f.seekg(0);
    out.resize((size_t)sz);
    if (!f.read(reinterpret_cast<char *>(out.data()), sz)) return false;
    uint32_t magic = 0;
    std::memcpy(&magic, out.data(), 4);
    return magic == kSpirvMagic;
}

void write_spv_file(const std::filesystem::path &p, const std::vector<uint8_t> &spv) {
    if (p.empty() || spv.empty()) return;
    std::filesystem::path tmp = p.string() + ".tmp";
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return;
    f.write(reinterpret_cast<const char *>(spv.data()), (std::streamsize)spv.size());
    f.close();
    std::error_code ec;
    std::filesystem::rename(tmp, p, ec);
}

static void compute_lsfg_extent(uint32_t swapW, uint32_t swapH, int maxHeight,
                                uint32_t &outLsfgW, uint32_t &outLsfgH,
                                uint32_t &outNatW, uint32_t &outNatH) {
    uint32_t natW = swapW;
    uint32_t natH = swapH;
    const char *ew = std::getenv("FF13_WIDTH");
    const char *eh = std::getenv("FF13_HEIGHT");
    if (ew && eh) {
        int gw = std::atoi(ew);
        int gh = std::atoi(eh);
        if (gw >= 320 && gh >= 180) {
            natW = std::min<uint32_t>(swapW, (uint32_t)gw);
            natH = std::min<uint32_t>(swapH, (uint32_t)gh);
        }
    }
    if (natW > 1280u) {
        natH = (uint32_t)((uint64_t)natH * 1280u / natW);
        natW = 1280u;
    }
    if (natH > 720u) {
        natW = (uint32_t)((uint64_t)natW * 720u / natH);
        natH = 720u;
    }
    outNatW = std::max<uint32_t>(64u, natW & ~1u);
    outNatH = std::max<uint32_t>(64u, natH & ~1u);

    uint32_t targetW = outNatW;
    uint32_t targetH = outNatH;
    if (maxHeight >= 240 && targetH > (uint32_t)maxHeight) {
        targetW = (uint32_t)((uint64_t)targetW * (uint32_t)maxHeight / targetH);
        targetH = (uint32_t)maxHeight;
    }
    outLsfgW = std::max<uint32_t>(64u, targetW & ~7u);
    outLsfgH = std::max<uint32_t>(64u, targetH & ~7u);
}

bool init_chain_locked(const FF13LsfgPresentArgs *args, int mult, int flow, int maxH, bool perf,
                       const std::string &dllPath, const std::string &key, std::string &why) {
    teardown_locked();
    if (S.sessionOff) {
        why = S.offReason;
        return false;
    }

    if (!load_ahb_api(why)) return false;
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(args->fnGetInstProcAddr);
    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(args->fnGetDevProcAddr);
    VkInstance       inst = reinterpret_cast<VkInstance>(args->instance);
    VkPhysicalDevice pd   = reinterpret_cast<VkPhysicalDevice>(args->physicalDevice);
    VkDevice         dev  = reinterpret_cast<VkDevice>(args->device);
    if (!gipa || !gdpa || !inst || !pd || !dev) {
        why = "Missing Vulkan handles";
        return false;
    }
    if (!probe_gpu_locked(inst, pd, gipa, why)) return false;
    if (!S.fn.load(dev, gdpa)) {
        why = "DXVK device missing AHardwareBuffer Vulkan functions (restart required or driver unsupported)";
        return false;
    }
    S.dxvkDev = dev;

    std::string dllKey;
    if (!compute_dll_key(dllPath, dllKey)) {
        why = "Lossless.dll not found";
        return false;
    }

    std::filesystem::path cacheRoot;
    {
        std::lock_guard<std::mutex> lk(g_cfg_mtx);
        if (!g_cache_root.empty()) {
            cacheRoot = std::filesystem::path(g_cache_root);
        }
    }

    uint32_t lsfgW = args->width, lsfgH = args->height;
    uint32_t natW  = args->width, natH  = args->height;
    compute_lsfg_extent(args->width, args->height, maxH, lsfgW, lsfgH, natW, natH);
    bool wantNativeCopy = (lsfgW < natW || lsfgH < natH);

    size_t genCount = (size_t)std::clamp(mult - 1, 1, (int)kMaxGen);
    for (auto &inp : S.inputs) {
        if (!create_shared_ahb(inp, lsfgW, lsfgH, dev, S.fn)) {
            why = "Failed to allocate/import input AHardwareBuffer";
            teardown_locked();
            return false;
        }
    }
    std::vector<AHardwareBuffer *> outAhbs;
    outAhbs.reserve(genCount);
    for (size_t i = 0; i < genCount; ++i) {
        if (!create_shared_ahb(S.outputs[i], lsfgW, lsfgH, dev, S.fn)) {
            why = "Failed to allocate/import output AHardwareBuffer";
            teardown_locked();
            return false;
        }
        outAhbs.push_back(S.outputs[i].ahb);
    }
    if (wantNativeCopy) {
        VkFormat natFmt = static_cast<VkFormat>(args->vkFormat);
        bool okNat = true;
        for (auto &nat : S.nativeCopies) {
            if (!create_local_native_image(nat, natW, natH, natFmt, inst, pd, gipa, dev, S.fn)) {
                okNat = false;
                break;
            }
        }
        if (!okNat) {
            for (auto &nat : S.nativeCopies) destroy_native_image(nat);
            wantNativeCopy = false;
        }
    }

    VkCommandPoolCreateInfo cpci{};
    cpci.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = args->queueFamily;
    if (S.fn.createCmdPool(dev, &cpci, nullptr, &S.cmdPool) != VK_SUCCESS) {
        why = "vkCreateCommandPool failed";
        teardown_locked();
        return false;
    }

    VkCommandBuffer cbs[1 + kCmdSlots]{};
    VkCommandBufferAllocateInfo cbai{};
    cbai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool        = S.cmdPool;
    cbai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = (uint32_t)(1 + kCmdSlots);
    if (S.fn.allocCmdBufs(dev, &cbai, cbs) != VK_SUCCESS) {
        why = "vkAllocateCommandBuffers failed";
        teardown_locked();
        return false;
    }
    S.inCmd = cbs[0];

    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkSemaphoreCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (S.fn.createFence(dev, &fci, nullptr, &S.inFence) != VK_SUCCESS ||
        S.fn.createSem(dev, &sci, nullptr, &S.inCopyDoneSem) != VK_SUCCESS) {
        why = "Failed to create LSFG input sync primitives";
        teardown_locked();
        return false;
    }
    for (size_t i = 0; i < kCmdSlots; ++i) {
        S.slots[i].cmd = cbs[1 + i];
        S.slots[i].submitted = false;
        if (S.fn.createFence(dev, &fci, nullptr, &S.slots[i].fence) != VK_SUCCESS ||
            S.fn.createSem(dev, &sci, nullptr, &S.slots[i].doneSem) != VK_SUCCESS ||
            S.fn.createSem(dev, &sci, nullptr, &S.slots[i].acqSem) != VK_SUCCESS) {
            why = "Failed to create LSFG ring sync primitives";
            teardown_locked();
            return false;
        }
    }

    /* Transition all shared AHB images (inputs[0..1] and outputs[0..genCount-1]) to
     * VK_IMAGE_LAYOUT_GENERAL, zero-clear them, and release ownership to VK_QUEUE_FAMILY_EXTERNAL
     * so lsfgvk's very first presentContext() acquires every image symmetrically in GENERAL layout. */
    {
        VkQueue queue = reinterpret_cast<VkQueue>(args->queue);
        S.fn.resetCmdBuf(S.inCmd, 0);
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (S.fn.beginCmdBuf(S.inCmd, &bi) != VK_SUCCESS) {
            why = "Failed to begin LSFG AHB init command buffer";
            teardown_locked();
            return false;
        }

        std::vector<SharedAhbImage *> allAhbs;
        allAhbs.reserve(2 + genCount);
        allAhbs.push_back(&S.inputs[0]);
        allAhbs.push_back(&S.inputs[1]);
        for (size_t i = 0; i < genCount; ++i) allAhbs.push_back(&S.outputs[i]);

        std::vector<VkImageMemoryBarrier> toDst(allAhbs.size());
        for (size_t i = 0; i < allAhbs.size(); ++i) {
            VkImageMemoryBarrier &b = toDst[i];
            b = {};
            b.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.srcAccessMask       = 0;
            b.dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image               = allAhbs[i]->image;
            b.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        }
        S.fn.cmdBarrier(S.inCmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        0, 0, nullptr, 0, nullptr, (uint32_t)toDst.size(), toDst.data());

        if (S.fn.cmdClear) {
            VkClearColorValue black{};
            black.float32[3] = 1.0f;
            VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            for (SharedAhbImage *img : allAhbs) {
                S.fn.cmdClear(S.inCmd, img->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
            }
        }

        std::vector<VkImageMemoryBarrier> toExt(allAhbs.size());
        for (size_t i = 0; i < allAhbs.size(); ++i) {
            VkImageMemoryBarrier &b = toExt[i];
            b = {};
            b.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.dstAccessMask       = 0;
            b.oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.newLayout           = VK_IMAGE_LAYOUT_GENERAL;
            b.srcQueueFamilyIndex = args->queueFamily;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
            b.image               = allAhbs[i]->image;
            b.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        }
        S.fn.cmdBarrier(S.inCmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                        0, 0, nullptr, 0, nullptr, (uint32_t)toExt.size(), toExt.data());

        if (S.fn.endCmdBuf(S.inCmd) != VK_SUCCESS) {
            why = "Failed to record LSFG AHB init command buffer";
            teardown_locked();
            return false;
        }
        S.fn.resetFences(dev, 1, &S.inFence);
        VkSubmitInfo si{};
        si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers    = &S.inCmd;
        S.inSubmitted = (S.fn.queueSubmit(queue, 1, &si, S.inFence) == VK_SUCCESS);
        if (!S.inSubmitted ||
            S.fn.waitFences(dev, 1, &S.inFence, VK_TRUE, kFenceTimeoutNs) != VK_SUCCESS) {
            why = "Failed to submit LSFG AHB init barriers";
            teardown_locked();
            return false;
        }
        for (SharedAhbImage *img : allAhbs) img->initialized = true;
    }

    bool extracted = false;
    size_t hits = 0, translated = 0;
    bool actualPerf = perf;

    auto finalizeBackend = [](bool isPerf) {
        try {
            if (isPerf) LSFG_3_1P::finalize();
            else        LSFG_3_1::finalize();
        } catch (...) {}
    };

    auto isOomError = [](const std::string &msg) -> bool {
        return msg.find("error -2") != std::string::npos
            || msg.find("-1000069000") != std::string::npos
            || msg.find("allocate memory") != std::string::npos
            || msg.find("allocate descriptor set") != std::string::npos
            || msg.find("create descriptor pool") != std::string::npos
            || msg.find("OUT_OF_DEVICE_MEMORY") != std::string::npos
            || msg.find("OUT_OF_HOST_MEMORY") != std::string::npos
            || msg.find("OUT_OF_POOL_MEMORY") != std::string::npos;
    };

    auto tryInitBackend = [&](uint32_t spvVer, bool useVmm, bool usePerfMode) {
        std::filesystem::path cacheDir;
        if (!cacheRoot.empty()) {
            char tag[32];
            std::snprintf(tag, sizeof(tag), "_spv%u%u_%s",
                          (spvVer >> 16) & 0xFFu,
                          (spvVer >> 8) & 0xFFu,
                          useVmm ? "vmm" : "glsl");
            cacheDir = cacheRoot / (dllKey + tag);
            std::error_code ec;
            std::filesystem::create_directories(cacheDir, ec);
            if (ec) cacheDir.clear();
        }

        auto shaderLoader = [&](const std::string &name) -> std::vector<uint8_t> {
            std::filesystem::path cf;
            if (!cacheDir.empty()) {
                cf = cacheDir / sanitize_shader_name(name);
                std::vector<uint8_t> cached;
                if (read_spv_file(cf, cached)) {
                    ++hits;
                    return cached;
                }
            }
            if (!extracted) {
                Extract::extractShaders(dllPath);
                extracted = true;
            }
            auto dxbc = Extract::getShader(name);
            auto spv  = Extract::translateShader(std::move(dxbc), spvVer, useVmm);
            if (spv.size() < 20) throw std::runtime_error("Empty SPIR-V for " + name);
            write_spv_file(cf, spv);
            ++translated;
            return spv;
        };

        float flowInvScale = 100.0f / (float)std::clamp(flow, 25, 100);
        VkExtent2D ext{ lsfgW, lsfgH };
        if (usePerfMode) {
            LSFG_3_1P::initialize(S.deviceUuid, false, flowInvScale, (uint64_t)genCount, shaderLoader);
            S.ctxId = LSFG_3_1P::createContextFromAHB(S.inputs[0].ahb, S.inputs[1].ahb, outAhbs, ext, VK_FORMAT_R8G8B8A8_UNORM);
        } else {
            LSFG_3_1::initialize(S.deviceUuid, false, flowInvScale, (uint64_t)genCount, shaderLoader);
            S.ctxId = LSFG_3_1::createContextFromAHB(S.inputs[0].ahb, S.inputs[1].ahb, outAhbs, ext, VK_FORMAT_R8G8B8A8_UNORM);
        }
    };

    bool initOk = false;
    std::string lastErr;
    try {
        tryInitBackend(S.spirvVersion, S.useVmm, actualPerf);
        initOk = true;
    } catch (const std::exception &e) {
        lastErr = e.what();
        finalizeBackend(actualPerf);
        S.ctxId = -1;

        if (isOomError(lastErr) && !actualPerf) {
            /* LSFG 3.1 allocates ~2x more pyramid VkImages/VkDeviceMemory objects than 3.1P,
             * which can exceed mobile Vulkan driver memory/allocation limits (e.g. PanVK Mali).
             * Auto-fallback to LSFG 3.1P without falsely downgrading SPIR-V version. */
            LSFG_LOGW("LSFG 3.1 hit Vulkan memory limit (lsfg=%ux%u %dx flow=%d%%: %s) — auto-falling back to LSFG 3.1P",
                      lsfgW, lsfgH, mult, flow, lastErr.c_str());
            actualPerf = true;
            hits = 0;
            translated = 0;
            try {
                tryInitBackend(S.spirvVersion, S.useVmm, true);
                initOk = true;
            } catch (const std::exception &eOom) {
                lastErr = eOom.what();
                finalizeBackend(true);
                S.ctxId = -1;
            }
        }

        /* If SPIR-V 1.5/1.6 + VulkanMemoryModel failed pipeline/shader creation on a mobile driver
         * (e.g. Mali / PanVK returning VK_ERROR_INITIALIZATION_FAILED), retry once with
         * Vulkan 1.1-compliant SPIR-V 1.3 + Logical GLSL450 before giving up. */
        if (!initOk && !isOomError(lastErr) && (S.useVmm || S.spirvVersion > 0x00010300u)) {
            LSFG_LOGW("LSFG %s init failed with spv=%u.%u vmm=%d (%s) — retrying with SPIR-V 1.3 GLSL450",
                      actualPerf ? "3.1P" : "3.1",
                      (S.spirvVersion >> 16) & 0xFFu,
                      (S.spirvVersion >> 8) & 0xFFu,
                      (int)S.useVmm, lastErr.c_str());
            hits = 0;
            translated = 0;
            S.spirvVersion = 0x00010300u;
            S.useVmm = false;
            try {
                tryInitBackend(S.spirvVersion, S.useVmm, actualPerf);
                initOk = true;
            } catch (const std::exception &e2) {
                lastErr = e2.what();
                finalizeBackend(actualPerf);
                S.ctxId = -1;
                if (isOomError(lastErr) && !actualPerf) {
                    LSFG_LOGW("LSFG 3.1 (spv=1.3) hit Vulkan memory limit (%s) — auto-falling back to LSFG 3.1P",
                              lastErr.c_str());
                    actualPerf = true;
                    hits = 0;
                    translated = 0;
                    try {
                        tryInitBackend(S.spirvVersion, S.useVmm, true);
                        initOk = true;
                    } catch (const std::exception &e3) {
                        lastErr = e3.what();
                        finalizeBackend(true);
                        S.ctxId = -1;
                    }
                }
            }
        }
    }

    if (extracted) Extract::clearShaders();
    if (!initOk) {
        char ctxBuf[160];
        std::snprintf(ctxBuf, sizeof(ctxBuf), "LSFG %s init failed (lsfg=%ux%u %dx flow=%d%%): ",
                      actualPerf ? "3.1P" : "3.1", lsfgW, lsfgH, mult, flow);
        why = std::string(ctxBuf) + lastErr;
        teardown_locked();
        return false;
    }

    S.active        = true;
    S.usePerf       = actualPerf;
    S.genCount      = genCount;
    S.jobGen        = genCount;
    S.readyGen      = genCount;
    S.width         = lsfgW;
    S.height        = lsfgH;
    S.nativeWidth   = natW;
    S.nativeHeight  = natH;
    S.useNativeCopy = wantNativeCopy;
    S.activeKey     = key;
    S.flip          = 0;
    S.frameNo       = 0;
    S.slotCursor    = 0;
    start_worker_locked();
    LSFG_LOGI("LSFG %s active [async-worker, spv=%u.%u %s r8Storage=%d] (lsfg=%ux%u, native=%ux%u%s -> swap=%ux%u, %dx, flow=%d%%, spv_cache_hits=%zu, translated=%zu)",
              actualPerf ? "3.1P" : "3.1",
              (S.spirvVersion >> 16) & 0xFFu,
              (S.spirvVersion >> 8) & 0xFFu,
              S.useVmm ? "VMM" : "GLSL450",
              (int)S.r8StorageOk,
              lsfgW, lsfgH, natW, natH,
              wantNativeCopy ? " [crisp-native-copy]" : "",
              args->width, args->height, mult, flow, hits, translated);
    return true;
}

/* Lets the running job end. The next LSFG frame starts again at frame 0. */
bool pause_chain_locked() {
    if (!wait_worker_idle_locked() || S.sessionOff || !drain_dxvk_fences_locked()) {
        teardown_locked();
        return false;
    }
    S.frameNo = 0;
    S.lastNativeNs = 0;
    S.lastReturnNs = 0;
    S.fpsUpdateNs = 0;
    S.shown.clear();
    g_out_fps.store(0.0f, std::memory_order_relaxed);
    return true;
}

/* Submits swapImg -> dstInput (and optional full-res dstNative) copy asynchronously.
 * Signals S.inCopyDoneSem (for chained swapImg reuse/present) and S.inFence (for LSFG worker). */
bool blit_swap_to_input_async(const FF13LsfgPresentArgs *args, SharedAhbImage &dstInput,
                              LocalNativeImage *dstNative) {
    VkQueue queue = reinterpret_cast<VkQueue>(args->queue);
    VkImage swapImg = reinterpret_cast<VkImage>(args->swapImages[args->curImageIndex]);
    VkSemaphore waitSem = reinterpret_cast<VkSemaphore>(args->waitPresentSem);
    const bool doNative = (dstNative != nullptr && dstNative->image != VK_NULL_HANDLE);

    S.fn.resetCmdBuf(S.inCmd, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (S.fn.beginCmdBuf(S.inCmd, &bi) != VK_SUCCESS) return false;

    VkImageMemoryBarrier pre[3]{};
    uint32_t preCount = 2;
    pre[0].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    pre[0].srcAccessMask       = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    pre[0].dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
    pre[0].oldLayout           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    pre[0].newLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    pre[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[0].image               = swapImg;
    pre[0].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

    pre[1].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    pre[1].srcAccessMask       = 0;
    pre[1].dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
    pre[1].oldLayout           = dstInput.initialized ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
    pre[1].newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    pre[1].srcQueueFamilyIndex = dstInput.initialized ? VK_QUEUE_FAMILY_EXTERNAL : VK_QUEUE_FAMILY_IGNORED;
    pre[1].dstQueueFamilyIndex = dstInput.initialized ? args->queueFamily : VK_QUEUE_FAMILY_IGNORED;
    pre[1].image               = dstInput.image;
    pre[1].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

    if (doNative) {
        pre[2].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        pre[2].srcAccessMask       = 0;
        pre[2].dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
        pre[2].oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
        pre[2].newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        pre[2].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre[2].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre[2].image               = dstNative->image;
        pre[2].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        preCount = 3;
    }

    S.fn.cmdBarrier(S.inCmd,
                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT,
                    0, 0, nullptr, 0, nullptr, preCount, pre);

    if (S.width == args->width && S.height == args->height &&
        args->vkFormat == VK_FORMAT_R8G8B8A8_UNORM && S.fn.cmdCopy != nullptr) {
        VkImageCopy cp{};
        cp.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        cp.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        cp.extent         = { S.width, S.height, 1 };
        S.fn.cmdCopy(S.inCmd,
                     swapImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     dstInput.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     1, &cp);
    } else {
        VkImageBlit region{};
        region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        region.srcOffsets[1]  = { (int32_t)args->width, (int32_t)args->height, 1 };
        region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        region.dstOffsets[1]  = { (int32_t)S.width, (int32_t)S.height, 1 };
        S.fn.cmdBlit(S.inCmd,
                     swapImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     dstInput.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     1, &region, VK_FILTER_LINEAR);
    }

    if (doNative) {
        if (dstNative->width == args->width && dstNative->height == args->height && S.fn.cmdCopy != nullptr) {
            VkImageCopy cp{};
            cp.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            cp.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            cp.extent         = { dstNative->width, dstNative->height, 1 };
            S.fn.cmdCopy(S.inCmd,
                         swapImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         dstNative->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         1, &cp);
        } else {
            VkImageBlit region{};
            region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            region.srcOffsets[1]  = { (int32_t)args->width, (int32_t)args->height, 1 };
            region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            region.dstOffsets[1]  = { (int32_t)dstNative->width, (int32_t)dstNative->height, 1 };
            S.fn.cmdBlit(S.inCmd,
                         swapImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         dstNative->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         1, &region, VK_FILTER_LINEAR);
        }
    }

    VkImageMemoryBarrier post[3]{};
    uint32_t postCount = 2;
    post[0].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    post[0].srcAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
    post[0].dstAccessMask       = VK_ACCESS_MEMORY_READ_BIT;
    post[0].oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    post[0].newLayout           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    post[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post[0].image               = swapImg;
    post[0].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

    post[1].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    post[1].srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
    post[1].dstAccessMask       = 0;
    post[1].oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    post[1].newLayout           = VK_IMAGE_LAYOUT_GENERAL;
    post[1].srcQueueFamilyIndex = args->queueFamily;
    post[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    post[1].image               = dstInput.image;
    post[1].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

    if (doNative) {
        post[2].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        post[2].srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
        post[2].dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
        post[2].oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        post[2].newLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        post[2].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        post[2].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        post[2].image               = dstNative->image;
        post[2].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        postCount = 3;
    }

    S.fn.cmdBarrier(S.inCmd,
                    VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                    0, 0, nullptr, 0, nullptr, postCount, post);

    if (S.fn.endCmdBuf(S.inCmd) != VK_SUCCESS) return false;

    S.fn.resetFences(S.dxvkDev, 1, &S.inFence);
    S.inSubmitted = false;
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{};
    si.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount   = waitSem != VK_NULL_HANDLE ? 1u : 0u;
    si.pWaitSemaphores      = waitSem != VK_NULL_HANDLE ? &waitSem : nullptr;
    si.pWaitDstStageMask    = waitSem != VK_NULL_HANDLE ? &waitStage : nullptr;
    si.commandBufferCount   = 1;
    si.pCommandBuffers      = &S.inCmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores    = &S.inCopyDoneSem;

    if (S.fn.queueSubmit(queue, 1, &si, S.inFence) != VK_SUCCESS) return false;
    S.inSubmitted = true;
    dstInput.initialized = true;
    return true;
}

/* Null when the slot's previous present is still on the GPU. The next call then stops LSFG. */
CmdSlot *acquire_ring_slot() {
    CmdSlot &sl = S.slots[S.slotCursor];
    if (sl.submitted) {
        if (S.fn.waitFences(S.dxvkDev, 1, &sl.fence, VK_TRUE, kFenceTimeoutNs) == VK_TIMEOUT) {
            S.workerFailed = true;
            S.workerError  = "DXVK fence wait timed out for an LSFG present slot (2 s)";
            S.workerStage  = "present slot wait";
            S.fencesStuck  = true;
            S.waitTimedOut = true;
            return nullptr;
        }
        sl.submitted = false;
    }
    S.slotCursor = (S.slotCursor + 1u) % kCmdSlots;
    return &sl;
}

/* Presents the current swapchain image as it is, after blit_swap_to_input_async() took over its semaphore. */
int present_copied_frame(const FF13LsfgPresentArgs *args) {
    VkSwapchainKHR sc = reinterpret_cast<VkSwapchainKHR>(args->swapchain);
    VkPresentInfoKHR pi{};
    pi.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores    = &S.inCopyDoneSem;
    pi.swapchainCount     = 1;
    pi.pSwapchains        = &sc;
    pi.pImageIndices      = &args->curImageIndex;
    VkResult pr = S.fn.queuePresent(reinterpret_cast<VkQueue>(args->queue), &pi);
    return (pr == VK_SUCCESS || pr == VK_SUBOPTIMAL_KHR) ? 1 : -1;
}

VkResult present_ahb_pipelined(const FF13LsfgPresentArgs *args, SharedAhbImage &srcAhb,
                               uint32_t swapIdx, VkSemaphore waitAcqSem, CmdSlot &sl, bool useFsr) {
    VkQueue queue = reinterpret_cast<VkQueue>(args->queue);
    VkSwapchainKHR sc = reinterpret_cast<VkSwapchainKHR>(args->swapchain);
    VkImage swapImg = reinterpret_cast<VkImage>(args->swapImages[swapIdx]);

    S.fn.resetCmdBuf(sl.cmd, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (S.fn.beginCmdBuf(sl.cmd, &bi) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;

    bool fsrRecorded = false;
    bool alreadyAcquired = false;
    if (useFsr && srcAhb.view != VK_NULL_HANDLE) {
        VkImageMemoryBarrier preAhb{};
        preAhb.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        preAhb.srcAccessMask       = 0;
        preAhb.dstAccessMask       = VK_ACCESS_SHADER_READ_BIT;
        preAhb.oldLayout           = VK_IMAGE_LAYOUT_GENERAL;
        preAhb.newLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        preAhb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
        preAhb.dstQueueFamilyIndex = args->queueFamily;
        preAhb.image               = srcAhb.image;
        preAhb.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        S.fn.cmdBarrier(sl.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                        0, 0, nullptr, 0, nullptr, 1, &preAhb);
        alreadyAcquired = true;

        fsrRecorded = ff13fsr::record_upscale_to_swap(args, sl.cmd, srcAhb.view, S.width, S.height, swapIdx);
        if (fsrRecorded) {
            VkImageMemoryBarrier postAhb{};
            postAhb.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            postAhb.srcAccessMask       = VK_ACCESS_SHADER_READ_BIT;
            postAhb.dstAccessMask       = 0;
            postAhb.oldLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            postAhb.newLayout           = VK_IMAGE_LAYOUT_GENERAL;
            postAhb.srcQueueFamilyIndex = args->queueFamily;
            postAhb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
            postAhb.image               = srcAhb.image;
            postAhb.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            S.fn.cmdBarrier(sl.cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                            0, 0, nullptr, 0, nullptr, 1, &postAhb);
        } else {
            /* Revert AHB layout locally without re-acquiring from VK_QUEUE_FAMILY_EXTERNAL. */
            VkImageMemoryBarrier fix{};
            fix.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            fix.srcAccessMask       = 0;
            fix.dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
            fix.oldLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            fix.newLayout           = VK_IMAGE_LAYOUT_GENERAL;
            fix.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            fix.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            fix.image               = srcAhb.image;
            fix.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            S.fn.cmdBarrier(sl.cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            0, 0, nullptr, 0, nullptr, 1, &fix);
        }
    }

    if (!fsrRecorded) {
        VkImageMemoryBarrier pre[2]{};
        pre[0].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        pre[0].srcAccessMask       = 0;
        pre[0].dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
        pre[0].oldLayout           = VK_IMAGE_LAYOUT_GENERAL;
        pre[0].newLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        pre[0].srcQueueFamilyIndex = alreadyAcquired ? VK_QUEUE_FAMILY_IGNORED : VK_QUEUE_FAMILY_EXTERNAL;
        pre[0].dstQueueFamilyIndex = alreadyAcquired ? VK_QUEUE_FAMILY_IGNORED : args->queueFamily;
        pre[0].image               = srcAhb.image;
        pre[0].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

        pre[1].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        pre[1].srcAccessMask       = 0;
        pre[1].dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
        pre[1].oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
        pre[1].newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        pre[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre[1].image               = swapImg;
        pre[1].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

        S.fn.cmdBarrier(sl.cmd,
                        VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT,
                        0, 0, nullptr, 0, nullptr, 2, pre);

        if (S.width == args->width && S.height == args->height &&
            args->vkFormat == VK_FORMAT_R8G8B8A8_UNORM && S.fn.cmdCopy != nullptr) {
            VkImageCopy cp{};
            cp.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            cp.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            cp.extent         = { S.width, S.height, 1 };
            S.fn.cmdCopy(sl.cmd,
                         srcAhb.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         swapImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         1, &cp);
        } else {
            VkImageBlit region{};
            region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            region.srcOffsets[1]  = { (int32_t)S.width, (int32_t)S.height, 1 };
            region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            region.dstOffsets[1]  = { (int32_t)args->width, (int32_t)args->height, 1 };
            S.fn.cmdBlit(sl.cmd,
                         srcAhb.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         swapImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         1, &region, VK_FILTER_LINEAR);
        }

        VkImageMemoryBarrier post[2]{};
        post[0].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        post[0].srcAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
        post[0].dstAccessMask       = 0;
        post[0].oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        post[0].newLayout           = VK_IMAGE_LAYOUT_GENERAL;
        post[0].srcQueueFamilyIndex = args->queueFamily;
        post[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
        post[0].image               = srcAhb.image;
        post[0].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

        post[1].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        post[1].srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
        post[1].dstAccessMask       = 0;
        post[1].oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        post[1].newLayout           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        post[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        post[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        post[1].image               = swapImg;
        post[1].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

        S.fn.cmdBarrier(sl.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                        0, 0, nullptr, 0, nullptr, 2, post);
    }

    if (S.fn.endCmdBuf(sl.cmd) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;

    S.fn.resetFences(S.dxvkDev, 1, &sl.fence);
    VkPipelineStageFlags waitStage = fsrRecorded
        ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
        : VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{};
    si.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount   = waitAcqSem != VK_NULL_HANDLE ? 1u : 0u;
    si.pWaitSemaphores      = waitAcqSem != VK_NULL_HANDLE ? &waitAcqSem : nullptr;
    si.pWaitDstStageMask    = waitAcqSem != VK_NULL_HANDLE ? &waitStage : nullptr;
    si.commandBufferCount   = 1;
    si.pCommandBuffers      = &sl.cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores    = &sl.doneSem;

    VkResult sr = S.fn.queueSubmit(queue, 1, &si, sl.fence);
    if (sr != VK_SUCCESS) return sr;
    sl.submitted = true;

    VkPresentInfoKHR pi{};
    pi.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores    = &sl.doneSem;
    pi.swapchainCount     = 1;
    pi.pSwapchains        = &sc;
    pi.pImageIndices      = &swapIdx;
    return S.fn.queuePresent(queue, &pi);
}

VkResult present_local_native_pipelined(const FF13LsfgPresentArgs *args, LocalNativeImage &srcNat,
                                        uint32_t swapIdx, VkSemaphore waitAcqSem, CmdSlot &sl, bool useFsr) {
    VkQueue queue = reinterpret_cast<VkQueue>(args->queue);
    VkSwapchainKHR sc = reinterpret_cast<VkSwapchainKHR>(args->swapchain);
    VkImage swapImg = reinterpret_cast<VkImage>(args->swapImages[swapIdx]);

    S.fn.resetCmdBuf(sl.cmd, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (S.fn.beginCmdBuf(sl.cmd, &bi) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;

    bool fsrRecorded = false;
    bool inSampleLayout = false;
    if (useFsr && srcNat.view != VK_NULL_HANDLE) {
        VkImageMemoryBarrier toSample{};
        toSample.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toSample.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
        toSample.dstAccessMask       = VK_ACCESS_SHADER_READ_BIT;
        toSample.oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toSample.newLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toSample.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toSample.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toSample.image               = srcNat.image;
        toSample.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        S.fn.cmdBarrier(sl.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                        0, 0, nullptr, 0, nullptr, 1, &toSample);
        inSampleLayout = true;

        fsrRecorded = ff13fsr::record_upscale_to_swap(args, sl.cmd, srcNat.view,
                                                      srcNat.width, srcNat.height, swapIdx);
    }

    if (!fsrRecorded) {
        VkImageMemoryBarrier pre[2]{};
        uint32_t preCnt = 0;
        if (inSampleLayout) {
            pre[preCnt].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            pre[preCnt].srcAccessMask       = 0;
            pre[preCnt].dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
            pre[preCnt].oldLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            pre[preCnt].newLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            pre[preCnt].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            pre[preCnt].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            pre[preCnt].image               = srcNat.image;
            pre[preCnt].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            preCnt++;
        }
        pre[preCnt].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        pre[preCnt].srcAccessMask       = 0;
        pre[preCnt].dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
        pre[preCnt].oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
        pre[preCnt].newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        pre[preCnt].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre[preCnt].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre[preCnt].image               = swapImg;
        pre[preCnt].subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        preCnt++;

        S.fn.cmdBarrier(sl.cmd,
                        inSampleLayout ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT,
                        0, 0, nullptr, 0, nullptr, preCnt, pre);

        if (srcNat.width == args->width && srcNat.height == args->height && S.fn.cmdCopy != nullptr) {
            VkImageCopy cp{};
            cp.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            cp.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            cp.extent         = { srcNat.width, srcNat.height, 1 };
            S.fn.cmdCopy(sl.cmd,
                         srcNat.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         swapImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         1, &cp);
        } else {
            VkImageBlit region{};
            region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            region.srcOffsets[1]  = { (int32_t)srcNat.width, (int32_t)srcNat.height, 1 };
            region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            region.dstOffsets[1]  = { (int32_t)args->width, (int32_t)args->height, 1 };
            S.fn.cmdBlit(sl.cmd,
                         srcNat.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         swapImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         1, &region, VK_FILTER_LINEAR);
        }

        VkImageMemoryBarrier post{};
        post.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        post.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
        post.dstAccessMask       = 0;
        post.oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        post.newLayout           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        post.image               = swapImg;
        post.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        S.fn.cmdBarrier(sl.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                        0, 0, nullptr, 0, nullptr, 1, &post);
    }

    if (S.fn.endCmdBuf(sl.cmd) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;

    S.fn.resetFences(S.dxvkDev, 1, &sl.fence);
    VkPipelineStageFlags waitStage = fsrRecorded
        ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
        : VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{};
    si.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount   = waitAcqSem != VK_NULL_HANDLE ? 1u : 0u;
    si.pWaitSemaphores      = waitAcqSem != VK_NULL_HANDLE ? &waitAcqSem : nullptr;
    si.pWaitDstStageMask    = waitAcqSem != VK_NULL_HANDLE ? &waitStage : nullptr;
    si.commandBufferCount   = 1;
    si.pCommandBuffers      = &sl.cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores    = &sl.doneSem;

    VkResult sr = S.fn.queueSubmit(queue, 1, &si, sl.fence);
    if (sr != VK_SUCCESS) return sr;
    sl.submitted = true;

    VkPresentInfoKHR pi{};
    pi.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores    = &sl.doneSem;
    pi.swapchainCount     = 1;
    pi.pSwapchains        = &sc;
    pi.pImageIndices      = &swapIdx;
    return S.fn.queuePresent(queue, &pi);
}

} // namespace

extern "C" {

void ff13_lsfg_init_from_env(const char *cache_dir) {
    std::lock_guard<std::mutex> lk(g_cfg_mtx);
    if (cache_dir && *cache_dir) g_cache_root = cache_dir;
    const char *m  = std::getenv("FF13_LSFG_MULT");
    const char *t  = std::getenv("FF13_LSFG_TARGET");
    const char *f  = std::getenv("FF13_LSFG_FLOW");
    const char *mh = std::getenv("FF13_LSFG_MAX_H");
    const char *p  = std::getenv("FF13_LSFG_PERF");
    const char *d  = std::getenv("FF13_LSFG_DLL");
    const char *bf = std::getenv("FF13_LSFG_BYPASS_FMV");
    if (m && *m)   g_mult.store(std::clamp(std::atoi(m), 1, 4), std::memory_order_relaxed);
    if (t && *t)   ff13_lsfg_set_target_fps(std::atoi(t));
    if (f && *f)   g_flow.store(std::clamp(std::atoi(f), 25, 100), std::memory_order_relaxed);
    if (mh && *mh) {
        int h = std::atoi(mh);
        g_max_height.store((h <= 0) ? 0 : std::clamp(h, 240, 720), std::memory_order_relaxed);
    }
    if (p && *p)   g_perf.store(p[0] != '0' ? 1 : 0, std::memory_order_relaxed);
    if (bf && *bf) g_bypass_fmv.store(bf[0] != '0' ? 1 : 0, std::memory_order_relaxed);
    if (d && *d)   g_dll_path = d;
    if (g_mult.load(std::memory_order_relaxed) <= 1) set_status("Off");
    else set_status("Armed (waiting for swapchain)");
    ff13_fsr_init_from_env();
}

void ff13_lsfg_set_config(int multiplier, int flow_scale, int perf_mode, const char *dll_path) {
    g_mult.store(std::clamp(multiplier, 1, 4), std::memory_order_relaxed);
    g_flow.store(std::clamp(flow_scale, 25, 100), std::memory_order_relaxed);
    g_perf.store(perf_mode ? 1 : 0, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(g_cfg_mtx);
        if (dll_path) g_dll_path = dll_path;
    }
    if (multiplier <= 1) {
        set_status("Off");
        g_out_fps.store(0.0f, std::memory_order_relaxed);
    }
}

void ff13_lsfg_set_target_fps(int fps) {
    g_target_fps.store((fps <= 0) ? 0 : std::clamp(fps, 30, kMaxShownFps), std::memory_order_relaxed);
}

void ff13_lsfg_set_max_height(int max_height) {
    int clamped = (max_height <= 0) ? 0 : std::clamp(max_height, 240, 720);
    g_max_height.store(clamped, std::memory_order_relaxed);
}

void ff13_lsfg_set_bypass_fmv(int enabled) {
    g_bypass_fmv.store(enabled ? 1 : 0, std::memory_order_relaxed);
}

void ff13_lsfg_set_fmv_active(int active) {
    g_fmv_active.store(active ? 1 : 0, std::memory_order_release);
}

int ff13_lsfg_validate_dll(const char *dll_path, char *err_buf, size_t err_sz) {
    if (!dll_path || !*dll_path) {
        if (err_buf && err_sz) std::snprintf(err_buf, err_sz, "No Lossless.dll selected");
        return 0;
    }
    std::string reason;
    bool ok = Extract::validateDll(dll_path, reason);
    if (!ok && err_buf && err_sz) {
        std::snprintf(err_buf, err_sz, "%s", reason.c_str());
    }
    return ok ? 1 : 0;
}

void ff13_lsfg_get_status(char *buf, size_t buf_sz) {
    if (!buf || !buf_sz) return;
    std::lock_guard<std::mutex> lk(g_status_mtx);
    std::snprintf(buf, buf_sz, "%s", g_status.c_str());
}

float ff13_lsfg_get_output_fps(void) {
    int64_t last = g_out_last_ns.load(std::memory_order_acquire);
    if (last <= 0) return 0.0f;
    if ((now_monotonic_ns() - last) > 1500000000ll) return 0.0f;
    return g_out_fps.load(std::memory_order_relaxed);
}

void ff13_lsfg_on_swapchain_destroy(void) {
    {
        std::lock_guard<std::mutex> lk(S.mtx);
        teardown_locked();
    }
    ff13fsr::on_swapchain_destroy();
}

int ff13_lsfg_present(const FF13LsfgPresentArgs *args) {
    if (!args || args->width < 64 || args->height < 64) return 0;

    int mult = g_mult.load(std::memory_order_relaxed);
    if ((args->swapImageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == 0) {
        if (mult > 1) set_status("Unavailable: Swapchain lacks TRANSFER_SRC");
        return 0;
    }
    if (mult <= 1) {
        if (S.active) {
            std::lock_guard<std::mutex> lk(S.mtx);
            teardown_locked();
        }
        return ff13fsr::present_standalone(args);
    }

    /* Auto-bypass LSFG during native 60 FPS Bink2 FMVs so cutscenes stay locked 60 FPS. */
    if (g_bypass_fmv.load(std::memory_order_relaxed) && g_fmv_active.load(std::memory_order_acquire)) {
        if (S.active) {
            std::lock_guard<std::mutex> lk(S.mtx);
            if (!S.wasFmvBypassed) {
                if (!pause_chain_locked()) return ff13fsr::present_standalone(args);
                S.wasFmvBypassed = true;
                set_status("Paused (FMV 60fps)");
                LSFG_LOGI("LSFG auto-bypassed for active Bink2 FMV (native 60fps)");
            }
        } else {
            g_out_fps.store(0.0f, std::memory_order_relaxed);
            set_status("Paused (FMV 60fps)");
        }
        return ff13fsr::present_standalone(args);
    }

    /* A chain for 4x can generate any smaller number of frames too, so adaptive and 4x share one. */
    const int  target   = g_target_fps.load(std::memory_order_relaxed);
    const bool adaptive = target > 0;
    if (adaptive) mult = (int)kMaxGen + 1;

    int  flow = g_flow.load(std::memory_order_relaxed);
    int  maxH = g_max_height.load(std::memory_order_relaxed);
    bool perf = g_perf.load(std::memory_order_relaxed) != 0;
    std::string dllPath;
    {
        std::lock_guard<std::mutex> lk(g_cfg_mtx);
        dllPath = g_dll_path;
    }
    if (dllPath.empty()) {
        set_status("Unavailable: Lossless.dll not configured");
        return ff13fsr::present_standalone(args);
    }

    std::lock_guard<std::mutex> lk(S.mtx);
    if (S.sessionOff) {
        set_status("Error: " + S.offReason);
        return ff13fsr::present_standalone(args);
    }
    if (S.wasFmvBypassed) {
        S.wasFmvBypassed = false;
        if (S.active) {
            S.shownMode = 0;
            LSFG_LOGI("LSFG resumed after Bink2 FMV");
        }
    }

    std::string key = dllPath + "|" + std::to_string(mult) + "|" + std::to_string(flow) + "|"
                    + std::to_string(maxH) + "|" + (perf ? "1" : "0") + "|"
                    + std::to_string(args->width) + "x" + std::to_string(args->height);

    if (!S.active || S.activeKey != key || S.dxvkDev != reinterpret_cast<VkDevice>(args->device)) {
        if (S.failedKey == key) return ff13fsr::present_standalone(args);
        std::string why;
        if (!init_chain_locked(args, mult, flow, maxH, perf, dllPath, key, why)) {
            S.failedKey = key;
            LSFG_LOGW("LSFG unavailable: %s", why.c_str());
            if (!S.sessionOff) set_status("Unavailable: " + why);
            return ff13fsr::present_standalone(args);
        }
        S.failedKey.clear();
    }
    if (const int mode = adaptive ? target : mult; S.shownMode != mode) {
        S.shownMode = mode;
        set_status("Active (" + (adaptive ? std::to_string(target) + " FPS " : std::to_string(mult) + "x ")
                   + (S.usePerf ? "3.1P" : "3.1") + ")");
    }

    /* gen: frames between this frame and the one before it */
    const int64_t tCall = now_monotonic_ns();
    const int  maxFps = adaptive ? target : kMaxShownFps;
    S.rate.setMode(maxFps, (int)S.genCount, !adaptive);
    const size_t gen = (size_t)S.rate.next(S.rateLastNs > 0 ? (double)(tCall - S.rateLastNs) * 1e-9 : 0.0);
    S.rateLastNs = tCall;
    if (adaptive) {
        if (S.rate.resting()) {
            if (!S.resting) {
                if (!pause_chain_locked()) return ff13fsr::present_standalone(args);
                LSFG_LOGP("adaptive: resting, target %d FPS", target);
            }
            S.resting = true;
            return ff13fsr::present_standalone(args);
        }
        if (S.resting) LSFG_LOGP("adaptive: adding frames, the game runs at %.1f of %d FPS", S.rate.gameFps(), target);
    }
    S.resting = false;

    int64_t tStart = now_monotonic_ns();
    int64_t workOutsideNs = (S.lastReturnNs > 0) ? std::max<int64_t>(0, tStart - S.lastReturnNs) : 33333333ll;
    if (S.lastNativeNs > 0) {
        double dt = (double)(tStart - S.lastNativeNs);
        if (dt >= 8e6 && dt <= 100e6) {
            /* Track real frame interval smoothly every frame (faster when not back-pressured,
             * gentler under heavy GPU load) so pacing stays continuous without stale cliffs. */
            double alpha = (workOutsideNs >= 4000000ll) ? 0.15 : 0.05;
            S.smoothIntervalNs = S.smoothIntervalNs * (1.0 - alpha) + dt * alpha;
        }
    }
    S.lastNativeNs = tStart;

    /* Wait for the previous frame's background LSFG job (typically 0 ms since it ran on
     * LSFG's separate VkDevice while DXVK rendered the current frame). */
    if (!wait_worker_idle_locked()) {
        teardown_locked();
        return 0;
    }
    int64_t tAfterWorkerWait = now_monotonic_ns();

    if (S.workerFailed) {
        std::string err = S.workerError;
        LSFG_LOGW("LSFG async worker error: %s (job %llu, %s)", err.c_str(),
                  (unsigned long long)S.frameNo, S.workerStage.load());
        /* Mali-G57 r40p0 (driver 40.0.0) loses LSFG's own VkDevice about 1 s after start with SPIR-V 1.6 +
         * VulkanMemoryModel. Retry once with the SPIR-V 1.3 GLSL450 shaders before giving up; drivers
         * that never report a worker error never get here. */
        const bool deviceLost = err.find("(error -4)") != std::string::npos;
        const bool retry = deviceLost && (S.useVmm || S.spirvVersion > 0x00010300u);
        if (deviceLost && !retry) switch_off_locked(err);
        teardown_locked();
        if (S.sessionOff) return 0;
        if (retry) {
            S.spirvVersion = 0x00010300u;
            S.useVmm = false;
            LSFG_LOGW("LSFG device lost: retrying once with SPIR-V 1.3 GLSL450 shaders");
            set_status("Retrying (compatibility shaders)");
        } else {
            S.failedKey = key;
            set_status("Error: " + err);
        }
        return 0;
    }

    const bool useFsr = (ff13_fsr_get_mode() > 0);
    VkSwapchainKHR sc = reinterpret_cast<VkSwapchainKHR>(args->swapchain);

    /* Frame 0 warm-up: copy F0 -> inputs[flip], present F0 directly, and kick worker Job 0
     * to populate LSFG's feature pyramid in background while DXVK renders F1. */
    if (S.frameNo == 0) {
        SharedAhbImage &curInput = S.inputs[S.flip];
        LocalNativeImage *curNat = S.useNativeCopy ? &S.nativeCopies[S.flip] : nullptr;
        if (!blit_swap_to_input_async(args, curInput, curNat)) return 0;

        int handled = present_copied_frame(args);

        VkFence jf[1] = { S.inFence };
        dispatch_worker_job_locked(jf, 1, 0); /* its frames would never be shown */

        S.frameNo = 1;
        S.flip ^= 1u;
        S.lastReturnNs = now_monotonic_ns();
        return handled;
    }

    /* Frame 1 pipeline prime: copy F1 -> inputs[flip], present previous F0 once while
     * background worker computes G(F0 -> F1) into outputs[] in parallel with DXVK F2. */
    if (S.frameNo == 1) {
        SharedAhbImage &curInput  = S.inputs[S.flip];
        SharedAhbImage &prevInput = S.inputs[S.flip ^ 1u];
        LocalNativeImage *curNat  = S.useNativeCopy ? &S.nativeCopies[S.flip] : nullptr;
        LocalNativeImage *prevNat = S.useNativeCopy ? &S.nativeCopies[S.flip ^ 1u] : nullptr;
        if (!blit_swap_to_input_async(args, curInput, curNat)) return 0;

        CmdSlot *sl = acquire_ring_slot();
        if (!sl) return present_copied_frame(args);
        VkResult pr = prevNat
            ? present_local_native_pipelined(args, *prevNat, args->curImageIndex, S.inCopyDoneSem, *sl, useFsr)
            : present_ahb_pipelined(args, prevInput, args->curImageIndex, S.inCopyDoneSem, *sl, useFsr);
        if (pr != VK_SUCCESS && pr != VK_SUBOPTIMAL_KHR) return -1;

        VkFence jf[2] = { S.inFence, sl->fence };
        dispatch_worker_job_locked(jf, 2, gen);
        S.readyGen = gen;

        S.frameNo = 2;
        S.flip ^= 1u;
        S.lastReturnNs = now_monotonic_ns();
        return 1;
    }

    /* Steady-state Frame N >= 2:
     *   - S.outputs[0..gen-1] holds G(F_{N-2} -> F_{N-1}) (already computed by worker!)
     *   - S.nativeCopies[prevFlip] (or S.inputs[prevFlip]) holds F_{N-1} at full sharpness
     *   - S.inputs[S.flip]    held  F_{N-2} (free to receive F_N via async copy) */
    SharedAhbImage &curInput  = S.inputs[S.flip];
    SharedAhbImage &prevInput = S.inputs[S.flip ^ 1u];
    LocalNativeImage *curNat  = S.useNativeCopy ? &S.nativeCopies[S.flip] : nullptr;
    LocalNativeImage *prevNat = S.useNativeCopy ? &S.nativeCopies[S.flip ^ 1u] : nullptr;
    if (!blit_swap_to_input_async(args, curInput, curNat)) {
        return 0;
    }

    const size_t ready = S.readyGen;
    const size_t steps = std::max(ready, (size_t)S.rate.peak()); /* in the densest interval */
    const bool isFifo = (args->presentMode == (uint32_t)VK_PRESENT_MODE_FIFO_KHR ||
                         args->presentMode == (uint32_t)VK_PRESENT_MODE_FIFO_RELAXED_KHR);
    int64_t spacingNs = 0;
    /* In FIFO VSync mode, SurfaceFlinger hardware-paces every present to display VSync (16.67 ms),
     * so sleeping on dxvk-submit is pure waste. In MAILBOX/IMMEDIATE mode, compute a smooth
     * continuous gap (no binary 0ms <-> 13ms cliff) trimmed by worker wait time so generated
     * and native frames stay evenly separated without double-stalling dxvk-submit. */
    if (!isFifo) {
        int64_t workerWaitNs = std::max<int64_t>(0, tAfterWorkerWait - tStart);
        double targetGap = S.smoothIntervalNs / (double)(steps + 1);
        double capNs = (S.smoothIntervalNs < 20e6) ? 7.0e6 : 13.0e6;
        double baseGap = std::clamp(targetGap * ((S.smoothIntervalNs < 20e6) ? 0.70 : 0.85), 2.0e6, capNs);
        double headroom = std::clamp((double)workOutsideNs / 6.0e6, 0.0, 1.0);
        double budgetNs = std::max(0.0, S.smoothIntervalNs * 0.80 - (double)workerWaitNs);
        double desiredNs = std::min(baseGap * (0.25 + 0.75 * headroom),
                                    budgetNs / (double)std::max<size_t>(1, steps));
        double minSepNs = std::min(3.5e6, baseGap);
        spacingNs = (int64_t)std::max(desiredNs, minSepNs);
    }

    VkFence  jobFences[kMaxJobFences]{};
    uint32_t jobFenceCount = 0;
    jobFences[jobFenceCount++] = S.inFence;

    /* When image k of `ready` generated ones is due. k == ready is the frame of the game. */
    auto showAtNs = [&](size_t k) {
        const double span = (double)spacingNs * (double)(steps + 1);
        return tAfterWorkerWait + (int64_t)(span * S.rate.showAt((int)k, (int)ready));
    };
    /* The hard limit: leave out generated images that would be too many, and spread the rest. */
    const size_t shownGen = (size_t)std::max(0, S.shown.fit((int)ready + 1, (double)showAtNs(ready) * 1e-9, maxFps) - 1);
    const size_t totalOutputs = shownGen + 1;

    /* Unified single-image-at-a-time presentation loop:
     * n == 0 reuses args->curImageIndex waiting on S.inCopyDoneSem so swapImg is never
     * overwritten before inCopy finishes reading F_N. */
    for (size_t n = 0; n < totalOutputs; ++n) {
        const bool isGen = (n < shownGen);
        const size_t k = isGen ? (n + 1) * (ready + 1) / (shownGen + 1) - 1 : ready;
        CmdSlot *slot = acquire_ring_slot();
        if (!slot) return (n == 0) ? present_copied_frame(args) : 1;
        CmdSlot &sl = *slot;
        uint32_t targetIdx = args->curImageIndex;
        VkSemaphore waitAcq = S.inCopyDoneSem;

        if (spacingNs > 0) sleep_until_ns(showAtNs(k));
        if (n > 0) {
            /* No timeout on purpose: this waits for the compositor, not for LSFG, and
             * Presenter::presentImage() waits the same way when LSFG is off. */
            VkResult ar = S.fn.acquireNext(S.dxvkDev, sc, UINT64_MAX, sl.acqSem, VK_NULL_HANDLE, &targetIdx);
            if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) {
                return -1;
            }
            waitAcq = sl.acqSem;
        }

        VkResult pr = (!isGen && prevNat != nullptr)
            ? present_local_native_pipelined(args, *prevNat, targetIdx, waitAcq, sl, useFsr)
            : present_ahb_pipelined(args, isGen ? S.outputs[k] : prevInput, targetIdx, waitAcq, sl, useFsr);
        if (pr != VK_SUCCESS && pr != VK_SUBOPTIMAL_KHR) {
            return -1;
        }
        if (jobFenceCount < kMaxJobFences) {
            jobFences[jobFenceCount++] = sl.fence;
        }
    }

    /* Kick off LSFG optical flow for F_{N-1} -> F_N on the background worker thread!
     * Worker waits on inCopy + present fences, then computes on LSFG's own VkDevice
     * while dxvk-submit immediately returns to submit Frame N+1. */
    dispatch_worker_job_locked(jobFences, jobFenceCount, gen);
    S.readyGen = gen;

    S.frameNo++;
    S.flip ^= 1u;

    int64_t tEnd = now_monotonic_ns();
    S.lastReturnNs = tEnd;

    S.perfSamples++;
    S.perfWaitWorkerSumMs    += (double)(tAfterWorkerWait - tStart) * 1e-6;
    S.perfPresentSumMs       += (double)(tEnd - tAfterWorkerWait) * 1e-6;
    S.perfWorkerFenceSumMs   += S.lastWorkerFenceMs;
    S.perfWorkerComputeSumMs += S.lastWorkerComputeMs;

    g_out_last_ns.store(tEnd, std::memory_order_release);
    S.shown.add((double)tEnd * 1e-9, (int)totalOutputs);
    if (tEnd - S.fpsUpdateNs >= 500000000ll) {
        S.fpsUpdateNs = tEnd;
        g_out_fps.store((float)S.shown.fps(), std::memory_order_relaxed);
    }

    if (S.perfSamples >= 120) {
        double n = (double)S.perfSamples;
        LSFG_LOGP("async perf (120f): wait_worker=%.2fms dxvk_present=%.2fms | worker_fence=%.2fms lsfg_gpu=%.2fms | pace=%.1fms mode=%s out=%.1ffps",
                  S.perfWaitWorkerSumMs / n,
                  S.perfPresentSumMs / n,
                  S.perfWorkerFenceSumMs / n,
                  S.perfWorkerComputeSumMs / n,
                  (double)spacingNs * 1e-6,
                  isFifo ? "FIFO" : "ASYNC",
                  g_out_fps.load(std::memory_order_relaxed));
        S.perfSamples = 0;
        S.perfWaitWorkerSumMs = 0.0;
        S.perfPresentSumMs = 0.0;
        S.perfWorkerFenceSumMs = 0.0;
        S.perfWorkerComputeSumMs = 0.0;
    }
    return 1;
}

} // extern "C"

#else

extern "C" {
void  ff13_lsfg_init_from_env(const char *) {}
void  ff13_lsfg_set_config(int, int, int, const char *) {}
void  ff13_lsfg_set_target_fps(int) {}
void  ff13_lsfg_set_max_height(int) {}
void  ff13_lsfg_set_bypass_fmv(int) {}
void  ff13_lsfg_set_fmv_active(int) {}
int   ff13_lsfg_validate_dll(const char *, char *, size_t) { return 0; }
void  ff13_lsfg_get_status(char *buf, size_t sz) { if (buf && sz) buf[0] = '\0'; }
float ff13_lsfg_get_output_fps(void) { return 0.0f; }
int   ff13_lsfg_present(const FF13LsfgPresentArgs *) { return 0; }
void  ff13_lsfg_on_swapchain_destroy(void) {}
}

#endif
