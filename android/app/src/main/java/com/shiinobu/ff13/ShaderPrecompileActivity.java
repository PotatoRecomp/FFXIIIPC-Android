package com.shiinobu.ff13;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.system.Os;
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
    private TextView countsView;
    private TextView elapsedView;
    private ProgressBar progressBar;
    private TextView actionBtn;

    private final Handler ui = new Handler(Looper.getMainLooper());
    private volatile boolean cancelledByUser = false;
    private volatile boolean finished = false;
    private long startMs = 0L;

    private final Runnable elapsedTicker = new Runnable() {
        @Override
        public void run() {
            if (finished) return;
            long sec = Math.max(0L, (System.currentTimeMillis() - startMs) / 1000L);
            if (elapsedView != null) {
                elapsedView.setText(String.format(Locale.ROOT, "Elapsed: %d:%02d", sec / 60L, sec % 60L));
            }
            ui.postDelayed(this, 500L);
        }
    };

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
        boolean lowRam = false;
        long totalMb = 0L;
        try {
            ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
            if (am != null) {
                ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
                am.getMemoryInfo(mi);
                totalMb = mi.totalMem / (1024L * 1024L);
                if (am.isLowRamDevice() || (mi.totalMem > 0L && mi.totalMem <= 4608L * 1024L * 1024L)) {
                    lowRam = true;
                }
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

    private void buildUi() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(BG);
        root.setGravity(Gravity.CENTER_VERTICAL);
        root.setPadding(dp(22), dp(28), dp(22), dp(28));

        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(20), dp(20), dp(20), dp(20));
        card.setBackground(roundBox(CARD, 18, LINE));
        root.addView(card, matchWrap());

        badgeView = text("PROBING VULKAN DRIVER...", 11.5f, ACCENT, true);
        badgeView.setPadding(dp(10), dp(4), dp(10), dp(4));
        badgeView.setBackground(roundBox(CARD_ALT, 10, LINE));
        LinearLayout.LayoutParams bLp = wrap();
        bLp.bottomMargin = dp(12);
        card.addView(badgeView, bLp);

        titleView = text("Pre-Compiling All Built-In Shaders (1\u00D7 Required)", 18f, TEXT, true);
        card.addView(titleView, matchWrap());

        TextView sub = text(
            "Compiles all Square Enix SM3.0 shaders from your White_Data/ into GPU machine code once per driver " +
            "for smooth stutter-free gameplay across all chapters.",
            12.5f, SUB, false);
        sub.setPadding(0, dp(6), 0, dp(16));
        card.addView(sub, matchWrap());

        progressBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        progressBar.setMax(1000);
        progressBar.setIndeterminate(true);
        LinearLayout.LayoutParams pbLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(10));
        pbLp.bottomMargin = dp(12);
        card.addView(progressBar, pbLp);

        statusView = text("Initializing Vulkan driver...", 13.5f, TEXT, false);
        card.addView(statusView, matchWrap());

        countsView = text("VS: 0  \u00B7  PS: 0", 12.5f, SUB, false);
        countsView.setPadding(0, dp(4), 0, dp(2));
        card.addView(countsView, matchWrap());

        elapsedView = text("Elapsed: 0:00", 12f, SUB, false);
        elapsedView.setPadding(0, 0, 0, dp(18));
        card.addView(elapsedView, matchWrap());

        actionBtn = text("Cancel (Return to Launcher)", 14f, TEXT, true);
        actionBtn.setGravity(Gravity.CENTER);
        actionBtn.setPadding(dp(16), dp(12), dp(16), dp(12));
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
                actionBtn.setText("Saving partial cache...");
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

            if (isHybridPath) {
                ui.post(() -> {
                    badgeView.setText("\u25CF  HYBRID CACHE PRE-WARM \u00B7 " + fDriver);
                    badgeView.setTextColor(WARN);
                    titleView.setText("Pre-Warming Hybrid GPU Cache (Non-GPL Driver)");
                });
            } else {
                ui.post(() -> {
                    badgeView.setText("\u25CF  GPL FAST-LINK ACTIVE \u00B7 " + fDriver);
                    badgeView.setTextColor(OK);
                });
            }

            final int[] lastVs = new int[] { 0 };
            final int[] lastPs = new int[] { 0 };
            final int[] lastFail = new int[] { 0 };
            File wd = AppSettings.resolveWhiteDataDir(new File(gameDir));
            int rc = nativePrecompileWhiteData(wd.getAbsolutePath(), 0,
                (stage, cur, total, vs, ps, failed, txt) -> {
                    lastVs[0] = vs;
                    lastPs[0] = ps;
                    lastFail[0] = failed;
                    ui.post(() -> {
                        if (finished) return;
                        if (stage == 1 && total > 0) {
                            progressBar.setIndeterminate(false);
                            int p = Math.min(200, (int) ((cur * 200L) / total));
                            progressBar.setProgress(p);
                        } else if (stage == 2 && total > 0) {
                            progressBar.setIndeterminate(false);
                            int p = 200 + Math.min(780, (int) ((cur * 780L) / total));
                            progressBar.setProgress(p);
                        } else if (stage >= 3) {
                            progressBar.setIndeterminate(false);
                            progressBar.setProgress(1000);
                        }
                        statusView.setText(txt);
                        String pctStr = (stage == 2 && total > 0)
                            ? String.format(Locale.ROOT, " (%d%%)", (int) ((cur * 100L) / total))
                            : "";
                        if (isHybridPath && stage >= 2) {
                            countsView.setText(String.format(Locale.ROOT,
                                "Pipelines: %d%s", vs, pctStr));
                        } else {
                            countsView.setText(String.format(Locale.ROOT,
                                "VS: %d  \u00B7  PS: %d%s%s",
                                vs, ps, pctStr, failed > 0 ? ("  \u00B7  Skip: " + failed) : ""));
                        }
                    });
                });

            long sec = Math.max(1L, (System.currentTimeMillis() - startMs) / 1000L);
            String mPrefix = settings.precompileMarkerPrefix();
            boolean readyToLaunch = false;
            if (rc == 0) {
                String summary = String.format(Locale.ROOT, "%s \u00B7 %d shaders (%ds) \u00B7 %s",
                    mPrefix, lastVs[0] + lastPs[0], sec, fDriver);
                try { settings.gplHybridMarkerFile(this).delete(); } catch (Exception ignored) {}
                writeMarker(settings.gplPrecompileMarkerFile(this), summary);
                FF13Log.logEvent(this, settings, "PRECOMPILE", "Complete (GPL Full): " + summary);
                readyToLaunch = true;
            } else if (rc == 2) {
                String summary = String.format(Locale.ROOT, "%s \u00B7 Hybrid %d pipelines (%ds) \u00B7 %s",
                    mPrefix, lastVs[0], sec, fDriver);
                try { settings.gplPrecompileMarkerFile(this).delete(); } catch (Exception ignored) {}
                writeMarker(settings.gplHybridMarkerFile(this), summary);
                FF13Log.logEvent(this, settings, "PRECOMPILE", "Complete (Hybrid Full): " + summary);
                readyToLaunch = true;
            } else if (rc == 3) {
                String summary = mPrefix + " \u00B7 Hybrid (GPL auto-disabled) \u00B7 " + fDriver;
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
        tv.setText(s);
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
