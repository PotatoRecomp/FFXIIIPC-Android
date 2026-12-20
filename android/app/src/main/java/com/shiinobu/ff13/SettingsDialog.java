package com.shiinobu.ff13;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.Dialog;
import android.content.Context;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.List;

/**
 * DOAX3S-style two-column landscape in-game quick menu & settings panel.
 *
 * Left column: vertical section list (Display, Effects, Performance, GPU & DXVK, LSFG 3.1,
 * Controls & Audio). Right column: scrollable dark cards with chips, switches, and sliders
 * matching LauncherActivity's FF XIII Cocoon palette (no legacy white Android Spinners).
 */
public final class SettingsDialog {
    public interface Callbacks {
        void onSettingsChanged();
        void onRequestPickDriverZip();
        void onRequestPickLsfgDll();
        void onOpenLayoutEditor();
        void onRestartGame();
        void onExitGame();
    }

    // Matching DOAX3S + FF XIII Cocoon palette
    private static final int BG       = 0xFF0F1219;
    private static final int SIDEBAR  = 0xFF131722;
    private static final int CARD     = 0xFF1A1F2B;
    private static final int CARD_ALT = 0xFF141824;
    private static final int LINE     = 0xFF2B3448;
    private static final int ACCENT   = 0xFF38A4FF;
    private static final int SEL_BG   = 0x2B38A4FF;
    private static final int TEXT     = 0xFFF2F4F8;
    private static final int SUB      = 0xFF9AA6BC;
    private static final int OK       = 0xFF5AD882;
    private static final int WARN     = 0xFFFFC15A;
    private static final int ERR      = 0xFFFF6B78;

    private static final int[] REMAP_DIK_CODES = new int[] {
        0x1C, 0x0E, 0x39, 0x0F, 0x01, 0x10, 0x11, 0x12, 0x13,
        0x1E, 0x1F, 0x20, 0x21, 0x2C, 0x2D, 0x2E, 0x2F,
        0x2A, 0x1D, 0x38, 0x02, 0x0B, 0xC8, 0xD0, 0xCB, 0xCD
    };
    private static final String[] REMAP_DIK_NAMES = new String[] {
        "Enter (Confirm)", "Backspace (Cancel)", "Space (Center Cam)", "Tab (Paradigm)", "Esc (Menu)",
        "Q (LT/Zoom)", "W (Up)", "E (Y/Menu)", "R (RT/Cam)",
        "A (Left)", "S (Down)", "D (Right)", "F",
        "Z", "X (Map/Gestalt)", "C (RB/Libra)", "V",
        "LShift (Walk)", "LCtrl", "LAlt", "1 (Navi/Skip)", "0 (Pause)",
        "Arrow Up", "Arrow Down", "Arrow Left", "Arrow Right"
    };

    private SettingsDialog() {}

    public static Dialog show(Activity act, AppSettings settings, boolean inGame, Callbacks cb) {
        Dialog dlg = new Dialog(act);
        dlg.requestWindowFeature(Window.FEATURE_NO_TITLE);
        dlg.setCancelable(true);

        LinearLayout outer = new LinearLayout(act);
        outer.setOrientation(LinearLayout.VERTICAL);
        outer.setBackground(roundBox(act, BG, 16, LINE));

        // 1. Header bar
        LinearLayout header = new LinearLayout(act);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);
        header.setPadding(dp(act, 16), dp(act, 11), dp(act, 16), dp(act, 10));

        TextView title = text(act, inGame ? "FF13 Quick Menu" : ("FF13 Settings (" + BetaGate.displayVersion() + ")"), 16f, TEXT, true);
        header.addView(title, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        if (inGame) {
            TextView badge = text(act, "\u25CF  GAME PAUSED", 11.5f, WARN, true);
            badge.setPadding(dp(act, 10), dp(act, 4), dp(act, 10), dp(act, 4));
            badge.setBackground(roundBox(act, 0xFF282218, 10, WARN));
            header.addView(badge, wrap());
        }
        outer.addView(header, matchWrap());
        outer.addView(divider(act));

        // 2. Main 2-column split (Left sidebar sections + Right scrollable settings cards)
        LinearLayout mid = new LinearLayout(act);
        mid.setOrientation(LinearLayout.HORIZONTAL);

        String[] sections = new String[] {
            "Display", "Effects", "Performance", "GPU & DXVK", "LSFG", "Controls"
        };

        ScrollView sideScroll = new ScrollView(act);
        sideScroll.setBackgroundColor(SIDEBAR);
        LinearLayout sideList = new LinearLayout(act);
        sideList.setOrientation(LinearLayout.VERTICAL);
        sideList.setPadding(dp(act, 8), dp(act, 8), dp(act, 8), dp(act, 8));
        sideScroll.addView(sideList);
        mid.addView(sideScroll, new LinearLayout.LayoutParams(dp(act, 146), ViewGroup.LayoutParams.MATCH_PARENT));

        View vdiv = new View(act);
        vdiv.setBackgroundColor(LINE);
        mid.addView(vdiv, new LinearLayout.LayoutParams(1, ViewGroup.LayoutParams.MATCH_PARENT));

        ScrollView bodyScroll = new ScrollView(act);
        LinearLayout body = new LinearLayout(act);
        body.setOrientation(LinearLayout.VERTICAL);
        body.setPadding(dp(act, 14), dp(act, 10), dp(act, 14), dp(act, 16));
        bodyScroll.addView(body);
        mid.addView(bodyScroll, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f));

        outer.addView(mid, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        outer.addView(divider(act));

        // 3. Footer bar
        LinearLayout footer = new LinearLayout(act);
        footer.setOrientation(LinearLayout.HORIZONTAL);
        footer.setGravity(Gravity.CENTER_VERTICAL);
        footer.setPadding(dp(act, 14), dp(act, 9), dp(act, 14), dp(act, 10));

        if (inGame && cb != null) {
            TextView layoutBtn = pillBtn(act, "Edit Layout", false, 0);
            layoutBtn.setOnClickListener(v -> {
                cb.onOpenLayoutEditor();
                dlg.dismiss();
            });
            footer.addView(layoutBtn, wrap());

            TextView restartBtn = pillBtn(act, "Restart", false, WARN);
            restartBtn.setTextColor(WARN);
            LinearLayout.LayoutParams rlp = wrap();
            rlp.leftMargin = dp(act, 8);
            restartBtn.setOnClickListener(v -> {
                dlg.dismiss();
                cb.onRestartGame();
            });
            footer.addView(restartBtn, rlp);

            TextView exitBtn = pillBtn(act, "Exit Game", false, ERR);
            exitBtn.setTextColor(ERR);
            LinearLayout.LayoutParams elp = wrap();
            elp.leftMargin = dp(act, 8);
            exitBtn.setOnClickListener(v -> {
                dlg.dismiss();
                cb.onExitGame();
            });
            footer.addView(exitBtn, elp);
        }

        View spacer = new View(act);
        footer.addView(spacer, new LinearLayout.LayoutParams(0, 1, 1f));

        TextView closeBtn = pillBtn(act, inGame ? "Resume" : "Done", true, 0);
        closeBtn.setPadding(dp(act, 22), dp(act, 9), dp(act, 22), dp(act, 9));
        closeBtn.setOnClickListener(v -> {
            if (cb != null) cb.onSettingsChanged();
            dlg.dismiss();
        });
        footer.addView(closeBtn, wrap());
        outer.addView(footer, matchWrap());

        // Wire section switching
        TextView[] sideBtns = new TextView[sections.length];
        Runnable[] builders = new Runnable[sections.length];
        final int[] activeIdx = new int[] { 0 };

        Runnable rebuildCurrent = new Runnable() {
            @Override public void run() {
                for (int i = 0; i < sideBtns.length; i++) {
                    boolean sel = (i == activeIdx[0]);
                    sideBtns[i].setBackground(sel ? roundBox(act, SEL_BG, 10, ACCENT) : null);
                    sideBtns[i].setTextColor(sel ? ACCENT : TEXT);
                    sideBtns[i].setTypeface(sel ? Typeface.DEFAULT_BOLD : Typeface.DEFAULT);
                }
                body.removeAllViews();
                builders[activeIdx[0]].run();
            }
        };

        builders[0] = () -> buildDisplaySection(act, body, settings, inGame, cb, rebuildCurrent);
        builders[1] = () -> buildEffectsSection(act, body, settings, cb, rebuildCurrent);
        builders[2] = () -> buildPerfSection(act, body, settings, cb, rebuildCurrent);
        builders[3] = () -> buildGpuDxvkSection(act, body, settings, inGame, cb, rebuildCurrent);
        builders[4] = () -> buildLsfgSection(act, body, settings, inGame, cb, rebuildCurrent);
        builders[5] = () -> buildControlsSection(act, body, settings, inGame, cb, dlg, rebuildCurrent);

        for (int i = 0; i < sections.length; i++) {
            final int idx = i;
            TextView tv = text(act, sections[i], 13.5f, TEXT, false);
            tv.setPadding(dp(act, 12), dp(act, 10), dp(act, 10), dp(act, 10));
            tv.setSingleLine(true);
            tv.setOnClickListener(v -> {
                activeIdx[0] = idx;
                rebuildCurrent.run();
                bodyScroll.scrollTo(0, 0);
            });
            LinearLayout.LayoutParams lp = matchWrap();
            if (i > 0) lp.topMargin = dp(act, 3);
            sideList.addView(tv, lp);
            sideBtns[i] = tv;
        }

        rebuildCurrent.run();

        dlg.setContentView(outer);
        dlg.show();
        if (dlg.getWindow() != null) {
            dlg.getWindow().setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
            int sw = act.getResources().getDisplayMetrics().widthPixels;
            int sh = act.getResources().getDisplayMetrics().heightPixels;
            int w = Math.round(sw * 0.92f);
            int h = Math.round(sh * 0.88f);
            dlg.getWindow().setLayout(w, h);
        }
        return dlg;
    }

    // ---- Section 0: Display ----
    private static void buildDisplaySection(Activity act, LinearLayout body, AppSettings s,
                                            boolean inGame, Callbacks cb, Runnable refresh) {
        LinearLayout card = card(act, body, "Display & Resolution",
            inGame ? "Aspect Ratio, FSR, and HUD apply live. Resolution, MSAA, and Shadow Map apply on next launch."
                   : "Lower resolution or disable MSAA for maximum mobile GPU performance.");

        label(act, card, "Internal Resolution (restart)");
        addChipGrid(act, card, new String[] { "240p", "360p", "480p", "540p", "576p FSR Q", "720p", "1080p" },
            s.resPresetIndex(), 3, idx -> {
                s.setResolution(AppSettings.RES_PRESETS[idx][0], AppSettings.RES_PRESETS[idx][1]);
                if (cb != null) cb.onSettingsChanged();
                refresh.run();
            });

        label(act, card, "3D MSAA (restart)");
        addChipRow(act, card, new String[] { "Off (0x)", "2x MSAA", "4x MSAA" }, s.msaaIndex(), idx -> {
            s.setMsaaSamples(AppSettings.MSAA_VALUES[idx]);
            if (cb != null) cb.onSettingsChanged();
            refresh.run();
        });

        label(act, card, "Shadow Map Size (restart)");
        addChipRow(act, card, new String[] { "256", "512", "1024" }, s.shadowResIndex(), idx -> {
            s.setShadowRes(AppSettings.SHADOW_RES_VALUES[idx]);
            if (cb != null) cb.onSettingsChanged();
            refresh.run();
        });

        label(act, card, "Aspect Ratio (live)");
        addChipRow(act, card, new String[] { "16:9 Fit", "Fill / Stretch" }, s.aspectMode(), idx -> {
            s.setAspectMode(idx);
            if (cb != null) cb.onSettingsChanged();
            refresh.run();
        });

        label(act, card, "AMD FSR 1.0 Upscaling (live)");
        addChipRow(act, card, new String[] { "Off", "RCAS", "EASU+RCAS" }, s.fsrMode(), idx -> {
            s.setFsrMode(idx);
            if (cb != null) cb.onSettingsChanged();
            refresh.run();
        });

        addSlider(act, card, "FSR Sharpness (live)", 0, 100, 10, s.fsrSharpness(), "%", val -> {
            s.setFsrSharpness(val);
            if (cb != null) cb.onSettingsChanged();
        });

        label(act, card, "Performance Overlay (live)");
        addChipRow(act, card, new String[] { "Off", "Minimal", "Compact", "Full+Graph" }, s.hudMode(), idx -> {
            s.setHudMode(idx);
            if (cb != null) cb.onSettingsChanged();
            refresh.run();
        });
    }

    // ---- Section 1: Effects (live reversible!) ----
    private static void buildEffectsSection(Activity act, LinearLayout body, AppSettings s,
                                            Callbacks cb, Runnable refresh) {
        LinearLayout card = card(act, body, "Effects & Raw Performance (Live)",
            "Every toggle applies instantly in 3D scenes with zero restart.");

        label(act, card, "1-Click Preset");
        LinearLayout prow = new LinearLayout(act);
        prow.setOrientation(LinearLayout.HORIZONTAL);
        TextView pDef = pillBtn(act, "Default", false, 0);
        pDef.setOnClickListener(v -> {
            s.applyGfxPreset(0);
            if (cb != null) cb.onSettingsChanged();
            Toast.makeText(act, "Preset: Default Visual applied.", Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        TextView pPerf = pillBtn(act, "Performance", false, 0);
        pPerf.setOnClickListener(v -> {
            s.applyGfxPreset(1);
            if (cb != null) cb.onSettingsChanged();
            Toast.makeText(act, "Preset: Performance applied.", Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        TextView pUltra = pillBtn(act, "Ultra Raw", false, 0);
        pUltra.setOnClickListener(v -> {
            s.applyGfxPreset(2);
            if (cb != null) cb.onSettingsChanged();
            Toast.makeText(act, "Preset: Ultra Raw FPS applied.", Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        prow.addView(pDef, weight1(0));
        prow.addView(pPerf, weight1(dp(act, 6)));
        prow.addView(pUltra, weight1(dp(act, 6)));
        card.addView(prow, matchWrap());

        addSwitch(act, card, "PostFX Master (Glare / DOF / Blur)", null, s.gfxPostFx(), v -> {
            s.setGfxPostFx(v); if (cb != null) cb.onSettingsChanged();
        });
        label(act, card, "Shadows (live - Half-Rate cuts shadow GPU cost 50%)");
        int[] shModes = new int[] { 1, 2, 0 };
        int shIdx = s.gfxShadowsMode() == 1 ? 0 : (s.gfxShadowsMode() == 2 ? 1 : 2);
        addChipRow(act, card, new String[] { "Full", "Half-Rate", "Off" }, shIdx, idx -> {
            s.setGfxShadowsMode(shModes[idx]);
            if (cb != null) cb.onSettingsChanged();
            refresh.run();
        });
        addSwitch(act, card, "Bloom / Glare", null, s.gfxBloom(), v -> {
            s.setGfxBloom(v); if (cb != null) cb.onSettingsChanged();
        });
        addSwitch(act, card, "Depth of Field (DOF)", null, s.gfxDof(), v -> {
            s.setGfxDof(v); if (cb != null) cb.onSettingsChanged();
        });
        addSwitch(act, card, "Blur & Radial Blur", null, s.gfxBlur(), v -> {
            s.setGfxBlur(v); if (cb != null) cb.onSettingsChanged();
        });
        addSwitch(act, card, "Volumetric Light", null, s.gfxVolLight(), v -> {
            s.setGfxVolLight(v); if (cb != null) cb.onSettingsChanged();
        });
        addSwitch(act, card, "VFX Particles", null, s.gfxParticles(), v -> {
            s.setGfxParticles(v); if (cb != null) cb.onSettingsChanged();
        });
        addSwitch(act, card, "Distance Fog", null, s.gfxFog(), v -> {
            s.setGfxFog(v); if (cb != null) cb.onSettingsChanged();
        });

        label(act, card, "Dynamic Lighting (live)");
        addChipRow(act, card, new String[] { "Full", "No Point", "Simple" }, s.gfxLightingMode(), idx -> {
            s.setGfxLightingMode(idx); if (cb != null) cb.onSettingsChanged(); refresh.run();
        });

        label(act, card, "Texture Filtering (live)");
        addChipRow(act, card, new String[] { "Default", "Bilinear", "Fastest" }, s.gfxTexFilter(), idx -> {
            s.setGfxTexFilter(idx); if (cb != null) cb.onSettingsChanged(); refresh.run();
        });

        label(act, card, "Mipmap LOD Bias (live)");
        addChipRow(act, card, new String[] { "0 (Sharp)", "+1", "+2 (Max Save)" }, s.gfxMipLodBias(), idx -> {
            s.setGfxMipLodBias(idx); if (cb != null) cb.onSettingsChanged(); refresh.run();
        });

        label(act, card, "Draw Distance (live - safe prop/object culling)");
        addChipRow(act, card, new String[] { "Full", "High", "Med", "Low", "ULow" }, s.gfxDrawDistance(), idx -> {
            s.setGfxDrawDistance(idx); if (cb != null) cb.onSettingsChanged(); refresh.run();
        });
    }

    // ---- Section 2: Performance & Pacing ----
    private static void buildPerfSection(Activity act, LinearLayout body, AppSettings s,
                                         Callbacks cb, Runnable refresh) {
        LinearLayout card = card(act, body, "Frame Pacing & Thermal", null);

        addSwitch(act, card, "Unlock Engine Frame Pacer (live)",
            "Breaks Crystal Tools 30/20/15 FPS quantization trap (+54-60% FPS on mid-range SoCs).",
            s.unlockFramePacer(), v -> {
                s.setUnlockFramePacer(v);
                if (cb != null) cb.onSettingsChanged();
            });

        label(act, card, "FPS Cap (live)");
        addChipRow(act, card, new String[] { "Unlimited", "30 FPS", "40 FPS", "60 FPS" }, s.fpsCapIndex(), idx -> {
            s.setFpsCap(AppSettings.FPS_CAPS[idx]);
            if (cb != null) cb.onSettingsChanged();
            refresh.run();
        });

        addSwitch(act, card, "Thermal Backoff Control (live)",
            "Reduces background worker spin when device temperature climbs.",
            s.thermalControl(), v -> {
                s.setThermalControl(v);
                if (cb != null) cb.onSettingsChanged();
            });
    }

    // ---- Section 3: GPU Driver & DXVK ----
    private static void buildGpuDxvkSection(Activity act, LinearLayout body, AppSettings s,
                                            boolean inGame, Callbacks cb, Runnable refresh) {
        LinearLayout gpuCard = card(act, body, "Custom Vulkan Driver",
            "Driver selection applies on next game launch. Auto crash-guard reverts faulty drivers.");

        GpuDrivers.Driver active = GpuDrivers.find(act, s.gpuDriverId());
        TextView drvTxt = text(act, active != null ? ("\u25CF  " + active.label()) : "\u25CB  System Stock Vulkan",
            13f, active != null ? OK : TEXT, true);
        drvTxt.setPadding(0, dp(act, 4), 0, dp(act, 8));
        gpuCard.addView(drvTxt);

        List<GpuDrivers.Driver> installed = GpuDrivers.installed(act);
        String[] drvLabels = new String[installed.size() + 1];
        drvLabels[0] = "System Stock";
        int selIdx = 0;
        for (int i = 0; i < installed.size(); i++) {
            drvLabels[i + 1] = installed.get(i).label();
            if (installed.get(i).id.equals(s.gpuDriverId())) selIdx = i + 1;
        }
        if (drvLabels.length > 1) {
            addChipGrid(act, gpuCard, drvLabels, selIdx, Math.min(2, drvLabels.length), idx -> {
                s.setGpuDriverId(idx == 0 ? "" : installed.get(idx - 1).id);
                if (cb != null) cb.onSettingsChanged();
                refresh.run();
            });
        }

        if (!inGame && cb != null) {
            TextView pick = pillBtn(act, "Import Turnip .zip", false, 0);
            pick.setOnClickListener(v -> cb.onRequestPickDriverZip());
            LinearLayout.LayoutParams lp = wrap();
            lp.topMargin = dp(act, 8);
            gpuCard.addView(pick, lp);
        }

        LinearLayout dxvkCard = card(act, body, "DXVK Vulkan Tweaks (restart)", null);
        addSwitch(act, dxvkCard, "DXVK Async Pipelines (Flicker-Free)",
            "Offloads blended VFX shader compiles while keeping characters/world synchronous.",
            s.dxvkAsync(), v -> { s.setDxvkAsync(v); if (cb != null) cb.onSettingsChanged(); });
        addSwitch(act, dxvkCard, "DXVK TBDR RenderPass Optimization",
            "Uses VK_KHR_load_store_op_none to cut tile memory bandwidth.",
            s.dxvkTbdrOpt(), v -> { s.setDxvkTbdrOpt(v); if (cb != null) cb.onSettingsChanged(); });
        addSwitch(act, dxvkCard, "FP16 Pixel Shaders (Experimental, restart)",
            "Relaxes pixel color/lighting ALU to FP16 on Mali/mobile GPUs (UV/depth stay FP32; triggers 1x re-compile).",
            s.dxvkFp16(), v -> { s.setDxvkFp16(v); if (cb != null) cb.onSettingsChanged(); });
        addSwitch(act, dxvkCard, "VSync (presentInterval=1)", null,
            s.dxvkVsync(), v -> { s.setDxvkVsync(v); if (cb != null) cb.onSettingsChanged(); });
        addSwitch(act, dxvkCard, "Lenient Clear (faster TBDR clears)", null,
            s.dxvkLenientClear(), v -> { s.setDxvkLenientClear(v); if (cb != null) cb.onSettingsChanged(); });
        addSwitch(act, dxvkCard, "Strict D3D9 Float Emulation", null,
            s.dxvkFloatEmu(), v -> { s.setDxvkFloatEmu(v); if (cb != null) cb.onSettingsChanged(); });

        label(act, dxvkCard, "Max Frame Latency");
        addChipRow(act, dxvkCard, new String[] { "1", "2", "3", "4" }, Math.max(0, Math.min(3, s.dxvkMaxLatency() - 1)), idx -> {
            s.setDxvkMaxLatency(idx + 1); if (cb != null) cb.onSettingsChanged(); refresh.run();
        });

        LinearLayout cRow = new LinearLayout(act);
        cRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams cLp = matchWrap();
        cLp.topMargin = dp(act, 10);
        TextView clrDxvk = pillBtn(act, "Clear DXVK Cache", false, WARN);
        clrDxvk.setOnClickListener(v -> {
            File d = s.dxvkCacheDir();
            AppSettings.deleteRecursively(d);
            d.mkdirs();
            Toast.makeText(act, "DXVK shader cache cleared.", Toast.LENGTH_SHORT).show();
        });
        TextView clrLsfg = pillBtn(act, "Clear LSFG Cache", false, WARN);
        clrLsfg.setOnClickListener(v -> {
            File d = s.lsfgCacheDir();
            AppSettings.deleteRecursively(d);
            d.mkdirs();
            Toast.makeText(act, "LSFG SPIR-V cache cleared.", Toast.LENGTH_SHORT).show();
        });
        cRow.addView(clrDxvk, weight1(0));
        cRow.addView(clrLsfg, weight1(dp(act, 8)));
        dxvkCard.addView(cRow, cLp);
    }

    // ---- Section 4: LSFG ----
    private static void buildLsfgSection(Activity act, LinearLayout body, AppSettings s,
                                         boolean inGame, Callbacks cb, Runnable refresh) {
        LinearLayout card = card(act, body, "LSFG",
            "Frame Generation (Lossless). Uses Lossless.dll from your copy of Lossless Scaling.");

        String dll = s.resolveLsfgDll(act);
        boolean hasDll = !dll.isEmpty();
        TextView st = text(act, hasDll ? "\u25CF  Lossless.dll ready" : "\u25CB  Lossless.dll missing (import in Launcher)",
            13f, hasDll ? OK : WARN, true);
        st.setPadding(0, dp(act, 4), 0, dp(act, 8));
        card.addView(st);

        if (!inGame && cb != null) {
            TextView pick = pillBtn(act, hasDll ? "Change Lossless.dll" : "Pick Lossless.dll", false, 0);
            pick.setOnClickListener(v -> cb.onRequestPickLsfgDll());
            card.addView(pick, wrap());
        }

        // Multiplier row: disabled & dimmed when Lossless.dll is missing
        LinearLayout multWrap = new LinearLayout(act);
        multWrap.setOrientation(LinearLayout.VERTICAL);
        label(act, multWrap, "Multiplier (live)");
        int multIdx = hasDll ? Math.max(0, Math.min(3, s.lsfgMultiplier() - 1)) : 0;
        addChipRow(act, multWrap, new String[] { "Off", "2x", "3x", "4x" }, multIdx, idx -> {
            if (!hasDll) return;
            s.setLsfgMultiplier(idx + 1);
            if (cb != null) cb.onSettingsChanged();
            refresh.run();
        });
        setSectionEnabled(multWrap, hasDll);
        card.addView(multWrap, matchWrap());

        // Sub-options below Multiplier: disabled & dimmed when Lossless.dll is missing OR Multiplier is Off
        boolean lsfgActive = hasDll && s.lsfgMultiplier() > 1;
        LinearLayout subWrap = new LinearLayout(act);
        subWrap.setOrientation(LinearLayout.VERTICAL);
        label(act, subWrap, "Optical Flow Scale (live)");
        int[] flowVals = new int[] { 25, 35, 50, 75, 100 };
        int curFlow = s.lsfgFlowScale();
        int flowIdx = curFlow <= 30 ? 0 : (curFlow <= 42 ? 1 : (curFlow <= 62 ? 2 : (curFlow <= 85 ? 3 : 4)));
        addChipRow(act, subWrap, new String[] { "25%", "35%", "50%", "75%", "100%" }, flowIdx, idx -> {
            if (!lsfgActive) return;
            s.setLsfgFlowScale(flowVals[idx]);
            if (cb != null) cb.onSettingsChanged();
            refresh.run();
        });
        label(act, subWrap, "LSFG Compute Resolution (live - keeps native crisp)");
        int[] maxHVals = new int[] { 432, 480, 540, 0 };
        int curMaxH = s.lsfgMaxHeight();
        int maxHIdx = (curMaxH == 0) ? 3 : (curMaxH <= 448 ? 0 : (curMaxH <= 500 ? 1 : 2));
        addChipRow(act, subWrap, new String[] { "432p", "480p", "540p", "Native" }, maxHIdx, idx -> {
            if (!lsfgActive) return;
            s.setLsfgMaxHeight(maxHVals[idx]);
            if (cb != null) cb.onSettingsChanged();
            refresh.run();
        });
        addSwitch(act, subWrap, "Auto-Bypass during Bink2 FMV (live)", null, s.lsfgBypassFmv(), v -> {
            if (!lsfgActive) return;
            s.setLsfgBypassFmv(v);
            if (cb != null) cb.onSettingsChanged();
        });
        setSectionEnabled(subWrap, lsfgActive);
        card.addView(subWrap, matchWrap());
    }

    private static void setSectionEnabled(View v, boolean enabled) {
        v.setEnabled(enabled);
        v.setAlpha(enabled ? 1.0f : 0.35f);
        if (v instanceof ViewGroup) {
            ViewGroup vg = (ViewGroup) v;
            for (int i = 0; i < vg.getChildCount(); i++) {
                View child = vg.getChildAt(i);
                child.setEnabled(enabled);
                child.setClickable(enabled);
                if (child instanceof ViewGroup) {
                    setChildEnabledDeep((ViewGroup) child, enabled);
                }
            }
        }
    }

    private static void setChildEnabledDeep(ViewGroup vg, boolean enabled) {
        for (int i = 0; i < vg.getChildCount(); i++) {
            View child = vg.getChildAt(i);
            child.setEnabled(enabled);
            child.setClickable(enabled);
            if (child instanceof ViewGroup) {
                setChildEnabledDeep((ViewGroup) child, enabled);
            }
        }
    }

    // ---- Section 5: Controls & Audio ----
    private static void buildControlsSection(Activity act, LinearLayout body, AppSettings s,
                                             boolean inGame, Callbacks cb, Dialog dlg, Runnable refresh) {
        LinearLayout audioCard = card(act, body, "Audio (Live)", null);
        addSlider(act, audioCard, "Master Volume", 0, 100, 5, s.masterVolume(), "%", val -> {
            s.setMasterVolume(val); if (cb != null) cb.onSettingsChanged();
        });
        addSwitch(act, audioCard, "Mute Audio", null, s.audioMuted(), v -> {
            s.setAudioMuted(v); if (cb != null) cb.onSettingsChanged();
        });
        label(act, audioCard, "Audio CPU Mode (live)");
        addChipRow(act, audioCard, new String[] { "Normal", "Low-CPU", "Silent" }, s.audioPerfMode(), idx -> {
            s.setAudioPerfMode(idx); if (cb != null) cb.onSettingsChanged(); refresh.run();
        });

        LinearLayout touchCard = card(act, body, "Touch Controls & Gamepad (Live)", null);
        label(act, touchCard, "On-Screen Touch Gamepad");
        addChipRow(act, touchCard, new String[] { "Auto", "Always", "Hidden" }, s.touchShowMode(), idx -> {
            s.setTouchShowMode(idx); if (cb != null) cb.onSettingsChanged(); refresh.run();
        });

        addSlider(act, touchCard, "Button Opacity", 15, 100, 5, Math.round(s.touchOpacity() * 100f), "%", val -> {
            s.setTouchOpacity(val / 100f); if (cb != null) cb.onSettingsChanged();
        });
        addSlider(act, touchCard, "Global Button Scale", 60, 160, 5, Math.round(s.touchScale() * 100f), "%", val -> {
            s.setTouchScale(val / 100f); if (cb != null) cb.onSettingsChanged();
        });
        addSlider(act, touchCard, "Camera Swipe Sensitivity", 25, 250, 15, Math.round(s.touchCameraSens() * 100f), "%", val -> {
            s.setTouchCameraSens(val / 100f); if (cb != null) cb.onSettingsChanged();
        });

        addSwitch(act, touchCard, "Dynamic Left Stick (follows thumb)", null, s.leftStickDynamic(), v -> {
            s.setLeftStickDynamic(v); if (cb != null) cb.onSettingsChanged();
        });

        LinearLayout btnRow = new LinearLayout(act);
        btnRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams brLp = matchWrap();
        brLp.topMargin = dp(act, 10);

        TextView remapBtn = pillBtn(act, "Remap Buttons", false, 0);
        remapBtn.setOnClickListener(v -> showRemapDialog(act, s, cb));
        btnRow.addView(remapBtn, weight1(0));

        TextView resetBtn = pillBtn(act, "Reset Settings", false, ERR);
        resetBtn.setTextColor(ERR);
        resetBtn.setOnClickListener(v -> {
            s.resetAll();
            if (cb != null) cb.onSettingsChanged();
            Toast.makeText(act, "All settings reset to defaults.", Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        btnRow.addView(resetBtn, weight1(dp(act, 8)));
        touchCard.addView(btnRow, brLp);
    }

    private static void showRemapDialog(Activity act, AppSettings s, Callbacks cb) {
        int[] km = s.keyMap();
        String[] rows = new String[AppSettings.BTN_NAMES.length];
        for (int i = 0; i < rows.length; i++) {
            rows[i] = AppSettings.BTN_NAMES[i] + "  \u2192  " + dikName(km[i]);
        }
        new AlertDialog.Builder(act)
            .setTitle("Remap Touch Button")
            .setItems(rows, (d, which) -> {
                new AlertDialog.Builder(act)
                    .setTitle("Assign key for " + AppSettings.BTN_NAMES[which])
                    .setItems(REMAP_DIK_NAMES, (d2, kIdx) -> {
                        s.setKeyMap(which, REMAP_DIK_CODES[kIdx]);
                        if (cb != null) cb.onSettingsChanged();
                        showRemapDialog(act, s, cb);
                    })
                    .setNegativeButton("Cancel", null)
                    .show();
            })
            .setNeutralButton("Reset Bindings", (d, w) -> {
                s.resetKeyMap();
                if (cb != null) cb.onSettingsChanged();
                Toast.makeText(act, "Button bindings reset.", Toast.LENGTH_SHORT).show();
            })
            .setNegativeButton("Close", null)
            .show();
    }

    private static String dikName(int code) {
        for (int i = 0; i < REMAP_DIK_CODES.length; i++) {
            if (REMAP_DIK_CODES[i] == code) return REMAP_DIK_NAMES[i];
        }
        return String.format("DIK 0x%02X", code);
    }

    /** Copy user-picked Lossless.dll into app-private files/lsfg/Lossless.dll (shared with LauncherActivity). */
    public static File importLsfgDll(Context ctx, InputStream in) throws Exception {
        File dir = new File(ctx.getFilesDir(), "lsfg");
        dir.mkdirs();
        File dst = new File(dir, "Lossless.dll");
        File tmp = new File(dir, "Lossless.dll.tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            byte[] buf = new byte[65536];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        }
        if (tmp.length() < 65536) {
            tmp.delete();
            throw new Exception("File too small to be Lossless.dll");
        }
        if (dst.exists()) dst.delete();
        if (!tmp.renameTo(dst)) {
            try (FileInputStream fin = new FileInputStream(tmp);
                 FileOutputStream fout = new FileOutputStream(dst)) {
                byte[] buf = new byte[65536];
                int n;
                while ((n = fin.read(buf)) > 0) fout.write(buf, 0, n);
            }
            tmp.delete();
        }
        return dst;
    }

    // ---- DOAX3S-style widget helpers ----

    private interface IntPick { void onPick(int idx); }
    private interface BoolPick { void onToggle(boolean v); }

    private static LinearLayout card(Context ctx, LinearLayout into, String title, String sub) {
        LinearLayout c = new LinearLayout(ctx);
        c.setOrientation(LinearLayout.VERTICAL);
        c.setPadding(dp(ctx, 13), dp(ctx, 11), dp(ctx, 13), dp(ctx, 13));
        c.setBackground(roundBox(ctx, CARD, 14, LINE));
        LinearLayout.LayoutParams lp = matchWrap();
        lp.bottomMargin = dp(ctx, 10);
        into.addView(c, lp);
        if (title != null) c.addView(text(ctx, title, 14.5f, TEXT, true));
        if (sub != null) {
            TextView sv = text(ctx, sub, 11.5f, SUB, false);
            sv.setPadding(0, dp(ctx, 2), 0, dp(ctx, 6));
            c.addView(sv);
        }
        return c;
    }

    private static void label(Context ctx, LinearLayout card, String s) {
        TextView tv = text(ctx, s, 11.5f, SUB, true);
        tv.setPadding(0, dp(ctx, 9), 0, dp(ctx, 5));
        card.addView(tv);
    }

    private static void addChipRow(Context ctx, LinearLayout card, String[] labels, int selIdx, IntPick cb) {
        LinearLayout row = new LinearLayout(ctx);
        row.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < labels.length; i++) {
            final int idx = i;
            boolean sel = (i == selIdx);
            TextView ch = text(ctx, labels[i], 12f, sel ? 0xFF081018 : TEXT, sel);
            ch.setGravity(Gravity.CENTER);
            ch.setSingleLine(true);
            ch.setPadding(dp(ctx, 6), dp(ctx, 7), dp(ctx, 6), dp(ctx, 7));
            ch.setBackground(roundBox(ctx, sel ? ACCENT : CARD_ALT, 11, sel ? ACCENT : LINE));
            ch.setOnClickListener(v -> cb.onPick(idx));
            row.addView(ch, weight1(i > 0 ? dp(ctx, 6) : 0));
        }
        card.addView(row, matchWrap());
    }

    private static void addChipGrid(Context ctx, LinearLayout card, String[] labels, int selIdx, int cols, IntPick cb) {
        for (int start = 0; start < labels.length; start += cols) {
            LinearLayout row = new LinearLayout(ctx);
            row.setOrientation(LinearLayout.HORIZONTAL);
            LinearLayout.LayoutParams rlp = matchWrap();
            if (start > 0) rlp.topMargin = dp(ctx, 6);
            int end = Math.min(labels.length, start + cols);
            for (int i = start; i < end; i++) {
                final int idx = i;
                boolean sel = (i == selIdx);
                TextView ch = text(ctx, labels[i], 12f, sel ? 0xFF081018 : TEXT, sel);
                ch.setGravity(Gravity.CENTER);
                ch.setSingleLine(true);
                ch.setPadding(dp(ctx, 6), dp(ctx, 7), dp(ctx, 6), dp(ctx, 7));
                ch.setBackground(roundBox(ctx, sel ? ACCENT : CARD_ALT, 11, sel ? ACCENT : LINE));
                ch.setOnClickListener(v -> cb.onPick(idx));
                row.addView(ch, weight1(i > start ? dp(ctx, 6) : 0));
            }
            card.addView(row, rlp);
        }
    }

    private static void addSwitch(Context ctx, LinearLayout card, String title, String sub, boolean checked, BoolPick cb) {
        LinearLayout row = new LinearLayout(ctx);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, dp(ctx, 6), 0, dp(ctx, 2));

        LinearLayout col = new LinearLayout(ctx);
        col.setOrientation(LinearLayout.VERTICAL);
        col.addView(text(ctx, title, 13f, TEXT, false));
        if (sub != null && !sub.isEmpty()) {
            TextView sv = text(ctx, sub, 11f, SUB, false);
            sv.setPadding(0, dp(ctx, 1), 0, 0);
            col.addView(sv);
        }
        row.addView(col, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Switch sw = new Switch(ctx);
        sw.setChecked(checked);
        sw.setOnCheckedChangeListener((b, isChecked) -> cb.onToggle(isChecked));
        row.addView(sw, wrap());
        card.addView(row, matchWrap());
    }

    private static void addSlider(Context ctx, LinearLayout card, String title,
                                  int min, int max, int step, int cur, String unit, IntPick cb) {
        LinearLayout top = new LinearLayout(ctx);
        top.setOrientation(LinearLayout.HORIZONTAL);
        top.setPadding(0, dp(ctx, 8), 0, dp(ctx, 2));
        top.addView(text(ctx, title, 12.5f, TEXT, false),
            new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        TextView valTv = text(ctx, cur + unit, 12.5f, ACCENT, true);
        top.addView(valTv, wrap());
        card.addView(top, matchWrap());

        SeekBar sb = new SeekBar(ctx);
        sb.setMax((max - min) / step);
        sb.setProgress(Math.max(0, Math.min(sb.getMax(), (cur - min) / step)));
        sb.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar seekBar, int p, boolean fromUser) {
                int v = min + p * step;
                valTv.setText(v + unit);
                if (fromUser) cb.onPick(v);
            }
            @Override public void onStartTrackingTouch(SeekBar seekBar) {}
            @Override public void onStopTrackingTouch(SeekBar seekBar) {}
        });
        card.addView(sb, matchWrap());
    }

    private static TextView pillBtn(Context ctx, String label, boolean primary, int borderOverride) {
        int stroke = borderOverride != 0 ? borderOverride : (primary ? ACCENT : LINE);
        TextView b = text(ctx, label, 13f, primary ? 0xFF081018 : TEXT, true);
        b.setGravity(Gravity.CENTER);
        b.setSingleLine(true);
        b.setPadding(dp(ctx, 13), dp(ctx, 8), dp(ctx, 13), dp(ctx, 8));
        b.setBackground(roundBox(ctx, primary ? ACCENT : CARD_ALT, 12, stroke));
        return b;
    }

    private static View divider(Context ctx) {
        View v = new View(ctx);
        v.setBackgroundColor(LINE);
        v.setLayoutParams(new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 1));
        return v;
    }

    private static TextView text(Context ctx, String s, float sp, int color, boolean bold) {
        TextView tv = new TextView(ctx);
        tv.setText(s);
        tv.setTextSize(sp);
        tv.setTextColor(color);
        if (bold) tv.setTypeface(Typeface.DEFAULT_BOLD);
        return tv;
    }

    private static GradientDrawable roundBox(Context ctx, int fill, int radiusDp, int stroke) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(dp(ctx, radiusDp));
        d.setStroke(dp(ctx, 1), stroke);
        return d;
    }

    private static LinearLayout.LayoutParams matchWrap() {
        return new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
    }

    private static LinearLayout.LayoutParams wrap() {
        return new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
    }

    private static LinearLayout.LayoutParams weight1(int leftMarginPx) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        lp.leftMargin = leftMarginPx;
        return lp;
    }

    private static int dp(Context ctx, int v) {
        return Math.round(v * ctx.getResources().getDisplayMetrics().density);
    }
}
