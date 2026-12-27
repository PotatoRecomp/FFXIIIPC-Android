package com.shiinobu.ff13;

import android.content.Context;
import android.content.SharedPreferences;
import android.system.Os;
import android.util.Log;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Properties;
import java.util.Set;

/**
 * Persistent player settings shared between LauncherActivity and FF13Activity.
 * Uses pure Android Framework SharedPreferences (no AndroidX dependencies).
 */
public final class AppSettings {
    private static final String TAG = "FF13Settings";
    private static final String PREFS = "ff13_recomp_prefs";
    public static final String HOME_FOLDER = !BuildConfig.BETA_TRACK.isEmpty()
        ? ("FF13-Recomp-" + BuildConfig.BETA_TRACK)
        : (BuildConfig.BETA ? "FF13-Recomp-Beta" : "FFXIIIPC");
    public static final String DEFAULT_GAME_DIR = "/sdcard/" + HOME_FOLDER;

    /** Verified CLEAN unpacked Steam PC hashes (matching runtime/loader/rt.h & bink2_iat.h). */
    public static final String CLEAN_EXE_SHA256   = "0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75";
    public static final String STEAMSTUB_SHA256   = "956E36529798B25D6FA515237D32478CFDA4D17233AB5CFC5B1BED715C32FF57";
    public static final String CLEAN_BINK2_SHA256 = "6FCA2816B77584A5CFC96F567C0B808890CDEB85CBB390810CE26FA7CB531E66";

    private static volatile boolean readmeWritten = false;

    public static final int ASPECT_16_9_FIT = 0;
    public static final int ASPECT_FILL     = 1;
    public static final int ASPECT_HOR_PLUS = 2; // wider picture on screens wider than 16:9, needs a restart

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
        { 1280, 720 },
        { 1920, 1080 },
    };
    public static final String[] RES_LABELS = new String[] {
        "424x240 (240p - Max Raw FPS)",
        "640x360 (360p - Ultra Fast)",
        "854x480 (480p - Fast)",
        "960x540 (540p - Balanced)",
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
        "A \u00B7 Confirm", "B \u00B7 Cancel", "X \u00B7 Map/Gestalt", "Y \u00B7 Menu/Exec",
        "LB \u00B7 Paradigm", "RB \u00B7 Intel/Libra", "SKIP \u00B7 Navi/Skip", "PAUSE \u00B7 Start",
        "D-Pad Up", "D-Pad Down", "D-Pad Left", "D-Pad Right",
        "LT \u00B7 Zoom/Prev", "RT \u00B7 Cam/Next", "L3 \u00B7 Walk", "R3 \u00B7 Center Cam"
    };
    public static final int[] DEFAULT_DIK = new int[] {
        0x1C, 0x0E, 0x2D, 0x12,
        0x0F, 0x2E, 0x02, 0x0B,
        0xC8, 0xD0, 0xCB, 0xCD,
        0x10, 0x13, 0x2A, 0x39
    };

    /**
     * Atomic cross-process file-backed key-value store (replaces broken MODE_MULTI_PROCESS
     * SharedPreferences on Android 6-16). Both LauncherActivity (main) and FF13Activity (:game)
     * read and write the exact same file with automatic reload-on-change and atomic rename.
     */
    private static final class CrossProcessStore {
        private final File file;
        private final Properties props = new Properties();
        private long lastMtime = -1L;
        private long lastLen = -1L;

        CrossProcessStore(Context ctx) {
            Context appCtx = ctx.getApplicationContext();
            File dir = appCtx.getFilesDir();
            if (dir != null && !dir.exists()) dir.mkdirs();
            this.file = new File(dir, "ff13_settings.properties");
            synchronized (this) {
                if (!file.isFile() || file.length() == 0L) {
                    migrateFromLegacyPrefs(appCtx);
                } else {
                    loadFromDiskLocked();
                }
            }
        }

        @SuppressWarnings("deprecation")
        private void migrateFromLegacyPrefs(Context appCtx) {
            try {
                SharedPreferences legacy = appCtx.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
                Map<String, ?> all = legacy.getAll();
                if (all != null) {
                    for (Map.Entry<String, ?> e : all.entrySet()) {
                        if (e.getKey() != null && e.getValue() != null) {
                            props.setProperty(e.getKey(), String.valueOf(e.getValue()));
                        }
                    }
                }
            } catch (Exception ex) {
                Log.w(TAG, "Legacy SharedPreferences migration warning: " + ex.getMessage());
            }
            saveToDiskLocked();
        }

        private void loadFromDiskLocked() {
            if (!file.isFile()) return;
            Properties fresh = new Properties();
            try (FileInputStream fis = new FileInputStream(file)) {
                fresh.load(fis);
                props.clear();
                props.putAll(fresh);
                lastMtime = file.lastModified();
                lastLen = file.length();
            } catch (Exception ex) {
                Log.w(TAG, "Failed to read settings file: " + ex.getMessage());
            }
        }

        synchronized void reloadIfChanged() {
            if (!file.isFile()) return;
            long m = file.lastModified();
            long l = file.length();
            if (m != lastMtime || l != lastLen) {
                loadFromDiskLocked();
            }
        }

        private void saveToDiskLocked() {
            File tmp = new File(file.getParentFile(), "ff13_settings.properties.tmp." + android.os.Process.myPid());
            try (FileOutputStream fos = new FileOutputStream(tmp, false)) {
                props.store(fos, "ff13-recomp unified cross-process settings");
                fos.flush();
                try { fos.getFD().sync(); } catch (Exception ignored) {}
            } catch (Exception ex) {
                Log.w(TAG, "Failed to write settings temp file: " + ex.getMessage());
                tmp.delete();
                return;
            }
            if (!tmp.renameTo(file)) {
                try (FileInputStream fin = new FileInputStream(tmp);
                     FileOutputStream fout = new FileOutputStream(file, false)) {
                    byte[] buf = new byte[16384];
                    int n;
                    while ((n = fin.read(buf)) > 0) fout.write(buf, 0, n);
                    fout.flush();
                } catch (Exception ex) {
                    Log.w(TAG, "Fallback settings write failed: " + ex.getMessage());
                }
                tmp.delete();
            }
            lastMtime = file.lastModified();
            lastLen = file.length();
        }

        synchronized boolean contains(String key) {
            reloadIfChanged();
            return props.containsKey(key);
        }

        synchronized String getString(String key, String defVal) {
            reloadIfChanged();
            String v = props.getProperty(key);
            return v != null ? v : defVal;
        }

        synchronized int getInt(String key, int defVal) {
            reloadIfChanged();
            String v = props.getProperty(key);
            if (v == null) return defVal;
            try { return Integer.parseInt(v.trim()); } catch (Exception e) { return defVal; }
        }

        synchronized boolean getBoolean(String key, boolean defVal) {
            reloadIfChanged();
            String v = props.getProperty(key);
            if (v == null) return defVal;
            String s = v.trim();
            if ("true".equalsIgnoreCase(s) || "1".equals(s)) return true;
            if ("false".equalsIgnoreCase(s) || "0".equals(s)) return false;
            return defVal;
        }

        synchronized float getFloat(String key, float defVal) {
            reloadIfChanged();
            String v = props.getProperty(key);
            if (v == null) return defVal;
            try { return Float.parseFloat(v.trim()); } catch (Exception e) { return defVal; }
        }

        Editor edit() { return new Editor(); }

        final class Editor {
            private boolean clearAll = false;
            private final Map<String, String> puts = new LinkedHashMap<>();
            private final Set<String> removes = new HashSet<>();

            Editor clear() { clearAll = true; puts.clear(); removes.clear(); return this; }
            Editor putString(String k, String v) {
                if (v == null) { removes.add(k); puts.remove(k); }
                else { puts.put(k, v); removes.remove(k); }
                return this;
            }
            Editor putInt(String k, int v)         { puts.put(k, String.valueOf(v)); removes.remove(k); return this; }
            Editor putBoolean(String k, boolean v) { puts.put(k, v ? "true" : "false"); removes.remove(k); return this; }
            Editor putFloat(String k, float v)     { puts.put(k, String.valueOf(v)); removes.remove(k); return this; }
            Editor remove(String k)                { removes.add(k); puts.remove(k); return this; }

            boolean commit() {
                synchronized (CrossProcessStore.this) {
                    reloadIfChanged();
                    if (clearAll) props.clear();
                    for (String rk : removes) props.remove(rk);
                    for (Map.Entry<String, String> e : puts.entrySet()) {
                        props.setProperty(e.getKey(), e.getValue());
                    }
                    saveToDiskLocked();
                    return true;
                }
            }
        }
    }

    private final CrossProcessStore prefs;

    private static final int PREFS_SCHEMA_VERSION = 7;

    public AppSettings(Context ctx) {
        prefs = new CrossProcessStore(ctx);
        int ver = prefs.getInt("prefs_schema_version", 1);
        if (ver < PREFS_SCHEMA_VERSION) {
            CrossProcessStore.Editor ed = prefs.edit().putInt("prefs_schema_version", PREFS_SCHEMA_VERSION);
            if (ver < 2) {
                ed.putBoolean("dxvk_tbdr_opt", true)
                  .putBoolean("dxvk_async", true);
            }
            if (ver < 4) {
                ed.putInt("dxvk_max_latency", 2)
                  .putBoolean("dxvk_lenient_clear", true)
                  .putBoolean("dxvk_float_emu", false);
            }
            // 576p was removed in Beta 26.
            if (ver < 7 && resWidth() == 1024 && resHeight() == 576) {
                ed.putInt("res_width", 960).putInt("res_height", 540);
            }
            ed.commit();
            if (ver < 5) {
                migrateAutoDxvkConfToV5();
            }
        }
        Lang.apply(uiLanguage());
    }

    /** "en", "id", or empty while the user has not chosen one (follows the device language). */
    public String uiLanguage() { return prefs.getString("ui_language", ""); }
    public void setUiLanguage(String language) {
        prefs.edit().putString("ui_language", language).commit();
        Lang.apply(language);
    }

    /** Apply hardware-detected optimal settings automatically once on fresh install. */
    public boolean applyAutoProfileIfFirstRun(Context ctx) {
        if (ctx == null) return false;
        if (prefs.getInt("auto_profile_ver", 0) >= 1) return false;
        DeviceProfile prof = DeviceProfile.detect(ctx);
        prof.applyOptimal(ctx, this, false);
        return true;
    }

    /**
     * Re-tunes once after the app was updated, for users who never tap Auto-Optimize. A different
     * detected profile gets the full Auto-Optimize; the same profile only gets its technical settings,
     * so resolution, FSR, effects, FPS cap, LSFG, GPU driver and GPL stay as the user left them.
     * Needs storage access (Config/dxvk.conf). Returns a log line, or null when nothing was due.
     */
    public String autoTuneAfterUpdate(Context ctx) {
        if (ctx == null || prefs.getInt("auto_profile_ver", 0) < 1) return null;
        int from = prefs.getInt("auto_profile_build", 0);
        if (from == BuildConfig.VERSION_CODE || !configDir().canWrite()) return null;
        DeviceProfile prof = DeviceProfile.detect(ctx);
        // A failed GPU probe classifies as generic: keep the current settings and retry on the next start.
        if (prof.gpuRenderer.isEmpty()) return null;
        String oldCode = appliedAutoProfileCode();
        String result;
        if (!prof.profileCode.equals(oldCode)) {
            prof.applyOptimal(ctx, this, false);
            result = "full profile (was " + (oldCode.isEmpty() ? "none" : oldCode) + ")";
        } else {
            String changes = prof.applyTechnical(this);
            markAutoProfileApplied(prof.profileCode);
            result = changes.isEmpty() ? "already optimal" : changes;
        }
        return "build " + from + " -> " + BuildConfig.VERSION_CODE + " | " + prof.profileCode
            + " (" + prof.gpuRenderer + ") | " + result;
    }

    public void markAutoProfileApplied(String code) {
        CrossProcessStore.Editor e = prefs.edit()
            .putInt("auto_profile_ver", 1)
            .putString("auto_profile_code", code == null ? "" : code);
        // Without storage access Config/dxvk.conf was not written: leave it due for autoTuneAfterUpdate().
        if (configDir().canWrite()) e.putInt("auto_profile_build", BuildConfig.VERSION_CODE);
        e.commit();
    }

    public String appliedAutoProfileCode() {
        return prefs.getString("auto_profile_code", "");
    }

    /** Rewrite Config/dxvk.conf cleanly from current UI/auto-profile settings (when no override file exists). */
    public void rewriteAutoDxvkConfNow() {
        File cfgDir = configDir();
        if (new File(cfgDir, "dxvk_override.conf").isFile()) return;
        cfgDir.mkdirs();
        writeAutoDxvkConf(new File(cfgDir, "dxvk.conf"));
    }

    /** Force-check disk for changes written by another process (:game / :precompile / Launcher). */
    public void reloadIfChanged() {
        prefs.reloadIfChanged();
        Lang.apply(uiLanguage());
    }

    // ---- Paths (Unified Opsi A workspace under <gameDir>, default /sdcard/FFXIIIPC) ----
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
     * containing a nested FFXIIIPC/ff13 subfolder automatically resolves to the workspace root.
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
            String[] commonChildren = new String[] { "FFXIIIPC", "FF13-Recomp", "ff13", "FF13", "FF13_CLEAN_Base_Lite" };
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

    /** App version whose "use the normal APK" advice was already closed (ARMv8.0 APK on a newer CPU). */
    public String normalApkHintVersion() { return prefs.getString("normal_apk_hint_version", ""); }
    public void setNormalApkHintVersion(String version) {
        prefs.edit().putString("normal_apk_hint_version", version).commit();
    }

    /** When the game last restarted itself after the GPU driver failed (wall clock, 0 = never). */
    public long gpuLostRestartAt() {
        try { return Long.parseLong(prefs.getString("gpu_lost_restart_at", "0")); } catch (NumberFormatException e) { return 0L; }
    }
    public void setGpuLostRestartAt(long time) {
        prefs.edit().putString("gpu_lost_restart_at", Long.toString(time)).commit();
    }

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
        new File(mods, "Exe").mkdirs();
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

    /**
     * Seed or losslessly merge GPU-agnostic DXVK v10 state cache from APK assets into
     * Cache/Dxvk/app_process64.dxvk-cache without losing user-discovered pipelines.
     * Also deduplicates existing entries and writes a fast marker so subsequent boots are O(1).
     */
    /**
     * Form of the entries, see ff13_pipeline_form.h. Until Beta 28 they depended on the phone, so a file with another
     * tag is replaced instead of merged. Nothing is compiled twice: the driver keeps its own VkPipelineCache.
     */
    private static final String SEED_FORM = "form2:";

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

            String seedTag = SEED_FORM + seed.length + ":" + fnv1aBytesHex(seed);
            File marker = new File(dxvkDir, ".seed_merged_tag");
            if (dst.isFile() && dst.length() >= 12 && seedTag.equals(readFirstLine(marker))) {
                return;
            }

            byte[] outBytes = null;
            String oldTag = readFirstLine(marker);
            if (!dst.isFile() || dst.length() < 12 || oldTag == null || !oldTag.startsWith(SEED_FORM)) {
                outBytes = seed;
            } else {
                byte[] existing = readFileBytesBounded(dst, 32 * 1024 * 1024);
                if (existing == null || existing.length < 12 || !isDxvkV10Cache(existing)) {
                    outBytes = seed;
                } else if (isDxvkV10Cache(seed)) {
                    java.util.LinkedHashMap<String, byte[]> merged = new java.util.LinkedHashMap<>();
                    int existingRaw = parseDxvkV10Entries(existing, merged);
                    int existingUnique = merged.size();
                    parseDxvkV10Entries(seed, merged);
                    if (merged.size() > existingUnique || existingRaw > existingUnique) {
                        java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream(
                            Math.max(existing.length, seed.length));
                        out.write(seed, 0, 12); // DXVK v10 header (magic="DXVK", ver=10, entrySize=0)
                        for (byte[] rec : merged.values()) {
                            out.write(rec);
                        }
                        outBytes = out.toByteArray();
                        Log.i(TAG, "Merged DXVK seed cache: existing=" + existingRaw
                            + " (uniq=" + existingUnique + ") -> merged=" + merged.size()
                            + " (" + outBytes.length + " B)");
                    }
                }
            }

            if (outBytes != null) {
                File tmpFile = new File(dxvkDir, "app_process64.dxvk-cache.tmp");
                try (java.io.FileOutputStream fos = new java.io.FileOutputStream(tmpFile)) {
                    fos.write(outBytes);
                    fos.flush();
                }
                if (!tmpFile.renameTo(dst)) {
                    try (java.io.FileOutputStream fos = new java.io.FileOutputStream(dst)) {
                        fos.write(outBytes);
                        fos.flush();
                    }
                    tmpFile.delete();
                }
            }
            try (java.io.FileOutputStream mf = new java.io.FileOutputStream(marker, false)) {
                mf.write((seedTag + "\n").getBytes(java.nio.charset.StandardCharsets.UTF_8));
            }
        } catch (Exception ignored) {
            // Optional asset; DXVK will still build its own cache cleanly.
        }
    }

    private static boolean isDxvkV10Cache(byte[] data) {
        if (data == null || data.length < 12) return false;
        if (data[0] != 'D' || data[1] != 'X' || data[2] != 'V' || data[3] != 'K') return false;
        int ver = (data[4] & 0xFF) | ((data[5] & 0xFF) << 8) | ((data[6] & 0xFF) << 16) | ((data[7] & 0xFF) << 24);
        int esz = (data[8] & 0xFF) | ((data[9] & 0xFF) << 8) | ((data[10] & 0xFF) << 16) | ((data[11] & 0xFF) << 24);
        return ver == 10 && esz == 0;
    }

    private static int parseDxvkV10Entries(byte[] data, java.util.LinkedHashMap<String, byte[]> out) {
        int off = 12;
        int count = 0;
        final char[] hex = "0123456789abcdef".toCharArray();
        char[] keyChars = new char[42];
        while (off + 24 <= data.length) {
            int packed = (data[off] & 0xFF)
                | ((data[off + 1] & 0xFF) << 8)
                | ((data[off + 2] & 0xFF) << 16)
                | ((data[off + 3] & 0xFF) << 24);
            int stageMask = packed & 0xFF;
            int esize = packed >>> 8;
            if (esize <= 0 || off + 24 + esize > data.length) break;
            keyChars[0] = hex[(stageMask >>> 4) & 0xF];
            keyChars[1] = hex[stageMask & 0xF];
            for (int i = 0; i < 20; i++) {
                int b = data[off + 4 + i] & 0xFF;
                keyChars[2 + i * 2] = hex[(b >>> 4) & 0xF];
                keyChars[3 + i * 2] = hex[b & 0xF];
            }
            String key = new String(keyChars);
            if (!out.containsKey(key)) {
                byte[] rec = new byte[24 + esize];
                System.arraycopy(data, off, rec, 0, rec.length);
                out.put(key, rec);
            }
            off += 24 + esize;
            count++;
        }
        return count;
    }

    private static byte[] readFileBytesBounded(File f, int maxBytes) {
        if (f == null || !f.isFile() || f.length() <= 0 || f.length() > maxBytes) return null;
        try (java.io.FileInputStream in = new java.io.FileInputStream(f)) {
            int len = (int) f.length();
            byte[] buf = new byte[len];
            int pos = 0;
            while (pos < len) {
                int r = in.read(buf, pos, len - pos);
                if (r <= 0) break;
                pos += r;
            }
            if (pos != len) {
                byte[] trimmed = new byte[pos];
                System.arraycopy(buf, 0, trimmed, 0, pos);
                return trimmed;
            }
            return buf;
        } catch (Exception e) {
            return null;
        }
    }

    private static String fnv1aBytesHex(byte[] data) {
        int h = (int) 2166136261L;
        for (byte b : data) {
            h ^= (b & 0xFF);
            h *= 16777619;
        }
        return String.format(java.util.Locale.ROOT, "%08x", h);
    }

    private static void writeReadmeIfChanged(File dst) {
        String text =
            HOME_FOLDER + ": what each folder is for\n"
            + "\n"
            + "White_Data/  CLEAN Steam PC game assets (extract Base Lite + optional Movie Pack here).\n"
            + "Saves/       Save game data (SquareEnix/FinalFantasyXIII/save/*.dat). Safe across APK reinstalls.\n"
            + "Saves_Backup/  Zip backups made by the launcher (Save Games).\n"
            + "Cache/       DXVK Vulkan shader cache (Dxvk/) and LSFG SPIR-V cache (Lsfg_Spv/). Safe to delete.\n"
            + "Config/      Auto-generated dxvk.conf and optional manual dxvk_override.conf.\n"
            + "Logs/        Unified newest-first ff13.log (Launcher, crashes, and native trace) for bug reports.\n"
            + "Mods/        Mods. One folder per mod with the changed files inside; trainers go to Mods/Exe. Switch them on in Settings.\n"
            + "Texture/     Reserved folder for future texture overrides.\n"
            + "\n"
            + "--- Bahasa Indonesia ---\n"
            + "\n"
            + "White_Data/  Aset game PC Steam versi CLEAN (ekstrak Base Lite + opsional Movie Pack di sini).\n"
            + "Saves/       Data save game. Aman tidak terhapus saat uninstall/install ulang APK.\n"
            + "Saves_Backup/  Cadangan save berupa zip, dibuat dari launcher (Save Game).\n"
            + "Cache/       Cache shader DXVK (Dxvk/) dan SPIR-V LSFG (Lsfg_Spv/). Aman dihapus kapan saja.\n"
            + "Config/      dxvk.conf otomatis dari Settings UI dan opsional dxvk_override.conf.\n"
            + "Logs/        Log terpadu ff13.log (terbaru di paling atas) untuk lapor bug / crash.\n"
            + "Mods/        Mod. Satu folder per mod berisi file yang diubah; trainer masuk ke Mods/Exe. Nyalakan dari Setelan.\n"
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
        return 4; // 720p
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

    // 0=Off, 1=On (legacy Half-Rate value 2 migrates cleanly to 1=On to avoid shadow flicker)
    public int gfxShadowsMode() {
        if (prefs.contains("gfx_shadows_mode")) {
            return prefs.getInt("gfx_shadows_mode", 1) != 0 ? 1 : 0;
        }
        return prefs.getBoolean("gfx_shadows", true) ? 1 : 0;
    }
    public void setGfxShadowsMode(int m) {
        int c = (m != 0) ? 1 : 0;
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

    // 0=Full (off), 1=High, 2=Medium, 3=Low, 4=Ultra Low (octree distance+screen-size cull)
    public int gfxDrawDistance()          { return prefs.getInt("gfx_draw_dist", 0); }
    public void setGfxDrawDistance(int m) { prefs.edit().putInt("gfx_draw_dist", Math.max(0, Math.min(4, m))).commit(); }

    public int audioPerfMode()          { return prefs.getInt("audio_perf_mode", 0); }
    public void setAudioPerfMode(int m) { prefs.edit().putInt("audio_perf_mode", Math.max(0, Math.min(2, m))).commit(); }

    /** Returns active effects preset index: 0=Default, 1=Balanced, 2=Performance, 3=Ultra Raw, -1=Custom. */
    public int activeGfxPreset() {
        int sh = gfxShadowsMode();
        boolean bl = gfxBloom(), df = gfxDof(), br = gfxBlur(), vl = gfxVolLight();
        boolean pf = gfxPostFx(), pa = gfxParticles(), fg = gfxFog();
        int lt = gfxLightingMode(), tf = gfxTexFilter(), ld = gfxMipLodBias(), dd = gfxDrawDistance();
        if (sh == 1 && bl && df && br && vl && pf && lt == 0 && pa && fg && tf == 0 && ld == 0 && dd == 0) {
            return 0;
        }
        if (sh == 1 && bl && !df && !br && !vl && pf && lt == 0 && pa && fg && tf == 1 && ld == 0 && dd == 1) {
            return 1;
        }
        if (sh == 0 && !bl && !df && !br && !vl && pf && lt == 1 && pa && fg && tf == 1 && ld == 1 && dd == 1) {
            return 2;
        }
        if (sh == 0 && !bl && !df && !br && !vl && !pf && lt == 2 && !pa && !fg && tf == 2 && ld == 2 && dd == 4) {
            return 3;
        }
        return -1;
    }

    private static final String[] GFX_PRESET_NAMES = { "Default", "Balanced", "Performance", "Ultra Raw" };

    public String activeGfxPresetName() {
        int p = activeGfxPreset();
        if (p == 0) return "Default";
        if (p == 1) return "Balanced";
        if (p == 2) return "Performance";
        if (p == 3) return "UltraRaw";
        return "Custom";
    }

    /** Snapshot of all restart-only settings captured when :game launches. */
    public static final class RestartSnapshot {
        public final int resW, resH, msaa, shadowRes, maxLat, compilerThreads, asyncMode, warmWorkers,
            bufPolicy, csBigPin, uiRange, frameSkip;
        public final String gpuDriverId;
        public final boolean horPlus, gpl, async, tbdr, fp16, vsync, lenientClear, floatEmu, adpf;

        RestartSnapshot(AppSettings s) {
            this.resW = s.resWidth();
            this.resH = s.resHeight();
            this.horPlus = s.aspectMode() == ASPECT_HOR_PLUS;
            this.msaa = s.msaaSamples();
            this.shadowRes = s.shadowRes();
            this.gpuDriverId = s.gpuDriverId();
            this.gpl = s.dxvkGpl();
            this.async = s.dxvkAsync();
            this.tbdr = s.dxvkTbdrOpt();
            this.fp16 = s.dxvkFp16();
            this.vsync = s.dxvkVsync();
            this.lenientClear = s.dxvkLenientClear();
            this.floatEmu = s.dxvkFloatEmu();
            this.maxLat = s.dxvkMaxLatency();
            this.compilerThreads = s.dxvkCompilerThreads();
            this.asyncMode = s.dxvkAsyncModeOverride();
            this.warmWorkers = s.scWarmWorkersOverride();
            this.bufPolicy = s.bufferLockPolicyOverride();
            this.uiRange = s.uiRangeUploadOverride();
            this.csBigPin = s.csBigCorePinOverride();
            this.adpf = s.adpfEnabled();
            this.frameSkip = s.frameSkip();
        }
    }

    public RestartSnapshot captureRestartSnapshot() {
        reloadIfChanged();
        return new RestartSnapshot(this);
    }

    /** List human-readable names of restart-only settings that differ from the active game session. */
    public List<String> changedRestartLabels(RestartSnapshot base) {
        List<String> out = new ArrayList<>();
        if (base == null) return out;
        reloadIfChanged();
        if (resWidth() != base.resW || resHeight() != base.resH) out.add("Resolution");
        if ((aspectMode() == ASPECT_HOR_PLUS) != base.horPlus) out.add("Widescreen Hor+");
        if (msaaSamples() != base.msaa) out.add("MSAA");
        if (shadowRes() != base.shadowRes) out.add("Shadow Map Size");
        if (!gpuDriverId().equals(base.gpuDriverId)) out.add("GPU Driver");
        if (dxvkGpl() != base.gpl) out.add("Vulkan GPL");
        if (dxvkAsync() != base.async) out.add("DXVK Async");
        if (dxvkTbdrOpt() != base.tbdr) out.add("DXVK TBDR");
        if (dxvkFp16() != base.fp16) out.add("FP16 Shaders");
        if (dxvkVsync() != base.vsync) out.add("VSync");
        if (dxvkLenientClear() != base.lenientClear) out.add("Lenient Clear");
        if (dxvkFloatEmu() != base.floatEmu) out.add("Float Emulation");
        if (dxvkMaxLatency() != base.maxLat) out.add("Max Frame Latency");
        if (dxvkCompilerThreads() != base.compilerThreads) out.add("Compiler Threads");
        if (dxvkAsyncModeOverride() != base.asyncMode) out.add("Async Mode");
        if (scWarmWorkersOverride() != base.warmWorkers) out.add("Gameplay Shader Workers");
        if (bufferLockPolicyOverride() != base.bufPolicy) out.add("Buffer Lock Policy");
        if (uiRangeUploadOverride() != base.uiRange) out.add("HUD Buffer Upload");
        if (csBigCorePinOverride() != base.csBigPin) out.add("Render Thread Big-Core Pin");
        if (adpfEnabled() != base.adpf) out.add("ADPF");
        if (frameSkip() != base.frameSkip) out.add("Frameskip");
        return out;
    }

    /** 1-click LIVE effects presets (strictly scoped to the 12 Effects tab toggles; never alters LSFG/FSR/Audio/DXVK/MSAA/ShadowMap):
     *  0=Default Visual, 1=Balanced, 2=Performance, 3=Ultra Raw FPS. */
    public void applyGfxPreset(int preset) {
        CrossProcessStore.Editor e = prefs.edit();
        if (preset == 0) {
            e.putInt("gfx_shadows_mode", 1)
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
             .putInt("gfx_draw_dist", 0);
        } else if (preset == 1) {
            e.putInt("gfx_shadows_mode", 1)
             .putBoolean("gfx_shadows", true)
             .putBoolean("gfx_bloom", true)
             .putBoolean("gfx_dof", false)
             .putBoolean("gfx_blur", false)
             .putBoolean("gfx_vol_light", false)
             .putBoolean("gfx_postfx", true)
             .putInt("gfx_lighting", 0)
             .putBoolean("gfx_particles", true)
             .putBoolean("gfx_fog", true)
             .putInt("gfx_tex_filter", 1)
             .putInt("gfx_mip_lod", 0)
             .putInt("gfx_draw_dist", 1);
        } else if (preset == 2) {
            e.putInt("gfx_shadows_mode", 0)
             .putBoolean("gfx_shadows", false)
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
             .putInt("gfx_draw_dist", 1);
        } else {
            e.putInt("gfx_shadows_mode", 0)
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
             .putInt("gfx_draw_dist", 4);
        }
        e.commit();
    }

    /**
     * The four presets of the launcher {width, height, shadow map, effects preset, FPS cap}. MSAA, FSR, LSFG, driver,
     * audio and the technical settings stay as they are.
     */
    private static final int[][] DEVICE_TIERS = new int[][] {
        {  640, 360,  256, 2, 30 }, // Lite: the coolest phone
        {  854, 480,  256, 2,  0 }, // Fast: the highest FPS
        {  960, 540,  512, 1, 30 }, // Medium: the same as the automatic profile of a mid-range phone
        { 1280, 720, 1024, 0,  0 }, // High: the best picture
    };

    public void applyDevicePreset(int tier) {
        int[] t = DEVICE_TIERS[tier];
        setResolution(t[0], t[1]);
        setShadowRes(t[2]);
        applyGfxPreset(t[3]);
        setFpsCap(t[4]);
    }

    /** Index of the active quality tier, or -1 when the settings match none. */
    public int activeDevicePreset() {
        for (int i = 0; i < DEVICE_TIERS.length; i++) {
            int[] t = DEVICE_TIERS[i];
            if (resWidth() == t[0] && resHeight() == t[1] && shadowRes() == t[2] && activeGfxPreset() == t[3]
                && fpsCap() == t[4]) return i;
        }
        return -1;
    }

    /** "480p \u00B7 No FPS cap", in the UI language. */
    static String devicePresetLabel(int tier) {
        return DEVICE_TIERS[tier][1] + "p \u00B7 " + fpsCapLabel(DEVICE_TIERS[tier][4]);
    }

    static String fpsCapLabel(int cap) { return cap > 0 ? cap + " FPS" : Lang.t("No FPS cap"); }

    /** "540p \u00B7 Balanced \u00B7 30 FPS", in the UI language. */
    static String qualityLine(int height, int gfxPreset, int cap) {
        return height + "p \u00B7 " + Lang.t(gfxPreset < 0 ? "Own effects" : GFX_PRESET_NAMES[gfxPreset]) + " \u00B7 " + fpsCapLabel(cap);
    }

    /** What is set now. */
    String qualitySummary() { return qualityLine(resHeight(), activeGfxPreset(), fpsCap()); }

    public int aspectMode() { return prefs.getInt("aspect_mode", ASPECT_16_9_FIT); }
    public void setAspectMode(int m) { prefs.edit().putInt("aspect_mode", m).commit(); }

    public int fpsCap() { return prefs.getInt("fps_cap", 0); }
    public void setFpsCap(int cap) { prefs.edit().putInt("fps_cap", cap).commit(); }
    /** Frameskip (experimental): 0 off, 1 or 2 pictures left out after each one, 3 automatic. See runtime/loader/frame_skip.h. */
    public static final int FRAME_SKIP_AUTO = 3;
    public int frameSkip() { return Math.max(0, Math.min(FRAME_SKIP_AUTO, prefs.getInt("frame_skip", 0))); }
    public void setFrameSkip(int mode) { prefs.edit().putInt("frame_skip", mode).commit(); }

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
    public int dxvkMaxLatency() { return prefs.getInt("dxvk_max_latency", 2); }
    public void setDxvkMaxLatency(int v) {
        int clamped = Math.max(1, Math.min(4, v));
        prefs.edit().putInt("dxvk_max_latency", clamped).commit();
        patchDxvkConfKey("d3d9.maxFrameLatency", String.valueOf(clamped));
    }

    public boolean dxvkVsync() { return prefs.getBoolean("dxvk_vsync", false); }
    public void setDxvkVsync(boolean v) {
        prefs.edit().putBoolean("dxvk_vsync", v).commit();
        patchDxvkConfKey("d3d9.presentInterval", v ? "1" : "0");
    }

    public int dxvkCompilerThreads() { return prefs.getInt("dxvk_compiler_threads", 4); }
    public void setDxvkCompilerThreads(int v) {
        int clamped = Math.max(1, Math.min(8, v));
        prefs.edit().putInt("dxvk_compiler_threads", clamped).commit();
        patchDxvkConfKey("dxvk.numCompilerThreads", String.valueOf(clamped));
    }

    public boolean dxvkLenientClear() { return prefs.getBoolean("dxvk_lenient_clear", true); }
    public void setDxvkLenientClear(boolean v) {
        prefs.edit().putBoolean("dxvk_lenient_clear", v).commit();
        patchDxvkConfKey("d3d9.lenientClear", v ? "True" : "False");
    }

    public boolean dxvkFloatEmu() { return prefs.getBoolean("dxvk_float_emu", false); }
    public void setDxvkFloatEmu(boolean v) {
        prefs.edit().putBoolean("dxvk_float_emu", v).commit();
        patchDxvkConfKey("d3d9.floatEmulation", v ? "True" : "False");
    }

    public boolean dxvkTbdrOpt() { return prefs.getBoolean("dxvk_tbdr_opt", true); }
    public void setDxvkTbdrOpt(boolean v) { prefs.edit().putBoolean("dxvk_tbdr_opt", v).commit(); }

    public boolean dxvkAsync() { return prefs.getBoolean("dxvk_async", true); }
    public void setDxvkAsync(boolean v) { prefs.edit().putBoolean("dxvk_async", v).commit(); }

    public boolean dxvkGpl() { return prefs.getBoolean("dxvk_gpl", true); }
    public void setDxvkGpl(boolean v) { prefs.edit().putBoolean("dxvk_gpl", v).commit(); }

    public boolean dxvkFp16() { return prefs.getBoolean("dxvk_fp16", false); }
    public void setDxvkFp16(boolean v) { prefs.edit().putBoolean("dxvk_fp16", v).commit(); }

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

    public File vkPipelineCacheFile(Context ctx) {
        return new File(dxvkCacheDir(), "vk_pipeline_cache_" + driverCacheHash(ctx) + ".bin");
    }

    private String buildLegacyAutoDxvkConf() {
        return
            "d3d9.maxFrameLatency = " + dxvkMaxLatency() + "\n" +
            "d3d9.presentInterval = " + (dxvkVsync() ? 1 : 0) + "\n" +
            "d3d9.lenientClear = " + (dxvkLenientClear() ? "True" : "False") + "\n" +
            "d3d9.strictPow = False\n" +
            "d3d9.floatEmulation = " + (dxvkFloatEmu() ? "True" : "False") + "\n" +
            "dxvk.numCompilerThreads = " + dxvkCompilerThreads() + "\n";
    }

    /**
     * One-time schema upgrade (v1..v4 -> v5): re-sync any auto-generated Config/dxvk.conf so
     * stale keys from Beta 8/9 (e.g. old maxFrameLatency=3 or v3 forceSamplerTypeSpecConstants)
     * never leave dxvk.conf out of sync with SharedPreferences. Manual user edits are untouched.
     */
    private void migrateAutoDxvkConfToV5() {
        File cfgDir = configDir();
        if (new File(cfgDir, "dxvk_override.conf").isFile()) return;
        File cfg = new File(cfgDir, "dxvk.conf");
        String cur = readSmallFileNormalized(cfg);
        if (cur == null || cur.trim().isEmpty()) return;
        if (cur.startsWith("# Auto-generated by FF13 Settings UI") && hasOnlyKnownAutoDxvkKeys(cur)) {
            writeAutoDxvkConf(cfg);
        }
    }

    private static boolean hasOnlyKnownAutoDxvkKeys(String body) {
        if (body == null) return false;
        String[] lines = body.split("\n");
        for (String raw : lines) {
            String line = raw.trim();
            if (line.isEmpty() || line.startsWith("#")) continue;
            int eq = line.indexOf('=');
            if (eq <= 0) return false;
            String k = line.substring(0, eq).trim();
            if (!k.equals("d3d9.maxFrameLatency")
                && !k.equals("d3d9.presentInterval")
                && !k.equals("d3d9.lenientClear")
                && !k.equals("d3d9.strictPow")
                && !k.equals("d3d9.floatEmulation")
                && !k.equals("d3d9.forceSamplerTypeSpecConstants")
                && !k.equals("dxvk.numCompilerThreads")) {
                return false;
            }
        }
        return true;
    }

    private String buildAutoDxvkConf() {
        return
            "# Auto-generated by FF13 Settings UI (manual edits here are preserved across launches).\n" +
            "# For a permanent override immune to Settings UI changes, create Config/dxvk_override.conf.\n" +
            buildLegacyAutoDxvkConf();
    }

    private static String fnv1aHex(String s) {
        int h = (int) 2166136261L;
        byte[] bytes = s.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        for (byte b : bytes) {
            h ^= (b & 0xFF);
            h *= 16777619;
        }
        return String.format(java.util.Locale.ROOT, "%08x", h);
    }

    private static String readSmallFileNormalized(File f) {
        if (f == null || !f.isFile()) return null;
        try (java.io.FileInputStream in = new java.io.FileInputStream(f)) {
            byte[] buf = new byte[16384];
            int total = 0;
            while (total < buf.length) {
                int n = in.read(buf, total, buf.length - total);
                if (n <= 0) break;
                total += n;
            }
            return new String(buf, 0, total, java.nio.charset.StandardCharsets.UTF_8).replace("\r\n", "\n");
        } catch (Exception e) {
            return null;
        }
    }

    private void writeTextFile(File f, String content) {
        try {
            byte[] bytes = content.getBytes(java.nio.charset.StandardCharsets.UTF_8);
            try (java.io.FileOutputStream out = new java.io.FileOutputStream(f, false)) {
                out.write(bytes);
                out.flush();
            }
        } catch (Exception e) {
            Log.w(TAG, "Failed to write " + f.getName() + ": " + e.getMessage());
        }
    }

    private void writeAutoDxvkConf(File cfg) {
        String content = buildAutoDxvkConf();
        writeTextFile(cfg, content);
        prefs.edit().putString("last_auto_dxvk_conf_hash", fnv1aHex(content)).commit();
    }

    /** Patch a single DXVK config key in-place so manual edits to other keys in Config/dxvk.conf are never lost. */
    private void patchDxvkConfKey(String key, String value) {
        File cfgDir = configDir();
        if (new File(cfgDir, "dxvk_override.conf").isFile()) return;
        cfgDir.mkdirs();
        File cfg = new File(cfgDir, "dxvk.conf");
        String cur = readSmallFileNormalized(cfg);
        if (cur == null || cur.trim().isEmpty()) {
            writeAutoDxvkConf(cfg);
            return;
        }
        String[] lines = cur.split("\n", -1);
        StringBuilder sb = new StringBuilder(cur.length() + 64);
        boolean replaced = false;
        for (int i = 0; i < lines.length; i++) {
            String line = lines[i];
            String trim = line.trim();
            if (!replaced && !trim.startsWith("#")) {
                int eq = trim.indexOf('=');
                if (eq > 0 && trim.substring(0, eq).trim().equals(key)) {
                    sb.append(key).append(" = ").append(value);
                    replaced = true;
                } else {
                    sb.append(line);
                }
            } else {
                sb.append(line);
            }
            if (i + 1 < lines.length) sb.append('\n');
        }
        if (!replaced) {
            if (sb.length() > 0 && sb.charAt(sb.length() - 1) != '\n') sb.append('\n');
            sb.append(key).append(" = ").append(value).append('\n');
        }
        writeTextFile(cfg, sb.toString());
    }

    /** True when the user manually edited Config/dxvk.conf (and dxvk_override.conf is not present). */
    public boolean isManualDxvkConfActive() {
        File cfgDir = configDir();
        if (new File(cfgDir, "dxvk_override.conf").isFile()) return false;
        File cfg = new File(cfgDir, "dxvk.conf");
        String cur = readSmallFileNormalized(cfg);
        if (cur == null || cur.trim().isEmpty()) return false;
        return !cur.equals(buildAutoDxvkConf()) && !cur.equals(buildLegacyAutoDxvkConf());
    }

    /** Ensure a DXVK config file exists without ever overwriting an existing Config/dxvk.conf or dxvk_override.conf. */
    public File ensureDxvkConfigFile() {
        File cfgDir = configDir();
        cfgDir.mkdirs();
        File ov = new File(cfgDir, "dxvk_override.conf");
        if (ov.isFile()) return ov;
        File cfg = new File(cfgDir, "dxvk.conf");
        String cur = readSmallFileNormalized(cfg);
        if (cur != null && !cur.trim().isEmpty()) {
            return cfg;
        }
        writeAutoDxvkConf(cfg);
        return cfg;
    }

    /**
     * Short FNV-1a signature of ONLY the DXSO shader-affecting DXVK config options so
     * non-shader changes (numCompilerThreads, maxFrameLatency, lenientClear, presentInterval,
     * comments, whitespace, or schema migrations) NEVER trigger false "Re-compile required" loops.
     */
    public String shaderConfigSignature() {
        return readShaderConfig().signature();
    }

    /** DXSO shader-affecting options as written in the active dxvk.conf / dxvk_override.conf. */
    static final class ShaderConfig {
        boolean strictPow;
        boolean floatEmu;
        boolean samplerSpec;
        boolean invPos;
        boolean longMad;
        boolean alphaWiggle;
        boolean devLocalCb;
        int shaderModel = 3;
        boolean fp16;

        ShaderConfig copy() {
            ShaderConfig c = new ShaderConfig();
            c.strictPow = strictPow; c.floatEmu = floatEmu; c.samplerSpec = samplerSpec;
            c.invPos = invPos; c.longMad = longMad; c.alphaWiggle = alphaWiggle;
            c.devLocalCb = devLocalCb; c.shaderModel = shaderModel; c.fp16 = fp16;
            return c;
        }

        // Keep canonical default string identical to prior releases ("std:strictPow=0:floatEmu=0" -> b6f9af70)
        // and append extra shader-affecting flags only when set to non-default values.
        String signature() {
            StringBuilder key = new StringBuilder();
            key.append("std:strictPow=").append(strictPow ? '1' : '0')
               .append(":floatEmu=").append(floatEmu ? '1' : '0');
            if (samplerSpec) key.append(":samplerSpec=1");
            if (invPos) key.append(":invPos=1");
            if (longMad) key.append(":longMad=1");
            if (alphaWiggle) key.append(":alphaWiggle=1");
            if (devLocalCb) key.append(":devLocalCb=1");
            if (shaderModel != 3) key.append(":sm=").append(shaderModel);
            if (fp16) key.append(":fp16=2");
            return fnv1aHex(key.toString());
        }
    }

    /* Shader keys that d3d9_options_custom.cpp overrides natively for the active GPU profile, so
     * their dxvk.conf value never changes the compiled shaders (ff13_gpu_profile.h is the source). */
    static final int NATIVE_FORCES_STRICT_POW   = 1;
    static final int NATIVE_FORCES_FLOAT_EMU    = 2;
    static final int NATIVE_FORCES_SAMPLER_SPEC = 4;
    static final int NATIVE_FORCES_INV_POS      = 8;
    static final int NATIVE_FORCES_MALI_LEGACY  =
        NATIVE_FORCES_STRICT_POW | NATIVE_FORCES_FLOAT_EMU | NATIVE_FORCES_SAMPLER_SPEC | NATIVE_FORCES_INV_POS;

    /**
     * Mirrors classify_gpu_profile(): Stock Adreno and Custom Qualcomm AdPkg force samplerSpec=0;
     * Stock Mali-Legacy forces the G99-stable preset (all four keys); Stock Mali-Modern forces
     * samplerSpec=0; Turnip / PanVK / other drivers force nothing.
     */
    int nativeForcedShaderKeys(Context ctx) {
        if (ctx == null) return 0;
        GpuDrivers.Driver drv = GpuDrivers.find(ctx, gpuDriverId());
        if (drv != null) {
            return "qualcomm_adpkg".equals(drv.kind) ? NATIVE_FORCES_SAMPLER_SPEC : 0;
        }
        DeviceProfile prof = DeviceProfile.detect(ctx);
        if (prof.isQualcommAdreno) return NATIVE_FORCES_SAMPLER_SPEC;
        if (prof.isArmMali) {
            boolean vk13 = false;
            try {
                vk13 = ctx.getPackageManager().hasSystemFeature(
                    android.content.pm.PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, 0x00403000);
            } catch (Throwable ignored) {}
            boolean legacy = !vk13 || DeviceProfile.isNativeLegacyMaliName(prof.gpuRenderer);
            return legacy ? NATIVE_FORCES_MALI_LEGACY : NATIVE_FORCES_SAMPLER_SPEC;
        }
        return 0;
    }

    /**
     * True when a marker line "<base>[<sig>]..." was written for shaders identical to the current
     * config: either the exact signature, or one that differs only in keys native code forces for
     * this GPU (e.g. Auto-Optimize rewriting d3d9.strictPow on Mali-Legacy no longer looks like a
     * config change). Markers keep the raw dxvk.conf signature so older builds still read them.
     */
    boolean markerMatches(Context ctx, String line, String base) {
        if (line == null || !line.startsWith(base + "[")) return false;
        int open = base.length() + 1;
        int close = line.indexOf(']', open);
        if (close < 0) return false;
        String markerSig = line.substring(open, close);
        ShaderConfig cur = readShaderConfig();
        if (markerSig.equals(cur.signature())) return true;
        return signatureEquivalent(markerSig, cur, nativeForcedShaderKeys(ctx));
    }

    /** Pure check: {@code markerSig} equals {@code cur} with any combination of the {@code forced} keys. */
    static boolean signatureEquivalent(String markerSig, ShaderConfig cur, int forced) {
        if (markerSig == null || cur == null) return false;
        if (markerSig.equals(cur.signature())) return true;
        if (forced == 0) return false;
        for (int combo = 0; combo < 16; combo++) {
            if ((combo & ~forced) != 0) continue;
            ShaderConfig v = cur.copy();
            if ((forced & NATIVE_FORCES_STRICT_POW) != 0)   v.strictPow   = (combo & NATIVE_FORCES_STRICT_POW) != 0;
            if ((forced & NATIVE_FORCES_FLOAT_EMU) != 0)    v.floatEmu    = (combo & NATIVE_FORCES_FLOAT_EMU) != 0;
            if ((forced & NATIVE_FORCES_SAMPLER_SPEC) != 0) v.samplerSpec = (combo & NATIVE_FORCES_SAMPLER_SPEC) != 0;
            if ((forced & NATIVE_FORCES_INV_POS) != 0)      v.invPos      = (combo & NATIVE_FORCES_INV_POS) != 0;
            if (markerSig.equals(v.signature())) return true;
        }
        return false;
    }

    /** Re-applies shader-affecting keys from {@code prev} to Config/dxvk.conf (after an Auto-Optimize rewrite). */
    void restoreShaderConfig(ShaderConfig prev) {
        if (prev == null) return;
        ShaderConfig cur = readShaderConfig();
        if (cur.strictPow != prev.strictPow)
            patchDxvkConfKey("d3d9.strictPow", prev.strictPow ? "True" : "False");
        if (cur.floatEmu != prev.floatEmu)
            patchDxvkConfKey("d3d9.floatEmulation", prev.floatEmu ? "True" : "False");
        if (cur.samplerSpec != prev.samplerSpec)
            patchDxvkConfKey("d3d9.forceSamplerTypeSpecConstants", prev.samplerSpec ? "True" : "False");
        if (cur.invPos != prev.invPos)
            patchDxvkConfKey("d3d9.invariantPosition", prev.invPos ? "True" : "False");
        if (cur.longMad != prev.longMad)
            patchDxvkConfKey("d3d9.longMad", prev.longMad ? "True" : "False");
        if (cur.alphaWiggle != prev.alphaWiggle)
            patchDxvkConfKey("d3d9.alphaTestWiggleRoom", prev.alphaWiggle ? "True" : "False");
        if (cur.devLocalCb != prev.devLocalCb)
            patchDxvkConfKey("d3d9.deviceLocalConstantBuffers", prev.devLocalCb ? "True" : "False");
        if (cur.shaderModel != prev.shaderModel)
            patchDxvkConfKey("d3d9.shaderModel", String.valueOf(prev.shaderModel));
    }

    ShaderConfig readShaderConfig() {
        boolean strictPow = false;
        boolean floatEmu = dxvkFloatEmu();
        boolean samplerSpec = false;
        boolean invPos = false;
        boolean longMad = false;
        boolean alphaWiggle = false;
        boolean devLocalCb = false;
        int shaderModel = 3;

        File ov = new File(configDir(), "dxvk_override.conf");
        File active = ov.isFile() ? ov : new File(configDir(), "dxvk.conf");
        String body = readSmallFileNormalized(active);
        if (body != null && !body.trim().isEmpty()) {
            String[] lines = body.split("\n");
            for (String raw : lines) {
                String line = raw.trim();
                if (line.isEmpty() || line.startsWith("#")) continue;
                int hashIdx = line.indexOf('#');
                if (hashIdx >= 0) line = line.substring(0, hashIdx).trim();
                int eq = line.indexOf('=');
                if (eq <= 0) continue;
                String k = line.substring(0, eq).trim();
                String v = line.substring(eq + 1).trim();
                if (k.equals("d3d9.strictPow")) strictPow = parseDxvkBool(v, strictPow);
                else if (k.equals("d3d9.floatEmulation")) floatEmu = parseDxvkBool(v, floatEmu);
                else if (k.equals("d3d9.forceSamplerTypeSpecConstants")) samplerSpec = parseDxvkBool(v, samplerSpec);
                else if (k.equals("d3d9.invariantPosition")) invPos = parseDxvkBool(v, invPos);
                else if (k.equals("d3d9.longMad")) longMad = parseDxvkBool(v, longMad);
                else if (k.equals("d3d9.alphaTestWiggleRoom")) alphaWiggle = parseDxvkBool(v, alphaWiggle);
                else if (k.equals("d3d9.deviceLocalConstantBuffers")) devLocalCb = parseDxvkBool(v, devLocalCb);
                else if (k.equals("d3d9.shaderModel")) {
                    try { shaderModel = Integer.parseInt(v); } catch (Exception ignored) {}
                }
            }
        }

        ShaderConfig c = new ShaderConfig();
        c.strictPow = strictPow;
        c.floatEmu = floatEmu;
        c.samplerSpec = samplerSpec;
        c.invPos = invPos;
        c.longMad = longMad;
        c.alphaWiggle = alphaWiggle;
        c.devLocalCb = devLocalCb;
        c.shaderModel = shaderModel;
        c.fp16 = dxvkFp16();
        return c;
    }

    private static boolean parseDxvkBool(String v, boolean fallback) {
        if (v == null) return fallback;
        String s = v.trim().toLowerCase(java.util.Locale.ROOT);
        if (s.equals("true") || s.equals("1") || s.equals("yes") || s.equals("on")) return true;
        if (s.equals("false") || s.equals("0") || s.equals("no") || s.equals("off")) return false;
        return fallback;
    }

    /** GPL pre-compile marker generation (compiles 100% of White_Data directly; independent of Hybrid seed bumps). */
    static final String GPL_MARKER_BASE = "Full-v6";
    /**
     * Hybrid pre-compile marker generation. Bump it with every seed growth (delta run) or shader code change.
     * Full-v11: fixed varying locations (dxso_util_fixed_slots.cpp). Older caches hold shaders the game
     * never asks for, so they are rebuilt from scratch.
     * Full-v12: 4,702 more seed pipelines (Ch.1-13 playthrough); a Full-v11 cache takes the delta run.
     * Full-v13: seed in one form for all phones. Most of it never matched before, so the delta run is long once.
     */
    static final String HYBRID_MARKER_BASE = "Full-v13";
    /** Oldest generation whose cache was built with the current shader code and can take a delta run. */
    static final int FIRST_DELTA_GENERATION = 11;
    /** Marker text of profiles that skip the upfront compile (rc=5) and keep no VkPipelineCache on disk. */
    static final String ON_DEMAND_MARKER_TAG = "On-Demand Async (PowerVR)";
    /** Hybrid generation of Beta 16-25: still valid for GPL and where nothing is compiled upfront. */
    static final String LEGACY_HYBRID_MARKER_BASE = "Full-v7";

    public String precompileMarkerPrefix() {
        return GPL_MARKER_BASE + "[" + shaderConfigSignature() + "]";
    }

    public String hybridPrecompileMarkerPrefix() {
        return HYBRID_MARKER_BASE + "[" + shaderConfigSignature() + "]";
    }

    /** False where the game never uses GPL, whatever a pre-compile of an older version left behind (ff13_gpu_profile.h). */
    private boolean usesGpl(Context ctx) {
        GpuDrivers.Driver drv = GpuDrivers.find(ctx, gpuDriverId());
        return dxvkGpl() && (drv == null || !drv.isTurnip());
    }

    private boolean matchesGplMarker(Context ctx, String line) {
        return markerMatches(ctx, line, GPL_MARKER_BASE) || markerMatches(ctx, line, HYBRID_MARKER_BASE)
            || markerMatches(ctx, line, LEGACY_HYBRID_MARKER_BASE);
    }

    private boolean matchesHybridMarker(Context ctx, String line) {
        return markerMatches(ctx, line, HYBRID_MARKER_BASE);
    }

    /** True when the current driver + config was set up without an upfront compile (nothing is prewarmed). */
    private boolean isOnDemandReady(Context ctx) {
        File hyb = gplHybridMarkerFile(ctx);
        if (!hyb.isFile()) return false;
        String line = readFirstLine(hyb);
        // Nothing was compiled upfront, so a seed bump (any older generation) changes nothing here.
        String base = markerBase(line);
        return base != null && line.contains(ON_DEMAND_MARKER_TAG) && markerMatches(ctx, line, base);
    }

    /** True when Hybrid (non-GPL) 1x pre-compile has already warmed vk_pipeline_cache_<driver>.bin. */
    public boolean isHybridPrewarmed(Context ctx) {
        if (isOnDemandReady(ctx)) return false;
        File cacheBin = vkPipelineCacheFile(ctx);
        if (!cacheBin.isFile() || cacheBin.length() < 64L) return false;
        File hyb = gplHybridMarkerFile(ctx);
        return hyb.isFile() && matchesHybridMarker(ctx, readFirstLine(hyb));
    }

    /** "Full-vN" generation of a marker line "Full-vN[sig] ...", or null when the line is not a marker. */
    static String markerBase(String line) {
        if (line == null || !line.startsWith("Full-v")) return null;
        int open = line.indexOf('[');
        if (open <= "Full-v".length()) return null;
        for (int i = "Full-v".length(); i < open; i++) {
            if (!Character.isDigit(line.charAt(i))) return null;
        }
        return line.substring(0, open);
    }

    /**
     * True when the existing Hybrid VkPipelineCache was built (by any marker generation) for shaders
     * identical to the current config, so a mandatory re-compile after a seed bump only has to add the
     * new pipelines: the old entries are driver cache hits instead of a reset and full ~7 min compile.
     */
    public boolean canDeltaPrecompile(Context ctx) {
        File cacheBin = vkPipelineCacheFile(ctx);
        if (!cacheBin.isFile() || cacheBin.length() < 64L) return false;
        File hyb = gplHybridMarkerFile(ctx);
        if (!hyb.isFile()) return false;
        String line = readFirstLine(hyb);
        String base = markerBase(line);
        if (base == null) return false;
        if (Integer.parseInt(base.substring("Full-v".length())) < FIRST_DELTA_GENERATION) return false;
        return markerMatches(ctx, line, base);
    }

    /** Full 1x shader pre-compile is mandatory once per active GPU driver + shader config (no quick/skip bypass). */
    public boolean needsFirstTimePrecompile(Context ctx) {
        if (isOnDemandReady(ctx)) return false;
        File cacheBin = vkPipelineCacheFile(ctx);
        if (!cacheBin.isFile() || cacheBin.length() < 64L) return true;
        File done = gplPrecompileMarkerFile(ctx);
        if (usesGpl(ctx) && done.isFile() && matchesGplMarker(ctx, readFirstLine(done))) return false;
        File hyb = gplHybridMarkerFile(ctx);
        if (hyb.isFile() && matchesHybridMarker(ctx, readFirstLine(hyb))) return false;
        return true;
    }

    /** Marker line of the last pre-compile for this driver, or "" when there is none. */
    public String precompileDetail(Context ctx) {
        File done = gplPrecompileMarkerFile(ctx);
        return readFirstLine(usesGpl(ctx) && done.isFile() ? done : gplHybridMarkerFile(ctx));
    }

    public String gplPrecompileStatusLabel(Context ctx) {
        boolean hasOverride = new File(configDir(), "dxvk_override.conf").isFile();
        String ovNote = hasOverride
            ? Lang.t(" \u00B7 Custom Config/dxvk_override.conf active")
            : (isManualDxvkConfActive() ? Lang.t(" \u00B7 Custom Config/dxvk.conf active") : "");
        if (isOnDemandReady(ctx)) return Lang.t("Ready") + ovNote;
        File cacheBin = vkPipelineCacheFile(ctx);
        boolean hasCache = cacheBin.isFile() && cacheBin.length() >= 64L;
        File done = gplPrecompileMarkerFile(ctx);
        if (hasCache && usesGpl(ctx) && done.isFile()) {
            String line = readFirstLine(done);
            if (matchesGplMarker(ctx, line)) {
                return Lang.t("Ready") + ovNote;
            }
            if (line.startsWith("Full")) {
                return Lang.t("Re-compile required") + ovNote;
            }
        }
        File hyb = gplHybridMarkerFile(ctx);
        if (hasCache && hyb.isFile()) {
            String line = readFirstLine(hyb);
            if (matchesHybridMarker(ctx, line)) {
                return Lang.t("Hybrid Ready") + ovNote;
            }
            if (line.startsWith("Full")) {
                return Lang.t("Re-compile required") + ovNote;
            }
        }
        return Lang.t("Not compiled yet") + ovNote;
    }

    private static String readFirstLine(File f) {
        try (java.io.BufferedReader br = new java.io.BufferedReader(new java.io.FileReader(f))) {
            String s = br.readLine();
            return s != null ? s.trim() : "";
        } catch (Exception e) {
            return "";
        }
    }

    public boolean thermalControl() { return prefs.getBoolean("thermal_control", false); }
    public void setThermalControl(boolean v) { prefs.edit().putBoolean("thermal_control", v).commit(); }

    // ---- Field A/B overrides (native defaults come from the per-driver GPU profile) ----
    /** APerformanceHintManager exists since Android 12. */
    public static boolean adpfSupported() { return android.os.Build.VERSION.SDK_INT >= 31; }
    public boolean adpfEnabled() { return adpfSupported() && prefs.getBoolean("adpf_enabled", true); }
    public void setAdpfEnabled(boolean v) { prefs.edit().putBoolean("adpf_enabled", v).commit(); }

    /** FF13_DXVK_ASYNC_MODE override: -1 = per-driver default, 0 = off, 1 = safe VFX/shadow, 2 = aggressive 3D. */
    public int dxvkAsyncModeOverride() {
        int v = prefs.getInt("dxvk_async_mode", -1);
        return (v < -1 || v > 2) ? -1 : v;
    }
    public void setDxvkAsyncModeOverride(int v) {
        prefs.edit().putInt("dxvk_async_mode", (v < -1 || v > 2) ? -1 : v).commit();
    }

    /** FF13_SC_WARM_WORKERS override: -1 = per-driver default (0, Stock Adreno 1), else 0..3 gameplay workers. */
    public int scWarmWorkersOverride() {
        int v = prefs.getInt("sc_warm_workers", -1);
        return (v < -1 || v > 3) ? -1 : v;
    }
    public void setScWarmWorkersOverride(int v) {
        prefs.edit().putInt("sc_warm_workers", (v < -1 || v > 3) ? -1 : v).commit();
    }

    /** FF13_BUF_POLICY override: -1 = per-driver default, 0 = direct (Beta 14), 1 = split (Beta 15-17), 2 = hybrid. */
    public int bufferLockPolicyOverride() {
        int v = prefs.getInt("buf_lock_policy", -1);
        return (v < -1 || v > 2) ? -1 : v;
    }
    public void setBufferLockPolicyOverride(int v) {
        prefs.edit().putInt("buf_lock_policy", (v < -1 || v > 2) ? -1 : v).commit();
    }

    /** FF13_UI_RANGE override: -1 = per-driver default, 0 = whole 2D vertex buffer per element, 1 = new vertices only. */
    public int uiRangeUploadOverride() {
        int v = prefs.getInt("ui_range_upload", -1);
        return (v < -1 || v > 1) ? -1 : v;
    }
    public void setUiRangeUploadOverride(int v) {
        prefs.edit().putInt("ui_range_upload", (v < -1 || v > 1) ? -1 : v).commit();
    }

    /** FF13_CS_BIG_PIN override: -1 = per-driver default, 0 = off, 1 = keep the render thread on big cores (>= 3 big cores). */
    public int csBigCorePinOverride() {
        int v = prefs.getInt("cs_big_core_pin", -1);
        return (v < -1 || v > 1) ? -1 : v;
    }
    public void setCsBigCorePinOverride(int v) {
        prefs.edit().putInt("cs_big_core_pin", (v < -1 || v > 1) ? -1 : v).commit();
    }

    // ---- Custom GPU Driver ----
    public String gpuDriverId() { return prefs.getString("gpu_driver_id", ""); }
    public void setGpuDriverId(String id) { prefs.edit().putString("gpu_driver_id", id == null ? "" : id).commit(); }

    public boolean tuDebugSysmem() { return prefs.getBoolean("tu_debug_sysmem", false); }
    public void setTuDebugSysmem(boolean v) { prefs.edit().putBoolean("tu_debug_sysmem", v).commit(); }

    // ---- Lossless Frame Generation (Vulkan LSFG) ----
    public int lsfgMultiplier() { return prefs.getInt("lsfg_multiplier", 1); } // 1=Off, 2, 3, 4
    public void setLsfgMultiplier(int m) { prefs.edit().putInt("lsfg_multiplier", Math.max(1, Math.min(4, m))).commit(); }

    /** 0 = always {@link #lsfgMultiplier()} frames, 60/90/120 = as many as this FPS needs. The multiplier stays above 1. */
    public int lsfgTargetFps() { return lsfgMultiplier() > 1 ? prefs.getInt("lsfg_target_fps", 0) : 0; }
    public void setLsfgTargetFps(int fps) { prefs.edit().putInt("lsfg_target_fps", Math.max(0, fps)).commit(); }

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

    public boolean touchSnap() { return prefs.getBoolean("touch_snap", true); }
    public void setTouchSnap(boolean v) { prefs.edit().putBoolean("touch_snap", v).commit(); }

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
        CrossProcessStore.Editor e = prefs.edit();
        for (int i = 0; i < DEFAULT_DIK.length; i++) e.remove("dik_map_" + i);
        e.commit();
    }

    public void resetAll() {
        String savedDir = gameDir();
        String savedDll = lsfgDllPath();
        String savedLanguage = uiLanguage();
        prefs.edit().clear()
            .putString("ui_language", savedLanguage)
            .putString("game_dir", savedDir)
            .putString("lsfg_dll_path", savedDll)
            .commit();
    }

    /** Low-RAM guard shared by :precompile and :game (ActivityManager low-RAM flag or <= 4.5 GB total). */
    public static boolean isLowRamDevice(Context ctx) {
        if (ctx == null) return false;
        try {
            android.app.ActivityManager am =
                (android.app.ActivityManager) ctx.getSystemService(Context.ACTIVITY_SERVICE);
            if (am == null) return false;
            android.app.ActivityManager.MemoryInfo mi = new android.app.ActivityManager.MemoryInfo();
            am.getMemoryInfo(mi);
            return am.isLowRamDevice() || (mi.totalMem > 0L && mi.totalMem <= 4608L * 1024L * 1024L);
        } catch (Throwable ignored) {
            return false;
        }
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
            Os.setenv("FF13_GFX_DRAWDIST", String.valueOf(gfxDrawDistance()), true);
            Os.setenv("FF13_AUDIO_PERF", String.valueOf(audioPerfMode()), true);
            Os.setenv("FF13_FPS_CAP", String.valueOf(fpsCap()), true);
            Os.setenv("FF13_FRAMESKIP", String.valueOf(frameSkip()), true);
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
            Os.setenv("FF13_DXVK_FP16", dxvkFp16() ? "1" : "0", true);
            Os.setenv("FF13_HYBRID_PREWARMED", isHybridPrewarmed(ctx) ? "1" : "0", true);
            // Same guard as :precompile, so DXVK worker caps also apply in the :game process.
            Os.setenv("FF13_PRECOMPILE_LOW_RAM", isLowRamDevice(ctx) ? "1" : "0", true);
            Os.setenv("FF13_THERMAL_CTRL", thermalControl() ? "1" : "0", true);
            Os.setenv("FF13_ADPF", adpfEnabled() ? "1" : "0", true);
            int asyncMode = dxvkAsyncModeOverride();
            if (asyncMode >= 0) Os.setenv("FF13_DXVK_ASYNC_MODE", String.valueOf(asyncMode), true);
            else Os.unsetenv("FF13_DXVK_ASYNC_MODE");
            int warmWorkers = scWarmWorkersOverride();
            if (warmWorkers >= 0) Os.setenv("FF13_SC_WARM_WORKERS", String.valueOf(warmWorkers), true);
            else Os.unsetenv("FF13_SC_WARM_WORKERS");
            int bufPolicy = bufferLockPolicyOverride();
            if (bufPolicy >= 0) Os.setenv("FF13_BUF_POLICY", String.valueOf(bufPolicy), true);
            else Os.unsetenv("FF13_BUF_POLICY");
            int uiRange = uiRangeUploadOverride();
            if (uiRange >= 0) Os.setenv("FF13_UI_RANGE", String.valueOf(uiRange), true);
            else Os.unsetenv("FF13_UI_RANGE");
            int csBigPin = csBigCorePinOverride();
            if (csBigPin >= 0) Os.setenv("FF13_CS_BIG_PIN", String.valueOf(csBigPin), true);
            else Os.unsetenv("FF13_CS_BIG_PIN");
            Os.setenv("FF13_FSR_MODE", String.valueOf(fsrMode()), true);
            Os.setenv("FF13_FSR_SHARPNESS", String.valueOf(fsrSharpness()), true);
            String logDir = logsDir(ctx).getAbsolutePath();
            File dxvkCfg = ensureDxvkConfigFile();
            Os.setenv("DXVK_CONFIG_FILE", dxvkCfg.getAbsolutePath(), true);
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
            Os.setenv("FF13_LSFG_TARGET", String.valueOf(lsfgTargetFps()), true);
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

    /** Next to the Saves folder, so backups survive a reinstall and a lost save. */
    SaveStore saveStore(Context ctx) {
        File saves = savesDir(ctx);
        return new SaveStore(saves, new File(saves.getParentFile(), "Saves_Backup"));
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
