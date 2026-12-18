package com.ff13recomp.app;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.graphics.Color;
import android.os.Build;
import android.os.Bundle;
import android.util.DisplayMetrics;
import android.view.View;
import android.view.ViewGroup;
import android.widget.RelativeLayout;
import java.io.File;
import java.io.FileWriter;
import java.util.Date;
import java.util.List;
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
    public static native int     nativeHasPhysicalGamepad();
    public static native String  nativeGetGpuDriverName();
    public static native void    nativeSetLsfgConfig(int mult, int flowScale, boolean perfMode, String dllPath);
    public static native String  nativeValidateLsfgDll(String dllPath);
    public static native String  nativeGetLsfgStatus();
    public static native float   nativeGetLsfgOutputFps();

    private AppSettings settings;
    private TouchOverlayView touchOverlay;
    private LayoutEditor layoutEditor;

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL2", "ff13_gpu_lsfg", "dxvk_d3d9", "main" };
    }

    @Override
    protected String[] getArguments() {
        String gameDir = getIntent().getStringExtra("game_dir");
        String saveDir = getIntent().getStringExtra("save_dir");
        if (gameDir == null || gameDir.isEmpty()) gameDir = settings != null ? settings.gameDir() : "/sdcard/ff13";
        if (saveDir == null || saveDir.isEmpty()) saveDir = AppSettings.saveDir(this);
        return new String[] { gameDir, saveDir };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        recordLastExit();
        settings = new AppSettings(this);
        // Export all FF13_* env vars & arm custom Vulkan driver BEFORE SDL loads libraries / starts SDL_main.
        settings.applyEnvToProcess(this);
        GpuDrivers.applyToGame(this, settings);

        super.onCreate(savedInstanceState);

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
                touchOverlay.reloadFromSettings();
                applyLiveNativeSettings();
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
        }

        applyLiveNativeSettings();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applySurfaceAspectMode();
        }
    }

    private void applySurfaceAspectMode() {
        if (mSurface == null || settings == null) return;
        DisplayMetrics dm = new DisplayMetrics();
        getWindowManager().getDefaultDisplay().getRealMetrics(dm);
        int sw = Math.max(dm.widthPixels, dm.heightPixels);
        int sh = Math.min(dm.widthPixels, dm.heightPixels);
        if (sw <= 0 || sh <= 0) return;

        RelativeLayout.LayoutParams slp;
        if (settings.aspectMode() == AppSettings.ASPECT_16_9_FIT) {
            int fitW = Math.min(sw, Math.round(sh * 16f / 9f));
            int fitH = Math.min(sh, Math.round(sw * 9f / 16f));
            slp = new RelativeLayout.LayoutParams(fitW, fitH);
            slp.addRule(RelativeLayout.CENTER_IN_PARENT);
        } else {
            slp = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            );
        }
        mSurface.setLayoutParams(slp);
        mSurface.requestLayout();
    }

    private void applyLiveNativeSettings() {
        if (settings == null) return;
        try {
            nativeSetKeyMap(settings.keyMap());
            nativeSetCameraSens(settings.touchCameraSens());
            nativeSetAudioVolume(settings.effectiveAudioVolume());
            nativeSetFpsCap(settings.fpsCap());
            nativeSetLsfgConfig(
                settings.lsfgMultiplier(),
                settings.lsfgFlowScale(),
                settings.lsfgPerfMode(),
                settings.resolveLsfgDll(this)
            );
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    private void openInGameSettings() {
        SettingsDialog.show(this, settings, true, new SettingsDialog.Callbacks() {
            @Override public void onSettingsChanged() {
                applySurfaceAspectMode();
                applyLiveNativeSettings();
                if (touchOverlay != null) touchOverlay.reloadFromSettings();
            }
            @Override public void onRequestPickDriverZip() {}
            @Override public void onRequestPickLsfgDll() {}
            @Override public void onOpenLayoutEditor() {
                if (layoutEditor != null) layoutEditor.open();
            }
            @Override public void onExitGame() {
                GpuDrivers.endedOnPurpose(FF13Activity.this);
                finish();
                android.os.Process.killProcess(android.os.Process.myPid());
            }
        });
    }

    @Override
    protected void onDestroy() {
        GpuDrivers.endedOnPurpose(this);
        super.onDestroy();
    }

    private void recordLastExit() {
        if (Build.VERSION.SDK_INT < 30) return;
        try {
            ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
            List<ApplicationExitInfo> infos = am.getHistoricalProcessExitReasons(null, 0, 3);
            File ext = getExternalFilesDir(null);
            if (infos == null || infos.isEmpty() || ext == null) return;
            File out = new File(ext, "last_exit.txt");
            try (FileWriter fw = new FileWriter(out)) {
                for (ApplicationExitInfo e : infos) {
                    fw.write(new Date(e.getTimestamp())
                        + " reason=" + e.getReason()
                        + " status=" + e.getStatus()
                        + " pss=" + (e.getPss() / 1024) + "MB"
                        + " rss=" + (e.getRss() / 1024) + "MB"
                        + " desc=" + e.getDescription() + "\n");
                }
            }
        } catch (Exception ignored) {
        }
    }
}
