package com.ff13recomp.app;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Spinner;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/**
 * Full Settings UI dialog usable both from LauncherActivity and in-game from FF13Activity.
 * Pure Android Framework views (no AndroidX).
 */
public final class SettingsDialog {
    public interface Callbacks {
        void onSettingsChanged();
        void onRequestPickDriverZip();
        void onRequestPickLsfgDll();
        void onOpenLayoutEditor(); // null when in Launcher
        void onExitGame();         // null when in Launcher
    }

    private static final int[] REMAP_DIK_VALUES = new int[] {
        0x1C, 0x0E, 0x2D, 0x12, 0x0F, 0x2E, 0x02, 0x0B,
        0xC8, 0xD0, 0xCB, 0xCD, 0x10, 0x13, 0x2A, 0x39,
        0x01, 0x11, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x2C, 0x2F, 0x32, 0x1D
    };
    private static final String[] REMAP_DIK_LABELS = new String[] {
        "Enter (0x1C)", "Backspace (0x0E)", "X (0x2D)", "E (0x12)",
        "Tab (0x0F)", "C (0x2E)", "1 (0x02)", "0 (0x0B)",
        "Up (0xC8)", "Down (0xD0)", "Left (0xCB)", "Right (0xCD)",
        "Q (0x10)", "R (0x13)", "LShift (0x2A)", "Space (0x39)",
        "Escape (0x01)", "W (0x11)", "A (0x1E)", "S (0x1F)", "D (0x20)",
        "F (0x21)", "G (0x22)", "Z (0x2C)", "V (0x2F)", "M (0x32)", "LCtrl (0x1D)"
    };

    private SettingsDialog() {}

    public static AlertDialog show(Activity act, AppSettings settings, boolean inGame, Callbacks cb) {
        LinearLayout outer = new LinearLayout(act);
        outer.setOrientation(LinearLayout.VERTICAL);
        outer.setBackgroundColor(0xFF101726);
        outer.setPadding(dp(act, 14), dp(act, 10), dp(act, 14), dp(act, 10));

        // Header bar
        LinearLayout header = new LinearLayout(act);
        header.setGravity(Gravity.CENTER_VERTICAL);
        TextView title = text(act, inGame ? "FF13 Quick Menu & Settings" : "FF13 Settings (M7)", 17, 0xFFFFFFFF, true);
        header.addView(title, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        outer.addView(header);

        // Category tabs
        String[] tabNames = new String[] { "Display", "Effects", "GPU Driver", "LSFG", "DXVK", "Controls" };
        LinearLayout tabBar = new LinearLayout(act);
        tabBar.setOrientation(LinearLayout.HORIZONTAL);
        tabBar.setPadding(0, dp(act, 8), 0, dp(act, 8));

        ScrollView bodyScroll = new ScrollView(act);
        int screenH = act.getResources().getDisplayMetrics().heightPixels;
        int scrollH = Math.max(dp(act, 160), Math.min(dp(act, 250), Math.round(screenH * 0.44f)));
        bodyScroll.setLayoutParams(new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, scrollH));
        LinearLayout body = new LinearLayout(act);
        body.setOrientation(LinearLayout.VERTICAL);
        body.setPadding(dp(act, 4), dp(act, 4), dp(act, 4), dp(act, 8));
        bodyScroll.addView(body);

        TextView[] tabBtns = new TextView[tabNames.length];
        AlertDialog[] dialogHolder = new AlertDialog[1];

        Runnable[] builders = new Runnable[tabNames.length];
        final int[] activeTab = new int[] { 0 };

        Runnable refreshTabs = () -> {
            for (int i = 0; i < tabBtns.length; i++) {
                boolean sel = (i == activeTab[0]);
                tabBtns[i].setBackground(box(sel ? 0xFF28559A : 0xFF1A2438, sel ? 0xFF60A0FF : 0xFF324464, dp(act, 8)));
                tabBtns[i].setTextColor(sel ? 0xFFFFFFFF : 0xFFB0C4DE);
            }
            body.removeAllViews();
            builders[activeTab[0]].run();
            bodyScroll.scrollTo(0, 0);
        };

        builders[0] = () -> buildDisplayTab(act, body, settings, inGame, cb);
        builders[1] = () -> buildEffectsTab(act, body, settings, inGame, cb, refreshTabs);
        builders[2] = () -> buildGpuTab(act, body, settings, inGame, cb, refreshTabs);
        builders[3] = () -> buildLsfgTab(act, body, settings, inGame, cb, refreshTabs);
        builders[4] = () -> buildDxvkTab(act, body, settings, cb);
        builders[5] = () -> buildControlsAudioTab(act, body, settings, inGame, cb, dialogHolder);

        for (int i = 0; i < tabNames.length; i++) {
            final int idx = i;
            TextView tv = text(act, tabNames[i], 12, 0xFFFFFFFF, true);
            tv.setGravity(Gravity.CENTER);
            tv.setPadding(dp(act, 8), dp(act, 6), dp(act, 8), dp(act, 6));
            tv.setOnClickListener(v -> { activeTab[0] = idx; refreshTabs.run(); });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(act, 4);
            tabBar.addView(tv, lp);
            tabBtns[i] = tv;
        }
        outer.addView(tabBar);
        outer.addView(bodyScroll);

        // Footer buttons
        LinearLayout footer = new LinearLayout(act);
        footer.setGravity(Gravity.END | Gravity.CENTER_VERTICAL);
        footer.setPadding(0, dp(act, 8), 0, 0);

        if (inGame && cb != null && cb.getClass() != null) {
            Button layoutBtn = actionBtn(act, "Edit Layout", 0xFF244A7A);
            layoutBtn.setOnClickListener(v -> {
                if (dialogHolder[0] != null) dialogHolder[0].dismiss();
                cb.onOpenLayoutEditor();
            });
            footer.addView(layoutBtn);

            Button exitBtn = actionBtn(act, "Exit Game", 0xFF7A2626);
            LinearLayout.LayoutParams elp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            elp.leftMargin = dp(act, 8);
            exitBtn.setOnClickListener(v -> {
                if (dialogHolder[0] != null) dialogHolder[0].dismiss();
                cb.onExitGame();
            });
            footer.addView(exitBtn, elp);
        }

        View sp = new View(act);
        footer.addView(sp, new LinearLayout.LayoutParams(0, 1, 1f));

        Button closeBtn = actionBtn(act, inGame ? "Resume" : "Done", 0xFF256B3E);
        closeBtn.setOnClickListener(v -> {
            if (cb != null) cb.onSettingsChanged();
            if (dialogHolder[0] != null) dialogHolder[0].dismiss();
        });
        footer.addView(closeBtn);
        outer.addView(footer);

        refreshTabs.run();

        AlertDialog dlg = new AlertDialog.Builder(act)
            .setView(outer)
            .setCancelable(true)
            .create();
        dialogHolder[0] = dlg;
        dlg.show();
        if (dlg.getWindow() != null) {
            int w = (int) (act.getResources().getDisplayMetrics().widthPixels * 0.92f);
            dlg.getWindow().setLayout(w, ViewGroup.LayoutParams.WRAP_CONTENT);
        }
        return dlg;
    }

    // ---- Tab 1: Display & Render ----
    private static void buildDisplayTab(Activity act, LinearLayout body, AppSettings s, boolean inGame, Callbacks cb) {
        addSectionNote(act, body, inGame
            ? "Aspect Ratio, FPS Cap, and HUD apply live. Internal Resolution applies on next launch."
            : "Lowering Internal Resolution (e.g. 540p) cuts GPU fillrate ~1.8x on Adreno 618.");

        addSpinnerRow(act, body, "Internal Resolution (restart)", AppSettings.RES_LABELS, s.resPresetIndex(), idx -> {
            s.setResolution(AppSettings.RES_PRESETS[idx][0], AppSettings.RES_PRESETS[idx][1]);
            if (cb != null) cb.onSettingsChanged();
        });

        addSpinnerRow(act, body, "3D MSAA (restart)", AppSettings.MSAA_LABELS, s.msaaIndex(), idx -> {
            s.setMsaaSamples(AppSettings.MSAA_VALUES[idx]);
            if (cb != null) cb.onSettingsChanged();
        });

        addSpinnerRow(act, body, "Shadow Map Size (restart)", AppSettings.SHADOW_RES_LABELS, s.shadowResIndex(), idx -> {
            s.setShadowRes(AppSettings.SHADOW_RES_VALUES[idx]);
            if (cb != null) cb.onSettingsChanged();
        });

        addSpinnerRow(act, body, "Aspect Ratio (live)", new String[] {
            "16:9 Fit (Recommended - Clean Margins)",
            "Fill / Stretch (Full Display)"
        }, s.aspectMode(), idx -> {
            s.setAspectMode(idx);
            if (cb != null) cb.onSettingsChanged();
        });

        addSpinnerRow(act, body, "FPS Cap (live)", AppSettings.FPS_LABELS, s.fpsCapIndex(), idx -> {
            s.setFpsCap(AppSettings.FPS_CAPS[idx]);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Unlock Engine Frame Pacer (Fix 20/30 FPS Step Lock, live)", s.unlockFramePacer(), checked -> {
            s.setUnlockFramePacer(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Show FPS, Frametime & Driver HUD (live)", s.showFps(), checked -> {
            s.setShowFps(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addSpinnerRow(act, body, "AMD FSR 1.0 Upscaling (live)", AppSettings.FSR_LABELS, s.fsrMode(), idx -> {
            s.setFsrMode(idx);
            if (cb != null) cb.onSettingsChanged();
        });

        addSliderRow(act, body, "FSR Sharpness (live)", 0, 100, 5, s.fsrSharpness(), "%", val -> {
            s.setFsrSharpness(val);
            if (cb != null) cb.onSettingsChanged();
        });
    }

    // ---- Tab 2: Graphics & Raw Performance Effects ----
    private static void buildEffectsTab(Activity act, LinearLayout body, AppSettings s, boolean inGame,
                                        Callbacks cb, Runnable refreshTab) {
        addSectionNote(act, body,
            "All toggles below apply LIVE at engine level (skipping CPU + GPU passes). Use presets for 1-click raw FPS tuning.");

        LinearLayout presetRow = new LinearLayout(act);
        presetRow.setOrientation(LinearLayout.HORIZONTAL);
        presetRow.setPadding(0, dp(act, 4), 0, dp(act, 8));

        Button pDef = actionBtn(act, "Default", 0xFF2A4266);
        pDef.setOnClickListener(v -> {
            s.applyGfxPreset(0);
            if (cb != null) cb.onSettingsChanged();
            Toast.makeText(act, "Preset: Default Visual applied.", Toast.LENGTH_SHORT).show();
            refreshTab.run();
        });
        presetRow.addView(pDef);

        Button pPerf = actionBtn(act, "Performance", 0xFF28559A);
        LinearLayout.LayoutParams lp1 = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp1.leftMargin = dp(act, 6);
        pPerf.setOnClickListener(v -> {
            s.applyGfxPreset(1);
            if (cb != null) cb.onSettingsChanged();
            Toast.makeText(act, "Preset: Performance applied (Bloom/DOF/Blur/VolLight/PointLights OFF).", Toast.LENGTH_SHORT).show();
            refreshTab.run();
        });
        presetRow.addView(pPerf, lp1);

        Button pUltra = actionBtn(act, "Ultra Raw FPS", 0xFF8A3B12);
        LinearLayout.LayoutParams lp2 = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp2.leftMargin = dp(act, 6);
        pUltra.setOnClickListener(v -> {
            s.applyGfxPreset(2);
            if (cb != null) cb.onSettingsChanged();
            Toast.makeText(act, "Preset: Ultra Raw FPS applied (all heavy FX OFF).", Toast.LENGTH_SHORT).show();
            refreshTab.run();
        });
        presetRow.addView(pUltra, lp2);
        body.addView(presetRow);

        addCheckRow(act, body, "Post-Processing Master (live - off skips RT copy)", s.gfxPostFx(), checked -> {
            s.setGfxPostFx(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Bloom / Glare (live)", s.gfxBloom(), checked -> {
            s.setGfxBloom(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Depth of Field / DOF (live)", s.gfxDof(), checked -> {
            s.setGfxDof(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Blur / Motion & Radial Blur (live)", s.gfxBlur(), checked -> {
            s.setGfxBlur(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Volumetric Lighting / Spotlights (live)", s.gfxVolLight(), checked -> {
            s.setGfxVolLight(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Dynamic Shadows (live)", s.gfxShadows(), checked -> {
            s.setGfxShadows(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addSpinnerRow(act, body, "Lighting Quality (live)", AppSettings.LIGHTING_LABELS, s.gfxLightingMode(), idx -> {
            s.setGfxLightingMode(idx);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "VFX / Particles (live)", s.gfxParticles(), checked -> {
            s.setGfxParticles(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Fog (live)", s.gfxFog(), checked -> {
            s.setGfxFog(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addSpinnerRow(act, body, "Texture Filtering (live)", AppSettings.TEX_FILTER_LABELS, s.gfxTexFilter(), idx -> {
            s.setGfxTexFilter(idx);
            if (cb != null) cb.onSettingsChanged();
        });

        addSpinnerRow(act, body, "Mipmap LOD Bias (live)", AppSettings.MIP_LOD_LABELS, s.gfxMipLodBias(), idx -> {
            s.setGfxMipLodBias(idx);
            if (cb != null) cb.onSettingsChanged();
        });
    }

    // ---- Tab 2: Custom Vulkan GPU Driver ----
    private static void buildGpuTab(Activity act, LinearLayout body, AppSettings s, boolean inGame,
                                    Callbacks cb, Runnable refreshTab) {
        addSectionNote(act, body, "Custom Turnip drivers (libadrenotools) enable hardware BC1-BC5 textures and VK_EXT_robustness2 (required for LSFG on Adreno 6xx). Changes apply on next launch.");

        List<GpuDrivers.Driver> drivers = GpuDrivers.installed(act);
        List<String> labels = new ArrayList<>();
        labels.add("System Stock Vulkan");
        int selIdx = 0;
        String curId = s.gpuDriverId();
        for (int i = 0; i < drivers.size(); i++) {
            GpuDrivers.Driver d = drivers.get(i);
            labels.add(d.label());
            if (d.id.equals(curId)) selIdx = i + 1;
        }

        addSpinnerRow(act, body, "Active Vulkan Driver", labels.toArray(new String[0]), selIdx, idx -> {
            if (idx == 0) s.setGpuDriverId("");
            else s.setGpuDriverId(drivers.get(idx - 1).id);
            if (cb != null) cb.onSettingsChanged();
            refreshTab.run();
        });

        // Show selected driver details / caps
        GpuDrivers.Driver active = GpuDrivers.find(act, s.gpuDriverId());
        if (active != null) {
            Map<String, String> caps = GpuDrivers.caps(active);
            StringBuilder info = new StringBuilder();
            info.append("Selected: ").append(active.label()).append(" (").append(active.library).append(")\n");
            if (!active.author.isEmpty()) info.append("Author: ").append(active.author).append("\n");
            if (!caps.isEmpty()) {
                info.append("Last probe: ").append(caps.getOrDefault("device", "?"))
                    .append(" | Vulkan ").append(caps.getOrDefault("api", "?"))
                    .append(" | HW BC=").append("1".equals(caps.get("bc")) ? "YES" : "NO")
                    .append(" | LSFG Rob2=").append("1".equals(caps.get("null_descriptor")) ? "YES" : "NO");
            } else {
                info.append("Not probed yet — launch game once to detect capabilities.");
            }
            addInfoCard(act, body, info.toString());
        } else {
            addInfoCard(act, body, "Using System Stock Vulkan driver (software BC fallback active if hardware BC is absent).");
        }

        LinearLayout btnRow = new LinearLayout(act);
        btnRow.setOrientation(LinearLayout.HORIZONTAL);
        btnRow.setPadding(0, dp(act, 6), 0, dp(act, 6));

        Button scanBtn = actionBtn(act, "Scan /sdcard/Download", 0xFF28559A);
        scanBtn.setOnClickListener(v -> {
            List<File> zips = GpuDrivers.scanExternalDriverZips(s.gameDir());
            if (zips.isEmpty()) {
                Toast.makeText(act, "No Turnip/Vulkan .zip packs found in /sdcard/Download or game dir.", Toast.LENGTH_LONG).show();
                return;
            }
            String[] names = new String[zips.size()];
            for (int i = 0; i < zips.size(); i++) names[i] = zips.get(i).getName();
            new AlertDialog.Builder(act)
                .setTitle("Install Driver Pack")
                .setItems(names, (d, which) -> {
                    try {
                        GpuDrivers.Driver inst = GpuDrivers.install(act, zips.get(which));
                        s.setGpuDriverId(inst.id);
                        Toast.makeText(act, "Installed & selected: " + inst.label(), Toast.LENGTH_LONG).show();
                        if (cb != null) cb.onSettingsChanged();
                        refreshTab.run();
                    } catch (Exception ex) {
                        Toast.makeText(act, "Install failed: " + ex.getMessage(), Toast.LENGTH_LONG).show();
                    }
                })
                .show();
        });
        btnRow.addView(scanBtn);

        if (!inGame && cb != null) {
            Button pickBtn = actionBtn(act, "Browse .zip", 0xFF2A4266);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.leftMargin = dp(act, 8);
            pickBtn.setOnClickListener(v -> cb.onRequestPickDriverZip());
            btnRow.addView(pickBtn, lp);
        }

        if (active != null) {
            Button remBtn = actionBtn(act, "Remove", 0xFF7A2626);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.leftMargin = dp(act, 8);
            remBtn.setOnClickListener(v -> {
                GpuDrivers.remove(act, active);
                s.setGpuDriverId("");
                Toast.makeText(act, "Removed " + active.label(), Toast.LENGTH_SHORT).show();
                if (cb != null) cb.onSettingsChanged();
                refreshTab.run();
            });
            btnRow.addView(remBtn, lp);
        }
        body.addView(btnRow);

        addCheckRow(act, body, "Force Turnip sysmem mode (TU_DEBUG=sysmem, Adreno 610 fix)", s.tuDebugSysmem(), checked -> {
            s.setTuDebugSysmem(checked);
            if (cb != null) cb.onSettingsChanged();
        });
    }

    // ---- Tab 3: Lossless Frame Generation (Vulkan LSFG) ----
    private static void buildLsfgTab(Activity act, LinearLayout body, AppSettings s, boolean inGame,
                                     Callbacks cb, Runnable refreshTab) {
        addSectionNote(act, body, "Vulkan Lossless Frame Generation (LSFG 3.1 / 3.1P) interpolates intermediate frames on GPU using your own Lossless.dll (no proprietary shaders bundled). Requires VK_EXT_robustness2 + Vulkan 1.2 (use Turnip on Adreno 618).");

        addSpinnerRow(act, body, "Frame Generation Multiplier (live)", new String[] {
            "Off (1x Native)",
            "2x (e.g. 30 -> 60 FPS)",
            "3x (e.g. 20 -> 60 FPS)",
            "4x (Experimental)"
        }, Math.max(0, Math.min(3, s.lsfgMultiplier() - 1)), idx -> {
            s.setLsfgMultiplier(idx + 1);
            if (cb != null) cb.onSettingsChanged();
        });

        addSliderRow(act, body, "Flow Scale (lower = faster GPU)", 25, 100, 5, s.lsfgFlowScale(), "%", val -> {
            s.setLsfgFlowScale(val);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Performance Mode (LSFG 3.1P - Recommended for Mobile)", s.lsfgPerfMode(), checked -> {
            s.setLsfgPerfMode(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Auto-Bypass LSFG during 60 FPS FMVs (live)", s.lsfgBypassFmv(), checked -> {
            s.setLsfgBypassFmv(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        String resolved = s.resolveLsfgDll(act);
        StringBuilder status = new StringBuilder();
        status.append("Lossless.dll: ").append(resolved.isEmpty() ? "NOT FOUND (import or place in /sdcard/Download/Lossless.dll)" : resolved);
        if (inGame) {
            status.append("\nRuntime status: ").append(FF13Activity.nativeGetLsfgStatus());
        }
        addInfoCard(act, body, status.toString());

        LinearLayout btnRow = new LinearLayout(act);
        btnRow.setOrientation(LinearLayout.HORIZONTAL);
        btnRow.setPadding(0, dp(act, 6), 0, dp(act, 6));

        Button scanBtn = actionBtn(act, "Import from /sdcard/Download", 0xFF28559A);
        scanBtn.setOnClickListener(v -> {
            File[] candidates = new File[] {
                new File("/sdcard/Download/Lossless.dll"),
                new File(s.gameDir(), "Lossless.dll"),
                new File("/sdcard/Lossless.dll")
            };
            File hit = null;
            for (File c : candidates) { if (c.isFile()) { hit = c; break; } }
            if (hit == null) {
                Toast.makeText(act, "Lossless.dll not found in /sdcard/Download or game folder.", Toast.LENGTH_LONG).show();
                return;
            }
            try {
                File dest = importLsfgDll(act, new FileInputStream(hit));
                s.setLsfgDllPath(dest.getAbsolutePath());
                Toast.makeText(act, "Imported Lossless.dll (" + (dest.length() / 1024) + " KB)", Toast.LENGTH_LONG).show();
                if (cb != null) cb.onSettingsChanged();
                refreshTab.run();
            } catch (Exception ex) {
                Toast.makeText(act, "Import failed: " + ex.getMessage(), Toast.LENGTH_LONG).show();
            }
        });
        btnRow.addView(scanBtn);

        if (!inGame && cb != null) {
            Button pickBtn = actionBtn(act, "Browse Lossless.dll", 0xFF2A4266);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.leftMargin = dp(act, 8);
            pickBtn.setOnClickListener(v -> cb.onRequestPickLsfgDll());
            btnRow.addView(pickBtn, lp);
        }
        body.addView(btnRow);
    }

    public static File importLsfgDll(Activity act, InputStream in) throws Exception {
        File dir = new File(act.getFilesDir(), "lsfg");
        dir.mkdirs();
        File dst = new File(dir, "Lossless.dll");
        File tmp = new File(dir, "Lossless.dll.tmp");
        try (InputStream is = in; OutputStream os = new FileOutputStream(tmp)) {
            byte[] buf = new byte[65536];
            int n;
            long total = 0;
            while ((n = is.read(buf)) > 0) {
                total += n;
                if (total > (128L << 20)) throw new Exception("File too large");
                os.write(buf, 0, n);
            }
            if (total < 1024) throw new Exception("File too small to be Lossless.dll");
        }
        if (dst.exists()) dst.delete();
        if (!tmp.renameTo(dst)) throw new Exception("Failed to store Lossless.dll");
        return dst;
    }

    // ---- Tab 4: DXVK & Cache ----
    private static void buildDxvkTab(Activity act, LinearLayout body, AppSettings s, Callbacks cb) {
        addSectionNote(act, body, "DXVK-Native Vulkan translation settings (written to dxvk.conf on next game start).");

        addSpinnerRow(act, body, "Max Frame Latency", new String[] { "1 (Lowest Latency)", "2 (Recommended)", "3", "4 (Max Buffering)" },
            s.dxvkMaxLatency() - 1, idx -> {
                s.setDxvkMaxLatency(idx + 1);
                if (cb != null) cb.onSettingsChanged();
            });

        addCheckRow(act, body, "VSync (presentInterval = 1; Off = lower latency)", s.dxvkVsync(), checked -> {
            s.setDxvkVsync(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addSliderRow(act, body, "Shader Compiler Threads", 1, 8, 1, s.dxvkCompilerThreads(), "", val -> {
            s.setDxvkCompilerThreads(val);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Lenient Clear (faster mobile tile clears)", s.dxvkLenientClear(), checked -> {
            s.setDxvkLenientClear(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Async Shader Pipeline Compile (Eliminate Stutter, restart)", s.dxvkAsync(), checked -> {
            s.setDxvkAsync(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "TBDR Mobile Render-Pass Opt (STORE_OP_NONE, restart)", s.dxvkTbdrOpt(), checked -> {
            s.setDxvkTbdrOpt(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Thermal Control & ADPF Adaptive Backoff (live)", s.thermalControl(), checked -> {
            s.setThermalControl(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Strict D3D9 Float Emulation (slower, debug only)", s.dxvkFloatEmu(), checked -> {
            s.setDxvkFloatEmu(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        LinearLayout cacheRow = new LinearLayout(act);
        cacheRow.setOrientation(LinearLayout.HORIZONTAL);
        cacheRow.setPadding(0, dp(act, 8), 0, dp(act, 4));

        Button clearDxvk = actionBtn(act, "Clear DXVK Shader Cache", 0xFF664420);
        clearDxvk.setOnClickListener(v -> {
            File d = new File(AppSettings.saveDir(act), "dxvk_cache");
            AppSettings.deleteRecursively(d);
            Toast.makeText(act, "DXVK shader cache cleared.", Toast.LENGTH_SHORT).show();
        });
        cacheRow.addView(clearDxvk);

        Button clearLsfg = actionBtn(act, "Clear LSFG Cache", 0xFF664420);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.leftMargin = dp(act, 8);
        clearLsfg.setOnClickListener(v -> {
            File d = new File(AppSettings.saveDir(act), "lsfg_spv");
            AppSettings.deleteRecursively(d);
            Toast.makeText(act, "LSFG SPIR-V cache cleared.", Toast.LENGTH_SHORT).show();
        });
        cacheRow.addView(clearLsfg, lp);
        body.addView(cacheRow);
    }

    // ---- Tab 5: Controls & Audio ----
    private static void buildControlsAudioTab(Activity act, LinearLayout body, AppSettings s, boolean inGame,
                                              Callbacks cb, AlertDialog[] dialogHolder) {
        addSliderRow(act, body, "Master Audio Volume (live)", 0, 100, 5, s.masterVolume(), "%", val -> {
            s.setMasterVolume(val);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Mute Audio (live)", s.audioMuted(), checked -> {
            s.setAudioMuted(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        addSpinnerRow(act, body, "Audio CPU Mode (live)", AppSettings.AUDIO_PERF_LABELS, s.audioPerfMode(), idx -> {
            s.setAudioPerfMode(idx);
            if (cb != null) cb.onSettingsChanged();
        });

        addSpinnerRow(act, body, "On-Screen Touch Pad (live)", new String[] {
            "Auto (Hide when physical gamepad connected)",
            "Always Show",
            "Always Hide"
        }, s.touchShowMode(), idx -> {
            s.setTouchShowMode(idx);
            if (cb != null) cb.onSettingsChanged();
        });

        addSliderRow(act, body, "Touch Opacity (live)", 15, 100, 5, Math.round(s.touchOpacity() * 100f), "%", val -> {
            s.setTouchOpacity(val / 100f);
            if (cb != null) cb.onSettingsChanged();
        });

        addSliderRow(act, body, "Touch Global Scale (live)", 60, 150, 5, Math.round(s.touchScale() * 100f), "%", val -> {
            s.setTouchScale(val / 100f);
            if (cb != null) cb.onSettingsChanged();
        });

        addSliderRow(act, body, "Camera Sensitivity (live)", 25, 300, 25, Math.round(s.touchCameraSens() * 100f), "%", val -> {
            s.setTouchCameraSens(val / 100f);
            if (cb != null) cb.onSettingsChanged();
        });

        addCheckRow(act, body, "Dynamic Floating Left Stick", s.leftStickDynamic(), checked -> {
            s.setLeftStickDynamic(checked);
            if (cb != null) cb.onSettingsChanged();
        });

        LinearLayout row = new LinearLayout(act);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setPadding(0, dp(act, 8), 0, dp(act, 4));

        Button remapBtn = actionBtn(act, "Remap Buttons (DIK)", 0xFF28559A);
        remapBtn.setOnClickListener(v -> showRemapDialog(act, s, cb));
        row.addView(remapBtn);

        if (inGame && cb != null) {
            Button edBtn = actionBtn(act, "Open Layout Editor", 0xFF2A586E);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.leftMargin = dp(act, 8);
            edBtn.setOnClickListener(v -> {
                if (dialogHolder[0] != null) dialogHolder[0].dismiss();
                cb.onOpenLayoutEditor();
            });
            row.addView(edBtn, lp);
        }

        Button resetBtn = actionBtn(act, "Reset All", 0xFF7A2626);
        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rlp.leftMargin = dp(act, 8);
        resetBtn.setOnClickListener(v -> {
            s.resetAll();
            Toast.makeText(act, "All settings reset to defaults.", Toast.LENGTH_SHORT).show();
            if (cb != null) cb.onSettingsChanged();
            if (dialogHolder[0] != null) dialogHolder[0].dismiss();
        });
        row.addView(resetBtn, rlp);
        body.addView(row);
    }

    private static void showRemapDialog(Activity act, AppSettings s, Callbacks cb) {
        int[] map = s.keyMap();
        String[] items = new String[AppSettings.BTN_NAMES.length];
        for (int i = 0; i < items.length; i++) {
            items[i] = AppSettings.BTN_NAMES[i] + "  ->  " + dikName(map[i]);
        }
        new AlertDialog.Builder(act)
            .setTitle("Remap Gamepad / Touch Buttons")
            .setItems(items, (d, btnIdx) -> {
                new AlertDialog.Builder(act)
                    .setTitle("Bind " + AppSettings.BTN_NAMES[btnIdx])
                    .setItems(REMAP_DIK_LABELS, (d2, keyIdx) -> {
                        s.setKeyMap(btnIdx, REMAP_DIK_VALUES[keyIdx]);
                        if (cb != null) cb.onSettingsChanged();
                        showRemapDialog(act, s, cb);
                    })
                    .show();
            })
            .setNeutralButton("Reset Defaults", (d, w) -> {
                s.resetKeyMap();
                if (cb != null) cb.onSettingsChanged();
                Toast.makeText(act, "Button bindings reset.", Toast.LENGTH_SHORT).show();
            })
            .setPositiveButton("Close", null)
            .show();
    }

    private static String dikName(int dik) {
        for (int i = 0; i < REMAP_DIK_VALUES.length; i++) {
            if (REMAP_DIK_VALUES[i] == dik) return REMAP_DIK_LABELS[i];
        }
        return String.format("DIK 0x%02X", dik);
    }

    // ---- UI Helpers ----

    private interface IntConsumer { void accept(int v); }
    private interface BoolConsumer { void accept(boolean v); }

    private static void addSectionNote(Activity act, LinearLayout parent, String msg) {
        TextView tv = text(act, msg, 12, 0xFF9EB4D2, false);
        tv.setPadding(0, dp(act, 2), 0, dp(act, 8));
        parent.addView(tv);
    }

    private static void addInfoCard(Activity act, LinearLayout parent, String msg) {
        TextView tv = text(act, msg, 12, 0xFFDCE8FA, false);
        tv.setPadding(dp(act, 10), dp(act, 8), dp(act, 10), dp(act, 8));
        tv.setBackground(box(0xFF182236, 0xFF334A6E, dp(act, 8)));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(act, 4);
        lp.bottomMargin = dp(act, 4);
        parent.addView(tv, lp);
    }

    private static void addSpinnerRow(Activity act, LinearLayout parent, String label, String[] opts,
                                      int initial, IntConsumer onPick) {
        LinearLayout row = new LinearLayout(act);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, dp(act, 5), 0, dp(act, 5));

        TextView tv = text(act, label, 13, 0xFFE6F0FF, false);
        row.addView(tv, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Spinner sp = new Spinner(act);
        ArrayAdapter<String> ad = new ArrayAdapter<>(act, android.R.layout.simple_spinner_item, opts);
        ad.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        sp.setAdapter(ad);
        int safeIdx = Math.max(0, Math.min(opts.length - 1, initial));
        sp.setSelection(safeIdx, false);
        final boolean[] ready = new boolean[] { false };
        sp.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) {
                if (v instanceof TextView) ((TextView) v).setTextColor(Color.WHITE);
                if (!ready[0]) { ready[0] = true; return; }
                onPick.accept(pos);
            }
            @Override public void onNothingSelected(AdapterView<?> p) {}
        });
        sp.post(() -> ready[0] = true);
        row.addView(sp, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.15f));
        parent.addView(row);
    }

    private static void addCheckRow(Activity act, LinearLayout parent, String label, boolean initial, BoolConsumer onToggle) {
        CheckBox cb = new CheckBox(act);
        cb.setText(label);
        cb.setTextColor(0xFFE6F0FF);
        cb.setTextSize(13f);
        cb.setChecked(initial);
        cb.setPadding(dp(act, 4), dp(act, 6), dp(act, 4), dp(act, 6));
        cb.setOnCheckedChangeListener((btn, checked) -> onToggle.accept(checked));
        parent.addView(cb);
    }

    private static void addSliderRow(Activity act, LinearLayout parent, String label, int min, int max, int step,
                                     int initial, String suffix, IntConsumer onChange) {
        LinearLayout box = new LinearLayout(act);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(0, dp(act, 4), 0, dp(act, 4));

        LinearLayout top = new LinearLayout(act);
        TextView lbl = text(act, label, 13, 0xFFE6F0FF, false);
        TextView val = text(act, initial + suffix, 13, 0xFF70C8FF, true);
        top.addView(lbl, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        top.addView(val);
        box.addView(top);

        SeekBar sb = new SeekBar(act);
        sb.setMax((max - min) / step);
        sb.setProgress(Math.max(0, Math.min(sb.getMax(), (initial - min) / step)));
        sb.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar bar, int p, boolean fromUser) {
                int v = min + p * step;
                val.setText(v + suffix);
                if (fromUser) onChange.accept(v);
            }
            @Override public void onStartTrackingTouch(SeekBar bar) {}
            @Override public void onStopTrackingTouch(SeekBar bar) {}
        });
        box.addView(sb);
        parent.addView(box);
    }

    private static TextView text(Activity act, String s, int sp, int color, boolean bold) {
        TextView tv = new TextView(act);
        tv.setText(s);
        tv.setTextSize(sp);
        tv.setTextColor(color);
        if (bold) tv.setTypeface(Typeface.DEFAULT_BOLD);
        return tv;
    }

    private static Button actionBtn(Activity act, String s, int bg) {
        Button b = new Button(act);
        b.setText(s);
        b.setTextColor(Color.WHITE);
        b.setAllCaps(false);
        b.setPadding(dp(act, 12), dp(act, 6), dp(act, 12), dp(act, 6));
        b.setBackground(box(bg, 0xFF5674A0, dp(act, 8)));
        return b;
    }

    private static GradientDrawable box(int fill, int stroke, int radius) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setStroke(2, stroke);
        d.setCornerRadius(radius);
        return d;
    }

    private static int dp(Activity act, int v) {
        return Math.round(v * act.getResources().getDisplayMetrics().density);
    }
}
