package com.ff13recomp.app;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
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
import android.widget.Toast;
import java.io.File;
import java.io.InputStream;

public class LauncherActivity extends Activity {
    private static final int REQ_STORAGE     = 1001;
    private static final int REQ_PICK_DRIVER = 1002;
    private static final int REQ_PICK_LSFG   = 1003;

    private AppSettings settings;
    private EditText pathInput;
    private TextView bannerView;
    private TextView statusView;
    private TextView summaryView;
    private Button launchBtn;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        settings = new AppSettings(this);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(0xFF0E1420);
        root.setPadding(dp(20), dp(16), dp(20), dp(16));

        TextView title = new TextView(this);
        title.setText("FINAL FANTASY XIII — Static Recomp (M7 ARM64)");
        title.setTextColor(Color.WHITE);
        title.setTextSize(20f);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        root.addView(title);

        bannerView = new TextView(this);
        bannerView.setTextColor(0xFFFFD080);
        bannerView.setTextSize(13f);
        bannerView.setPadding(dp(12), dp(8), dp(12), dp(8));
        bannerView.setBackground(makeBox(0xFF3A2414, 0xFFAA6830, dp(8)));
        bannerView.setVisibility(android.view.View.GONE);
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        blp.topMargin = dp(10);
        root.addView(bannerView, blp);

        TextView hint = new TextView(this);
        hint.setText("Game root directory (must contain white_data/prog/win/bin/ffxiiiimg.exe):");
        hint.setTextColor(0xFFB8C7E0);
        hint.setPadding(0, dp(12), 0, dp(6));
        root.addView(hint);

        pathInput = new EditText(this);
        pathInput.setText(settings.gameDir());
        pathInput.setTextColor(Color.WHITE);
        pathInput.setBackground(makeBox(0xFF1A2334, 0xFF3A4E70, dp(8)));
        pathInput.setPadding(dp(12), dp(10), dp(12), dp(10));
        pathInput.setSingleLine(true);
        root.addView(pathInput);

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setPadding(0, dp(12), 0, dp(12));
        row.setGravity(Gravity.START);

        launchBtn = makeBtn("Launch Game", 0xFF256B3E);
        launchBtn.setOnClickListener(v -> launchGame());
        row.addView(launchBtn);

        Button settingsBtn = makeBtn("Settings", 0xFF28559A);
        settingsBtn.setOnClickListener(v -> openSettings());
        row.addView(settingsBtn, btnMargin());

        Button checkBtn = makeBtn("Verify Files", 0xFF283852);
        checkBtn.setOnClickListener(v -> refreshStatus());
        row.addView(checkBtn, btnMargin());

        Button permBtn = makeBtn("Storage Perm", 0xFF283852);
        permBtn.setOnClickListener(v -> requestStoragePermission());
        row.addView(permBtn, btnMargin());

        root.addView(row);

        summaryView = new TextView(this);
        summaryView.setTextColor(0xFF8CD0FF);
        summaryView.setTextSize(13f);
        summaryView.setPadding(dp(12), dp(10), dp(12), dp(10));
        summaryView.setBackground(makeBox(0xFF152034, 0xFF304B74, dp(8)));
        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        slp.bottomMargin = dp(10);
        root.addView(summaryView, slp);

        statusView = new TextView(this);
        statusView.setTextColor(0xFFDCE6F5);
        statusView.setTextSize(13f);
        root.addView(statusView);

        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(0xFF0E1420);
        scroll.addView(root);
        setContentView(scroll);

        String reverted = GpuDrivers.checkLastStart(this, settings);
        if (reverted != null) {
            bannerView.setText("Driver safety guard: " + reverted);
            bannerView.setVisibility(android.view.View.VISIBLE);
        }
        refreshStatus();
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshStatus();
    }

    private void openSettings() {
        settings.setGameDir(pathInput.getText().toString().trim());
        SettingsDialog.show(this, settings, false, new SettingsDialog.Callbacks() {
            @Override public void onSettingsChanged() { refreshStatus(); }
            @Override public void onRequestPickDriverZip() {
                Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                i.addCategory(Intent.CATEGORY_OPENABLE);
                i.setType("*/*");
                startActivityForResult(i, REQ_PICK_DRIVER);
            }
            @Override public void onRequestPickLsfgDll() {
                Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                i.addCategory(Intent.CATEGORY_OPENABLE);
                i.setType("*/*");
                startActivityForResult(i, REQ_PICK_LSFG);
            }
            @Override public void onOpenLayoutEditor() {}
            @Override public void onExitGame() {}
        });
    }

    @Override
    protected void onActivityResult(int reqCode, int resCode, Intent data) {
        super.onActivityResult(reqCode, resCode, data);
        if (resCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        if (reqCode == REQ_PICK_DRIVER) {
            try (InputStream in = getContentResolver().openInputStream(uri)) {
                if (in == null) throw new Exception("Unable to open selected file");
                GpuDrivers.Driver d = GpuDrivers.install(this, in);
                settings.setGpuDriverId(d.id);
                Toast.makeText(this, "Installed & selected driver: " + d.label(), Toast.LENGTH_LONG).show();
                refreshStatus();
            } catch (Exception e) {
                Toast.makeText(this, "Driver import failed: " + e.getMessage(), Toast.LENGTH_LONG).show();
            }
        } else if (reqCode == REQ_PICK_LSFG) {
            try (InputStream in = getContentResolver().openInputStream(uri)) {
                if (in == null) throw new Exception("Unable to open selected file");
                File dst = SettingsDialog.importLsfgDll(this, in);
                settings.setLsfgDllPath(dst.getAbsolutePath());
                Toast.makeText(this, "Imported Lossless.dll (" + (dst.length() / 1024) + " KB)", Toast.LENGTH_LONG).show();
                refreshStatus();
            } catch (Exception e) {
                Toast.makeText(this, "Lossless.dll import failed: " + e.getMessage(), Toast.LENGTH_LONG).show();
            }
        }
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
            }, REQ_STORAGE);
        }
    }

    private void refreshStatus() {
        String dir = pathInput.getText().toString().trim();
        File exe = new File(dir, "white_data/prog/win/bin/ffxiiiimg.exe");
        File fl  = new File(dir, "white_data/sys/filelistu.win32.bin");
        File img = new File(dir, "white_data/sys/white_imgu.win32.bin");
        String saveDir = AppSettings.saveDir(this);

        GpuDrivers.Driver drv = GpuDrivers.find(this, settings.gpuDriverId());
        String drvName = (drv != null) ? drv.label() : "System Stock Vulkan";
        String lsfgStr = settings.lsfgMultiplier() > 1
            ? (settings.lsfgMultiplier() + "x (" + (settings.lsfgPerfMode() ? "3.1P" : "3.1")
               + ", flow " + settings.lsfgFlowScale() + "%, dll="
               + (settings.resolveLsfgDll(this).isEmpty() ? "MISSING" : "READY") + ")")
            : "Off";
        String capStr = settings.fpsCap() > 0 ? (settings.fpsCap() + " FPS") : "Unlimited";

        String msaaStr = settings.msaaSamples() > 0 ? (settings.msaaSamples() + "x MSAA") : "MSAA Off";
        String fxStr = !settings.gfxPostFx() ? "PostFX Off"
            : ((settings.gfxBloom() ? "Bloom" : "NoBloom")
               + "/" + (settings.gfxDof() ? "DOF" : "NoDOF")
               + "/" + (settings.gfxShadows() ? ("Shd" + settings.shadowRes()) : "NoShd"));
        summaryView.setText(
            "Render: " + settings.resWidth() + "x" + settings.resHeight()
            + " · " + msaaStr + " · " + fxStr
            + " · Cap: " + capStr + "\n"
            + "GPU Driver: " + drvName + "\n"
            + "LSFG Frame Gen: " + lsfgStr
        );

        StringBuilder sb = new StringBuilder();
        sb.append("Storage permission: ").append(hasStoragePermission() ? "GRANTED" : "MISSING").append("\n");
        sb.append("ffxiiiimg.exe:      ").append(exe.isFile() ? "FOUND" : "MISSING (" + exe.getPath() + ")").append("\n");
        sb.append("filelistu.win32:    ").append(fl.isFile() ? "FOUND" : "MISSING").append("\n");
        sb.append("white_imgu.win32:   ").append(img.isFile() ? "FOUND" : "MISSING").append("\n");
        sb.append("Isolated save dir:  ").append(saveDir).append("\n");
        sb.append("In-game tip: tap \u2699 at top-right for live Settings, Layout Editor, Audio, FPS Cap, and LSFG.");
        statusView.setText(sb.toString());
        launchBtn.setEnabled(exe.isFile());
    }

    private void launchGame() {
        String dir = pathInput.getText().toString().trim();
        settings.setGameDir(dir);
        String saveDir = AppSettings.saveDir(this);
        new File(saveDir).mkdirs();

        Intent intent = new Intent(this, FF13Activity.class);
        intent.putExtra("game_dir", dir);
        intent.putExtra("save_dir", saveDir);
        startActivity(intent);
    }

    private Button makeBtn(String label, int bg) {
        Button b = new Button(this);
        b.setText(label);
        b.setTextColor(Color.WHITE);
        b.setAllCaps(false);
        b.setPadding(dp(14), dp(8), dp(14), dp(8));
        b.setBackground(makeBox(bg, 0xFF5674A0, dp(8)));
        return b;
    }

    private LinearLayout.LayoutParams btnMargin() {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.leftMargin = dp(8);
        return lp;
    }

    private static GradientDrawable makeBox(int fill, int stroke, int radius) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setStroke(2, stroke);
        d.setCornerRadius(radius);
        return d;
    }

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }
}
