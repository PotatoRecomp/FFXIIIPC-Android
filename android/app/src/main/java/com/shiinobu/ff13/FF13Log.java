package com.shiinobu.ff13;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.net.Uri;
import android.os.Build;
import android.util.Log;
import android.widget.Toast;
import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * Unified newest-first logger for ff13-recomp (<workspace>/logs/ff13.log).
 *
 * Captures Launcher events, Java uncaught exceptions (both Launcher and :game processes),
 * Android 11+ ApplicationExitInfo crash/OOM diagnostics, and merges any leftover native
 * .ff13_session.log blocks cleanly to the top of ff13.log so the newest dated entry is
 * always first.
 */
public final class FF13Log {
    private static final String TAG = "FF13Log";
    private static final String MASTER_NAME = "ff13.log";
    private static final String SESSION_NAME = ".ff13_session.log";
    private static final int MAX_MASTER_BYTES = 2 * 1024 * 1024;
    private static final int MAX_SESSION_BYTES = 1024 * 1024;
    private static final Object LOCK = new Object();

    private static volatile boolean crashHandlerInstalled = false;

    private FF13Log() {}

    public static String nowStamp() {
        return new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(new Date());
    }

    public static String formatTime(long epochMs) {
        return new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(new Date(epochMs));
    }

    public static File resolveLogDir(Context ctx, AppSettings settings) {
        if (settings != null) {
            File preferred = settings.logsDir(ctx);
            if (preferred != null && (preferred.isDirectory() || preferred.mkdirs()) && preferred.canWrite()) {
                return preferred;
            }
        }
        File ext = ctx != null ? ctx.getExternalFilesDir(null) : null;
        File fallback = new File(ext != null ? ext : (ctx != null ? ctx.getFilesDir() : new File(AppSettings.DEFAULT_GAME_DIR)), "Logs");
        fallback.mkdirs();
        return fallback;
    }

    public static File masterLogFile(File logDir) {
        return new File(logDir, MASTER_NAME);
    }

    /** Prepend a timestamped block to the very top of logs/ff13.log (atomic, capped at 2 MiB). */
    public static void prependBlock(File logDir, String tag, String body) {
        if (logDir == null) return;
        synchronized (LOCK) {
            try {
                if (!logDir.isDirectory() && !logDir.mkdirs()) return;
                String stamp = nowStamp();
                String header = "==== [" + stamp + "] " + tag + " ====\n";
                String cleanBody = body == null ? "" : body;
                if (!cleanBody.endsWith("\n")) cleanBody = cleanBody + "\n";
                String footer = "==== END " + tag + " ====\n\n";
                byte[] prefix = (header + cleanBody + footer).getBytes(StandardCharsets.UTF_8);
                prependRawBytesLocked(logDir, prefix);
            } catch (Exception e) {
                Log.w(TAG, "prependBlock failed: " + e.getMessage());
            }
        }
    }

    /** Merge any leftover native .ff13_session.log (e.g. from SIGKILL/OOM) to the top of ff13.log. */
    public static void mergePendingNativeSession(File logDir) {
        if (logDir == null) return;
        synchronized (LOCK) {
            File sess = new File(logDir, SESSION_NAME);
            if (!sess.isFile() || sess.length() <= 0) {
                if (sess.exists()) sess.delete();
                return;
            }
            try {
                byte[] raw = readLimited(sess, MAX_SESSION_BYTES);
                if (raw.length > 0) {
                    String mtime = formatTime(sess.lastModified());
                    String header = "==== [" + mtime + "] RECOVERED NATIVE SESSION (.ff13_session.log) ====\n";
                    String tail = (raw[raw.length - 1] == '\n' ? "" : "\n")
                        + "==== END RECOVERED NATIVE SESSION ====\n\n";
                    ByteArrayOutputStream baos = new ByteArrayOutputStream(raw.length + 256);
                    baos.write(header.getBytes(StandardCharsets.UTF_8));
                    baos.write(raw);
                    baos.write(tail.getBytes(StandardCharsets.UTF_8));
                    prependRawBytesLocked(logDir, baos.toByteArray());
                }
                sess.delete();
            } catch (Exception e) {
                Log.w(TAG, "mergePendingNativeSession failed: " + e.getMessage());
            }
        }
    }

    public static void logEvent(Context ctx, AppSettings settings, String tag, String message) {
        File dir = resolveLogDir(ctx, settings);
        String line = "[" + nowStamp() + "] " + message;
        Log.i(TAG, "[" + tag + "] " + message);
        prependBlock(dir, tag, line);
    }

    public static String deviceBanner(Context ctx, AppSettings settings) {
        String ver = "unknown";
        if (ctx != null) {
            try {
                PackageInfo pi = ctx.getPackageManager().getPackageInfo(ctx.getPackageName(), 0);
                ver = pi.versionName + " (code " + pi.versionCode + ")";
            } catch (Exception ignored) {}
        }
        StringBuilder sb = new StringBuilder();
        sb.append("App: ").append(BuildConfig.APPLICATION_ID).append(" ").append(BetaGate.buildTag())
          .append(" (pkg ").append(ver).append(")")
          .append(" | Device: ").append(Build.MANUFACTURER).append(" ").append(Build.MODEL)
          .append(" (").append(Build.DEVICE).append(", ").append(Build.HARDWARE).append(")")
          .append(" | Android ").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT).append(")\n");
        if (settings != null && ctx != null) {
            DeviceProfile prof = DeviceProfile.detect(ctx);
            sb.append("Workspace: ").append(settings.gameDir())
              .append(" | Profile: ").append(prof.profileCode).append(" (").append(prof.gpuRenderer.isEmpty() ? "?" : prof.gpuRenderer).append(")")
              .append(" | Render: ").append(settings.resWidth()).append("x").append(settings.resHeight())
              .append(" MSAA=").append(settings.msaaSamples())
              .append(" FpsCap=").append(settings.fpsCap())
              .append(" FrameSkip=").append(settings.frameSkip())
              .append(" Preset=").append(settings.activeGfxPresetName())
              .append(" PacerUnlock=").append(settings.unlockFramePacer() ? 1 : 0)
              .append(" Async=").append(settings.dxvkAsync() ? 1 : 0)
              .append(" TBDR=").append(settings.dxvkTbdrOpt() ? 1 : 0)
              .append(" LSFG=").append(settings.lsfgMultiplier()).append("x")
              .append(settings.lsfgTargetFps() > 0 ? "(auto" + settings.lsfgTargetFps() + ")" : "")
              .append(" Cheats=").append(CheatGate.get(ctx).summary())
              .append(" Mods=").append(ModsGate.get(ctx).summary())
              .append(" Cfg=").append(settings.shaderConfigSignature())
              .append(" | GPU: ").append(GpuDrivers.activeDriverSummary(ctx, settings));
        }
        return sb.toString();
    }

    /** Install an uncaught Java exception handler that logs full stack traces to the top of logs/ff13.log. */
    public static void installCrashHandler(Context ctx, String processTag) {
        if (crashHandlerInstalled || ctx == null) return;
        crashHandlerInstalled = true;
        final Context appCtx = ctx.getApplicationContext();
        final Thread.UncaughtExceptionHandler prev = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((thread, throwable) -> {
            try {
                AppSettings s = new AppSettings(appCtx);
                File logDir = resolveLogDir(appCtx, s);
                StringWriter sw = new StringWriter();
                PrintWriter pw = new PrintWriter(sw);
                pw.println(deviceBanner(appCtx, s));
                pw.println("Process: " + processTag + " | Thread: " + thread.getName() + " (id=" + thread.getId() + ")");
                throwable.printStackTrace(pw);
                pw.flush();
                prependBlock(logDir, "JAVA CRASH (" + processTag + ")", sw.toString());
            } catch (Throwable ignored) {
            }
            if (prev != null) {
                prev.uncaughtException(thread, throwable);
            }
        });
    }

    /** Record new Android 11+ historical abnormal process exits (native crash, ANR, OOM kill) into logs/ff13.log. */
    public static void recordProcessExitReasons(Context ctx, AppSettings settings) {
        if (Build.VERSION.SDK_INT < 30 || ctx == null) return;
        try {
            ActivityManager am = (ActivityManager) ctx.getSystemService(Context.ACTIVITY_SERVICE);
            if (am == null) return;
            String pkg = ctx.getPackageName();
            List<ApplicationExitInfo> infos = am.getHistoricalProcessExitReasons(pkg, 0, 5);
            if (infos == null || infos.isEmpty()) return;

            SharedPreferences prefs = ctx.getApplicationContext()
                .getSharedPreferences("ff13_log_state", Context.MODE_PRIVATE);
            long lastLoggedTs = prefs.getLong("last_exit_ts", 0L);
            long newestTs = lastLoggedTs;

            StringBuilder sb = new StringBuilder();
            for (ApplicationExitInfo e : infos) {
                String proc = e.getProcessName();
                if (proc == null || !proc.startsWith(pkg)) continue;
                long ts = e.getTimestamp();
                if (ts <= lastLoggedTs) continue;
                int r = e.getReason();
                // Skip clean user exits (EXIT_SELF / USER_REQUESTED / USER_STOPPED)
                if (r == ApplicationExitInfo.REASON_EXIT_SELF
                    || r == ApplicationExitInfo.REASON_USER_REQUESTED
                    || r == ApplicationExitInfo.REASON_USER_STOPPED) {
                    if (ts > newestTs) newestTs = ts;
                    continue;
                }
                if (ts > newestTs) newestTs = ts;
                sb.append("[").append(formatTime(ts)).append("] ")
                  .append("proc=").append(e.getProcessName())
                  .append(" reason=").append(exitReasonName(r)).append("(").append(r).append(")")
                  .append(" status=").append(e.getStatus())
                  .append(" pss=").append(e.getPss() / 1024).append("MB")
                  .append(" rss=").append(e.getRss() / 1024).append("MB")
                  .append(" desc=").append(e.getDescription()).append("\n");

                // On Android 12+, save native crash tombstone protobuf for Share Log bundles.
                if (Build.VERSION.SDK_INT >= 31 && r == ApplicationExitInfo.REASON_CRASH_NATIVE) {
                    try (InputStream tin = e.getTraceInputStream()) {
                        if (tin != null) {
                            File logDir = resolveLogDir(ctx, settings);
                            File tomb = new File(logDir, "last_crash_tombstone.pb");
                            int saved = copyLimited(tin, tomb, 2 * 1024 * 1024);
                            if (saved > 0) {
                                sb.append("  tombstone saved: ").append(tomb.getName())
                                  .append(" (").append(saved / 1024).append(" KB)\n");
                            }
                        }
                    } catch (Throwable ignored) {}
                }
            }
            if (newestTs > lastLoggedTs) {
                prefs.edit().putLong("last_exit_ts", newestTs).apply();
            }
            if (sb.length() > 0) {
                File logDir = resolveLogDir(ctx, settings);
                prependBlock(logDir, "ANDROID PROCESS EXIT REPORT", sb.toString());
            }
        } catch (Exception e) {
            Log.w(TAG, "recordProcessExitReasons failed: " + e.getMessage());
        }
    }

    /** Read the newest top portion of logs/ff13.log for in-Launcher log preview / clipboard copy. */
    public static String readHead(File logDir, int maxBytes) {
        if (logDir == null) return "(log directory unavailable)";
        synchronized (LOCK) {
            File f = masterLogFile(logDir);
            if (!f.isFile() || f.length() == 0) {
                return "(Logs/ff13.log is empty — launch or verify game to record logs)";
            }
            try {
                byte[] data = readLimited(f, maxBytes);
                String text = new String(data, StandardCharsets.UTF_8);
                if (f.length() > maxBytes) {
                    text = text + "\n\n... [showing newest " + (maxBytes / 1024)
                        + " KB of " + (f.length() / 1024) + " KB total in " + f.getAbsolutePath() + "]";
                }
                return text;
            } catch (Exception e) {
                return "(failed to read log: " + e.getMessage() + ")";
            }
        }
    }

    /** The folder LogShareProvider serves, without the files of the last share. */
    static File emptyShareDir(Context ctx) {
        File dir = LogShareProvider.dir(ctx);
        File[] stale = dir.listFiles();
        if (stale != null) {
            for (File f : stale) f.delete();
        }
        return dir;
    }

    /** Opens the share sheet for a zip in the folder of {@link #emptyShareDir}. */
    static void shareZip(Activity act, File zip, String subject, String title) {
        Intent send = new Intent(Intent.ACTION_SEND);
        send.setType("application/zip");
        send.putExtra(Intent.EXTRA_STREAM, LogShareProvider.uriFor(zip));
        send.putExtra(Intent.EXTRA_SUBJECT, subject);
        send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        act.startActivity(Intent.createChooser(send, title));
    }

    /** Pack Logs/ff13.log, optional native tombstone, Config/dxvk.conf, and device info into a shareable zip. */
    public static void shareLogZip(Activity act, AppSettings settings) {
        if (act == null) return;
        try {
            File logDir = resolveLogDir(act, settings);
            mergePendingNativeSession(logDir);

            File shareDir = emptyShareDir(act);
            String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new Date());
            String zipName = "ff13-log-" + stamp + ".zip";
            File zipFile = new File(shareDir, zipName);

            try (ZipOutputStream zos = new ZipOutputStream(new FileOutputStream(zipFile))) {
                zos.putNextEntry(new ZipEntry("device_info.txt"));
                zos.write((deviceBanner(act, settings) + "\n").getBytes(StandardCharsets.UTF_8));
                zos.closeEntry();

                addFileToZip(zos, masterLogFile(logDir), "Logs/ff13.log");
                addFileToZip(zos, new File(logDir, "last_crash_tombstone.pb"), "Logs/last_crash_tombstone.pb");
                // Include any DXVK Vulkan diagnostic logs (e.g. *_d3d9.log) written to Logs/
                if (logDir != null && logDir.isDirectory()) {
                    File[] extras = logDir.listFiles();
                    if (extras != null) {
                        for (File f : extras) {
                            if (f != null && f.isFile()) {
                                String n = f.getName();
                                if (n.endsWith("_d3d9.log") || n.startsWith("dxvk") || n.equals("lsfg.log") || n.equals("cheats.log")) {
                                    addFileToZip(zos, f, "Logs/" + n);
                                }
                            }
                        }
                    }
                }
                if (settings != null) {
                    addFileToZip(zos, new File(settings.configDir(), "dxvk.conf"), "Config/dxvk.conf");
                    addFileToZip(zos, new File(settings.configDir(), "dxvk_override.conf"), "Config/dxvk_override.conf");
                    File stateCache = new File(settings.dxvkCacheDir(), "app_process64.dxvk-cache");
                    if (stateCache.isFile() && stateCache.length() > 0 && stateCache.length() <= 16L * 1024L * 1024L) {
                        addFileToZip(zos, stateCache, "Cache/Dxvk/app_process64.dxvk-cache");
                    }
                }
            }

            shareZip(act, zipFile, "Final Fantasy XIII Log (" + BetaGate.displayVersion() + ")", Lang.t("Share FF13 Log"));
        } catch (Exception e) {
            Toast.makeText(act, Lang.f("Share Log failed: %s", e.getMessage()), Toast.LENGTH_LONG).show();
        }
    }

    private static void addFileToZip(ZipOutputStream zos, File src, String entryName) throws Exception {
        if (src == null || !src.isFile() || src.length() == 0) return;
        zos.putNextEntry(new ZipEntry(entryName));
        byte[] buf = new byte[32768];
        try (FileInputStream in = new FileInputStream(src)) {
            int n;
            while ((n = in.read(buf)) > 0) zos.write(buf, 0, n);
        }
        zos.closeEntry();
    }

    private static int copyLimited(InputStream in, File dst, int maxBytes) throws Exception {
        int total = 0;
        byte[] buf = new byte[16384];
        try (FileOutputStream out = new FileOutputStream(dst, false)) {
            int n;
            while (total < maxBytes && (n = in.read(buf, 0, Math.min(buf.length, maxBytes - total))) > 0) {
                out.write(buf, 0, n);
                total += n;
            }
        }
        return total;
    }

    private static String exitReasonName(int reason) {
        if (Build.VERSION.SDK_INT < 30) return String.valueOf(reason);
        switch (reason) {
            case ApplicationExitInfo.REASON_CRASH: return "JAVA_CRASH";
            case ApplicationExitInfo.REASON_CRASH_NATIVE: return "NATIVE_CRASH";
            case ApplicationExitInfo.REASON_ANR: return "ANR";
            case ApplicationExitInfo.REASON_LOW_MEMORY: return "LOW_MEMORY_OOM";
            case ApplicationExitInfo.REASON_SIGNALED: return "SIGNALED";
            case ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE: return "EXCESSIVE_RESOURCE";
            case ApplicationExitInfo.REASON_PERMISSION_CHANGE: return "PERMISSION_CHANGE";
            case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE: return "INIT_FAILURE";
            default: return "OTHER";
        }
    }

    private static byte[] readLimited(File f, int limit) throws Exception {
        int toRead = (int) Math.min(f.length(), (long) limit);
        byte[] out = new byte[toRead];
        try (BufferedInputStream in = new BufferedInputStream(new FileInputStream(f))) {
            int off = 0;
            while (off < toRead) {
                int n = in.read(out, off, toRead - off);
                if (n <= 0) break;
                off += n;
            }
            if (off < toRead) {
                byte[] trimmed = new byte[off];
                System.arraycopy(out, 0, trimmed, 0, off);
                return trimmed;
            }
        }
        return out;
    }

    private static void prependRawBytesLocked(File logDir, byte[] prefix) throws Exception {
        File master = masterLogFile(logDir);
        byte[] existing = new byte[0];
        if (master.isFile() && master.length() > 0) {
            int keep = Math.max(0, MAX_MASTER_BYTES - prefix.length);
            if (keep > 0) existing = readLimited(master, keep);
        }
        File tmp = new File(logDir, MASTER_NAME + ".tmp");
        try (FileOutputStream fos = new FileOutputStream(tmp, false)) {
            fos.write(prefix);
            if (existing.length > 0) fos.write(existing);
            fos.flush();
        }
        if (!tmp.renameTo(master)) {
            try (FileOutputStream fos = new FileOutputStream(master, false)) {
                fos.write(prefix);
                if (existing.length > 0) fos.write(existing);
                fos.flush();
            }
            tmp.delete();
        }
    }
}
