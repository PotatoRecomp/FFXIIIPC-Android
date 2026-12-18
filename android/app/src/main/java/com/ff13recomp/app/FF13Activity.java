package com.ff13recomp.app;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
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
import android.os.PerformanceHintManager;
import android.os.PowerManager;
import android.util.DisplayMetrics;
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
    public static native void    nativeSetLsfgBypassFmv(boolean enabled);
    public static native String  nativeValidateLsfgDll(String dllPath);
    public static native String  nativeGetLsfgStatus();
    public static native float   nativeGetLsfgOutputFps();
    public static native void    nativeSetFsrConfig(int mode, int sharpnessPct);
    public static native void    nativeSetThermalLevel(int level, boolean controlEnabled);
    public static native void    nativeSetAppPaused(boolean paused);
    public static native int     nativeIsBinkPlaying();
    public static native void    nativeSetGfxOpts(boolean shadows, boolean bloom, boolean dof, boolean blur,
                                                  boolean volLight, boolean postfx, int lightingMode,
                                                  boolean particles, boolean fog, int texFilter, int mipLodBias);
    public static native void    nativeSetAudioPerfMode(int mode);
    public static native void    nativeSetFramePacerUnlock(boolean unlock);

    private AppSettings settings;
    private TouchOverlayView touchOverlay;
    private LayoutEditor layoutEditor;

    private AudioManager audioManager;
    private AudioFocusRequest audioFocusRequest;
    private boolean audioFocusDucked = false;
    private boolean audioFocusLost = false;

    private PerformanceHintManager.Session adpfSession;
    private final Handler thermalHandler = new Handler(Looper.getMainLooper());
    private final Runnable thermalPoller = new Runnable() {
        @Override
        public void run() {
            pollThermalAndAdpf();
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
        if (gameDir == null || gameDir.isEmpty()) gameDir = settings != null ? settings.gameDir() : "/sdcard/ff13";
        if (saveDir == null || saveDir.isEmpty()) saveDir = AppSettings.saveDir(this);
        return new String[] { gameDir, saveDir };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        recordLastExit();
        settings = new AppSettings(this);
        settings.applyEnvToProcess(this);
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

        initAdpfSession();
        applyLiveNativeSettings();
    }

    @Override
    protected void onResume() {
        super.onResume();
        requestGameAudioFocus();
        try {
            nativeSetAppPaused(false);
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

    private void initAdpfSession() {
        if (Build.VERSION.SDK_INT < 31) return;
        try {
            PerformanceHintManager phm = getSystemService(PerformanceHintManager.class);
            if (phm != null) {
                int[] tids = new int[] { android.os.Process.myTid() };
                long targetNs = 33333333L; // 30 FPS nominal 3D target
                adpfSession = phm.createHintSession(tids, targetNs);
            }
        } catch (Exception ignored) {
            adpfSession = null;
        }
    }

    private void pollThermalAndAdpf() {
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
        try {
            Intent bi = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
            if (bi != null) {
                int tenths = bi.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0);
                if (tenths > 0) tempC = tenths / 10.0f;
            }
        } catch (Exception ignored) {}

        // Also engage gentle backoff if battery sensor exceeds 43 C even before OS thermal triggers
        if (tempC >= 46.0f && backoffLevel < 2) backoffLevel = 2;
        else if (tempC >= 43.0f && backoffLevel < 1) backoffLevel = 1;

        try {
            nativeSetThermalLevel(backoffLevel, settings.thermalControl());
        } catch (UnsatisfiedLinkError ignored) {}

        if (touchOverlay != null) {
            touchOverlay.setThermalInfo(tempC, backoffLevel);
        }

        if (Build.VERSION.SDK_INT >= 31 && adpfSession != null && settings.thermalControl()) {
            try {
                float ftMs = nativeGetFrameTimeMs();
                if (ftMs > 1.0f && ftMs < 250.0f) {
                    adpfSession.reportActualWorkDuration((long) (ftMs * 1_000_000.0f));
                }
            } catch (Exception ignored) {}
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
            applyEffectiveAudioVolume();
            nativeSetAudioPerfMode(settings.audioPerfMode());
            nativeSetFpsCap(settings.fpsCap());
            nativeSetFramePacerUnlock(settings.unlockFramePacer());
            nativeSetGfxOpts(
                settings.gfxShadows(),
                settings.gfxBloom(),
                settings.gfxDof(),
                settings.gfxBlur(),
                settings.gfxVolLight(),
                settings.gfxPostFx(),
                settings.gfxLightingMode(),
                settings.gfxParticles(),
                settings.gfxFog(),
                settings.gfxTexFilter(),
                settings.gfxMipLodBias()
            );
            nativeSetFsrConfig(settings.fsrMode(), settings.fsrSharpness());
            nativeSetLsfgBypassFmv(settings.lsfgBypassFmv());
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
        thermalHandler.removeCallbacks(thermalPoller);
        if (Build.VERSION.SDK_INT >= 31 && adpfSession != null) {
            try { adpfSession.close(); } catch (Exception ignored) {}
            adpfSession = null;
        }
        abandonGameAudioFocus();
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
