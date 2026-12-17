package com.ff13recomp.app;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.view.Gravity;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.File;

public class LauncherActivity extends Activity {
    private static final String PREFS = "ff13_recomp_prefs";
    private static final String KEY_GAME_DIR = "game_dir";

    private EditText pathInput;
    private TextView statusView;
    private Button launchBtn;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        SharedPreferences prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        String savedPath = prefs.getString(KEY_GAME_DIR, "/sdcard/ff13");

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.parseColor("#111622"));
        root.setPadding(48, 36, 48, 36);

        TextView title = new TextView(this);
        title.setText("FINAL FANTASY XIII — Static Recomp (M5 ARM64)");
        title.setTextColor(Color.WHITE);
        title.setTextSize(22f);
        root.addView(title);

        TextView hint = new TextView(this);
        hint.setText("Game root directory (must contain white_data/prog/win/bin/ffxiiiimg.exe):");
        hint.setTextColor(Color.parseColor("#B8C7E0"));
        hint.setPadding(0, 24, 0, 8);
        root.addView(hint);

        pathInput = new EditText(this);
        pathInput.setText(savedPath);
        pathInput.setTextColor(Color.WHITE);
        pathInput.setBackgroundColor(Color.parseColor("#1D2638"));
        pathInput.setPadding(20, 16, 20, 16);
        pathInput.setSingleLine(true);
        root.addView(pathInput);

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setPadding(0, 20, 0, 20);
        row.setGravity(Gravity.START);

        Button permBtn = new Button(this);
        permBtn.setText("Grant Storage Permission");
        permBtn.setOnClickListener(v -> requestStoragePermission());
        row.addView(permBtn);

        Button checkBtn = new Button(this);
        checkBtn.setText("Verify Game Files");
        checkBtn.setOnClickListener(v -> refreshStatus());
        row.addView(checkBtn);

        launchBtn = new Button(this);
        launchBtn.setText("Launch Game");
        launchBtn.setOnClickListener(v -> launchGame());
        row.addView(launchBtn);

        root.addView(row);

        statusView = new TextView(this);
        statusView.setTextColor(Color.parseColor("#DCE6F5"));
        statusView.setTextSize(14f);
        root.addView(statusView);

        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(Color.parseColor("#111622"));
        scroll.addView(root);
        setContentView(scroll);

        refreshStatus();
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshStatus();
    }

    private boolean hasStoragePermission() {
        if (Build.VERSION.SDK_INT >= 30) {
            return Environment.isExternalStorageManager();
        }
        return checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED;
    }

    private void requestStoragePermission() {
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                Intent i = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                    Uri.parse("package:" + getPackageName()));
                startActivity(i);
            } catch (Exception e) {
                startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            }
        } else {
            requestPermissions(new String[] {
                Manifest.permission.READ_EXTERNAL_STORAGE,
                Manifest.permission.WRITE_EXTERNAL_STORAGE
            }, 1001);
        }
    }

    private void refreshStatus() {
        String dir = pathInput.getText().toString().trim();
        File exe = new File(dir, "white_data/prog/win/bin/ffxiiiimg.exe");
        File fl  = new File(dir, "white_data/sys/filelistu.win32.bin");
        File img = new File(dir, "white_data/sys/white_imgu.win32.bin");
        File ext = getExternalFilesDir(null);
        String saveDir = (ext != null ? ext.getAbsolutePath() : getFilesDir().getAbsolutePath()) + "/saves";

        StringBuilder sb = new StringBuilder();
        sb.append("Storage permission: ").append(hasStoragePermission() ? "GRANTED" : "MISSING").append("\n");
        sb.append("ffxiiiimg.exe:      ").append(exe.isFile() ? "FOUND" : "MISSING (" + exe.getPath() + ")").append("\n");
        sb.append("filelistu.win32:    ").append(fl.isFile() ? "FOUND" : "MISSING").append("\n");
        sb.append("white_imgu.win32:   ").append(img.isFile() ? "FOUND" : "MISSING").append("\n");
        sb.append("Isolated save dir:  ").append(saveDir).append("\n");
        sb.append("Controls: Gamepad (A=Confirm, B=Cancel, Y=Menu, X=Map, Start=Pause, Back=Skip) or Touch zones.");
        statusView.setText(sb.toString());
        launchBtn.setEnabled(exe.isFile());
    }

    private void launchGame() {
        String dir = pathInput.getText().toString().trim();
        getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(KEY_GAME_DIR, dir).apply();
        File ext = getExternalFilesDir(null);
        String saveDir = (ext != null ? ext.getAbsolutePath() : getFilesDir().getAbsolutePath()) + "/saves";
        new File(saveDir).mkdirs();

        Intent intent = new Intent(this, FF13Activity.class);
        intent.putExtra("game_dir", dir);
        intent.putExtra("save_dir", saveDir);
        startActivity(intent);
    }
}
