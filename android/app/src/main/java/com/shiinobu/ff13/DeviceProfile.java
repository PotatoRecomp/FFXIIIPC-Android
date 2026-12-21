package com.shiinobu.ff13;

import android.app.ActivityManager;
import android.content.Context;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES20;
import android.os.Build;
import android.util.Log;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * Hardware-aware automatic GPU/SoC profile detector and one-tap auto-tuner.
 *
 * Inspects real device properties (EGL GL_RENDERER/GL_VENDOR, Build.SOC_MODEL/HARDWARE/BOARD,
 * total RAM, and big.LITTLE CPU topology) to classify the device into one mutually-exclusive
 * profile so Mali Legacy (G52/G57), Dimensity Modern Mali (G610/G615/G715/G720/Immortalis),
 * Qualcomm Adreno 6xx, Qualcomm Adreno 7xx/8xx, and Generic mobile GPUs each get their exact
 * optimal config automatically without manual guesswork or cross-GPU conflicts.
 */
public final class DeviceProfile {
    private static final String TAG = "FF13Profile";

    public static final int PROFILE_GENERIC_MOBILE        = 0;
    public static final int PROFILE_ADRENO_MID            = 1; /* Adreno 6xx / older */
    public static final int PROFILE_ADRENO_HIGH           = 2; /* Adreno 7xx / 8xx */
    public static final int PROFILE_MALI_LOW_END          = 3; /* Mali-G52/G51/Unisoc T6xx/Helio G85/<5 GB */
    public static final int PROFILE_MALI_MID_G57          = 4; /* Mali-G57/G68/G76/G77 (Helio G99, etc.) */
    public static final int PROFILE_MALI_DIMENSITY_MODERN = 5; /* Mali-G610/G615/G710/G715/G720/Immortalis (Dimensity 7000/8000/9000) */
    public static final int PROFILE_POWERVR               = 6; /* Imagination PowerVR B-Series / Rogue (e.g. BXM-8-256 / Dimensity 7025) */

    public final int     profileId;
    public final String  profileCode;
    public final String  profileTitle;
    public final String  gpuRenderer;
    public final String  gpuVendor;
    public final String  socName;
    public final int     totalRamMb;
    public final int     bigCoreCount;
    public final int     maxClockMhz;
    public final boolean isQualcommAdreno;
    public final boolean isArmMali;
    public final boolean supportsTurnip;

    /* Recommended auto-tuned defaults for this hardware profile */
    public final int     recResW;
    public final int     recResH;
    public final int     recShadowRes;
    public final int     recFsrMode;
    public final int     recGfxPreset;       /* 0=Default, 1=Balanced, 2=Performance, 3=UltraRaw */
    public final boolean recDxvkLenientClear;
    public final boolean recDxvkFloatEmu;
    public final boolean recDxvkGpl;
    public final int     recDxvkMaxLatency;
    public final int     recDxvkCompilerThreads;
    public final String  shortSummary;

    private static volatile DeviceProfile sCached;

    private DeviceProfile(int profileId, String profileCode, String profileTitle,
                          String gpuRenderer, String gpuVendor, String socName,
                          int totalRamMb, int bigCoreCount, int maxClockMhz,
                          boolean isQualcommAdreno, boolean isArmMali, boolean supportsTurnip,
                          int recResW, int recResH, int recShadowRes, int recFsrMode, int recGfxPreset,
                          boolean recDxvkLenientClear, boolean recDxvkFloatEmu, boolean recDxvkGpl,
                          int recDxvkMaxLatency, int recDxvkCompilerThreads, String shortSummary) {
        this.profileId              = profileId;
        this.profileCode            = profileCode;
        this.profileTitle           = profileTitle;
        this.gpuRenderer            = gpuRenderer;
        this.gpuVendor              = gpuVendor;
        this.socName                = socName;
        this.totalRamMb             = totalRamMb;
        this.bigCoreCount           = bigCoreCount;
        this.maxClockMhz            = maxClockMhz;
        this.isQualcommAdreno       = isQualcommAdreno;
        this.isArmMali              = isArmMali;
        this.supportsTurnip         = supportsTurnip;
        this.recResW                = recResW;
        this.recResH                = recResH;
        this.recShadowRes           = recShadowRes;
        this.recFsrMode             = recFsrMode;
        this.recGfxPreset           = recGfxPreset;
        this.recDxvkLenientClear    = recDxvkLenientClear;
        this.recDxvkFloatEmu        = recDxvkFloatEmu;
        this.recDxvkGpl             = recDxvkGpl;
        this.recDxvkMaxLatency      = recDxvkMaxLatency;
        this.recDxvkCompilerThreads = recDxvkCompilerThreads;
        this.shortSummary           = shortSummary;
    }

    public static DeviceProfile detect(Context ctx) {
        DeviceProfile cached = sCached;
        if (cached != null) return cached;
        synchronized (DeviceProfile.class) {
            if (sCached != null) return sCached;
            sCached = probeNow(ctx);
            return sCached;
        }
    }

    /** Hardware descriptor line for logs and UI subtitle. */
    public String hardwareLine() {
        StringBuilder sb = new StringBuilder();
        if (!gpuRenderer.isEmpty()) sb.append(gpuRenderer);
        else sb.append("Unknown GPU");
        if (!socName.isEmpty()) sb.append(" \u00B7 ").append(socName);
        if (bigCoreCount > 0) {
            sb.append(" \u00B7 ").append(bigCoreCount).append(" Big");
            if (maxClockMhz > 0) sb.append(" @ ").append(String.format(Locale.US, "%.1fGHz", maxClockMhz / 1000.0));
        }
        if (totalRamMb > 0) {
            sb.append(" \u00B7 ").append(Math.max(1, Math.round(totalRamMb / 1024.0f))).append("GB RAM");
        }
        return sb.toString();
    }

    /** Check for common user misconfigurations that hurt FPS or visuals on this hardware. */
    public List<String> activeAdvisories(Context ctx, AppSettings s) {
        List<String> out = new ArrayList<>();
        if (s == null) return out;
        if (!s.unlockFramePacer()) {
            out.add("Unlock Engine Frame Pacer is OFF (caps FPS into 30/20/15 steps). Tap Auto-Optimize.");
        }
        if (s.fpsCap() > 0 && s.fpsCap() <= 30 && s.lsfgMultiplier() <= 1) {
            out.add("FPS Cap is locked to " + s.fpsCap() + " FPS without LSFG. Tap Auto-Optimize for Unlimited.");
        }
        File ov = new File(s.configDir(), "dxvk_override.conf");
        if (ov.isFile()) {
            out.add("Manual Config/dxvk_override.conf is active and overrides auto-tuned GPU settings.");
        }
        GpuDrivers.Driver activeDrv = (ctx != null) ? GpuDrivers.find(ctx, s.gpuDriverId()) : null;
        if (profileId == PROFILE_ADRENO_HIGH && activeDrv == null) {
            out.add("Adreno 7xx/8xx Stock driver can show Qualcomm GMEM tiling glitches. Import a Turnip (.zip) driver for clean visuals + Vulkan 1.3 GPL.");
        }
        if (isArmMali && activeDrv != null) {
            String lbl = activeDrv.label().toLowerCase(Locale.ROOT);
            if (lbl.contains("panvk") || lbl.contains("panfrost")) {
                out.add("PanVK custom driver active on Mali (compact ETC2 mode enabled). For lowest latency and max stability, System Stock Vulkan is recommended.");
            }
        }
        return out;
    }

    /**
     * Apply the verified optimal settings for this detected hardware profile.
     * Preserves gameDir, LSFG DLL path, touch layout, and custom GPU driver selection.
     * Optionally backs up any conflicting manual Config/dxvk_override.conf when requested.
     */
    public void applyOptimal(Context ctx, AppSettings s, boolean clearManualOverride) {
        if (s == null) return;
        // Never invalidate a finished shader pre-compile: keep every shader-affecting option
        // (floatEmulation, FP16, strictPow, ...) when the current cache is already valid.
        final boolean keepShaders = ctx != null && !s.needsFirstTimePrecompile(ctx);
        final AppSettings.ShaderConfig prevShaders = keepShaders ? s.readShaderConfig() : null;
        final boolean prevFloatEmu = s.dxvkFloatEmu();
        final boolean prevFp16 = s.dxvkFp16();
        boolean hasTurnip = false;
        if (ctx != null && supportsTurnip) {
            GpuDrivers.Driver drv = GpuDrivers.find(ctx, s.gpuDriverId());
            if (drv != null && drv.lib().isFile()) {
                hasTurnip = true;
            }
        }

        int targetW = recResW;
        int targetH = recResH;
        int targetFsr = recFsrMode;
        int targetGfx = recGfxPreset;
        if (profileId == PROFILE_ADRENO_MID) {
            if (hasTurnip) {
                targetW = 1024; targetH = 576;
                targetFsr = AppSettings.FSR_EASU_RCAS;
                targetGfx = 1; // Balanced
            } else {
                targetW = 960; targetH = 540;
                targetFsr = AppSettings.FSR_OFF;
                targetGfx = 1; // Balanced
            }
        }

        if (clearManualOverride) {
            File ov = new File(s.configDir(), "dxvk_override.conf");
            if (ov.isFile()) {
                File bak = new File(s.configDir(), "dxvk_override.conf.bak");
                if (bak.exists()) bak.delete();
                ov.renameTo(bak);
            }
        }

        s.setResolution(targetW, targetH);
        s.setMsaaSamples(0);
        s.setShadowRes(recShadowRes);
        s.setFsrMode(targetFsr);
        s.setFsrSharpness(75);
        s.applyGfxPreset(targetGfx);
        s.setUnlockFramePacer(true);
        s.setFpsCap(0);
        s.setThermalControl(true);
        s.setAdpfEnabled(true);
        s.setAudioPerfMode(0);

        s.setDxvkMaxLatency(recDxvkMaxLatency);
        s.setDxvkVsync(false);
        s.setDxvkLenientClear(recDxvkLenientClear);
        s.setDxvkFloatEmu(keepShaders ? prevFloatEmu : recDxvkFloatEmu);
        s.setDxvkCompilerThreads(recDxvkCompilerThreads);
        s.setDxvkTbdrOpt(true);
        s.setDxvkAsync(true);
        s.setDxvkGpl(recDxvkGpl);
        s.setDxvkFp16(keepShaders && prevFp16);
        /* Reset field A/B policy overrides to Auto so each GPU path uses its verified native policy
         * (e.g. Stock-Mali-Modern: hybrid VB/IB, cs_big_pin=1, 1 loading-only worker, 4-big worker pin). */
        s.setDxvkAsyncModeOverride(-1);
        s.setScWarmWorkersOverride(-1);
        s.setBufferLockPolicyOverride(-1);
        s.setCsBigCorePinOverride(-1);
        s.rewriteAutoDxvkConfNow();
        if (keepShaders && s.needsFirstTimePrecompile(ctx)) {
            s.restoreShaderConfig(prevShaders);
        }
        s.markAutoProfileApplied(profileCode);
    }

    /** True when current core performance/DXVK settings match this profile's auto-tuned target. */
    public boolean isOptimalActive(Context ctx, AppSettings s) {
        if (s == null) return false;
        if (!s.unlockFramePacer() || s.msaaSamples() != 0) return false;
        if (s.fpsCap() > 0 && s.fpsCap() <= 30 && s.lsfgMultiplier() <= 1) return false;
        if (new File(s.configDir(), "dxvk_override.conf").isFile()) return false;
        return s.dxvkTbdrOpt() && s.dxvkAsync() && !s.dxvkVsync()
            && s.adpfEnabled()
            && s.dxvkAsyncModeOverride() < 0
            && s.scWarmWorkersOverride() < 0
            && s.bufferLockPolicyOverride() < 0
            && s.csBigCorePinOverride() < 0
            && s.dxvkMaxLatency() == recDxvkMaxLatency
            && s.dxvkLenientClear() == recDxvkLenientClear;
    }

    /**
     * Mirrors ff13_gpu_profile.h is_legacy_mali_name(): Bifrost / Valhall Gen 1-2 tokens, where a
     * "Mali-Gxx" token must not be followed by another digit (Mali-G71 is legacy, Mali-G710 is not).
     */
    /** Beta 15/16 native rule: plain case-insensitive substring match of the same tokens. */
    public static boolean wasLegacyMaliNameBeforeBeta17(String name) {
        if (name == null) return false;
        String n = name.toLowerCase(Locale.ROOT);
        final String[] tokens = { "mali-g31", "mali-g51", "mali-g52", "mali-g57", "mali-g68",
                                  "mali-g71", "mali-g72", "mali-g76", "mali-g77", "mali-g78",
                                  "mali-t7", "mali-t8" };
        for (String tok : tokens) {
            if (n.contains(tok)) return true;
        }
        return false;
    }

    public static boolean isNativeLegacyMaliName(String name) {
        if (name == null) return false;
        String n = name.toLowerCase(Locale.ROOT);
        final String[] gTokens = { "mali-g31", "mali-g51", "mali-g52", "mali-g57", "mali-g68",
                                   "mali-g71", "mali-g72", "mali-g76", "mali-g77", "mali-g78" };
        for (String tok : gTokens) {
            int from = 0;
            int idx;
            while ((idx = n.indexOf(tok, from)) >= 0) {
                int end = idx + tok.length();
                if (end >= n.length() || !Character.isDigit(n.charAt(end))) return true;
                from = idx + 1;
            }
        }
        return n.contains("mali-t7") || n.contains("mali-t8");
    }

    private static DeviceProfile probeNow(Context ctx) {
        String[] gl = probeEglStrings();
        String renderer = gl[0];
        String vendor   = gl[1];

        String soc = "";
        if (Build.VERSION.SDK_INT >= 31) {
            try {
                if (Build.SOC_MODEL != null && !Build.SOC_MODEL.isEmpty() && !"unknown".equalsIgnoreCase(Build.SOC_MODEL)) {
                    soc = Build.SOC_MODEL;
                }
            } catch (Throwable ignored) {}
        }
        if (soc.isEmpty()) {
            soc = (Build.HARDWARE != null && !Build.HARDWARE.isEmpty()) ? Build.HARDWARE : Build.BOARD;
        }
        if (soc == null) soc = "";

        int ramMb = probeTotalRamMb(ctx);
        int[] cpu = probeBigCoreSummary();
        int bigCount = cpu[0];
        int maxMhz   = cpu[1];

        return classify(renderer, vendor, soc, Build.HARDWARE, Build.BOARD, ramMb, bigCount, maxMhz);
    }

    /** Pure deterministic classifier (easy to verify across all tester hardware logs). */
    public static DeviceProfile classify(String renderer, String vendor, String soc,
                                         String hardware, String board,
                                         int ramMb, int bigCount, int maxMhz) {
        String r = renderer != null ? renderer.trim() : "";
        String v = vendor != null ? vendor.trim() : "";
        String s = soc != null ? soc.trim() : "";
        String rl = r.toLowerCase(Locale.ROOT);
        String vl = v.toLowerCase(Locale.ROOT);
        String sl = (s + " " + (hardware != null ? hardware : "") + " " + (board != null ? board : "")).toLowerCase(Locale.ROOT);

        int threads = (ramMb > 0 && ramMb <= 4600) ? 2 : 4;

        boolean isAdreno = rl.contains("adreno") || vl.contains("qualcomm");
        boolean isMali   = rl.contains("mali") || rl.contains("immortalis") || vl.contains("arm");

        if (isAdreno) {
            int num = extractFirstNumberAfter(rl, "adreno");
            if (num >= 700) {
                return new DeviceProfile(
                    PROFILE_ADRENO_HIGH, "adreno_high", "Snapdragon High-End (Adreno 7xx/8xx)",
                    r, v, s, ramMb, bigCount, maxMhz, true, false, true,
                    1280, 720, 1024, AppSettings.FSR_OFF, 0,
                    true, false, true, 2, threads,
                    "720p \u00B7 Default \u00B7 Turnip GPL Ready"
                );
            }
            return new DeviceProfile(
                PROFILE_ADRENO_MID, "adreno_mid", "Snapdragon Mid-Range (Adreno 6xx)",
                r, v, s, ramMb, bigCount, maxMhz, true, false, true,
                960, 540, 512, AppSettings.FSR_OFF, 1,
                true, false, true, 2, threads,
                "540p/576p FSR \u00B7 Balanced \u00B7 Turnip/ETC2 Ready"
            );
        }

        if (isMali) {
            boolean isModernMali =
                rl.contains("immortalis") ||
                rl.contains("g610") || rl.contains("g615") ||
                rl.contains("g710") || rl.contains("g715") ||
                rl.contains("g720") || rl.contains("g725") ||
                rl.contains("g925") ||
                sl.contains("mt6878") || sl.contains("mt6886") ||
                sl.contains("mt6895") || sl.contains("mt6897") ||
                sl.contains("mt6899") ||
                sl.contains("mt6983") || sl.contains("mt6985") ||
                sl.contains("mt6989") || sl.contains("mt6991") ||
                sl.contains("dimensity 7") || sl.contains("dimensity 8") || sl.contains("dimensity 9");

            if (isModernMali) {
                /* Verified default from Beta 20 Dimensity 7300 (Infinix X6876 / Mali-G615 MC2, naaaa_7):
                 * 1024x576, MSAA=0, Shadow=512, Balanced, FpsCap=0, Stock Vulkan (hybrid VB/IB,
                 * cs_big_pin=1, 1 loading-only worker, 4-big worker pin): 40.4-40.5 FPS avg (min 38.2). */
                return new DeviceProfile(
                    PROFILE_MALI_DIMENSITY_MODERN, "mali_dimensity_modern", "Dimensity / Modern Mali (Valhall Gen 3-4+)",
                    r, v, s, ramMb, bigCount, maxMhz, false, true, false,
                    1024, 576, 512, AppSettings.FSR_RCAS, 1,
                    true, false, false, 2, threads,
                    "576p FSR RCAS \u00B7 Balanced \u00B7 Fast Mali Native + 4-Big Pin"
                );
            }

            boolean isLowEndMali =
                rl.contains("g31") || rl.contains("g51") || rl.contains("g52") ||
                rl.contains("t7") || rl.contains("t8") ||
                sl.contains("ums9230") || sl.contains("t606") || sl.contains("t612") ||
                sl.contains("mt6768") || sl.contains("mt6769") ||
                (ramMb > 0 && ramMb < 4800);

            if (isLowEndMali) {
                return new DeviceProfile(
                    PROFILE_MALI_LOW_END, "mali_low_end", "Mali Low-End (G52 / Unisoc / <=4 GB)",
                    r, v, s, ramMb, bigCount, maxMhz, false, true, false,
                    854, 480, 256, AppSettings.FSR_OFF, 2,
                    false, true, false, 2, 2,
                    "480p \u00B7 Performance \u00B7 Mali Safe + Low-RAM 2-Thread"
                );
            }

            return new DeviceProfile(
                PROFILE_MALI_MID_G57, "mali_mid_g57", "Mali Mid-Range (Helio G99 / Mali-G57)",
                r, v, s, ramMb, bigCount, maxMhz, false, true, false,
                960, 540, 512, AppSettings.FSR_OFF, 2,
                false, true, false, 2, threads,
                "540p \u00B7 Performance \u00B7 Mali G99-Stable Safe Preset"
            );
        }

        boolean isPowerVr = rl.contains("powervr") || rl.contains("bxm") || rl.contains("rogue")
            || vl.contains("imagination") || sl.contains("mt6855");
        if (isPowerVr) {
            return new DeviceProfile(
                PROFILE_POWERVR, "powervr", "PowerVR (Imagination B-Series / Rogue)",
                r, v, s, ramMb, bigCount, maxMhz, false, false, false,
                960, 540, 512, AppSettings.FSR_RCAS, 2,
                true, false, false, 2, 2,
                "540p FSR RCAS \u00B7 Performance \u00B7 PowerVR On-Demand Async"
            );
        }

        // Generic / Xclipse / Maleoon
        if (bigCount >= 3 && (ramMb == 0 || ramMb >= 7000)) {
            return new DeviceProfile(
                PROFILE_GENERIC_MOBILE, "generic_high", "Mobile High-Tier (" + (r.isEmpty() ? "Vulkan" : r) + ")",
                r, v, s, ramMb, bigCount, maxMhz, false, false, false,
                1024, 576, 512, AppSettings.FSR_RCAS, 1,
                true, false, true, 2, threads,
                "576p FSR \u00B7 Balanced \u00B7 Auto Vulkan"
            );
        }
        if (ramMb > 0 && ramMb < 4800) {
            return new DeviceProfile(
                PROFILE_GENERIC_MOBILE, "generic_low", "Mobile Low-RAM (" + (r.isEmpty() ? "Vulkan" : r) + ")",
                r, v, s, ramMb, bigCount, maxMhz, false, false, false,
                854, 480, 256, AppSettings.FSR_OFF, 2,
                true, false, true, 2, 2,
                "480p \u00B7 Performance \u00B7 Low-RAM 2-Thread"
            );
        }
        return new DeviceProfile(
            PROFILE_GENERIC_MOBILE, "generic_mid", "Mobile Balanced (" + (r.isEmpty() ? "Vulkan" : r) + ")",
            r, v, s, ramMb, bigCount, maxMhz, false, false, false,
            960, 540, 512, AppSettings.FSR_OFF, 1,
            true, false, true, 2, threads,
            "540p \u00B7 Balanced \u00B7 Auto Vulkan"
        );
    }

    private static int extractFirstNumberAfter(String s, String anchor) {
        int idx = s.indexOf(anchor);
        if (idx < 0) return 0;
        int i = idx + anchor.length();
        while (i < s.length() && (s.charAt(i) < '0' || s.charAt(i) > '9')) i++;
        int val = 0;
        while (i < s.length() && s.charAt(i) >= '0' && s.charAt(i) <= '9') {
            val = val * 10 + (s.charAt(i) - '0');
            i++;
        }
        return val;
    }

    private static int probeTotalRamMb(Context ctx) {
        if (ctx == null) return 0;
        try {
            ActivityManager am = (ActivityManager) ctx.getSystemService(Context.ACTIVITY_SERVICE);
            if (am != null) {
                ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
                am.getMemoryInfo(mi);
                return (int) (mi.totalMem / (1024L * 1024L));
            }
        } catch (Throwable ignored) {}
        return 0;
    }

    private static int[] probeBigCoreSummary() {
        int ncpu = Math.min(32, Math.max(1, Runtime.getRuntime().availableProcessors()));
        long[] cap = new long[ncpu];
        long[] khz = new long[ncpu];
        long maxCap = 0, minCap = Long.MAX_VALUE;
        long maxKhz = 0, minKhz = Long.MAX_VALUE;
        int validCap = 0, validKhz = 0;

        for (int i = 0; i < ncpu; i++) {
            cap[i] = readSysfsLong("/sys/devices/system/cpu/cpu" + i + "/cpu_capacity");
            if (cap[i] > 0) {
                validCap++;
                if (cap[i] > maxCap) maxCap = cap[i];
                if (cap[i] < minCap) minCap = cap[i];
            }
            khz[i] = readSysfsLong("/sys/devices/system/cpu/cpu" + i + "/cpufreq/cpuinfo_max_freq");
            if (khz[i] <= 0) {
                khz[i] = readSysfsLong("/sys/devices/system/cpu/cpu" + i + "/cpufreq/scaling_max_freq");
            }
            if (khz[i] > 0) {
                validKhz++;
                if (khz[i] > maxKhz) maxKhz = khz[i];
                if (khz[i] < minKhz) minKhz = khz[i];
            }
        }

        int nbig = 0;
        if (validCap == ncpu && maxCap > 0 && minCap < maxCap) {
            for (int i = 0; i < ncpu; i++) {
                if (cap[i] * 100 >= maxCap * 75) nbig++;
            }
            if (nbig == ncpu) {
                nbig = 0;
                for (int i = 0; i < ncpu; i++) if (cap[i] >= maxCap) nbig++;
            }
        } else if (validKhz == ncpu && maxKhz > 0 && minKhz < maxKhz) {
            for (int i = 0; i < ncpu; i++) {
                if (khz[i] * 100 >= maxKhz * 85) nbig++;
            }
            if (nbig == ncpu) {
                nbig = 0;
                for (int i = 0; i < ncpu; i++) if (khz[i] >= maxKhz) nbig++;
            }
        }
        return new int[] { nbig, (int) (maxKhz / 1000L) };
    }

    private static long readSysfsLong(String path) {
        File f = new File(path);
        if (!f.isFile()) return 0L;
        try (BufferedReader br = new BufferedReader(new FileReader(f))) {
            String line = br.readLine();
            return line != null ? Long.parseLong(line.trim()) : 0L;
        } catch (Throwable ignored) {
            return 0L;
        }
    }

    private static String[] probeEglStrings() {
        String renderer = "";
        String vendor   = "";
        EGLDisplay dpy = EGL14.EGL_NO_DISPLAY;
        EGLSurface surf = EGL14.EGL_NO_SURFACE;
        EGLContext eglCtx = EGL14.EGL_NO_CONTEXT;
        try {
            dpy = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
            if (dpy == EGL14.EGL_NO_DISPLAY) return new String[] { "", "" };
            int[] ver = new int[2];
            if (!EGL14.eglInitialize(dpy, ver, 0, ver, 1)) return new String[] { "", "" };
            int[] cfgAttribs = new int[] {
                EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
                EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT,
                EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8,
                EGL14.EGL_NONE
            };
            EGLConfig[] cfgs = new EGLConfig[1];
            int[] numCfg = new int[1];
            if (!EGL14.eglChooseConfig(dpy, cfgAttribs, 0, cfgs, 0, 1, numCfg, 0) || numCfg[0] < 1) {
                return new String[] { "", "" };
            }
            int[] surfAttribs = new int[] { EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE };
            surf = EGL14.eglCreatePbufferSurface(dpy, cfgs[0], surfAttribs, 0);
            int[] ctxAttribs = new int[] { EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE };
            eglCtx = EGL14.eglCreateContext(dpy, cfgs[0], EGL14.EGL_NO_CONTEXT, ctxAttribs, 0);
            if (surf != EGL14.EGL_NO_SURFACE && eglCtx != EGL14.EGL_NO_CONTEXT
                && EGL14.eglMakeCurrent(dpy, surf, surf, eglCtx)) {
                String r = GLES20.glGetString(GLES20.GL_RENDERER);
                String v = GLES20.glGetString(GLES20.GL_VENDOR);
                if (r != null) renderer = r.trim();
                if (v != null) vendor = v.trim();
            }
        } catch (Throwable t) {
            Log.w(TAG, "EGL GPU probe warning: " + t.getMessage());
        } finally {
            try {
                if (dpy != EGL14.EGL_NO_DISPLAY) {
                    EGL14.eglMakeCurrent(dpy, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
                    if (surf != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(dpy, surf);
                    if (eglCtx != EGL14.EGL_NO_CONTEXT) EGL14.eglDestroyContext(dpy, eglCtx);
                    EGL14.eglTerminate(dpy);
                }
            } catch (Throwable ignored) {}
        }
        return new String[] { renderer, vendor };
    }
}
