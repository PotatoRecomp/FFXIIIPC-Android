package com.shiinobu.ff13;

import android.content.Intent;
import android.content.IntentFilter;
import android.graphics.Color;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.util.DisplayMetrics;
import android.view.ViewGroup;
import android.widget.RelativeLayout;
import org.libsdl.app.SDLActivity;

public class FF13Activity extends SDLActivity {
    public static native void    nativeSetTouchInput(float lsx, float lsy, float rsx, float rsy,
                                                     int btnMask, int camDx, int camDy);
    public static native void    nativeSetKeyMap(int[] dikMap);
    public static native void    nativeSetCameraSens(float sens);
    public static native void    nativeSetAudioVolume(float vol);
    public static native void    nativeSetFpsCap(int fpsCap);
    public static native float   nativeGetFps();
    public static native float   nativeGetFrameTimeMs();
    public static native int     nativeGetTelemetry(float[] outStats, float[] outFtHistory);
    public static native int     nativeHasPhysicalGamepad();
    public static native String  nativeGetGpuDriverName();
    public static native void    nativeSetLsfgConfig(int mult, int flowScale, boolean perfMode, String dllPath);
    public static native void    nativeSetLsfgMaxHeight(int maxHeight);
    public static native void    nativeSetLsfgTargetFps(int fps);
    public static native void    nativeSetLsfgBypassFmv(boolean enabled);
    public static native String  nativeValidateLsfgDll(String dllPath);
    public static native String  nativeGetLsfgStatus();
    public static native float   nativeGetLsfgOutputFps();
    public static native void    nativeSetFsrConfig(int mode, int sharpnessPct);
    public static native void    nativeSetThermalLevel(int level, boolean controlEnabled, int tempTenths, int osStatus);
    public static native void    nativeSetAppPaused(boolean paused);
    public static native void    nativeSetGamePaused(boolean paused);
    public static native int     nativeIsBinkPlaying();
    public static native int     nativeIsBinkDummy();
    public static native void    nativeSkipDummyFmv(boolean menuOpen);
    public static native int     nativeGetShaderCompilePending();
    public static native boolean nativeIsGpuLost();
    public static native void    nativeSetGfxOpts(int shadows, boolean bloom, boolean dof, boolean blur,
                                                  boolean volLight, boolean postfx, int lightingMode,
                                                  boolean particles, boolean fog, int texFilter, int mipLodBias,
                                                  int drawDistance);
    public static native void    nativeSetAudioPerfMode(int mode);
    public static native void    nativeSetFramePacerUnlock(boolean unlock);
    public static native void    nativeSetCheatOpts(boolean masterEnabled, boolean traceLog,
                                                    boolean godMode, boolean oneHitKill, int damageMult,
                                                    boolean maxStats, boolean maxGil, boolean maxCp,
                                                    int cpMult, int itemDrops, boolean infTp,
                                                    int gameSpeedPct, boolean quickShift, boolean betterCamera,
                                                    boolean sevenAccessories);
    public static native int     nativeAccessoryPage();
    public static native void    nativeSwitchAccessoryPage();
    public static native void    nativeReloadMods(boolean gateOn, String planPath);
    public static native byte[]  nativeGetModsProblems();
    public static native void    nativeDumpCheatStats(String reason);
    public static native void    nativeFlushLog();

    private AppSettings settings;
    private AppSettings.RestartSnapshot launchSnapshot;
    private TouchOverlayView touchOverlay;
    private LayoutEditor layoutEditor;
    private boolean menuPaused = false;
    private boolean inLayoutEditor = false;
    private boolean horPlus = false; // this session renders wider than 16:9

    private AudioManager audioManager;
    private AudioFocusRequest audioFocusRequest;
    private boolean audioFocusDucked = false;
    private boolean audioFocusLost = false;

    // Native NDK ADPF (d3d9_bridge.cpp) tracks T1 + DxvkCsThread per frame directly.
    private final Handler thermalHandler = new Handler(Looper.getMainLooper());
    private final long createdAt = android.os.SystemClock.elapsedRealtime();
    private final Runnable thermalPoller = new Runnable() {
        @Override
        public void run() {
            if (handleGpuLost()) return;
            pollThermal();
            thermalHandler.postDelayed(this, 2000);
        }
    };

    private final AudioManager.OnAudioFocusChangeListener audioFocusListener = focusChange -> {
        if (focusChange == AudioManager.AUDIOFOCUS_LOSS ||
            focusChange == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT) {
            audioFocusLost = true;
            audioFocusDucked = false;
            applyEffectiveAudioVolume();
        } else if (focusChange == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK) {
            audioFocusLost = false;
            audioFocusDucked = true;
            applyEffectiveAudioVolume();
        } else if (focusChange == AudioManager.AUDIOFOCUS_GAIN) {
            audioFocusLost = false;
            audioFocusDucked = false;
            applyEffectiveAudioVolume();
        }
    };

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL2", "ff13_gpu_lsfg", "dxvk_d3d9", "main" };
    }

    @Override
    protected String[] getArguments() {
        String gameDir = getIntent().getStringExtra("game_dir");
        String saveDir = getIntent().getStringExtra("save_dir");
        if (gameDir == null || gameDir.isEmpty()) {
            gameDir = settings != null ? settings.gameDir() : AppSettings.DEFAULT_GAME_DIR;
        }
        if (saveDir == null || saveDir.isEmpty()) {
            saveDir = settings != null ? settings.savesDir(this).getAbsolutePath() : AppSettings.saveDir(this);
        }
        return new String[] { gameDir, saveDir };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        FF13Log.installCrashHandler(this, "GAME_JAVA");
        settings = new AppSettings(this);
        settings.reloadIfChanged();
        launchSnapshot = settings.captureRestartSnapshot();
        settings.ensureWorkspaceDirs(this);
        FF13Log.mergePendingNativeSession(FF13Log.resolveLogDir(this, settings));
        FF13Log.recordProcessExitReasons(this, settings);
        settings.applyEnvToProcess(this);
        applyHorPlus();
        CheatGate.get(this).applyEnvToProcess();
        ModsGate.get(this).applyEnvToProcess();
        GpuDrivers.applyToGame(this, settings);

        super.onCreate(savedInstanceState);
        audioManager = (AudioManager) getSystemService(AUDIO_SERVICE);

        if (mLayout != null) {
            mLayout.setBackgroundColor(Color.BLACK);
            applySurfaceAspectMode();

            touchOverlay = new TouchOverlayView(this, settings);
            RelativeLayout.LayoutParams lp = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            );
            mLayout.addView(touchOverlay, lp);

            layoutEditor = new LayoutEditor(this, touchOverlay, settings, () -> {
                inLayoutEditor = false;
                touchOverlay.reloadFromSettings();
                applyLiveNativeSettings();
                setMenuPaused(false);
            });
            mLayout.addView(layoutEditor.view(), new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            ));

            touchOverlay.setListener(new TouchOverlayView.Listener() {
                @Override public void onOpenMenu() {
                    openInGameSettings();
                }
                @Override public void onEditSelectionChanged(String key, String label, float scale, boolean hidden, boolean canHide) {
                    if (layoutEditor != null) layoutEditor.onSelectionChanged(key, label, scale, hidden, canHide);
                }
                @Override public void onEditDragStateChanged(boolean dragging) {
                    if (layoutEditor != null) layoutEditor.onDragStateChanged(dragging);
                }
            });

            mLayout.addView(new OpeningScreen(this), new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            ));
        }

        applyLiveNativeSettings();
    }

    @Override
    protected void onResume() {
        super.onResume();
        requestGameAudioFocus();
        try {
            nativeSetAppPaused(false);
            if (menuPaused) {
                nativeSetGamePaused(true);
            }
        } catch (UnsatisfiedLinkError ignored) {}
        applyLiveNativeSettings();
        applySurfaceAspectMode();
        thermalHandler.removeCallbacks(thermalPoller);
        thermalHandler.postDelayed(thermalPoller, 1000);
    }

    @Override
    protected void onPause() {
        thermalHandler.removeCallbacks(thermalPoller);
        if (touchOverlay != null) touchOverlay.clearTouchState();
        try {
            nativeSetAppPaused(true);
        } catch (UnsatisfiedLinkError ignored) {}
        abandonGameAudioFocus();
        super.onPause();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applySurfaceAspectMode();
        } else if (touchOverlay != null) {
            touchOverlay.clearTouchState();
        }
    }

    /** Early enough that no progress is lost. */
    private static final int REQ_PICK_SAVE = 2001;
    private static final long GPU_LOST_AUTO_RESTART_MS = 60_000L;
    /** A second failure within this time is shown to the player instead of restarting in a loop. */
    private static final long GPU_LOST_REPEAT_MS = 10 * 60_000L;

    /** The driver stopped working in this process. Restarts right after the start, later it asks. */
    private boolean handleGpuLost() {
        try {
            if (!nativeIsGpuLost()) return false;
        } catch (UnsatisfiedLinkError e) {
            return false;
        }
        long now = System.currentTimeMillis();
        long uptime = android.os.SystemClock.elapsedRealtime() - createdAt;
        long sinceLast = now - settings.gpuLostRestartAt();
        boolean auto = uptime < GPU_LOST_AUTO_RESTART_MS && (sinceLast < 0 || sinceLast > GPU_LOST_REPEAT_MS);
        FF13Log.logEvent(this, settings, "GPU LOST",
            "VK_ERROR_DEVICE_LOST " + uptime / 1000 + " s after the start, " + (auto ? "restarting" : "asking the player"));
        if (auto) {
            settings.setGpuLostRestartAt(now);
            restartGame();
            return true;
        }
        inLayoutEditor = true;
        setMenuPaused(true);
        new android.app.AlertDialog.Builder(this)
            .setTitle(Lang.t("The GPU stopped responding"))
            .setMessage(Lang.t("The game cannot go on and has to be restarted. Progress since your last save is lost. "
                + "If this happens often, lower the resolution or switch the GPU driver."))
            .setCancelable(false)
            .setPositiveButton(Lang.t("Restart Now"), (d, w) -> restartGame())
            .setNegativeButton(Lang.t("Exit Game"), (d, w) -> exitGame())
            .show();
        return true;
    }

    private void restartGame() {
        try { nativeDumpCheatStats("restart"); } catch (UnsatisfiedLinkError ignored) {}
        try { nativeFlushLog(); } catch (UnsatisfiedLinkError ignored) {}
        GpuDrivers.endedOnPurpose(this);
        Intent ri = new Intent(this, LauncherActivity.class);
        ri.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TOP);
        ri.putExtra(LauncherActivity.EXTRA_RESTART, true);
        ri.putExtra(LauncherActivity.EXTRA_OLD_PID, android.os.Process.myPid());
        startActivity(ri);
        finish();
        android.os.Process.killProcess(android.os.Process.myPid());
    }

    private void exitGame() {
        try { nativeDumpCheatStats("exit"); } catch (UnsatisfiedLinkError ignored) {}
        try { nativeFlushLog(); } catch (UnsatisfiedLinkError ignored) {}
        GpuDrivers.endedOnPurpose(this);
        finishAndRemoveTask();
        android.os.Process.killProcess(android.os.Process.myPid());
    }

    private void pollThermal() {
        if (settings == null) return;
        int thermalStatus = 0;
        if (Build.VERSION.SDK_INT >= 29) {
            try {
                PowerManager pm = (PowerManager) getSystemService(POWER_SERVICE);
                if (pm != null) thermalStatus = pm.getCurrentThermalStatus();
            } catch (Exception ignored) {}
        }

        // Map Android PowerManager thermal status (0=NONE, 1=LIGHT, 2=MODERATE, 3=SEVERE, 4+=CRITICAL)
        // to native backoff level (0=normal, 1=moderate, 2=severe, 3=critical).
        int backoffLevel = 0;
        if (thermalStatus >= 4) backoffLevel = 3;
        else if (thermalStatus == 3) backoffLevel = 2;
        else if (thermalStatus == 2) backoffLevel = 1;

        float tempC = 0f;
        int batteryPct = -1;
        try {
            Intent bi = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
            if (bi != null) {
                int tenths = bi.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0);
                if (tenths > 0) tempC = tenths / 10.0f;
                int lvl = bi.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
                int scl = bi.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
                if (lvl >= 0 && scl > 0) batteryPct = Math.round(lvl * 100.0f / scl);
            }
        } catch (Exception ignored) {}

        // Also engage gentle backoff if battery sensor exceeds 43 C even before OS thermal triggers
        if (tempC >= 46.0f && backoffLevel < 2) backoffLevel = 2;
        else if (tempC >= 43.0f && backoffLevel < 1) backoffLevel = 1;

        int tempTenths = Math.round(tempC * 10.0f);
        try {
            nativeSetThermalLevel(backoffLevel, settings.thermalControl(), tempTenths, thermalStatus);
        } catch (UnsatisfiedLinkError ignored) {}

        if (touchOverlay != null) {
            touchOverlay.setThermalInfo(tempC, backoffLevel, batteryPct);
        }
    }

    @SuppressWarnings("deprecation")
    private void requestGameAudioFocus() {
        if (audioManager == null) return;
        try {
            if (Build.VERSION.SDK_INT >= 26) {
                if (audioFocusRequest == null) {
                    AudioAttributes attrs = new AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_GAME)
                        .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
                        .build();
                    audioFocusRequest = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                        .setAudioAttributes(attrs)
                        .setOnAudioFocusChangeListener(audioFocusListener)
                        .build();
                }
                audioManager.requestAudioFocus(audioFocusRequest);
            } else {
                audioManager.requestAudioFocus(audioFocusListener, AudioManager.STREAM_MUSIC, AudioManager.AUDIOFOCUS_GAIN);
            }
        } catch (Exception ignored) {}
    }

    @SuppressWarnings("deprecation")
    private void abandonGameAudioFocus() {
        if (audioManager == null) return;
        try {
            if (Build.VERSION.SDK_INT >= 26 && audioFocusRequest != null) {
                audioManager.abandonAudioFocusRequest(audioFocusRequest);
            } else {
                audioManager.abandonAudioFocus(audioFocusListener);
            }
        } catch (Exception ignored) {}
    }

    private void applyEffectiveAudioVolume() {
        if (settings == null) return;
        float vol = settings.effectiveAudioVolume();
        if (audioFocusLost) vol = 0.0f;
        else if (audioFocusDucked) vol *= 0.25f;
        try {
            nativeSetAudioVolume(vol);
        } catch (UnsatisfiedLinkError ignored) {}
    }

    /** Size of the game window in landscape. Android keeps it away from the front camera. */
    private int[] windowSize() {
        android.view.Display d = getWindowManager().getDefaultDisplay();
        DisplayMetrics dm = new DisplayMetrics();
        d.getRealMetrics(dm);
        int camera = 0;
        if (Build.VERSION.SDK_INT >= 29 && d.getCutout() != null) {
            android.view.DisplayCutout c = d.getCutout();
            camera = dm.widthPixels > dm.heightPixels
                ? c.getSafeInsetLeft() + c.getSafeInsetRight() : c.getSafeInsetTop() + c.getSafeInsetBottom();
        }
        return new int[] { Math.max(dm.widthPixels, dm.heightPixels) - camera, Math.min(dm.widthPixels, dm.heightPixels) };
    }

    /** Widescreen Hor+: the game renders in the shape of its window. Screens that are not wider than 16:9 stay as they are. */
    private void applyHorPlus() {
        int[] win = windowSize();
        horPlus = settings.aspectMode() == AppSettings.ASPECT_HOR_PLUS && win[0] * 9 > win[1] * 16 * 1.01f;
        try {
            android.system.Os.setenv("FF13_WIDE", horPlus ? "1" : "0", true);
            if (!horPlus) return;
            int width = Math.round((float) settings.resHeight() * win[0] / win[1] / 8f) * 8;
            android.system.Os.setenv("FF13_WIDTH", String.valueOf(width), true);
        } catch (android.system.ErrnoException e) {
            horPlus = false;
            android.util.Log.e("FF13Activity", "Hor+ not applied", e);
        }
    }

    private int lastSurfaceBufW = 0;
    private int lastSurfaceBufH = 0;

    private void applySurfaceAspectMode() {
        if (mSurface == null || settings == null) return;
        DisplayMetrics dm = new DisplayMetrics();
        getWindowManager().getDefaultDisplay().getRealMetrics(dm);
        int sw = Math.max(dm.widthPixels, dm.heightPixels);
        int sh = Math.min(dm.widthPixels, dm.heightPixels);
        if (sw <= 0 || sh <= 0) return;

        int viewW, viewH;
        RelativeLayout.LayoutParams slp;
        if (horPlus) { // until the restart, whatever is chosen now
            int[] win = windowSize();
            viewW = win[0];
            viewH = win[1];
            slp = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            );
        } else if (settings.aspectMode() != AppSettings.ASPECT_FILL) {
            int fitW = Math.min(sw, Math.round(sh * 16f / 9f));
            int fitH = Math.min(sh, Math.round(sw * 9f / 16f));
            viewW = fitW;
            viewH = fitH;
            slp = new RelativeLayout.LayoutParams(fitW, fitH);
            slp.addRule(RelativeLayout.CENTER_IN_PARENT);
        } else {
            viewW = sw;
            viewH = sh;
            slp = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            );
        }
        mSurface.setLayoutParams(slp);

        /* Match Vulkan swapchain buffer size to internal render resolution when FSR/LSFG are off
         * so Android HWC hardware-scales to panel resolution at 0 GPU cost (cuts swapchain VRAM &
         * present fill-rate 4-5x on mobile TBDR GPUs). Cap output when FSR/LSFG are active so
         * 2K+ panels never force bloated swapchains for 540p/720p rendering. */
        int resW = Math.max(320, settings.resWidth());
        int resH = Math.max(180, settings.resHeight());
        boolean wantUpscaleHeadroom = (settings.fsrMode() > AppSettings.FSR_OFF);
        int targetH;
        if (!wantUpscaleHeadroom) {
            targetH = Math.min(viewH, resH);
        } else {
            int capH = (resH <= 540) ? 720 : 1080;
            targetH = Math.min(viewH, Math.max(resH, capH));
        }
        int bufH = Math.max(180, targetH & ~1);
        int bufW = Math.max(320, Math.round((float) bufH * (float) viewW / (float) viewH) & ~1);
        if (bufW > viewW) bufW = viewW & ~1;
        if (bufH > viewH) bufH = viewH & ~1;
        if (bufW != lastSurfaceBufW || bufH != lastSurfaceBufH) {
            lastSurfaceBufW = bufW;
            lastSurfaceBufH = bufH;
            try {
                mSurface.getHolder().setFixedSize(bufW, bufH);
                android.util.Log.i("FF13Activity", "SurfaceView fixed buffer: " + bufW + "x" + bufH
                    + " (render=" + resW + "x" + resH + ", view=" + viewW + "x" + viewH
                    + ", fsr=" + settings.fsrMode() + ", lsfg=" + settings.lsfgMultiplier() + "x)");
            } catch (Throwable ignored) {}
        }
        mSurface.requestLayout();
    }

    private void applyLiveNativeSettings() {
        if (settings == null) return;
        try {
            nativeSetKeyMap(settings.keyMap());
            nativeSetCameraSens(settings.touchCameraSens());
            applyEffectiveAudioVolume();
            nativeSetAudioPerfMode(settings.audioPerfMode());
            nativeSetFpsCap(settings.fpsCap());
            nativeSetFramePacerUnlock(settings.unlockFramePacer());
            nativeSetGfxOpts(
                settings.gfxShadowsMode(),
                settings.gfxBloom(),
                settings.gfxDof(),
                settings.gfxBlur(),
                settings.gfxVolLight(),
                settings.gfxPostFx(),
                settings.gfxLightingMode(),
                settings.gfxParticles(),
                settings.gfxFog(),
                settings.gfxTexFilter(),
                settings.gfxMipLodBias(),
                settings.gfxDrawDistance()
            );
            nativeSetFsrConfig(settings.fsrMode(), settings.fsrSharpness());
            nativeSetLsfgBypassFmv(settings.lsfgBypassFmv());
            nativeSetLsfgMaxHeight(settings.lsfgMaxHeight());
            nativeSetLsfgTargetFps(settings.lsfgTargetFps());
            nativeSetLsfgConfig(
                settings.lsfgMultiplier(),
                settings.lsfgFlowScale(),
                settings.lsfgPerfMode(),
                settings.resolveLsfgDll(this)
            );
            CheatGate.get(this).applyLiveNative();
            ModsGate.get(this).applyLiveNative();
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    private void setMenuPaused(boolean paused) {
        menuPaused = paused;
        try {
            nativeSetGamePaused(paused);
        } catch (UnsatisfiedLinkError ignored) {}
    }

    private void openInGameSettings() {
        if (touchOverlay != null) touchOverlay.clearTouchState();
        inLayoutEditor = false;
        setMenuPaused(true);
        android.app.Dialog dlg = SettingsDialog.show(this, settings, launchSnapshot, new SettingsDialog.Callbacks() {
            @Override public void onSettingsChanged() {
                applySurfaceAspectMode();
                applyLiveNativeSettings();
                if (touchOverlay != null) touchOverlay.reloadFromSettings();
            }
            @Override public void onRequestImportSave() {
                Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                i.addCategory(Intent.CATEGORY_OPENABLE);
                i.setType("*/*");
                startActivityForResult(i, REQ_PICK_SAVE);
            }
            @Override public void onOpenLayoutEditor() {
                inLayoutEditor = true;
                if (layoutEditor != null) layoutEditor.open();
            }
            @Override public void onRestartGame() {
                inLayoutEditor = true; // prevent dismiss listener from briefly unpausing before restart
                restartGame();
            }
            @Override public void onExitGame() {
                inLayoutEditor = true;
                exitGame();
            }
        });
        if (dlg != null) {
            dlg.setOnDismissListener(d -> {
                if (!inLayoutEditor) {
                    setMenuPaused(false);
                }
            });
        }
    }

    @Override
    protected void onActivityResult(int reqCode, int resCode, Intent data) {
        super.onActivityResult(reqCode, resCode, data);
        if (reqCode != REQ_PICK_SAVE || resCode != RESULT_OK || data == null || data.getData() == null) return;
        SavesPanel.importSave(this, settings, data.getData(), this::restartGame);
    }

    @Override
    protected void onDestroy() {
        thermalHandler.removeCallbacks(thermalPoller);
        abandonGameAudioFocus();
        try { nativeFlushLog(); } catch (UnsatisfiedLinkError ignored) {}
        GpuDrivers.endedOnPurpose(this);
        super.onDestroy();
    }
}
