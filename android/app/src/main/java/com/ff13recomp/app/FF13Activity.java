package com.ff13recomp.app;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.os.Build;
import android.os.Bundle;
import android.view.ViewGroup;
import android.widget.RelativeLayout;
import java.io.File;
import java.io.FileWriter;
import java.util.Date;
import java.util.List;
import org.libsdl.app.SDLActivity;

public class FF13Activity extends SDLActivity {
    public static native void nativeSetTouchInput(float stickX, float stickY, int btnMask, int camDx, int camDy);
    public static native float nativeGetFps();

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL2", "dxvk_d3d9", "main" };
    }

    @Override
    protected String[] getArguments() {
        String gameDir = getIntent().getStringExtra("game_dir");
        String saveDir = getIntent().getStringExtra("save_dir");
        if (gameDir == null || gameDir.isEmpty()) gameDir = "/sdcard/ff13";
        if (saveDir == null || saveDir.isEmpty()) {
            File ext = getExternalFilesDir(null);
            saveDir = (ext != null ? ext.getAbsolutePath() : getFilesDir().getAbsolutePath()) + "/saves";
        }
        return new String[] { gameDir, saveDir };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        recordLastExit();
        super.onCreate(savedInstanceState);
        if (mLayout != null) {
            TouchOverlayView overlay = new TouchOverlayView(this);
            RelativeLayout.LayoutParams lp = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            );
            mLayout.addView(overlay, lp);
        }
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
