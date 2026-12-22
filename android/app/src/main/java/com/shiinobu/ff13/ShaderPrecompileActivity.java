package com.shiinobu.ff13;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ClipDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.LayerDrawable;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.system.Os;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;
import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Locale;

/**
 * Isolated :precompile Activity that probes the active Vulkan driver (System Stock or
 * custom Turnip/PanVK) for VK_EXT_graphics_pipeline_library (GPL) fast-linking and performs
 * a 1x post-install / post-driver-switch compilation of FF13's built-in SM3.0 shaders from
 * the user's own legal White_Data/ folder directly into vk_pipeline_cache_<driver>.bin.
 *
 * On non-GPL Vulkan 1.1/1.2 or older Mali drivers, records a .hybrid marker and hands off
 * directly to FF13Activity with zero delay (preserving the proven Hybrid Fallback path).
 */
public class ShaderPrecompileActivity extends Activity {
    public static final String EXTRA_GAME_DIR     = "game_dir";
    public static final String EXTRA_SAVE_DIR     = "save_dir";
    public static final String EXTRA_LAUNCH_AFTER = "launch_after";
    public static final String EXTRA_MODE         = "precompile_mode"; // 0=Full, 1=Quick (Ch.1)
    /** Automatic mandatory runs may reuse a compatible warm cache; the manual Settings button always starts clean. */
    public static final String EXTRA_ALLOW_DELTA  = "precompile_allow_delta";

    public interface ProgressCallback {
        void onProgress(int stage, int current, int total, int vs, int ps, int failed, String text);
    }

    public static native String nativeProbeGplSupport();
    public static native int    nativePrecompileWhiteData(String whiteDataDir, int mode, ProgressCallback cb);
    public static native void   nativeCancelPrecompile();

    private static final int BG       = 0xFF0F1219;
    private static final int CARD     = 0xFF1A1F2B;
    private static final int CARD_ALT = 0xFF141824;
    private static final int LINE     = 0xFF2B3448;
    private static final int ACCENT   = 0xFF38A4FF;
    private static final int TEXT     = 0xFFF2F4F8;
    private static final int SUB      = 0xFF9AA6BC;
    private static final int OK       = 0xFF5AD882;
    private static final int WARN     = 0xFFFFC15A;

    private AppSettings settings;
    private String gameDir;
    private String saveDir;
    private boolean launchAfter;
    private int mode;

    private TextView badgeView;
    private TextView titleView;
    private TextView statusView;
    private TextView pctView;
    private TextView countsView;
    private TextView elapsedView;
    private ProgressBar progressBar;
    private TextView actionBtn;

    private final Handler ui = new Handler(Looper.getMainLooper());
    private volatile boolean cancelledByUser = false;
    private volatile boolean finished = false;
    private long startMs = 0L;
    private long compileStartMs = 0L;
    private volatile int lastStage = 0;
    private volatile int lastCur = 0;
    private volatile int lastTotal = 0;

    private final Runnable elapsedTicker = new Runnable() {
        @Override
        public void run() {
            if (finished) return;
            updateTimeLabel();
            ui.postDelayed(this, 500L);
        }
    };

    private void updateTimeLabel() {
        if (elapsedView == null) return;
        long sec = Math.max(0L, (System.currentTimeMillis() - startMs) / 1000L);
        String el = String.format(Locale.ROOT, "%d:%02d", sec / 60L, sec % 60L);
        if (lastStage == 2 && compileStartMs > 0L && lastTotal > 0 && lastCur > 0 && lastCur < lastTotal) {
            long cMs = System.currentTimeMillis() - compileStartMs;
            if (cMs >= 3000L && lastCur >= Math.max(20, lastTotal / 100)) {
                long remSec = Math.max(1L, ((long) (lastTotal - lastCur) * cMs) / ((long) lastCur * 1000L));
                String rem = Lang.f("~%s left", String.format(Locale.ROOT, "%d:%02d", remSec / 60L, remSec % 60L));
                elapsedView.setText(el + "  \u00B7  " + rem);
                return;
            }
        }
        elapsedView.setText(Lang.f("Elapsed %s", el));
    }

    private static String formatCleanDriverBadge(String rawDriver, boolean isHybridPath) {
        String s = (rawDriver != null) ? rawDriver.trim() : "Vulkan GPU";
        String vkVer = "";
        int vkIdx = s.indexOf("Vk ");
        if (vkIdx >= 0) {
            int end = s.indexOf(')', vkIdx);
            vkVer = (end > vkIdx ? s.substring(vkIdx, end) : s.substring(vkIdx)).trim();
            vkVer = vkVer.replace("Vk ", "Vulkan ");
        }
        int par = s.indexOf('(');
        String gpu = (par > 0 ? s.substring(0, par) : s).trim();
        gpu = gpu.replace("(TM)", "").replace("  ", " ").trim();
        if (gpu.isEmpty()) gpu = "Vulkan GPU";
        StringBuilder out = new StringBuilder("\u25CF  ").append(gpu);
        if (!vkVer.isEmpty()) out.append("  \u00B7  ").append(vkVer);
        out.append(isHybridPath ? "  \u00B7  Standard" : "  \u00B7  Fast-Link");
        return out.toString();
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        FF13Log.installCrashHandler(this, "PRECOMPILE");
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (Build.VERSION.SDK_INT >= 21) {
            getWindow().setStatusBarColor(BG);
            getWindow().setNavigationBarColor(BG);
        }

        settings = new AppSettings(this);
        settings.ensureWorkspaceDirs(this);
        settings.applyEnvToProcess(this);
        configurePrecompileMemoryGuard();
        GpuDrivers.applyToGame(this, settings);
        configureDeltaPrecompile();

        gameDir = getIntent().getStringExtra(EXTRA_GAME_DIR);
        if (gameDir == null || gameDir.isEmpty()) gameDir = settings.gameDir();
        saveDir = getIntent().getStringExtra(EXTRA_SAVE_DIR);
        if (saveDir == null || saveDir.isEmpty()) saveDir = settings.savesDir(this).getAbsolutePath();
        launchAfter = getIntent().getBooleanExtra(EXTRA_LAUNCH_AFTER, true);
        mode = getIntent().getIntExtra(EXTRA_MODE, 0);

        buildUi();
        startMs = System.currentTimeMillis();
        ui.post(elapsedTicker);
        startPrecompileWorker();
    }

    @Override
    public void onBackPressed() {
        triggerCancel();
    }

    @Override
    protected void onDestroy() {
        finished = true;
        ui.removeCallbacksAndMessages(null);
        super.onDestroy();
    }

    private void configurePrecompileMemoryGuard() {
        boolean lowRam = AppSettings.isLowRamDevice(this);
        long totalMb = 0L;
        try {
            ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
            if (am != null) {
                ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
                am.getMemoryInfo(mi);
                totalMb = mi.totalMem / (1024L * 1024L);
            }
        } catch (Throwable ignored) {}
        try {
            Os.setenv("FF13_PRECOMPILE_LOW_RAM", lowRam ? "1" : "0", true);
        } catch (Throwable ignored) {}
        if (lowRam) {
            FF13Log.logEvent(this, settings, "PRECOMPILE",
                "Low-RAM guard active (totalMem=" + totalMb + " MB): capping compiler threads to 2");
        }
    }

    private void configureDeltaPrecompile() {
        boolean delta = getIntent().getBooleanExtra(EXTRA_ALLOW_DELTA, false)
            && settings.canDeltaPrecompile(this);
        try {
            Os.setenv("FF13_PRECOMPILE_DELTA", delta ? "1" : "0", true);
        } catch (Throwable ignored) {}
        if (delta) {
            File hyb = settings.gplHybridMarkerFile(this);
            FF13Log.logEvent(this, settings, "PRECOMPILE",
                "Delta pre-compile: keeping warm VkPipelineCache built for identical shaders ("
                + hyb.getName() + "); only new seed pipelines need a real compile");
        }
    }

    private void buildUi() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(BG);
        root.setGravity(Gravity.CENTER_VERTICAL);
        root.setPadding(dp(20), dp(28), dp(20), dp(28));

        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(22), dp(22), dp(22), dp(22));
        card.setBackground(roundBox(CARD, 20, LINE));
        root.addView(card, matchWrap());

        badgeView = text("\u25CF  Checking GPU driver...", 12f, ACCENT, true);
        badgeView.setSingleLine(true);
        badgeView.setEllipsize(TextUtils.TruncateAt.END);
        badgeView.setPadding(dp(12), dp(6), dp(12), dp(6));
        badgeView.setBackground(roundBox(CARD_ALT, 12, LINE));
        LinearLayout.LayoutParams bLp = wrap();
        bLp.bottomMargin = dp(16);
        card.addView(badgeView, bLp);

        titleView = text("Optimizing Shaders", 21f, TEXT, true);
        card.addView(titleView, matchWrap());

        TextView sub = text(
            "One-time setup for this GPU driver to make gameplay smoother. Please keep the screen on.",
            13.5f, 0xFFB8C2D4, false);
        sub.setLineSpacing(0f, 1.25f);
        sub.setPadding(0, dp(8), 0, dp(20));
        card.addView(sub, matchWrap());

        LinearLayout headerRow = new LinearLayout(this);
        headerRow.setOrientation(LinearLayout.HORIZONTAL);
        headerRow.setGravity(Gravity.BOTTOM);
        LinearLayout.LayoutParams hrLp = matchWrap();
        hrLp.bottomMargin = dp(10);

        statusView = text("Preparing...", 14.5f, TEXT, true);
        LinearLayout.LayoutParams stLp = new LinearLayout.LayoutParams(
            0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        headerRow.addView(statusView, stLp);

        pctView = text("0%", 22f, ACCENT, true);
        pctView.setPadding(dp(12), 0, 0, 0);
        headerRow.addView(pctView, wrap());
        card.addView(headerRow, hrLp);

        progressBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        progressBar.setMax(1000);
        progressBar.setIndeterminate(true);
        GradientDrawable pbTrack = roundBox(0xFF232B3D, 8, 0);
        GradientDrawable pbFill = roundBox(ACCENT, 8, 0);
        ClipDrawable pbClip = new ClipDrawable(pbFill, Gravity.START, ClipDrawable.HORIZONTAL);
        LayerDrawable pbDrawable = new LayerDrawable(new Drawable[] { pbTrack, pbClip });
        pbDrawable.setId(0, android.R.id.background);
        pbDrawable.setId(1, android.R.id.progress);
        progressBar.setProgressDrawable(pbDrawable);
        LinearLayout.LayoutParams pbLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(12));
        pbLp.bottomMargin = dp(14);
        card.addView(progressBar, pbLp);

        LinearLayout metaRow = new LinearLayout(this);
        metaRow.setOrientation(LinearLayout.HORIZONTAL);
        metaRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams mrLp = matchWrap();
        mrLp.bottomMargin = dp(22);

        countsView = text("Starting...", 13.5f, 0xFFD2DAE8, false);
        LinearLayout.LayoutParams cntLp = new LinearLayout.LayoutParams(
            0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        metaRow.addView(countsView, cntLp);

        elapsedView = text(Lang.f("Elapsed %s", "0:00"), 13f, SUB, false);
        elapsedView.setPadding(dp(10), 0, 0, 0);
        metaRow.addView(elapsedView, wrap());
        card.addView(metaRow, mrLp);

        actionBtn = text("Cancel", 14.5f, TEXT, true);
        actionBtn.setGravity(Gravity.CENTER);
        actionBtn.setPadding(dp(16), dp(13), dp(16), dp(13));
        actionBtn.setBackground(roundBox(CARD_ALT, 14, LINE));
        actionBtn.setOnClickListener(v -> triggerCancel());
        card.addView(actionBtn, matchWrap());

        setContentView(root);
    }

    private void triggerCancel() {
        if (cancelledByUser || finished) return;
        cancelledByUser = true;
        ui.post(() -> {
            if (actionBtn != null) {
                actionBtn.setText(Lang.t("Saving partial cache..."));
                actionBtn.setEnabled(false);
                actionBtn.setAlpha(0.6f);
            }
        });
        try {
            nativeCancelPrecompile();
        } catch (UnsatisfiedLinkError ignored) {}
    }

    private void startPrecompileWorker() {
        new Thread(() -> {
            String driverName = "Vulkan GPU";
            int probeRc = -1;
            try {
                System.loadLibrary("ff13_gpu_lsfg");
                System.loadLibrary("dxvk_d3d9");
                String probe = nativeProbeGplSupport();
                if (probe != null) {
                    int sep = probe.indexOf('|');
                    if (sep > 0) {
                        probeRc = Integer.parseInt(probe.substring(0, sep));
                        driverName = probe.substring(sep + 1);
                    }
                }
            } catch (Throwable t) {
                FF13Log.logEvent(this, settings, "PRECOMPILE", "Native load/probe error: " + t.getMessage());
                completeAndHandoff();
                return;
            }

            final String fDriver = driverName;
            final boolean isHybridPath = (probeRc == 0);
            if (probeRc < 0) {
                FF13Log.logEvent(this, settings, "PRECOMPILE", "Vulkan probe failed (" + probeRc + "): " + fDriver);
                completeAndHandoff();
                return;
            }

            final String badgeText = formatCleanDriverBadge(fDriver, isHybridPath);
            ui.post(() -> {
                badgeView.setText(badgeText);
                badgeView.setTextColor(isHybridPath ? ACCENT : OK);
            });

            final int[] lastVs = new int[] { 0 };
            final int[] lastPs = new int[] { 0 };
            final int[] lastFail = new int[] { 0 };
            File wd = AppSettings.resolveWhiteDataDir(new File(gameDir));
            int rc = nativePrecompileWhiteData(wd.getAbsolutePath(), 0,
                (stage, cur, total, vs, ps, failed, txt) -> {
                    lastVs[0] = vs;
                    lastPs[0] = ps;
                    lastFail[0] = failed;
                    if (stage == 2 && compileStartMs == 0L && total > 0) {
                        compileStartMs = System.currentTimeMillis();
                    }
                    lastStage = stage;
                    lastCur = cur;
                    lastTotal = total;
                    ui.post(() -> {
                        if (finished) return;
                        int pct = 0;
                        if (stage == 1 && total > 0) {
                            progressBar.setIndeterminate(false);
                            int p = Math.min(150, (int) ((cur * 150L) / total));
                            progressBar.setProgress(p);
                            pct = p / 10;
                            statusView.setText(Lang.t("Step 1/2  \u00B7  Scanning game files"));
                            countsView.setText(Lang.f("%,d / %,d files", cur, total));
                        } else if (stage == 2 && total > 0) {
                            progressBar.setIndeterminate(false);
                            int p = 150 + Math.min(840, (int) ((cur * 840L) / total));
                            progressBar.setProgress(p);
                            pct = Math.min(99, p / 10);
                            statusView.setText(Lang.t("Step 2/2  \u00B7  Compiling shaders"));
                            countsView.setText(Lang.f("%,d / %,d shaders", cur, total));
                        } else if (stage == 3) {
                            progressBar.setIndeterminate(false);
                            progressBar.setProgress(990);
                            pct = 99;
                            statusView.setText(Lang.t("Saving shader cache..."));
                            countsView.setText(Lang.f("%,d shaders compiled", Math.max(cur, vs + ps)));
                        } else if (stage >= 4) {
                            progressBar.setIndeterminate(false);
                            progressBar.setProgress(1000);
                            pct = 100;
                            pctView.setTextColor(OK);
                            statusView.setText(Lang.t("Done!"));
                            countsView.setText(Lang.t("Launching game..."));
                        } else {
                            statusView.setText(Lang.t("Preparing..."));
                        }
                        pctView.setText(pct + "%");
                        updateTimeLabel();
                    });
                });

            long sec = Math.max(1L, (System.currentTimeMillis() - startMs) / 1000L);
            String gplPrefix = settings.precompileMarkerPrefix();
            String hybPrefix = settings.hybridPrecompileMarkerPrefix(this);
            boolean readyToLaunch = false;
            if (rc == 0) {
                String summary = String.format(Locale.ROOT, "%s \u00B7 %d shaders (%ds) \u00B7 %s",
                    gplPrefix, lastVs[0] + lastPs[0], sec, fDriver);
                try { settings.gplHybridMarkerFile(this).delete(); } catch (Exception ignored) {}
                writeMarker(settings.gplPrecompileMarkerFile(this), summary);
                FF13Log.logEvent(this, settings, "PRECOMPILE", "Complete (GPL Full): " + summary);
                readyToLaunch = true;
            } else if (rc == 2) {
                String summary = String.format(Locale.ROOT, "%s \u00B7 Hybrid %d pipelines (%ds) \u00B7 %s",
                    hybPrefix, lastVs[0], sec, fDriver);
                try { settings.gplPrecompileMarkerFile(this).delete(); } catch (Exception ignored) {}
                writeMarker(settings.gplHybridMarkerFile(this), summary);
                FF13Log.logEvent(this, settings, "PRECOMPILE", "Complete (Hybrid Full): " + summary);
                readyToLaunch = true;
            } else if (rc == 4) {
                // Watchdog: the driver stopped returning from pipeline creation. The cache built so far is
                // saved; write the marker so the mandatory pre-compile does not restart on every launch.
                String summary = String.format(Locale.ROOT, "%s \u00B7 Hybrid %d pipelines, %d skipped (driver stalled, %ds) \u00B7 %s",
                    hybPrefix, lastVs[0], lastFail[0], sec, fDriver);
                try { settings.gplPrecompileMarkerFile(this).delete(); } catch (Exception ignored) {}
                writeMarker(settings.gplHybridMarkerFile(this), summary);
                FF13Log.logEvent(this, settings, "PRECOMPILE", "Complete with watchdog stop: " + summary);
                readyToLaunch = true;
            } else if (rc == 5) {
                String summary = hybPrefix + " \u00B7 " + AppSettings.ON_DEMAND_MARKER_TAG + " \u00B7 " + fDriver;
                try { settings.gplPrecompileMarkerFile(this).delete(); } catch (Exception ignored) {}
                writeMarker(settings.gplHybridMarkerFile(this), summary);
                FF13Log.logEvent(this, settings, "PRECOMPILE", "Complete (PowerVR On-Demand Async): " + summary);
                readyToLaunch = true;
            } else if (rc == 3) {
                String summary = hybPrefix + " \u00B7 Hybrid (GPL auto-disabled) \u00B7 " + fDriver;
                try { settings.gplPrecompileMarkerFile(this).delete(); } catch (Exception ignored) {}
                writeMarker(settings.gplHybridMarkerFile(this), summary);
                FF13Log.logEvent(this, settings, "PRECOMPILE", summary);
                readyToLaunch = true;
            } else if (rc == 1) {
                FF13Log.logEvent(this, settings, "PRECOMPILE",
                    String.format(Locale.ROOT, "Cancelled at VS=%d PS=%d (%ds); partial cache saved, returning to Launcher.",
                        lastVs[0], lastPs[0], sec));
            } else {
                FF13Log.logEvent(this, settings, "PRECOMPILE", "Ended with rc=" + rc + " (" + fDriver + ")");
            }

            final boolean doLaunch = launchAfter && readyToLaunch;
            ui.postDelayed(() -> completeAndHandoff(doLaunch), 250L);
        }, "ff13-precompile").start();
    }

    private void writeMarker(File f, String line) {
        try {
            File p = f.getParentFile();
            if (p != null) p.mkdirs();
            try (FileOutputStream out = new FileOutputStream(f, false)) {
                out.write((line + "\n").getBytes(StandardCharsets.UTF_8));
                out.flush();
            }
        } catch (Exception ignored) {}
    }

    private void completeAndHandoff() {
        completeAndHandoff(false);
    }

    private void completeAndHandoff(boolean launchGameNow) {
        if (finished) return;
        finished = true;
        ui.removeCallbacks(elapsedTicker);
        GpuDrivers.endedOnPurpose(this);
        if (launchGameNow) {
            Intent intent = new Intent(this, FF13Activity.class);
            intent.putExtra("game_dir", gameDir);
            intent.putExtra("save_dir", saveDir);
            startActivity(intent);
        } else if (launchAfter) {
            // Cancelled mandatory pre-compile before launch: return cleanly to LauncherActivity.
            Intent back = new Intent(this, LauncherActivity.class);
            back.addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_SINGLE_TOP);
            startActivity(back);
        }
        finish();
        // Reclaim 100% of :precompile Vulkan/driver memory immediately after Activity handoff.
        ui.postDelayed(() -> Process.killProcess(Process.myPid()), 300L);
    }

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }

    private LinearLayout.LayoutParams matchWrap() {
        return new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
    }

    private LinearLayout.LayoutParams wrap() {
        return new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
    }

    private TextView text(String s, float sp, int color, boolean bold) {
        TextView tv = new TextView(this);
        tv.setText(Lang.t(s));
        tv.setTextSize(sp);
        tv.setTextColor(color);
        if (bold) tv.setTypeface(Typeface.DEFAULT_BOLD);
        return tv;
    }

    private GradientDrawable roundBox(int fill, int radiusDp, int strokeColor) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(dp(radiusDp));
        if (strokeColor != 0) d.setStroke(dp(1), strokeColor);
        return d;
    }
}
