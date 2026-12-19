package com.shiinobu.ff13;

import android.content.Context;
import android.content.SharedPreferences;
import android.system.Os;
import android.util.Log;
import java.io.File;

/**
 * Persistent player settings shared between LauncherActivity and FF13Activity.
 * Uses pure Android Framework SharedPreferences (no AndroidX dependencies).
 */
public final class AppSettings {
    private static final String TAG = "FF13Settings";
    private static final String PREFS = "ff13_recomp_prefs";
    public static final String HOME_FOLDER = !BuildConfig.BETA_TRACK.isEmpty()
        ? ("FF13-Recomp-" + BuildConfig.BETA_TRACK)
        : (BuildConfig.BETA ? "FF13-Recomp-Beta" : "FF13-Recomp");
    public static final String DEFAULT_GAME_DIR = "/sdcard/" + HOME_FOLDER;

    /** Verified CLEAN unpacked Steam PC hashes (matching runtime/loader/rt.h & bink2_iat.h). */
    public static final String CLEAN_EXE_SHA256   = "0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75";
    public static final String STEAMSTUB_SHA256   = "956E36529798B25D6FA515237D32478CFDA4D17233AB5CFC5B1BED715C32FF57";
    public static final String CLEAN_BINK2_SHA256 = "6FCA2816B77584A5CFC96F567C0B808890CDEB85CBB390810CE26FA7CB531E66";

    private static volatile boolean readmeWritten = false;

    public static final int ASPECT_16_9_FIT = 0;
    public static final int ASPECT_FILL     = 1;

    public static final int TOUCH_MODE_AUTO   = 0;
    public static final int TOUCH_MODE_ALWAYS = 1;
    public static final int TOUCH_MODE_HIDDEN = 2;

    public static final int HUD_OFF     = 0;
    public static final int HUD_MINIMAL = 1;
    public static final int HUD_COMPACT = 2;
    public static final int HUD_FULL    = 3;

    public static final int FSR_OFF        = 0;
    public static final int FSR_RCAS       = 1;
    public static final int FSR_EASU_RCAS  = 2;
    public static final String[] FSR_LABELS = new String[] {
        "Off (Linear Blit)",
        "FSR 1.0 RCAS (Fast Sharpen)",
        "FSR 1.0 EASU + RCAS (Edge Upscale)",
    };

    public static final int[][] RES_PRESETS = new int[][] {
        { 424,  240 },
        { 640,  360 },
        { 854,  480 },
        { 960,  540 },
        { 1024, 576 },
        { 1280, 720 },
        { 1920, 1080 },
    };
    public static final String[] RES_LABELS = new String[] {
        "424x240 (240p - Max Raw FPS)",
        "640x360 (360p - Ultra Fast)",
        "854x480 (480p - Fast)",
        "960x540 (540p - Balanced)",
        "1024x576 (720p FSR Quality - -36% GPU)",
        "1280x720 (720p - Native HD)",
        "1920x1080 (1080p - High)",
    };

    public static final int[] MSAA_VALUES = new int[] { 0, 2, 4 };
    public static final String[] MSAA_LABELS = new String[] {
        "Off (0x - Huge TBDR Speedup)",
        "2x MSAA",
        "4x MSAA (Original PC Default)",
    };

    public static final int[] SHADOW_RES_VALUES = new int[] { 256, 512, 1024 };
    public static final String[] SHADOW_RES_LABELS = new String[] {
        "256x256 (Ultra Fast)",
        "512x512 (Fast)",
        "1024x1024 (Original PC)",
    };

    public static final String[] LIGHTING_LABELS = new String[] {
        "Full (Original PC)",
        "No Dynamic Point Lights (Faster)",
        "Simple (No Point / Volumetric)",
    };

    public static final String[] TEX_FILTER_LABELS = new String[] {
        "Game Default",
        "Fast Bilinear (AF 1x)",
        "Fastest (No Mip Blend)",
    };

    public static final String[] MIP_LOD_LABELS = new String[] {
        "0 (Sharp Default)",
        "+1 (Lower Texture Bandwidth)",
        "+2 (Max Bandwidth Save)",
    };

    public static final String[] AUDIO_PERF_LABELS = new String[] {
        "Normal (48 kHz Full)",
        "Low-CPU (Fast Resample)",
        "Silent Drain (0% Mix CPU)",
    };

    public static final int[] FPS_CAPS = new int[] { 0, 30, 40, 60 };
    public static final String[] FPS_LABELS = new String[] {
        "Unlimited (Game 60)",
        "30 FPS (Ideal for 2x LSFG)",
        "40 FPS",
        "60 FPS",
    };

    public static final String[] BTN_NAMES = new String[] {
        "A (Confirm)", "B (Cancel)", "X (Map/Gestalt)", "Y (Menu/Exec)",
        "LB (Paradigm)", "RB (Intel/Libra)", "SKIP (Navi/Skip)", "PAUSE (Start)",
        "D-Pad Up", "D-Pad Down", "D-Pad Left", "D-Pad Right",
        "LT (Zoom/Prev)", "RT (Cam/Next)", "L3 (Walk)", "R3 (Center Cam)"
    };
    public static final int[] DEFAULT_DIK = new int[] {
        0x1C, 0x0E, 0x2D, 0x12,
        0x0F, 0x2E, 0x02, 0x0B,
        0xC8, 0xD0, 0xCB, 0xCD,
        0x10, 0x13, 0x2A, 0x39
    };

    private final SharedPreferences prefs;

    @SuppressWarnings("deprecation")
    public AppSettings(Context ctx) {
        prefs = ctx.getApplicationContext().getSharedPreferences(PREFS, Context.MODE_PRIVATE | Context.MODE_MULTI_PROCESS);
    }

    // ---- Paths (Unified Opsi A workspace under <gameDir>, default /sdcard/FF13-Recomp) ----
    public String gameDir() {
        String v = prefs.getString("game_dir", "");
        if (v == null || v.trim().isEmpty()) return DEFAULT_GAME_DIR;
        return stripTrailingSlash(v.trim());
    }
    public void setGameDir(String v) {
        String clean = normalizeGameDir(v);
        prefs.edit().putString("game_dir", clean.isEmpty() ? DEFAULT_GAME_DIR : clean).commit();
    }

    public static String stripTrailingSlash(String p) {
        if (p == null) return "";
        String s = p.trim();
        while (s.length() > 1 && (s.endsWith("/") || s.endsWith("\\"))) {
            s = s.substring(0, s.length() - 1);
        }
        return s;
    }

    /**
     * Normalize user-picked folder paths so picking white_data/, white_data/prog/..., or a parent
     * containing a nested FF13-Recomp/ff13 subfolder automatically resolves to the workspace root.
     */
    public static String normalizeGameDir(String raw) {
        String s = stripTrailingSlash(raw);
        if (s.isEmpty()) return DEFAULT_GAME_DIR;
        File f = new File(s);
        if (hasExeAtRoot(f)) return f.getPath();

        // User picked white_data or inside white_data/...
        File cur = f;
        for (int depth = 0; depth < 4 && cur != null; depth++) {
            if ("white_data".equalsIgnoreCase(cur.getName()) && cur.getParentFile() != null) {
                File parent = cur.getParentFile();
                if (hasExeAtRoot(parent)) return parent.getPath();
                return parent.getPath();
            }
            cur = cur.getParentFile();
        }

        // User picked parent containing a 1-level child folder with white_data/
        if (f.isDirectory()) {
            String[] commonChildren = new String[] { "FF13-Recomp", "ff13", "FF13", "FF13_CLEAN_Base_Lite" };
            for (String child : commonChildren) {
                File c = new File(f, child);
                if (hasExeAtRoot(c)) return c.getPath();
            }
            File[] subs = f.listFiles();
            if (subs != null) {
                for (File sub : subs) {
                    if (sub.isDirectory() && hasExeAtRoot(sub)) return sub.getPath();
                }
            }
        }
        return s;
    }

    /** Resolve canonical White_Data/ folder (falls back to lowercase white_data/ if present). */
    public static File resolveWhiteDataDir(File root) {
        if (root == null) return new File(DEFAULT_GAME_DIR, "White_Data");
        File upper = new File(root, "White_Data");
        if (upper.isDirectory()) return upper;
        File lower = new File(root, "white_data");
        if (lower.isDirectory()) return lower;
        return upper;
    }

    private static boolean hasExeAtRoot(File root) {
        if (root == null) return false;
        File wd = resolveWhiteDataDir(root);
        return new File(wd, "prog/win/bin/ffxiiiimg.exe").isFile();
    }

    public File savesDir(Context ctx) {
        File d = new File(gameDir(), "Saves");
        if (d.isDirectory() || d.mkdirs()) return d;
        File ext = ctx != null ? ctx.getExternalFilesDir(null) : null;
        return new File(ext != null ? ext : (ctx != null ? ctx.getFilesDir() : new File(DEFAULT_GAME_DIR)), "Saves");
    }

    public File cacheDir()     { return new File(gameDir(), "Cache"); }
    public File dxvkCacheDir() { return new File(cacheDir(), "Dxvk"); }
    public File lsfgCacheDir() { return new File(cacheDir(), "Lsfg_Spv"); }
    public File configDir()    { return new File(gameDir(), "Config"); }
    public File logsDir(Context ctx) {
        File d = new File(gameDir(), "Logs");
        if (d.isDirectory() || d.mkdirs()) return d;
        File ext = ctx != null ? ctx.getExternalFilesDir(null) : null;
        return new File(ext != null ? ext : (ctx != null ? ctx.getFilesDir() : new File(DEFAULT_GAME_DIR)), "Logs");
    }
    public File modsDir()      { return new File(gameDir(), "Mods"); }
    public File textureDir()   { return new File(gameDir(), "Texture"); }
    public File pgoDir()       { return new File(gameDir(), "PGO"); }

    // ---- Beta Lifecycle Lock (BetaGate persistence) ----
    public String betaEnded() {
        String s = prefs.getString("beta_ended_msg", "");
        return (s != null && !s.isEmpty()) ? s : null;
    }
    public void setBetaEnded(String reason) {
        prefs.edit().putString("beta_ended_msg", reason == null ? "This Beta has ended." : reason).commit();
    }
    public void clearBetaEnded() {
        prefs.edit().remove("beta_ended_msg").commit();
    }

    /** Create unified Title-Case workspace directories, .nomedia guards, bilingual README.txt, and migrate legacy saves. */
    public void ensureWorkspaceDirs(Context ctx) {
        File root = new File(gameDir());
        root.mkdirs();
        new File(root, "Saves").mkdirs();
        File dxvkDir = new File(root, "Cache/Dxvk");
        dxvkDir.mkdirs();
        seedDxvkStateCacheIfNeeded(ctx, dxvkDir);
        new File(root, "Cache/Lsfg_Spv").mkdirs();
        new File(root, "Config").mkdirs();
        new File(root, "Logs").mkdirs();
        File mods = new File(root, "Mods");
        File tex  = new File(root, "Texture");
        mods.mkdirs();
        tex.mkdirs();
        if (BuildConfig.PGO_RECORDER) {
            new File(root, "PGO").mkdirs();
        }
        ensureNoMedia(mods);
        ensureNoMedia(tex);
        if (!readmeWritten && root.isDirectory() && root.canWrite()) {
            readmeWritten = true;
            writeReadmeIfChanged(new File(root, "README.txt"));
        }
        migrateLegacySavesIfNeeded(ctx);
    }

    private static void ensureNoMedia(File dir) {
        try {
            File marker = new File(dir, ".nomedia");
            if (!marker.exists()) marker.createNewFile();
        } catch (Exception ignored) {}
    }

    /** Seed GPU-agnostic DXVK state cache from APK assets on fresh installs without overwriting larger user caches. */
    private static void seedDxvkStateCacheIfNeeded(Context ctx, File dxvkDir) {
        if (ctx == null || dxvkDir == null || !dxvkDir.isDirectory()) return;
        File dst = new File(dxvkDir, "app_process64.dxvk-cache");
        try (java.io.InputStream in = ctx.getAssets().open("ff13_seed.dxvk-cache")) {
            java.io.ByteArrayOutputStream buf = new java.io.ByteArrayOutputStream();
            byte[] tmp = new byte[16384];
            int n;
            while ((n = in.read(tmp)) > 0) buf.write(tmp, 0, n);
            byte[] seed = buf.toByteArray();
            if (seed.length < 64) return;
            if (dst.isFile() && dst.length() >= seed.length) return;
            File tmpFile = new File(dxvkDir, "app_process64.dxvk-cache.tmp");
            try (java.io.FileOutputStream fos = new java.io.FileOutputStream(tmpFile)) {
                fos.write(seed);
            }
            if (!tmpFile.renameTo(dst)) {
                try (java.io.FileOutputStream fos = new java.io.FileOutputStream(dst)) {
                    fos.write(seed);
                }
                tmpFile.delete();
            }
        } catch (Exception ignored) {
            // Optional asset; DXVK will still build its own cache cleanly.
        }
    }

    private static void writeReadmeIfChanged(File dst) {
        String text =
            HOME_FOLDER + ": what each folder is for\n"
            + "\n"
            + "White_Data/  CLEAN Steam PC game assets (extract Base Lite + optional Movie Pack here).\n"
            + "Saves/       Save game data (SquareEnix/FinalFantasyXIII/save/*.dat). Safe across APK reinstalls.\n"
            + "Cache/       DXVK Vulkan shader cache (Dxvk/) and LSFG SPIR-V cache (Lsfg_Spv/). Safe to delete.\n"
            + "Config/      Auto-generated dxvk.conf and optional manual dxvk_override.conf.\n"
            + "Logs/        Unified newest-first ff13.log (Launcher, crashes, and native trace) for bug reports.\n"
            + "Mods/        Reserved folder for future game file mods.\n"
            + "Texture/     Reserved folder for future texture overrides.\n"
            + "\n"
            + "--- Bahasa Indonesia ---\n"
            + "\n"
            + "White_Data/  Aset game PC Steam versi CLEAN (ekstrak Base Lite + opsional Movie Pack di sini).\n"
            + "Saves/       Data save game. Aman tidak terhapus saat uninstall/install ulang APK.\n"
            + "Cache/       Cache shader DXVK (Dxvk/) dan SPIR-V LSFG (Lsfg_Spv/). Aman dihapus kapan saja.\n"
            + "Config/      dxvk.conf otomatis dari Settings UI dan opsional dxvk_override.conf.\n"
            + "Logs/        Log terpadu ff13.log (terbaru di paling atas) untuk lapor bug / crash.\n"
            + "Mods/        Folder khusus mod game (disiapkan untuk update berikutnya).\n"
            + "Texture/     Folder khusus mod tekstur (disiapkan untuk update berikutnya).\n";
        try {
            byte[] bytes = text.replace("\n", "\r\n").getBytes(java.nio.charset.StandardCharsets.UTF_8);
            if (dst.isFile() && dst.length() == bytes.length) return;
            try (java.io.FileOutputStream out = new java.io.FileOutputStream(dst, false)) {
                out.write(bytes);
            }
        } catch (Exception ignored) {}
    }

    private void migrateLegacySavesIfNeeded(Context ctx) {
        if (ctx == null) return;
        File[] legacyDirs = new File[] {
            ctx.getExternalFilesDir(null) != null ? new File(ctx.getExternalFilesDir(null), "saves/SquareEnix/FinalFantasyXIII/save") : null,
            new File("/sdcard/Android/data/com.ff13recomp.app/files/saves/SquareEnix/FinalFantasyXIII/save"),
        };
        File newSaveDir = new File(gameDir(), "Saves/SquareEnix/FinalFantasyXIII/save");
        int copied = 0;
        for (File oldSaveDir : legacyDirs) {
            if (oldSaveDir == null || !oldSaveDir.isDirectory()) continue;
            File[] oldFiles = oldSaveDir.listFiles();
            if (oldFiles == null || oldFiles.length == 0) continue;
            if (!newSaveDir.isDirectory() && !newSaveDir.mkdirs()) return;
            for (File src : oldFiles) {
                if (!src.isFile()) continue;
                File dst = new File(newSaveDir, src.getName());
                if (dst.exists()) continue;
                try (java.io.FileInputStream in = new java.io.FileInputStream(src);
                     java.io.FileOutputStream out = new java.io.FileOutputStream(dst)) {
                    byte[] buf = new byte[65536];
                    int n;
                    while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                    copied++;
                } catch (Exception ignored) {}
            }
        }
        if (copied > 0) {
            FF13Log.logEvent(ctx, this, "MIGRATION",
                "Migrated " + copied + " legacy save file(s) -> " + newSaveDir.getAbsolutePath());
        }
    }

    public String lsfgDllPath() { return prefs.getString("lsfg_dll_path", ""); }
    public void setLsfgDllPath(String v) { prefs.edit().putString("lsfg_dll_path", v == null ? "" : v.trim()).commit(); }

    // ---- Display & Render ----
    public int resWidth() { return prefs.getInt("res_width", 1280); }
    public int resHeight() { return prefs.getInt("res_height", 720); }
    public void setResolution(int w, int h) {
        prefs.edit().putInt("res_width", w).putInt("res_height", h).commit();
    }
    public int resPresetIndex() {
        int w = resWidth(), h = resHeight();
        for (int i = 0; i < RES_PRESETS.length; i++) {
            if (RES_PRESETS[i][0] == w && RES_PRESETS[i][1] == h) return i;
        }
        return 5; // 720p
    }

    // ---- Graphics & Raw Performance Effects ----
    public int msaaSamples() { return prefs.getInt("gfx_msaa", 0); } // Default 0 (Off) on Android TBDR!
    public void setMsaaSamples(int v) { prefs.edit().putInt("gfx_msaa", v).commit(); }
    public int msaaIndex() {
        int v = msaaSamples();
        for (int i = 0; i < MSAA_VALUES.length; i++) if (MSAA_VALUES[i] == v) return i;
        return 0;
    }

    public int shadowRes() { return prefs.getInt("gfx_shadow_res", 512); }
    public void setShadowRes(int v) { prefs.edit().putInt("gfx_shadow_res", v).commit(); }
    public int shadowResIndex() {
        int v = shadowRes();
        for (int i = 0; i < SHADOW_RES_VALUES.length; i++) if (SHADOW_RES_VALUES[i] == v) return i;
        return 1;
    }

    // 0=Off, 1=Full (every frame), 2=Half-Rate (every 2nd frame, flicker-free)
    public int gfxShadowsMode() {
        if (prefs.contains("gfx_shadows_mode")) {
            return Math.max(0, Math.min(2, prefs.getInt("gfx_shadows_mode", 1)));
        }
        return prefs.getBoolean("gfx_shadows", true) ? 1 : 0;
    }
    public void setGfxShadowsMode(int m) {
        int c = Math.max(0, Math.min(2, m));
        prefs.edit().putInt("gfx_shadows_mode", c).putBoolean("gfx_shadows", c != 0).commit();
    }
    public boolean gfxShadows()         { return gfxShadowsMode() != 0; }
    public void setGfxShadows(boolean v){ setGfxShadowsMode(v ? 1 : 0); }

    public boolean gfxBloom()           { return prefs.getBoolean("gfx_bloom", true); }
    public void setGfxBloom(boolean v)  { prefs.edit().putBoolean("gfx_bloom", v).commit(); }

    public boolean gfxDof()             { return prefs.getBoolean("gfx_dof", true); }
    public void setGfxDof(boolean v)    { prefs.edit().putBoolean("gfx_dof", v).commit(); }

    public boolean gfxBlur()            { return prefs.getBoolean("gfx_blur", true); }
    public void setGfxBlur(boolean v)   { prefs.edit().putBoolean("gfx_blur", v).commit(); }

    public boolean gfxVolLight()        { return prefs.getBoolean("gfx_vol_light", true); }
    public void setGfxVolLight(boolean v){ prefs.edit().putBoolean("gfx_vol_light", v).commit(); }

    public boolean gfxPostFx()          { return prefs.getBoolean("gfx_postfx", true); }
    public void setGfxPostFx(boolean v) { prefs.edit().putBoolean("gfx_postfx", v).commit(); }

    public int gfxLightingMode()        { return prefs.getInt("gfx_lighting", 0); }
    public void setGfxLightingMode(int m){ prefs.edit().putInt("gfx_lighting", Math.max(0, Math.min(2, m))).commit(); }

    public boolean gfxParticles()       { return prefs.getBoolean("gfx_particles", true); }
    public void setGfxParticles(boolean v){ prefs.edit().putBoolean("gfx_particles", v).commit(); }

    public boolean gfxFog()             { return prefs.getBoolean("gfx_fog", true); }
    public void setGfxFog(boolean v)    { prefs.edit().putBoolean("gfx_fog", v).commit(); }

    public int gfxTexFilter()           { return prefs.getInt("gfx_tex_filter", 0); }
    public void setGfxTexFilter(int m)  { prefs.edit().putInt("gfx_tex_filter", Math.max(0, Math.min(2, m))).commit(); }

    public int gfxMipLodBias()          { return prefs.getInt("gfx_mip_lod", 0); }
    public void setGfxMipLodBias(int m) { prefs.edit().putInt("gfx_mip_lod", Math.max(0, Math.min(2, m))).commit(); }

    public int audioPerfMode()          { return prefs.getInt("audio_perf_mode", 0); }
    public void setAudioPerfMode(int m) { prefs.edit().putInt("audio_perf_mode", Math.max(0, Math.min(2, m))).commit(); }

    /** 1-click graphics presets: 0=Default Visual, 1=Performance, 2=Ultra Raw FPS. */
    public void applyGfxPreset(int preset) {
        SharedPreferences.Editor e = prefs.edit();
        if (preset == 0) {
            e.putInt("gfx_msaa", 0)
             .putInt("gfx_shadow_res", 1024)
             .putInt("gfx_shadows_mode", 1)
             .putBoolean("gfx_shadows", true)
             .putBoolean("gfx_bloom", true)
             .putBoolean("gfx_dof", true)
             .putBoolean("gfx_blur", true)
             .putBoolean("gfx_vol_light", true)
             .putBoolean("gfx_postfx", true)
             .putInt("gfx_lighting", 0)
             .putBoolean("gfx_particles", true)
             .putBoolean("gfx_fog", true)
             .putInt("gfx_tex_filter", 0)
             .putInt("gfx_mip_lod", 0)
             .putInt("audio_perf_mode", 0);
        } else if (preset == 1) {
            e.putInt("gfx_msaa", 0)
             .putInt("gfx_shadow_res", 256)
             .putInt("gfx_shadows_mode", 2)
             .putBoolean("gfx_shadows", true)
             .putBoolean("gfx_bloom", false)
             .putBoolean("gfx_dof", false)
             .putBoolean("gfx_blur", false)
             .putBoolean("gfx_vol_light", false)
             .putBoolean("gfx_postfx", true)
             .putInt("gfx_lighting", 1)
             .putBoolean("gfx_particles", true)
             .putBoolean("gfx_fog", true)
             .putInt("gfx_tex_filter", 1)
             .putInt("gfx_mip_lod", 1)
             .putInt("fsr_mode", FSR_OFF)
             .putInt("lsfg_multiplier", 1)
             .putInt("audio_perf_mode", 0);
        } else {
            e.putInt("gfx_msaa", 0)
             .putInt("gfx_shadow_res", 256)
             .putInt("gfx_shadows_mode", 0)
             .putBoolean("gfx_shadows", false)
             .putBoolean("gfx_bloom", false)
             .putBoolean("gfx_dof", false)
             .putBoolean("gfx_blur", false)
             .putBoolean("gfx_vol_light", false)
             .putBoolean("gfx_postfx", false)
             .putInt("gfx_lighting", 2)
             .putBoolean("gfx_particles", false)
             .putBoolean("gfx_fog", false)
             .putInt("gfx_tex_filter", 2)
             .putInt("gfx_mip_lod", 2)
             .putInt("fsr_mode", FSR_OFF)
             .putInt("lsfg_multiplier", 1)
             .putInt("audio_perf_mode", 1);
        }
        e.commit();
    }

    public int aspectMode() { return prefs.getInt("aspect_mode", ASPECT_16_9_FIT); }
    public void setAspectMode(int m) { prefs.edit().putInt("aspect_mode", m).commit(); }

    public int fpsCap() { return prefs.getInt("fps_cap", 0); }
    public void setFpsCap(int cap) { prefs.edit().putInt("fps_cap", cap).commit(); }
    public int fpsCapIndex() {
        int c = fpsCap();
        for (int i = 0; i < FPS_CAPS.length; i++) if (FPS_CAPS[i] == c) return i;
        return 0;
    }

    public int hudMode() {
        if (prefs.contains("hud_mode")) {
            return Math.max(HUD_OFF, Math.min(HUD_FULL, prefs.getInt("hud_mode", HUD_COMPACT)));
        }
        return prefs.getBoolean("show_fps", true) ? HUD_COMPACT : HUD_OFF;
    }
    public void setHudMode(int m) {
        int clamped = Math.max(HUD_OFF, Math.min(HUD_FULL, m));
        prefs.edit().putInt("hud_mode", clamped).putBoolean("show_fps", clamped != HUD_OFF).commit();
    }

    public boolean showFps() { return hudMode() != HUD_OFF; }
    public void setShowFps(boolean v) { setHudMode(v ? HUD_COMPACT : HUD_OFF); }

    public boolean unlockFramePacer() { return prefs.getBoolean("unlock_frame_pacer", true); }
    public void setUnlockFramePacer(boolean v) { prefs.edit().putBoolean("unlock_frame_pacer", v).commit(); }

    public int fsrMode() { return prefs.getInt("fsr_mode", FSR_OFF); }
    public void setFsrMode(int m) { prefs.edit().putInt("fsr_mode", Math.max(0, Math.min(2, m))).commit(); }

    public int fsrSharpness() { return prefs.getInt("fsr_sharpness", 75); }
    public void setFsrSharpness(int pct) { prefs.edit().putInt("fsr_sharpness", Math.max(0, Math.min(100, pct))).commit(); }

    // ---- DXVK Tweaks ----
    public int dxvkMaxLatency() { return prefs.getInt("dxvk_max_latency", 3); }
    public void setDxvkMaxLatency(int v) { prefs.edit().putInt("dxvk_max_latency", Math.max(1, Math.min(4, v))).commit(); }

    public boolean dxvkVsync() { return prefs.getBoolean("dxvk_vsync", false); }
    public void setDxvkVsync(boolean v) { prefs.edit().putBoolean("dxvk_vsync", v).commit(); }

    public int dxvkCompilerThreads() { return prefs.getInt("dxvk_compiler_threads", 4); }
    public void setDxvkCompilerThreads(int v) { prefs.edit().putInt("dxvk_compiler_threads", Math.max(1, Math.min(8, v))).commit(); }

    public boolean dxvkLenientClear() { return prefs.getBoolean("dxvk_lenient_clear", true); }
    public void setDxvkLenientClear(boolean v) { prefs.edit().putBoolean("dxvk_lenient_clear", v).commit(); }

    public boolean dxvkFloatEmu() { return prefs.getBoolean("dxvk_float_emu", false); }
    public void setDxvkFloatEmu(boolean v) { prefs.edit().putBoolean("dxvk_float_emu", v).commit(); }

    public boolean dxvkTbdrOpt() { return prefs.getBoolean("dxvk_tbdr_opt", true); }
    public void setDxvkTbdrOpt(boolean v) { prefs.edit().putBoolean("dxvk_tbdr_opt", v).commit(); }

    public boolean dxvkAsync() { return prefs.getBoolean("dxvk_async", true); }
    public void setDxvkAsync(boolean v) { prefs.edit().putBoolean("dxvk_async", v).commit(); }

    public boolean dxvkGpl() { return prefs.getBoolean("dxvk_gpl", true); }
    public void setDxvkGpl(boolean v) { prefs.edit().putBoolean("dxvk_gpl", v).commit(); }

    /** Exact 32-bit FNV-1a hex hash matching dxvk_pipecache_custom.cpp (keyed by active driver .so path). */
    public String driverCacheHash(Context ctx) {
        String key = "system_stock";
        if (ctx != null) {
            GpuDrivers.Driver drv = GpuDrivers.find(ctx, gpuDriverId());
            if (drv != null && drv.lib().isFile()) {
                key = drv.lib().getAbsolutePath();
            }
        }
        int h = (int) 2166136261L;
        byte[] bytes = key.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        for (byte b : bytes) {
            h ^= (b & 0xFF);
            h *= 16777619;
        }
        return String.format(java.util.Locale.ROOT, "%08x", h);
    }

    public File gplPrecompileMarkerFile(Context ctx) {
        return new File(dxvkCacheDir(), "gpl_precompile_" + driverCacheHash(ctx) + ".done");
    }

    public File gplHybridMarkerFile(Context ctx) {
        return new File(dxvkCacheDir(), "gpl_precompile_" + driverCacheHash(ctx) + ".hybrid");
    }

    /** Full 1x shader pre-compile is mandatory once per active GPU driver (no quick/skip bypass). */
    public boolean needsFirstTimePrecompile(Context ctx) {
        File done = gplPrecompileMarkerFile(ctx);
        if (done.isFile() && readFirstLine(done).startsWith("Full")) return false;
        File hyb = gplHybridMarkerFile(ctx);
        if (hyb.isFile() && readFirstLine(hyb).startsWith("Full")) return false;
        return true;
    }

    public String gplPrecompileStatusLabel(Context ctx) {
        File done = gplPrecompileMarkerFile(ctx);
        if (done.isFile()) {
            String line = readFirstLine(done);
            if (line.startsWith("Full")) {
                return "Ready \u00B7 " + line;
            }
        }
        File hyb = gplHybridMarkerFile(ctx);
        if (hyb.isFile()) {
            String line = readFirstLine(hyb);
            if (line.startsWith("Full")) {
                return "Hybrid Ready \u00B7 " + line;
            }
        }
        return "Required 1\u00D7 Full compile (runs automatically before Play)";
    }

    private static String readFirstLine(File f) {
        try (java.io.BufferedReader br = new java.io.BufferedReader(new java.io.FileReader(f))) {
            String s = br.readLine();
            return s != null ? s.trim() : "";
        } catch (Exception e) {
            return "";
        }
    }

    public boolean thermalControl() { return prefs.getBoolean("thermal_control", true); }
    public void setThermalControl(boolean v) { prefs.edit().putBoolean("thermal_control", v).commit(); }

    // ---- Custom GPU Driver ----
    public String gpuDriverId() { return prefs.getString("gpu_driver_id", ""); }
    public void setGpuDriverId(String id) { prefs.edit().putString("gpu_driver_id", id == null ? "" : id).commit(); }

    public boolean tuDebugSysmem() { return prefs.getBoolean("tu_debug_sysmem", false); }
    public void setTuDebugSysmem(boolean v) { prefs.edit().putBoolean("tu_debug_sysmem", v).commit(); }

    // ---- Lossless Frame Generation (Vulkan LSFG) ----
    public int lsfgMultiplier() { return prefs.getInt("lsfg_multiplier", 1); } // 1=Off, 2, 3, 4
    public void setLsfgMultiplier(int m) { prefs.edit().putInt("lsfg_multiplier", Math.max(1, Math.min(4, m))).commit(); }

    public int lsfgFlowScale() { return prefs.getInt("lsfg_flow_scale", 35); } // 25..100
    public void setLsfgFlowScale(int f) { prefs.edit().putInt("lsfg_flow_scale", Math.max(25, Math.min(100, f))).commit(); }

    public int lsfgMaxHeight() { return prefs.getInt("lsfg_max_height", 480); } // 0=Native, 432/480/540
    public void setLsfgMaxHeight(int h) {
        int c = (h <= 0) ? 0 : Math.max(240, Math.min(720, h));
        prefs.edit().putInt("lsfg_max_height", c).commit();
    }

    public boolean lsfgPerfMode() { return prefs.getBoolean("lsfg_perf_mode", true); }
    public void setLsfgPerfMode(boolean v) { prefs.edit().putBoolean("lsfg_perf_mode", v).commit(); }

    public boolean lsfgBypassFmv() { return prefs.getBoolean("lsfg_bypass_fmv", true); }
    public void setLsfgBypassFmv(boolean v) { prefs.edit().putBoolean("lsfg_bypass_fmv", v).commit(); }

    // ---- Audio ----
    public int masterVolume() { return prefs.getInt("audio_volume", 100); }
    public void setMasterVolume(int pct) { prefs.edit().putInt("audio_volume", Math.max(0, Math.min(100, pct))).commit(); }

    public boolean audioMuted() { return prefs.getBoolean("audio_muted", false); }
    public void setAudioMuted(boolean v) { prefs.edit().putBoolean("audio_muted", v).commit(); }

    public float effectiveAudioVolume() {
        return audioMuted() ? 0.0f : (masterVolume() / 100.0f);
    }

    // ---- Touch Controls & Layout ----
    public int touchShowMode() { return prefs.getInt("touch_show_mode", TOUCH_MODE_AUTO); }
    public void setTouchShowMode(int m) { prefs.edit().putInt("touch_show_mode", m).commit(); }

    public float touchOpacity() { return prefs.getFloat("touch_opacity", 0.72f); }
    public void setTouchOpacity(float v) { prefs.edit().putFloat("touch_opacity", Math.max(0.15f, Math.min(1.0f, v))).commit(); }

    public float touchScale() { return prefs.getFloat("touch_scale", 1.0f); }
    public void setTouchScale(float v) { prefs.edit().putFloat("touch_scale", Math.max(0.60f, Math.min(1.60f, v))).commit(); }

    public float touchCameraSens() { return prefs.getFloat("touch_camera_sens", 1.0f); }
    public void setTouchCameraSens(float v) { prefs.edit().putFloat("touch_camera_sens", Math.max(0.25f, Math.min(3.0f, v))).commit(); }

    public boolean leftStickDynamic() { return prefs.getBoolean("left_stick_dynamic", false); }
    public void setLeftStickDynamic(boolean v) { prefs.edit().putBoolean("left_stick_dynamic", v).commit(); }

    public String touchLayoutJson() { return prefs.getString("touch_layout_json", ""); }
    public void setTouchLayoutJson(String json) { prefs.edit().putString("touch_layout_json", json == null ? "" : json).commit(); }

    public String touchPreset() { return prefs.getString("touch_preset", "full"); }
    public void setTouchPreset(String p) { prefs.edit().putString("touch_preset", p == null ? "full" : p).commit(); }

    public int[] keyMap() {
        int[] out = new int[DEFAULT_DIK.length];
        for (int i = 0; i < out.length; i++) {
            out[i] = prefs.getInt("dik_map_" + i, DEFAULT_DIK[i]);
        }
        return out;
    }

    public void setKeyMap(int idx, int dik) {
        if (idx >= 0 && idx < DEFAULT_DIK.length) {
            prefs.edit().putInt("dik_map_" + idx, dik).commit();
        }
    }

    public void resetKeyMap() {
        SharedPreferences.Editor e = prefs.edit();
        for (int i = 0; i < DEFAULT_DIK.length; i++) e.remove("dik_map_" + i);
        e.commit();
    }

    public void resetAll() {
        String savedDir = gameDir();
        String savedDll = lsfgDllPath();
        prefs.edit().clear()
            .putString("game_dir", savedDir)
            .putString("lsfg_dll_path", savedDll)
            .commit();
    }

    /** Export active settings to native process env vars before SDL/DXVK initialization. */
    public void applyEnvToProcess(Context ctx) {
        try {
            Os.setenv("FF13_WIDTH", String.valueOf(resWidth()), true);
            Os.setenv("FF13_HEIGHT", String.valueOf(resHeight()), true);
            Os.setenv("FF13_MSAA", String.valueOf(msaaSamples()), true);
            Os.setenv("FF13_SHADOW_RES", String.valueOf(shadowRes()), true);
            Os.setenv("FF13_GFX_SHADOWS", String.valueOf(gfxShadowsMode()), true);
            Os.setenv("FF13_GFX_BLOOM", gfxBloom() ? "1" : "0", true);
            Os.setenv("FF13_GFX_DOF", gfxDof() ? "1" : "0", true);
            Os.setenv("FF13_GFX_BLUR", gfxBlur() ? "1" : "0", true);
            Os.setenv("FF13_GFX_VOLLIGHT", gfxVolLight() ? "1" : "0", true);
            Os.setenv("FF13_GFX_POSTFX", gfxPostFx() ? "1" : "0", true);
            Os.setenv("FF13_GFX_LIGHTING", String.valueOf(gfxLightingMode()), true);
            Os.setenv("FF13_GFX_PARTICLES", gfxParticles() ? "1" : "0", true);
            Os.setenv("FF13_GFX_FOG", gfxFog() ? "1" : "0", true);
            Os.setenv("FF13_GFX_TEXFILTER", String.valueOf(gfxTexFilter()), true);
            Os.setenv("FF13_GFX_MIPLOD", String.valueOf(gfxMipLodBias()), true);
            Os.setenv("FF13_AUDIO_PERF", String.valueOf(audioPerfMode()), true);
            Os.setenv("FF13_FPS_CAP", String.valueOf(fpsCap()), true);
            Os.setenv("FF13_UNLOCK_PACER", unlockFramePacer() ? "1" : "0", true);
            Os.setenv("FF13_AUDIO_VOLUME", String.valueOf(effectiveAudioVolume()), true);
            Os.setenv("FF13_DXVK_MAX_LATENCY", String.valueOf(dxvkMaxLatency()), true);
            Os.setenv("FF13_DXVK_VSYNC", dxvkVsync() ? "1" : "0", true);
            Os.setenv("FF13_DXVK_COMPILER_THREADS", String.valueOf(dxvkCompilerThreads()), true);
            Os.setenv("FF13_DXVK_LENIENT_CLEAR", dxvkLenientClear() ? "1" : "0", true);
            Os.setenv("FF13_DXVK_FLOAT_EMU", dxvkFloatEmu() ? "1" : "0", true);
            Os.setenv("FF13_DXVK_TBDR", dxvkTbdrOpt() ? "1" : "0", true);
            Os.setenv("FF13_DXVK_ASYNC", dxvkAsync() ? "1" : "0", true);
            Os.setenv("FF13_DXVK_GPL", dxvkGpl() ? "1" : "0", true);
            Os.setenv("FF13_THERMAL_CTRL", thermalControl() ? "1" : "0", true);
            Os.setenv("FF13_FSR_MODE", String.valueOf(fsrMode()), true);
            Os.setenv("FF13_FSR_SHARPNESS", String.valueOf(fsrSharpness()), true);
            String logDir = logsDir(ctx).getAbsolutePath();
            Os.setenv("FF13_CACHE_DIR", cacheDir().getAbsolutePath(), true);
            Os.setenv("FF13_CONFIG_DIR", configDir().getAbsolutePath(), true);
            Os.setenv("FF13_LOG_DIR", logDir, true);
            Os.setenv("DXVK_LOG_PATH", logDir, true);
            Os.setenv("DXVK_LOG_LEVEL", "info", true);
            String dxvkCachePath = dxvkCacheDir().getAbsolutePath();
            Os.setenv("DXVK_STATE_CACHE_PATH", dxvkCachePath, true);
            Os.setenv("FF13_VK_PIPE_CACHE_DIR", dxvkCachePath, true);
            // Persistent per-driver Mesa/Turnip/PanVK disk shader cache on fast internal storage
            // so switching between multiple custom .zip drivers never evicts or pollutes entries.
            if (ctx != null && ctx.getCacheDir() != null) {
                String drvHash = driverCacheHash(ctx);
                File mesaDir = new File(new File(ctx.getCacheDir(), "mesa_shader_cache"), drvHash);
                File xdgDir  = new File(new File(ctx.getCacheDir(), "xdg_cache"), drvHash);
                mesaDir.mkdirs();
                xdgDir.mkdirs();
                Os.setenv("MESA_SHADER_CACHE_DISABLE", "false", true);
                Os.setenv("MESA_GLSL_CACHE_DISABLE", "false", true);
                Os.setenv("MESA_SHADER_CACHE_MAX_SIZE", "512M", true);
                Os.setenv("MESA_SHADER_CACHE_DIR", mesaDir.getAbsolutePath(), true);
                Os.setenv("XDG_CACHE_HOME", xdgDir.getAbsolutePath(), true);
            }
            Os.setenv("FF13_MODS_DIR", modsDir().getAbsolutePath(), true);
            Os.setenv("FF13_TEXTURE_DIR", textureDir().getAbsolutePath(), true);
            if (BuildConfig.PGO_RECORDER) {
                Os.setenv("FF13_PGO_DIR", pgoDir().getAbsolutePath(), true);
            }

            String dll = resolveLsfgDll(ctx);
            Os.setenv("FF13_LSFG_MULT", String.valueOf(lsfgMultiplier()), true);
            Os.setenv("FF13_LSFG_FLOW", String.valueOf(lsfgFlowScale()), true);
            Os.setenv("FF13_LSFG_MAX_H", String.valueOf(lsfgMaxHeight()), true);
            Os.setenv("FF13_LSFG_PERF", lsfgPerfMode() ? "1" : "0", true);
            Os.setenv("FF13_LSFG_BYPASS_FMV", lsfgBypassFmv() ? "1" : "0", true);
            Os.setenv("FF13_LSFG_DLL", dll, true);
        } catch (Exception e) {
            Log.w(TAG, "Failed to apply process env vars: " + e.getMessage());
        }
    }

    /** Returns configured Lossless.dll path or auto-discovered private/external copy if present. */
    public String resolveLsfgDll(Context ctx) {
        String p = lsfgDllPath();
        if (!p.isEmpty() && new File(p).isFile()) return p;
        File priv = new File(new File(ctx.getFilesDir(), "lsfg"), "Lossless.dll");
        if (priv.isFile()) return priv.getAbsolutePath();
        File inGame = new File(gameDir(), "Lossless.dll");
        if (inGame.isFile()) return inGame.getAbsolutePath();
        File inDl = new File("/sdcard/Download/Lossless.dll");
        if (inDl.isFile()) return inDl.getAbsolutePath();
        return "";
    }

    public static String saveDir(Context ctx) {
        if (ctx != null) {
            AppSettings s = new AppSettings(ctx);
            return s.savesDir(ctx).getAbsolutePath();
        }
        return DEFAULT_GAME_DIR + "/Saves";
    }

    public static boolean deleteRecursively(File f) {
        if (f == null || !f.exists()) return true;
        if (f.isDirectory()) {
            File[] children = f.listFiles();
            if (children != null) {
                for (File c : children) deleteRecursively(c);
            }
        }
        return f.delete();
    }
}
