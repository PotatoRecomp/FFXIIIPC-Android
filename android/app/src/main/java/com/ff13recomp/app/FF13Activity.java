package com.ff13recomp.app;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.os.Build;
import android.os.Bundle;
import java.io.File;
import java.io.FileWriter;
import java.util.Date;
import java.util.List;
import org.libsdl.app.SDLActivity;

public class FF13Activity extends SDLActivity {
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
