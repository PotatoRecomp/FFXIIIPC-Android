package com.shiinobu.ff13;

import android.content.Context;
import android.system.Os;
import android.util.Log;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.util.Properties;

/**
 * Isolated Cross-Process Cheat Gate (files/ff13_cheats.properties).
 *
 * Kept strictly separate from AppSettings (files/ff13_settings.properties) so cheat state
 * never touches graphics/DXVK/LSFG config or shaderCacheSignature(), and can be audited,
 * traced, or toggled cleanly across Launcher (main) and FF13Activity (:game).
 *
 * Master Gate defaults to OFF (false). When OFF, the native Cheat Gate performs zero guest
 * memory mutations and passes every wrapped function directly to the original code.
 */
public final class CheatGate {
    private static final String TAG = "FF13CheatGate";
    private static final String FILE_NAME = "ff13_cheats.properties";

    public static final int DROPS_DEFAULT = 0;
    public static final int DROPS_COMMON  = 1;
    public static final int DROPS_RARE    = 2;

    private static volatile CheatGate sInstance;

    private final File file;
    private final Properties props = new Properties();
    private long lastMtime = -1L;
    private long lastLen = -1L;

    public static CheatGate get(Context ctx) {
        CheatGate g = sInstance;
        if (g == null) {
            synchronized (CheatGate.class) {
                g = sInstance;
                if (g == null) {
                    g = new CheatGate(ctx);
                    sInstance = g;
                }
            }
        }
        g.reloadIfChanged();
        return g;
    }

    private CheatGate(Context ctx) {
        Context appCtx = ctx.getApplicationContext();
        File dir = appCtx.getFilesDir();
        if (dir != null && !dir.exists()) dir.mkdirs();
        this.file = new File(dir, FILE_NAME);
        synchronized (this) {
            if (file.isFile() && file.length() > 0L) {
                loadFromDiskLocked();
            }
        }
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
            Log.w(TAG, "Failed to read cheat gate file: " + ex.getMessage());
        }
    }

    public synchronized void reloadIfChanged() {
        if (!file.isFile()) return;
        long m = file.lastModified();
        long l = file.length();
        if (m != lastMtime || l != lastLen) {
            loadFromDiskLocked();
        }
    }

    private void saveToDiskLocked() {
        File tmp = new File(file.getParentFile(), FILE_NAME + ".tmp." + android.os.Process.myPid());
        try (FileOutputStream fos = new FileOutputStream(tmp, false)) {
            props.store(fos, "ff13-recomp isolated cross-process Cheat Gate");
            fos.flush();
            try { fos.getFD().sync(); } catch (Exception ignored) {}
        } catch (Exception ex) {
            Log.w(TAG, "Failed to write cheat gate temp file: " + ex.getMessage());
            tmp.delete();
            return;
        }
        if (!tmp.renameTo(file)) {
            try (FileInputStream fin = new FileInputStream(tmp);
                 FileOutputStream fout = new FileOutputStream(file, false)) {
                byte[] buf = new byte[8192];
                int n;
                while ((n = fin.read(buf)) > 0) fout.write(buf, 0, n);
                fout.flush();
            } catch (Exception ex) {
                Log.w(TAG, "Fallback cheat gate write failed: " + ex.getMessage());
            }
            tmp.delete();
        }
        lastMtime = file.lastModified();
        lastLen = file.length();
    }

    private synchronized boolean getBool(String key, boolean def) {
        reloadIfChanged();
        String v = props.getProperty(key);
        if (v == null) return def;
        return "true".equalsIgnoreCase(v) || "1".equals(v);
    }

    private synchronized int getInt(String key, int def) {
        reloadIfChanged();
        String v = props.getProperty(key);
        if (v == null) return def;
        try { return Integer.parseInt(v.trim()); } catch (Exception e) { return def; }
    }

    private synchronized void putBool(String key, boolean val) {
        reloadIfChanged();
        props.setProperty(key, val ? "true" : "false");
        saveToDiskLocked();
    }

    private synchronized void putInt(String key, int val) {
        reloadIfChanged();
        props.setProperty(key, Integer.toString(val));
        saveToDiskLocked();
    }

    // ---- Master Gate & Audit Trace ----
    public boolean masterEnabled() { return getBool("master_enabled", false); }
    public void setMasterEnabled(boolean v) { putBool("master_enabled", v); }

    public boolean traceLog() { return getBool("trace_log", false); }
    public void setTraceLog(boolean v) { putBool("trace_log", v); }

    // ---- Combat Cheats ----
    public boolean godMode() { return getBool("god_mode", false); }
    public void setGodMode(boolean v) { putBool("god_mode", v); }

    public boolean oneHitKill() { return getBool("one_hit_kill", false); }
    public void setOneHitKill(boolean v) { putBool("one_hit_kill", v); }

    public int damageMult() {
        int m = getInt("damage_mult", 1);
        return (m == 2 || m == 5 || m == 10) ? m : 1;
    }
    public void setDamageMult(int m) {
        putInt("damage_mult", (m == 2 || m == 5 || m == 10) ? m : 1);
    }

    public boolean maxStats() { return getBool("max_stats", false); }
    public void setMaxStats(boolean v) { putBool("max_stats", v); }

    public boolean infTp() { return getBool("inf_tp", false); }
    public void setInfTp(boolean v) { putBool("inf_tp", v); }

    // ---- Economy & Progression Cheats ----
    public boolean maxGil() { return getBool("max_gil", false); }
    public void setMaxGil(boolean v) { putBool("max_gil", v); }

    public boolean maxCp() { return getBool("max_cp", false); }
    public void setMaxCp(boolean v) { putBool("max_cp", v); }

    public int cpMult() {
        int m = getInt("cp_mult", 1);
        return (m == 2 || m == 4 || m == 8) ? m : 1;
    }
    public void setCpMult(int m) {
        putInt("cp_mult", (m == 2 || m == 4 || m == 8) ? m : 1);
    }

    public int itemDrops() {
        int d = getInt("item_drops", DROPS_DEFAULT);
        return (d >= DROPS_DEFAULT && d <= DROPS_RARE) ? d : DROPS_DEFAULT;
    }
    public void setItemDrops(int d) {
        putInt("item_drops", (d >= DROPS_DEFAULT && d <= DROPS_RARE) ? d : DROPS_DEFAULT);
    }

    // ---- Speed & QoL ----
    public int gameSpeedPct() {
        int pct = getInt("game_speed_pct", 100);
        if (pct < 100) pct = 100;
        if (pct > 400) pct = 400;
        return ((pct + 12) / 25) * 25;
    }
    public void setGameSpeedPct(int pct) {
        if (pct < 100) pct = 100;
        if (pct > 400) pct = 400;
        putInt("game_speed_pct", ((pct + 12) / 25) * 25);
    }

    public boolean quickShift() { return getBool("quick_shift", false); }
    public void setQuickShift(boolean v) { putBool("quick_shift", v); }

    public boolean betterCamera() { return getBool("better_camera", false); }
    public void setBetterCamera(boolean v) { putBool("better_camera", v); }

    /** Accessory slots 5 to 7 on a second page of the Equipment screen. */
    public boolean sevenAccessories() { return getBool("seven_accessories", false); }
    public void setSevenAccessories(boolean v) { putBool("seven_accessories", v); }

    public synchronized void resetAll() {
        props.clear();
        props.setProperty("master_enabled", "false");
        props.setProperty("trace_log", "false");
        props.setProperty("god_mode", "false");
        props.setProperty("one_hit_kill", "false");
        props.setProperty("damage_mult", "1");
        props.setProperty("max_stats", "false");
        props.setProperty("max_gil", "false");
        props.setProperty("max_cp", "false");
        props.setProperty("cp_mult", "1");
        props.setProperty("item_drops", "0");
        props.setProperty("inf_tp", "false");
        props.setProperty("game_speed_pct", "100");
        props.setProperty("quick_shift", "false");
        props.setProperty("better_camera", "false");
        props.setProperty("seven_accessories", "false");
        saveToDiskLocked();
    }

    /** Compact single-line summary for Logs/ff13.log deviceBanner and UI badge. */
    public String summary() {
        reloadIfChanged();
        if (!masterEnabled()) return "OFF";
        StringBuilder sb = new StringBuilder();
        if (godMode())            appendTag(sb, "God");
        if (oneHitKill())         appendTag(sb, "OHK");
        else if (damageMult() > 1) appendTag(sb, "Dmg=" + damageMult() + "x");
        if (maxStats())           appendTag(sb, "MaxStats");
        if (infTp())              appendTag(sb, "InfTP");
        if (maxGil())             appendTag(sb, "MaxGil");
        if (maxCp())              appendTag(sb, "MaxCP");
        if (cpMult() > 1)         appendTag(sb, "CPx" + cpMult());
        int dr = itemDrops();
        if (dr == DROPS_COMMON)   appendTag(sb, "Drop=Common100");
        else if (dr == DROPS_RARE) appendTag(sb, "Drop=Rare100");
        int spd = gameSpeedPct();
        if (spd > 100)            appendTag(sb, String.format(java.util.Locale.US, "Spd=%d.%02dx", spd / 100, spd % 100));
        if (quickShift())         appendTag(sb, "QuickShift");
        if (betterCamera())       appendTag(sb, "BetterCam");
        if (sevenAccessories())   appendTag(sb, "Acc7");
        if (traceLog())           appendTag(sb, "Trace");
        return sb.length() == 0 ? "ON(none)" : "ON(" + sb + ")";
    }

    private static void appendTag(StringBuilder sb, String tag) {
        if (sb.length() > 0) sb.append(',');
        sb.append(tag);
    }

    /** Push initial Cheat Gate env vars into :game process before libmain.so starts. */
    public void applyEnvToProcess() {
        reloadIfChanged();
        setenvSafe("FF13_CHEAT_MASTER",      masterEnabled() ? "1" : "0");
        setenvSafe("FF13_CHEAT_TRACE",       traceLog() ? "1" : "0");
        setenvSafe("FF13_CHEAT_GOD",         godMode() ? "1" : "0");
        setenvSafe("FF13_CHEAT_OHK",         oneHitKill() ? "1" : "0");
        setenvSafe("FF13_CHEAT_DMG_MULT",    Integer.toString(damageMult()));
        setenvSafe("FF13_CHEAT_MAX_STATS",   maxStats() ? "1" : "0");
        setenvSafe("FF13_CHEAT_MAX_GIL",     maxGil() ? "1" : "0");
        setenvSafe("FF13_CHEAT_MAX_CP",      maxCp() ? "1" : "0");
        setenvSafe("FF13_CHEAT_CP_MULT",     Integer.toString(cpMult()));
        setenvSafe("FF13_CHEAT_DROPS",       Integer.toString(itemDrops()));
        setenvSafe("FF13_CHEAT_INF_TP",      infTp() ? "1" : "0");
        setenvSafe("FF13_CHEAT_SPEED",       Integer.toString(gameSpeedPct()));
        setenvSafe("FF13_CHEAT_QUICK_SHIFT", quickShift() ? "1" : "0");
        setenvSafe("FF13_CHEAT_BETTER_CAM",  betterCamera() ? "1" : "0");
        setenvSafe("FF13_CHEAT_ACCESSORIES", sevenAccessories() ? "1" : "0");
    }

    /** Push live Cheat Gate state through JNI into running :game runtime. */
    public void applyLiveNative() {
        reloadIfChanged();
        try {
            FF13Activity.nativeSetCheatOpts(
                masterEnabled(),
                traceLog(),
                godMode(),
                oneHitKill(),
                damageMult(),
                maxStats(),
                maxGil(),
                maxCp(),
                cpMult(),
                itemDrops(),
                infTp(),
                gameSpeedPct(),
                quickShift(),
                betterCamera(),
                sevenAccessories()
            );
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    private static void setenvSafe(String k, String v) {
        try { Os.setenv(k, v, true); } catch (Throwable ignored) {}
    }
}
