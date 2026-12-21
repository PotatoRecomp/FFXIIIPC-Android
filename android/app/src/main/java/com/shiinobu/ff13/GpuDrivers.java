package com.shiinobu.ff13;

import android.content.Context;
import android.os.Build;
import android.system.Os;
import android.util.Log;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import org.json.JSONObject;

/**
 * Custom Android Vulkan GPU driver manager (Turnip / adrenotools .zip packs).
 * Unpacks driver packs into app-private storage (required by Android linker namespaces),
 * passes paths to native ff13_gpu_driver.cpp via env vars, and automatically reverts to
 * System Vulkan if a driver crashes during the first 20 seconds of boot.
 */
public final class GpuDrivers {
    private static final String TAG = "FF13GpuDrivers";
    private static final long MAX_ZIP_ENTRY = 256L << 20;

    public static final class Driver {
        public final String id;
        public final String name;
        public final String description;
        public final String author;
        public final String vendor;
        public final String version;
        public final String library;
        public final String kind;
        public final File dir;

        public Driver(String id, String name, String description, String author,
                      String vendor, String version, String library, String kind, File dir) {
            this.id = id;
            this.name = name;
            this.description = description;
            this.author = author;
            this.vendor = vendor != null ? vendor : "";
            this.version = version;
            this.library = library;
            this.kind = (kind != null && !kind.isEmpty()) ? kind : "custom_unknown";
            this.dir = dir;
        }

        public File lib() { return new File(dir, library); }

        public boolean isMesa() {
            return kind.startsWith("turnip_") || kind.startsWith("panvk_");
        }

        public boolean isTurnip() {
            return kind.startsWith("turnip_");
        }

        public boolean isPanVk() {
            return kind.startsWith("panvk_");
        }

        public boolean isTuDebugHardcoded() {
            if ("turnip_kimchi_gmem".equals(kind) || "turnip_kimchi_sysmem".equals(kind)) return true;
            String lo = (name + " " + description).toLowerCase(Locale.ROOT);
            return "turnip_weabchan".equals(kind) && (lo.contains("experimental") || lo.contains("sysmem"));
        }

        public String kindLabel() {
            switch (kind) {
                case "qualcomm_adpkg":       return "Qualcomm Proprietary AdPkg";
                case "turnip_kimchi":        return "Kimchi Turnip";
                case "turnip_kimchi_gmem":   return "Kimchi Turnip (GMEM)";
                case "turnip_kimchi_sysmem": return "Kimchi Turnip (SYSMEM)";
                case "turnip_mrpurple":      return "MrPurple Turnip";
                case "turnip_weabchan":      return "Weab-chan Turnip CI";
                case "turnip_whitebelyash":  return "whitebelyash Turnip Gen8";
                case "turnip_nihui":         return "nihui Mesa Turnip";
                case "turnip_generic":       return "Mesa Turnip";
                case "panvk_fristonerr":     return "FristOneRR PanVK";
                case "panvk_zenithblue":     return "zenithblue PanVK-kbase";
                case "panvk_jimvulkan":      return "JimVulkan PanVK";
                case "panvk_generic":        return "Mesa PanVK";
                default:                     return "Custom Vulkan";
            }
        }

        public String label() {
            return (version == null || version.isEmpty()) ? name : (name + " " + version);
        }
    }

    /** Classifies an installed custom driver pack from meta.json fields + library filename + sibling files. */
    public static String classifyKind(String name, String description, String author,
                                      String vendor, String version, String library, File dir) {
        String n = name != null ? name : "";
        String d = description != null ? description : "";
        String a = author != null ? author : "";
        String v = vendor != null ? vendor : "";
        String ver = version != null ? version : "";
        String lib = library != null ? library : "";
        String allLo = (n + " " + d + " " + a + " " + v + " " + ver).toLowerCase(Locale.ROOT);
        String libLo = lib.toLowerCase(Locale.ROOT);

        boolean hasQualcommQglc = (dir != null) && (
            new File(dir, "notllvm-glnext.so").isFile() ||
            new File(dir, "notllvm-qgl.so").isFile() ||
            new File(dir, "notgsl.so").isFile());
        if (hasQualcommQglc || "qualcomm".equalsIgnoreCase(v) || "vulkan.adreno.so".equals(libLo)) {
            if (!allLo.contains("turnip") && !allLo.contains("mesa") && !allLo.contains("freedreno")) {
                return "qualcomm_adpkg";
            }
        }

        boolean isPanVk = libLo.contains("panfrost") || libLo.contains("panvk")
                || allLo.contains("panvk") || allLo.contains("panfrost")
                || a.equalsIgnoreCase("FristOneRR") || a.equalsIgnoreCase("JimVulkan")
                || a.equalsIgnoreCase("panvk-kbase-android");
        if (isPanVk) {
            if (allLo.contains("faux123")) return "panvk_generic";
            if (allLo.contains("fristonerr")) return "panvk_fristonerr";
            if (allLo.contains("panvk-kbase") || allLo.contains("zenithblue")
                    || ver.toLowerCase(Locale.ROOT).contains("p01")) return "panvk_zenithblue";
            if (allLo.contains("jimvulkan") || allLo.contains("bifrost and valhall")) return "panvk_jimvulkan";
            return "panvk_generic";
        }

        boolean isTurnip = libLo.contains("freedreno") || libLo.contains("purple")
                || libLo.contains("ad07xx") || allLo.contains("turnip") || allLo.contains("freedreno");
        if (isTurnip) {
            if (libLo.contains("purple") || allLo.contains("purple")) return "turnip_mrpurple";
            if (allLo.contains("whitebelyash") || allLo.contains("mainline turnip")
                    || allLo.contains("stable turnip")) return "turnip_whitebelyash";
            if (allLo.contains("kimchi") || "vulkan.ad07xx.so".equals(lib)) {
                if (allLo.contains("gmem")) return "turnip_kimchi_gmem";
                if (allLo.contains("sysmem")) return "turnip_kimchi_sysmem";
                return "turnip_kimchi";
            }
            if ("vulkan.ad07XX.so".equals(lib) || allLo.contains("weab")) return "turnip_weabchan";
            if (allLo.contains("nihui") || allLo.contains("mesa-turnip-android")) return "turnip_nihui";
            return "turnip_generic";
        }

        return "custom_unknown";
    }

    private GpuDrivers() {}

    public static File root(Context ctx) {
        return new File(ctx.getFilesDir(), "gpu_drivers");
    }

    private static File marker(Context ctx) {
        return new File(root(ctx), "trying");
    }

    private static File failedFile(Context ctx) {
        return new File(root(ctx), "trying.failed");
    }

    public static boolean supported() {
        for (String abi : Build.SUPPORTED_64_BIT_ABIS) {
            if ("arm64-v8a".equals(abi)) return true;
        }
        return false;
    }

    public static List<Driver> installed(Context ctx) {
        List<Driver> list = new ArrayList<>();
        File[] dirs = root(ctx).listFiles(File::isDirectory);
        if (dirs == null) return list;
        Arrays.sort(dirs);
        for (File dir : dirs) {
            Driver d = read(dir);
            if (d != null) list.add(d);
        }
        return list;
    }

    public static Driver find(Context ctx, String id) {
        if (id == null || id.isEmpty()) return null;
        Driver d = read(new File(root(ctx), id));
        return (d != null && d.id.equals(id)) ? d : null;
    }

    private static Driver read(File dir) {
        try {
            File metaFile = new File(dir, "meta.json");
            if (!metaFile.isFile()) return null;
            JSONObject meta = new JSONObject(new String(readAll(new FileInputStream(metaFile)), StandardCharsets.UTF_8));
            String lib = meta.optString("libraryName", "");
            if (lib.isEmpty() || !new File(dir, lib).isFile()) return null;
            String name = meta.optString("name", dir.getName());
            String desc = meta.optString("description", "");
            String author = meta.optString("author", "");
            String vendor = meta.optString("vendor", "");
            String version = meta.optString("driverVersion", "");
            String kind = classifyKind(name, desc, author, vendor, version, lib, dir);
            return new Driver(dir.getName(), name, desc, author, vendor, version, lib, kind, dir);
        } catch (Exception e) {
            return null;
        }
    }

    /** Installs an adrenotools driver .zip (or raw single-.so Mesa zip like nihui Turnip). */
    public static Driver install(Context ctx, InputStream zipStream) throws IOException {
        return install(ctx, zipStream, "");
    }

    public static Driver install(Context ctx, InputStream zipStream, String sourceFileName) throws IOException {
        Map<String, byte[]> files = new HashMap<>();
        try (ZipInputStream in = new ZipInputStream(zipStream)) {
            ZipEntry entry;
            while ((entry = in.getNextEntry()) != null) {
                if (entry.isDirectory()) continue;
                String name = new File(entry.getName()).getName();
                if (name.isEmpty() || name.startsWith(".")) continue;
                files.put(name, readLimited(in));
            }
        } catch (IOException e) {
            throw new IOException("Cannot read .zip file: " + e.getMessage());
        }

        byte[] metaBytes = files.get("meta.json");
        JSONObject meta;
        if (metaBytes != null) {
            try {
                meta = new JSONObject(new String(metaBytes, StandardCharsets.UTF_8));
            } catch (Exception e) {
                throw new IOException("Invalid meta.json inside driver pack.");
            }
        } else {
            // Support clean upstream Mesa .zip packs that ship libvulkan_freedreno.so /
            // libvulkan_panfrost.so without a meta.json (e.g. nihui/mesa-turnip-android-driver).
            String candidateSo = pickPrimaryVulkanSo(files);
            if (candidateSo == null) {
                throw new IOException("No meta.json or Vulkan driver .so found inside .zip.");
            }
            meta = synthesizeMetaJson(candidateSo, sourceFileName);
            files.put("meta.json", meta.toString().getBytes(StandardCharsets.UTF_8));
        }
        String lib = meta.optString("libraryName", "");
        if (lib.isEmpty() || !files.containsKey(lib)) {
            throw new IOException("Driver library '" + lib + "' named by meta.json is missing from .zip.");
        }
        int minApi = meta.optInt("minApi", 0);
        if (minApi > Build.VERSION.SDK_INT) {
            throw new IOException("Driver requires Android API " + minApi + " (device is API " + Build.VERSION.SDK_INT + ").");
        }

        String name = meta.optString("name", lib);
        String ver = meta.optString("driverVersion", "");
        String id = (name + "-" + ver).toLowerCase(Locale.ROOT).replaceAll("[^a-z0-9._-]+", "_");
        if (id.length() > 64) id = id.substring(0, 64);
        if (id.isEmpty() || id.startsWith(".") || id.equals("trying")) id = "driver";

        File r = root(ctx);
        r.mkdirs();
        File dir = new File(r, id);
        File temp = new File(r, ".installing");
        AppSettings.deleteRecursively(temp);
        if (!temp.mkdirs()) throw new IOException("Failed to create private driver folder.");
        for (Map.Entry<String, byte[]> kv : files.entrySet()) {
            try (OutputStream out = new FileOutputStream(new File(temp, kv.getKey()))) {
                out.write(kv.getValue());
            }
        }
        AppSettings.deleteRecursively(dir);
        if (!temp.renameTo(dir)) throw new IOException("Failed to finalize driver folder.");
        Driver d = read(dir);
        if (d == null) throw new IOException("Driver could not be read back after unpack.");
        return d;
    }

    private static String pickPrimaryVulkanSo(Map<String, byte[]> files) {
        String[] preferred = new String[] {
            "libvulkan_freedreno.so", "libvulkan_panfrost.so",
            "vulkan.purple.so", "vulkan.ad07xx.so", "vulkan.ad07XX.so", "vulkan.adreno.so"
        };
        for (String p : preferred) {
            if (files.containsKey(p)) return p;
        }
        String onlySo = null;
        int soCount = 0;
        for (String k : files.keySet()) {
            if (k.toLowerCase(Locale.ROOT).endsWith(".so")) {
                onlySo = k;
                soCount++;
            }
        }
        return soCount == 1 ? onlySo : null;
    }

    private static JSONObject synthesizeMetaJson(String soName, String sourceFileName) {
        String src = sourceFileName != null ? sourceFileName : "";
        String base = src.toLowerCase(Locale.ROOT).endsWith(".zip")
                ? src.substring(0, src.length() - 4) : src;
        String srcLo = src.toLowerCase(Locale.ROOT);
        String soLo = soName.toLowerCase(Locale.ROOT);

        String vendor = (soLo.contains("freedreno") || soLo.contains("panfrost") || srcLo.contains("turnip") || srcLo.contains("mesa"))
                ? "Mesa" : "Custom";
        String author = (srcLo.contains("nihui") || srcLo.contains("mesa-turnip-android"))
                ? "nihui" : "custom";
        String displayName = !base.isEmpty() ? base : soName;
        String ver = "";
        int dashIdx = base.lastIndexOf('-');
        if (dashIdx > 0 && dashIdx + 1 < base.length() && Character.isDigit(base.charAt(dashIdx + 1))) {
            ver = base.substring(dashIdx + 1);
        }
        JSONObject meta = new JSONObject();
        try {
            meta.put("schemaVersion", 1);
            meta.put("name", displayName);
            meta.put("description", "Auto-imported Vulkan driver (" + soName + ")");
            meta.put("author", author);
            meta.put("vendor", vendor);
            meta.put("driverVersion", ver);
            meta.put("minApi", 28);
            meta.put("libraryName", soName);
            meta.put("synthesized", true);
        } catch (Exception ignored) {}
        return meta;
    }

    public static Driver install(Context ctx, File zipFile) throws IOException {
        try (InputStream in = new FileInputStream(zipFile)) {
            return install(ctx, in, zipFile != null ? zipFile.getName() : "");
        }
    }

    public static void remove(Context ctx, Driver driver) {
        if (driver != null) AppSettings.deleteRecursively(driver.dir);
    }

    /** Scans /sdcard/Download and gameDir for candidate Turnip/Vulkan driver .zip packs. */
    public static List<File> scanExternalDriverZips(String gameDir) {
        List<File> found = new ArrayList<>();
        File[] dirs = new File[] {
            new File("/sdcard/Download"),
            new File(gameDir)
        };
        for (File d : dirs) {
            File[] items = d.listFiles();
            if (items == null) continue;
            Arrays.sort(items);
            for (File f : items) {
                if (!f.isFile()) continue;
                String lo = f.getName().toLowerCase(Locale.ROOT);
                if (lo.endsWith(".zip") && (lo.contains("turnip") || lo.contains("adreno")
                        || lo.contains("vulkan") || lo.contains("driver") || lo.contains("mesa")
                        || lo.contains("freedreno") || lo.contains("mrpurple") || lo.contains("kimchi")
                        || lo.contains("panvk") || lo.contains("mali") || lo.contains("fourfect")
                        || lo.contains("vortek") || lo.contains("xclipse"))) {
                    found.add(f);
                }
            }
        }
        return found;
    }

    /** Checks if the previous start failed with a custom driver and reverts to System Vulkan. */
    public static String checkLastStart(Context ctx, AppSettings settings) {
        String reason = null;
        File failed = failedFile(ctx);
        if (failed.isFile()) {
            try {
                reason = new String(readAll(new FileInputStream(failed)), StandardCharsets.UTF_8).trim();
            } catch (IOException ignored) {
                reason = "driver initialization failed";
            }
            failed.delete();
        } else if (marker(ctx).isFile()) {
            reason = "game crashed during startup with this driver";
        }
        marker(ctx).delete();
        if (reason == null || settings.gpuDriverId().isEmpty()) return null;
        Driver prev = find(ctx, settings.gpuDriverId());
        settings.setGpuDriverId("");
        String msg = (prev != null ? prev.label() : "Custom GPU driver")
                + " reverted to System Vulkan: " + reason;
        Log.w(TAG, msg);
        return msg;
    }

    public static void endedOnPurpose(Context ctx) {
        marker(ctx).delete();
    }

    /** Reads driver capability report written by native ff13_gpu_driver.cpp. */
    public static Map<String, String> caps(Driver driver) {
        if (driver == null) return new HashMap<>();
        return readCapsFile(new File(driver.dir, "caps.txt"));
    }

    public static Map<String, String> systemCaps(Context ctx) {
        if (ctx == null) return new HashMap<>();
        return readCapsFile(new File(root(ctx), "system_caps.txt"));
    }

    private static Map<String, String> readCapsFile(File f) {
        Map<String, String> out = new HashMap<>();
        if (f == null || !f.isFile()) return out;
        try {
            String text = new String(readAll(new FileInputStream(f)), StandardCharsets.UTF_8);
            for (String line : text.split("\n")) {
                int eq = line.indexOf('=');
                if (eq > 0) out.put(line.substring(0, eq).trim(), line.substring(eq + 1).trim());
            }
        } catch (IOException ignored) {
        }
        return out;
    }

    /** Formats a short capability summary badge for Switch Driver / GPU cards. */
    public static String formatCapsBadge(Map<String, String> caps) {
        if (caps == null || !"ok".equals(caps.get("probe"))) return "";
        StringBuilder sb = new StringBuilder("[");
        String api = caps.get("api");
        if (api != null && api.length() >= 3) {
            int dot2 = api.indexOf('.', api.indexOf('.') + 1);
            sb.append("Vk ").append(dot2 > 0 ? api.substring(0, dot2) : api);
        }
        boolean gplFast = "1".equals(caps.get("gpl_fastlink"));
        sb.append(gplFast ? " \u00B7 GPL" : " \u00B7 Hybrid");
        if ("1".equals(caps.get("bc"))) sb.append(" \u00B7 BC");
        else if ("1".equals(caps.get("etc2"))) sb.append(" \u00B7 ETC2");
        if ("1".equals(caps.get("ahb"))) sb.append(" \u00B7 AHB");
        sb.append("]");
        return sb.toString();
    }

    /** Human-readable Stock vs Custom summary for logs and diagnostics. */
    public static String activeDriverSummary(Context ctx, AppSettings settings) {
        if (ctx == null || settings == null || settings.gpuDriverId().isEmpty()) {
            return "Stock Vulkan";
        }
        Driver d = find(ctx, settings.gpuDriverId());
        if (d == null) return "Stock Vulkan";
        return "Custom (" + d.kindLabel() + "): " + d.label();
    }

    /** Configures FF13_GPU_* environment variables before native libs initialize Vulkan. */
    public static void applyToGame(Context ctx, AppSettings settings) {
        try {
            Os.unsetenv("FF13_GPU_DRIVER");
            Os.unsetenv("FF13_GPU_HOOK_DIR");
            Os.unsetenv("FF13_GPU_DRIVER_MARKER");
            Os.unsetenv("FF13_GPU_DRIVER_KIND");
            Os.unsetenv("FF13_GPU_DRIVER_META_NAME");
            Os.unsetenv("FF13_GPU_DRIVER_META_AUTHOR");
            Os.unsetenv("FF13_GPU_DRIVER_META_VER");
            Os.unsetenv("FF13_GPU_DRIVER_LIB_NAME");
            Os.unsetenv("TU_DEBUG");
            File sysCaps = new File(root(ctx), "system_caps.txt");
            if (sysCaps.getParentFile() != null) sysCaps.getParentFile().mkdirs();
            Os.setenv("FF13_SYS_GPU_CAPS", sysCaps.getAbsolutePath(), true);
        } catch (Exception ignored) {
        }
        Driver driver = find(ctx, settings.gpuDriverId());
        if (driver == null) {
            if (!settings.gpuDriverId().isEmpty()) settings.setGpuDriverId("");
            // Stock System Vulkan: clear Mesa-specific shader cache env vars so vendor drivers never see them.
            try {
                Os.unsetenv("MESA_SHADER_CACHE_DIR");
                Os.unsetenv("MESA_SHADER_CACHE_DISABLE");
                Os.unsetenv("MESA_GLSL_CACHE_DISABLE");
                Os.unsetenv("MESA_SHADER_CACHE_MAX_SIZE");
            } catch (Exception ignored) {}
            return;
        }
        String nativeLibDir = ctx.getApplicationInfo().nativeLibraryDir;
        File mainHook = new File(nativeLibDir, "libmain_hook.so");
        if (!mainHook.isFile()) {
            Log.w(TAG, "libadrenotools hooks not found in " + nativeLibDir);
            return;
        }
        try {
            File m = marker(ctx);
            m.getParentFile().mkdirs();
            try (OutputStream out = new FileOutputStream(m)) {
                out.write(driver.id.getBytes(StandardCharsets.UTF_8));
            }
            Os.setenv("FF13_GPU_DRIVER", driver.lib().getAbsolutePath(), true);
            Os.setenv("FF13_GPU_HOOK_DIR", nativeLibDir, true);
            Os.setenv("FF13_GPU_DRIVER_MARKER", m.getAbsolutePath(), true);
            Os.setenv("FF13_GPU_DRIVER_KIND", driver.kind, true);
            Os.setenv("FF13_GPU_DRIVER_META_NAME", driver.name != null ? driver.name : "", true);
            Os.setenv("FF13_GPU_DRIVER_META_AUTHOR", driver.author != null ? driver.author : "", true);
            Os.setenv("FF13_GPU_DRIVER_META_VER", driver.version != null ? driver.version : "", true);
            Os.setenv("FF13_GPU_DRIVER_LIB_NAME", driver.library != null ? driver.library : "", true);

            // Clear Mesa disk cache env vars for non-Mesa custom drivers (e.g. Qualcomm Proprietary AdPkg).
            if (!driver.isMesa()) {
                Os.unsetenv("MESA_SHADER_CACHE_DIR");
                Os.unsetenv("MESA_SHADER_CACHE_DISABLE");
                Os.unsetenv("MESA_GLSL_CACHE_DISABLE");
                Os.unsetenv("MESA_SHADER_CACHE_MAX_SIZE");
            }

            // Only apply TU_DEBUG=sysmem on Turnip builds that do not already hard-bake GMEM/SYSMEM.
            if (settings.tuDebugSysmem() && driver.isTurnip() && !driver.isTuDebugHardcoded()) {
                Os.setenv("TU_DEBUG", "sysmem", true);
            }
            Log.i(TAG, "Custom Vulkan driver armed [" + driver.kind + "]: " + driver.label() + " -> " + driver.lib());
        } catch (Exception e) {
            Log.e(TAG, "Failed to arm custom GPU driver", e);
        }
    }

    private static byte[] readLimited(InputStream in) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[64 * 1024];
        long total = 0;
        int n;
        while ((n = in.read(buf)) > 0) {
            total += n;
            if (total > MAX_ZIP_ENTRY) throw new IOException("Zip entry too large");
            out.write(buf, 0, n);
        }
        return out.toByteArray();
    }

    private static byte[] readAll(InputStream stream) throws IOException {
        try (InputStream in = stream) {
            return readLimited(in);
        }
    }
}
