package com.shiinobu.ff13;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.util.List;

/**
 * Single-gate unified settings UI shared by BOTH LauncherActivity (portrait) and
 * SettingsDialog / FF13Activity (landscape 2-column in-game quick menu).
 *
 * Guarantees 100% identical controls, presets, high-contrast custom ON/OFF toggle pills,
 * active preset indicators, PostFX Master parent-child dimming, and explicit LIVE vs RESTART
 * tagging across every entry point.
 */
public final class SettingsPanel {
    public static final int SEC_DISPLAY     = 0;
    public static final int SEC_GRAPHICS    = 1;
    public static final int SEC_PERFORMANCE = 2;
    public static final int SEC_LSFG        = 3;
    public static final int SEC_AUDIO       = 4;
    public static final int SEC_CONTROLS    = 5;
    public static final int SEC_CHEATS      = 6;
    public static final int SEC_SYSTEM      = 7;
    public static final int SECTION_COUNT   = 8;
    private static final float LSFG_MIN_BASE_FPS = 20f;
    private static final int[] LSFG_TARGETS = { 60, 90, 120 };

    public static final String[] SECTION_TITLES = new String[] {
        "Display", "Graphics", "Performance", "LSFG", "Audio", "Controls", "Cheats", "System"
    };

    public interface HostCallbacks {
        void onSettingsChanged();
        void onRestartSettingChanged(String label);
        void onRequestSwitchDriver();
        void onRequestPickDriverZip();
        void onRequestPrecompileFull();
        void onRequestPickLsfgDll();
        void onCacheCleared();
        void onLanguageChanged();
    }

    // Unified FF XIII Cocoon dark palette
    public static final int BG       = 0xFF0F1219;
    public static final int SIDEBAR  = 0xFF131722;
    public static final int CARD     = 0xFF1A1F2B;
    public static final int CARD_ALT = 0xFF141824;
    public static final int LINE     = 0xFF2B3448;
    public static final int ACCENT   = 0xFF38A4FF;
    public static final int SEL_BG   = 0x2B38A4FF;
    public static final int TEXT     = 0xFFF2F4F8;
    public static final int SUB      = 0xFF9AA6BC;
    public static final int OK       = 0xFF5AD882;
    public static final int WARN     = 0xFFFFC15A;
    public static final int ERR      = 0xFFFF6B78;

    private static final int TOGGLE_ON_BG     = 0xFF124D3A;
    private static final int TOGGLE_ON_STROKE = 0xFF5AD882;
    private static final int TOGGLE_OFF_BG    = 0xFF1B202D;
    private static final int TOGGLE_OFF_STROKE= 0xFF4C5770;
    private static final int TOGGLE_OFF_KNOB  = 0xFF7D89A3;

    // Persist Expert/Advanced foldout states across UI rebuilds within the session
    private static boolean sAdvDxvkExpanded    = false;
    private static boolean sAdvEffectsExpanded = false;
    private static boolean sAdvPacingExpanded  = false;
    private static boolean sAdvDriverExpanded  = false;

    private static final int[] REMAP_DIK_CODES = new int[] {
        0x1C, 0x0E, 0x39, 0x0F, 0x01, 0x10, 0x11, 0x12, 0x13,
        0x1E, 0x1F, 0x20, 0x21, 0x2C, 0x2D, 0x2E, 0x2F,
        0x2A, 0x1D, 0x38, 0x02, 0x0B, 0xC8, 0xD0, 0xCB, 0xCD
    };
    private static final String[] REMAP_DIK_NAMES = new String[] {
        "Enter \u00B7 Confirm", "Backspace \u00B7 Cancel", "Space \u00B7 Center Cam", "Tab \u00B7 Paradigm", "Esc \u00B7 Menu",
        "Q \u00B7 LT/Zoom", "W \u00B7 Up", "E \u00B7 Y/Menu", "R \u00B7 RT/Cam",
        "A \u00B7 Left", "S \u00B7 Down", "D \u00B7 Right", "F",
        "Z", "X \u00B7 Map/Gestalt", "C \u00B7 RB/Libra", "V",
        "LShift \u00B7 Walk", "LCtrl", "LAlt", "1 \u00B7 Navi/Skip", "0 \u00B7 Pause",
        "Arrow Up", "Arrow Down", "Arrow Left", "Arrow Right"
    };

    private SettingsPanel() {}

    /** Render the launcher's sections sequentially. Cheats, Controls and Audio are in-game only. */
    public static void buildAllSections(Activity act, LinearLayout parent, AppSettings s,
                                        boolean inGame, HostCallbacks cb, Runnable refresh) {
        s.reloadIfChanged();
        for (int i = 0; i < SECTION_COUNT; i++) {
            if (!inGame && (i == SEC_CHEATS || i == SEC_CONTROLS || i == SEC_AUDIO)) continue;
            buildSection(act, parent, i, s, inGame, cb, refresh);
        }
    }

    /** Render a single section by index (Cheats is strictly in-game only). */
    public static void buildSection(Activity act, LinearLayout parent, int section, AppSettings s,
                                    boolean inGame, HostCallbacks cb, Runnable refresh) {
        s.reloadIfChanged();
        switch (section) {
            case SEC_DISPLAY:     buildDisplaySection(act, parent, s, inGame, cb, refresh); break;
            case SEC_GRAPHICS:    buildGraphicsSection(act, parent, s, inGame, cb, refresh); break;
            case SEC_PERFORMANCE: buildPerformanceSection(act, parent, s, inGame, cb, refresh); break;
            case SEC_LSFG:        buildLsfgSection(act, parent, s, inGame, cb, refresh); break;
            case SEC_AUDIO:       buildAudioSection(act, parent, s, inGame, cb, refresh); break;
            case SEC_CONTROLS:    buildControlsSection(act, parent, s, inGame, cb, refresh); break;
            case SEC_CHEATS:      if (inGame) buildCheatsSection(act, parent, s, inGame, cb, refresh); break;
            case SEC_SYSTEM:      buildSystemSection(act, parent, s, inGame, cb, refresh); break;
            default: break;
        }
    }

    private static void notifyLive(HostCallbacks cb) {
        if (cb != null) cb.onSettingsChanged();
    }

    private static void notifyRestart(Activity act, boolean inGame, HostCallbacks cb, String label) {
        if (cb != null) {
            cb.onSettingsChanged();
            if (inGame) cb.onRestartSettingChanged(label);
        }
        if (inGame) {
            Toast.makeText(act, Lang.f("Restart required to apply %s", Lang.t(label)), Toast.LENGTH_SHORT).show();
        }
    }

    // ---- Section 0: Display & Resolution ----
    private static void buildDisplaySection(Activity act, LinearLayout body, AppSettings s,
                                            boolean inGame, HostCallbacks cb, Runnable refresh) {
        // Hardware-aware Auto-Detected Profile Card (removes manual guesswork across Mali/Dimensity/Adreno)
        DeviceProfile prof = DeviceProfile.detect(act);
        boolean optOk = prof.isOptimalActive(act, s);
        List<String> advisories = prof.activeAdvisories(act, s);

        LinearLayout devCard = card(act, body, "Auto-Detected Device Profile", null);
        LinearLayout hdr = new LinearLayout(act);
        hdr.setOrientation(LinearLayout.HORIZONTAL);
        hdr.setGravity(Gravity.CENTER_VERTICAL);
        hdr.setPadding(0, dp(act, 4), 0, dp(act, 4));
        hdr.addView(badgePill(act,
            optOk && advisories.isEmpty() ? "AUTO-OPTIMIZED" : (optOk ? "OPTIMAL \u00B7 CHECK NOTE" : "CUSTOM / CHECK"),
            optOk && advisories.isEmpty() ? OK : WARN), wrap());
        View spacer = new View(act);
        hdr.addView(spacer, new LinearLayout.LayoutParams(0, 1, 1f));
        TextView devInfoBox = buildInfoDropdownBox(act,
            "FF13 automatically detects your GPU & SoC (Mali Legacy, Dimensity Modern Mali, Adreno 6xx/7xx, Turnip) "
            + "and applies a conflict-free profile on first start. After an app update it detects again and restores the "
            + "technical settings; your resolution, effects, FPS cap, LSFG and driver are kept.\n"
            + "Tap 'Auto-Optimize for This Device' anytime to restore the best settings (backs up any manual dxvk_override.conf). "
            + "MSAA and FSR are never changed automatically.");
        hdr.addView(buildInfoIconBtn(act, devInfoBox), new LinearLayout.LayoutParams(dp(act, 24), dp(act, 24)));
        devCard.addView(hdr, matchWrap());
        devCard.addView(devInfoBox, matchWrap());

        TextView profTitle = text(act, prof.profileTitle, 13f, TEXT, true);
        profTitle.setPadding(0, dp(act, 2), 0, dp(act, 1));
        devCard.addView(profTitle, matchWrap());

        TextView hwLine = text(act, prof.hardwareLine(), 11.5f, SUB, false);
        hwLine.setPadding(0, 0, 0, dp(act, 2));
        devCard.addView(hwLine, matchWrap());

        TextView recLine = text(act, Lang.f("Recommended: %s",
            String.join(" \u00B7 ", Lang.t(prof.shortSummary.split(" \u00B7 ")))), 11.5f, ACCENT, false);
        recLine.setPadding(0, 0, 0, dp(act, 8));
        devCard.addView(recLine, matchWrap());

        for (String adv : advisories) {
            TextView advTv = text(act, "\u26A0 " + Lang.msg(adv), 11f, WARN, false);
            advTv.setPadding(dp(act, 9), dp(act, 5), dp(act, 9), dp(act, 5));
            advTv.setBackground(roundBox(act, 0xFF252017, 8, 0x66FFC15A));
            LinearLayout.LayoutParams alp = matchWrap();
            alp.bottomMargin = dp(act, 6);
            devCard.addView(advTv, alp);
        }

        TextView autoBtn = pillBtn(act, "Auto-Optimize for This Device", true, 0);
        autoBtn.setOnClickListener(v -> {
            prof.applyOptimal(act, s, true);
            if (inGame) {
                notifyRestart(act, true, cb, "Auto-Optimize Profile");
            } else {
                notifyLive(cb);
            }
            Toast.makeText(act, Lang.f("Auto-Optimized for %s", prof.profileTitle), Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        devCard.addView(autoBtn, matchWrap());

        if (!inGame) {
            int activeDev = s.activeDevicePreset();
            sectionLabel(act, devCard, "Quick Quality Tier",
                "Lite: 360p, shadow 256, Performance.\nFast: 480p, shadow 256, Performance.\n"
                + "Medium: 540p, shadow 512, Balanced.\nHigh: 720p, shadow 1024, Default.\n"
                + "MSAA and FSR are not changed.",
                false, false, false);
            LinearLayout drow = new LinearLayout(act);
            drow.setOrientation(LinearLayout.HORIZONTAL);
            final String[] tiers = new String[] { "Lite", "Fast", "Medium", "High" };
            for (int i = 0; i < tiers.length; i++) {
                final int tier = i;
                TextView btn = presetBtn(act, tiers[i], activeDev == i);
                btn.setOnClickListener(v -> {
                    s.applyDevicePreset(tier);
                    notifyLive(cb);
                    Toast.makeText(act, Lang.f("Quality: %s", Lang.t(tiers[tier])), Toast.LENGTH_SHORT).show();
                    refresh.run();
                });
                drow.addView(btn, weight1(i > 0 ? dp(act, 6) : 0));
            }
            devCard.addView(drow, matchWrap());
        }

        LinearLayout card = card(act, body, "Display & Screen",
            inGame ? "Items tagged RESTART apply after restarting; LIVE items apply immediately." : null);

        sectionLabel(act, card, "Internal Resolution",
            "Render resolution of the 3D engine. FF13 is mostly limited by the CPU: in tester logs, 360p-480p gave no higher FPS than 540p-720p. Pick 240p/360p only if the GPU is the limit or the phone gets hot.",
            inGame, true, false);
        addChipGrid(act, card, new String[] { "240p", "360p", "480p", "540p", "720p", "1080p" },
            s.resPresetIndex(), 3, idx -> {
                s.setResolution(AppSettings.RES_PRESETS[idx][0], AppSettings.RES_PRESETS[idx][1]);
                notifyRestart(act, inGame, cb, "Resolution");
                refresh.run();
            });

        sectionLabel(act, card, "Aspect Ratio",
            "Widescreen Hor+ shows more of the world on the left and right of screens wider than 16:9, without stretching. It costs some FPS and needs a restart. Menus, HUD and movies stay 16:9 in the middle.",
            inGame, false, false);
        addChipRow(act, card, new String[] { "16:9 Fit", "Fill / Stretch", "Widescreen Hor+" }, s.aspectMode(), idx -> {
            boolean restart = (idx == AppSettings.ASPECT_HOR_PLUS) != (s.aspectMode() == AppSettings.ASPECT_HOR_PLUS);
            s.setAspectMode(idx);
            if (restart) notifyRestart(act, inGame, cb, "Widescreen Hor+");
            else notifyLive(cb);
            refresh.run();
        });

        if (!inGame) return;
        sectionLabel(act, card, "Performance Overlay",
            "Live 2 Hz real hardware telemetry (no double-smoothing): real 500 ms FPS & 1% Low, real per-frame ms + 60-frame stutter graph, nanosecond CPU total / Main T1 load, real process PSS RAM (incl. GPU/Vulkan), and battery thermal.",
            inGame, false, false);
        addChipRow(act, card, new String[] { "Off", "Minimal", "Compact", "Full+Graph" }, s.hudMode(), idx -> {
            s.setHudMode(idx);
            notifyLive(cb);
            refresh.run();
        });
    }

    // ---- Section 1: Graphics (GPU Driver, MSAA, Shadows Resolution, FSR) ----
    private static void buildGraphicsSection(Activity act, LinearLayout body, AppSettings s,
                                             boolean inGame, HostCallbacks cb, Runnable refresh) {
        DeviceProfile prof = DeviceProfile.detect(act);
        LinearLayout gpuCard = card(act, body, "GPU Vulkan Driver", null);

        GpuDrivers.Driver active = GpuDrivers.find(act, s.gpuDriverId());
        TextView drvTxt = text(act, active != null ? ("\u25CF  " + active.label()) : "\u25CB  System Stock Vulkan",
            13f, active != null ? OK : TEXT, true);
        drvTxt.setPadding(0, dp(act, 4), 0, dp(act, 4));
        gpuCard.addView(drvTxt);

        if (!prof.supportsTurnip) {
            TextView maliNote = text(act,
                Lang.f("Auto-tuned for %s: System Stock Vulkan is recommended for the lowest RAM use and best stability.", prof.profileTitle),
                11.5f, active == null ? OK : SUB, false);
            maliNote.setPadding(0, 0, 0, dp(act, 6));
            gpuCard.addView(maliNote);
        }

        if (!inGame && cb != null) {
            if (prof.supportsTurnip) {
                LinearLayout drvBtns = new LinearLayout(act);
                drvBtns.setOrientation(LinearLayout.HORIZONTAL);
                TextView pickDrv = pillBtn(act, "Import Turnip .zip", false, 0);
                pickDrv.setOnClickListener(v -> cb.onRequestPickDriverZip());
                drvBtns.addView(pickDrv, weight1(0));

                TextView switchDrv = pillBtn(act, "Switch Driver", false, 0);
                switchDrv.setOnClickListener(v -> cb.onRequestSwitchDriver());
                drvBtns.addView(switchDrv, weight1(dp(act, 8)));
                gpuCard.addView(drvBtns, matchWrap());
            } else {
                // Keep custom driver import available for Mali testers, collapsed by default so casual users aren't confused
                LinearLayout advDrvHdr = new LinearLayout(act);
                advDrvHdr.setOrientation(LinearLayout.HORIZONTAL);
                advDrvHdr.setGravity(Gravity.CENTER_VERTICAL);
                advDrvHdr.setPadding(dp(act, 10), dp(act, 8), dp(act, 10), dp(act, 8));
                advDrvHdr.setBackground(roundBox(act, CARD_ALT, 10, LINE));
                TextView advDrvTitle = text(act, (sAdvDriverExpanded ? "\u25BC  " : "\u25B6  ") + Lang.t("Custom Driver"),
                    12f, TEXT, true);
                advDrvHdr.addView(advDrvTitle, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
                advDrvHdr.addView(badgePill(act, "Optional", SUB), wrap());
                gpuCard.addView(advDrvHdr, matchWrap());

                LinearLayout advDrvBody = new LinearLayout(act);
                advDrvBody.setOrientation(LinearLayout.HORIZONTAL);
                advDrvBody.setPadding(0, dp(act, 8), 0, 0);
                advDrvBody.setVisibility(sAdvDriverExpanded ? View.VISIBLE : View.GONE);
                TextView pickDrv = pillBtn(act, "Import Driver .zip", false, 0);
                pickDrv.setOnClickListener(v -> cb.onRequestPickDriverZip());
                advDrvBody.addView(pickDrv, weight1(0));
                TextView switchDrv = pillBtn(act, "Switch Driver", false, 0);
                switchDrv.setOnClickListener(v -> cb.onRequestSwitchDriver());
                advDrvBody.addView(switchDrv, weight1(dp(act, 8)));
                gpuCard.addView(advDrvBody, matchWrap());

                advDrvHdr.setOnClickListener(v -> {
                    sAdvDriverExpanded = !sAdvDriverExpanded;
                    advDrvBody.setVisibility(sAdvDriverExpanded ? View.VISIBLE : View.GONE);
                    advDrvTitle.setText((sAdvDriverExpanded ? "\u25BC  " : "\u25B6  ") + Lang.t("Custom Driver"));
                });
            }
        } else {
            List<GpuDrivers.Driver> installed = GpuDrivers.installed(act);
            if (!installed.isEmpty()) {
                sectionLabel(act, gpuCard, "Select Installed Driver",
                    "Snapdragon/Adreno can use custom Turnip drivers (Vulkan 1.3 + hardware BC). MediaTek/Mali use System Stock.",
                    true, true, false);
                String[] drvLabels = new String[installed.size() + 1];
                drvLabels[0] = "System Stock";
                int selIdx = 0;
                for (int i = 0; i < installed.size(); i++) {
                    drvLabels[i + 1] = installed.get(i).label();
                    if (installed.get(i).id.equals(s.gpuDriverId())) selIdx = i + 1;
                }
                addChipGrid(act, gpuCard, drvLabels, selIdx, Math.min(2, drvLabels.length), idx -> {
                    s.setGpuDriverId(idx == 0 ? "" : installed.get(idx - 1).id);
                    notifyRestart(act, true, cb, "GPU Driver");
                    refresh.run();
                });
            }
        }

        LinearLayout gfxCard = card(act, body, "Graphics Quality & Upscaling", null);

        sectionLabel(act, gfxCard, "3D MSAA",
            "Keep Off (0x) on mobile GPUs for a large speedup; FF13 PC originally defaults to 4x MSAA.",
            inGame, true, false);
        addChipRow(act, gfxCard, new String[] { "Off", "2x MSAA", "4x MSAA" }, s.msaaIndex(), idx -> {
            s.setMsaaSamples(AppSettings.MSAA_VALUES[idx]);
            notifyRestart(act, inGame, cb, "MSAA");
            refresh.run();
        });

        sectionLabel(act, gfxCard, "Shadow Map Size",
            "Resolution of dynamic shadow maps. 512 is a good balance; 256 is fastest on low-end GPUs.",
            inGame, true, false);
        addChipRow(act, gfxCard, new String[] { "256", "512", "1024" }, s.shadowResIndex(), idx -> {
            s.setShadowRes(AppSettings.SHADOW_RES_VALUES[idx]);
            notifyRestart(act, inGame, cb, "Shadow Map Size");
            refresh.run();
        });

        sectionLabel(act, gfxCard, "AMD FSR 1.0 Upscaling",
            "Mobile FP16 edge-preserving upscaler & sharpener. Pair EASU+RCAS with 540p for sharp 720p+ output at <1 ms GPU cost.",
            inGame, false, false);
        addChipRow(act, gfxCard, new String[] { "Off", "RCAS", "EASU+RCAS" }, s.fsrMode(), idx -> {
            s.setFsrMode(idx);
            notifyLive(cb);
            refresh.run();
        });

        boolean fsrOn = s.fsrMode() > AppSettings.FSR_OFF;
        LinearLayout fsrWrap = new LinearLayout(act);
        fsrWrap.setOrientation(LinearLayout.VERTICAL);
        addSlider(act, fsrWrap, "FSR Sharpness", inGame, false, 0, 100, 10, s.fsrSharpness(), "%", val -> {
            if (!fsrOn) return;
            s.setFsrSharpness(val);
            notifyLive(cb);
        });
        setSectionEnabled(fsrWrap, fsrOn);
        gfxCard.addView(fsrWrap, matchWrap());
    }

    // ---- Section 2: Performance (Live Effects Presets + Collapsible Expert Tuning) ----
    private static void buildPerformanceSection(Activity act, LinearLayout body, AppSettings s,
                                                boolean inGame, HostCallbacks cb, Runnable refresh) {
        LinearLayout card = card(act, body, "Effects & Raw Performance", null);

        int activePreset = s.activeGfxPreset();
        LinearLayout presetHeader = new LinearLayout(act);
        presetHeader.setOrientation(LinearLayout.HORIZONTAL);
        presetHeader.setGravity(Gravity.CENTER_VERTICAL);
        presetHeader.setPadding(0, dp(act, 6), 0, dp(act, 5));
        TextView pLbl = text(act, "1-Click Preset", 11.5f, SUB, true);
        presetHeader.addView(pLbl, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        String activeText = activePreset == 0 ? "ACTIVE: DEFAULT"
                          : activePreset == 1 ? "ACTIVE: BALANCED"
                          : activePreset == 2 ? "ACTIVE: PERFORMANCE"
                          : activePreset == 3 ? "ACTIVE: ULTRA RAW"
                          : "CUSTOM";
        TextView pBadge = badgePill(act, activeText, activePreset >= 0 ? OK : WARN);
        presetHeader.addView(pBadge, wrap());
        TextView presetInfo = buildInfoDropdownBox(act,
            "Applies ONLY the 12 LIVE effects below (never turns off LSFG/FSR or requires Restart).\n"
            + "\u2022 Default: Original PC visuals.\n"
            + "\u2022 Balanced: Shadows + Bloom ON; disables heavy DOF/Blur/VolLight.\n"
            + "\u2022 Performance: Shadows & PostFX children OFF, Reduced Lighting, Mip +1.\n"
            + "\u2022 Ultra Raw: Maximum raw FPS (Shadows/PostFX/Particles/Fog OFF, Simple Lighting, Ultra Low Draw Distance). Note: dark caves/ruins (e.g. Lake Bresha) may appear pitch black without dynamic lighting — switch to Performance/Balanced there.");
        LinearLayout.LayoutParams piLp = new LinearLayout.LayoutParams(dp(act, 24), dp(act, 24));
        piLp.leftMargin = dp(act, 6);
        presetHeader.addView(buildInfoIconBtn(act, presetInfo), piLp);
        card.addView(presetHeader, matchWrap());
        card.addView(presetInfo, matchWrap());

        LinearLayout prow1 = new LinearLayout(act);
        prow1.setOrientation(LinearLayout.HORIZONTAL);
        TextView pDef = presetBtn(act, "Default", activePreset == 0);
        pDef.setOnClickListener(v -> {
            s.applyGfxPreset(0);
            notifyLive(cb);
            Toast.makeText(act, Lang.t("Preset: Default applied."), Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        TextView pBal = presetBtn(act, "Balanced", activePreset == 1);
        pBal.setOnClickListener(v -> {
            s.applyGfxPreset(1);
            notifyLive(cb);
            Toast.makeText(act, Lang.t("Preset: Balanced applied."), Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        prow1.addView(pDef, weight1(0));
        prow1.addView(pBal, weight1(dp(act, 6)));
        card.addView(prow1, matchWrap());

        LinearLayout prow2 = new LinearLayout(act);
        prow2.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams p2lp = matchWrap();
        p2lp.topMargin = dp(act, 6);
        TextView pPerf = presetBtn(act, "Performance", activePreset == 2);
        pPerf.setOnClickListener(v -> {
            s.applyGfxPreset(2);
            notifyLive(cb);
            Toast.makeText(act, Lang.t("Preset: Performance applied."), Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        TextView pUltra = presetBtn(act, "Ultra Raw", activePreset == 3);
        pUltra.setOnClickListener(v -> {
            s.applyGfxPreset(3);
            notifyLive(cb);
            Toast.makeText(act, Lang.t("Preset: Ultra Raw applied."), Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        prow2.addView(pPerf, weight1(0));
        prow2.addView(pUltra, weight1(dp(act, 6)));
        card.addView(prow2, p2lp);

        // Collapsible Fine-Tune Effects foldout (keeps UI clean — casual users just pick 1 of the 4 presets above)
        LinearLayout fxHdr = new LinearLayout(act);
        fxHdr.setOrientation(LinearLayout.HORIZONTAL);
        fxHdr.setGravity(Gravity.CENTER_VERTICAL);
        fxHdr.setPadding(dp(act, 10), dp(act, 9), dp(act, 10), dp(act, 9));
        fxHdr.setBackground(roundBox(act, CARD_ALT, 10, LINE));
        LinearLayout.LayoutParams fxHdrLp = matchWrap();
        fxHdrLp.topMargin = dp(act, 10);
        TextView fxTitle = text(act, (sAdvEffectsExpanded ? "\u25BC  " : "\u25B6  ") + Lang.t("Fine-Tune Effects"),
            12.5f, TEXT, true);
        fxHdr.addView(fxTitle, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        fxHdr.addView(badgePill(act, "12 Toggles", SUB), wrap());
        card.addView(fxHdr, fxHdrLp);

        LinearLayout fxBody = new LinearLayout(act);
        fxBody.setOrientation(LinearLayout.VERTICAL);
        fxBody.setPadding(dp(act, 4), dp(act, 6), dp(act, 4), dp(act, 2));
        fxBody.setVisibility(sAdvEffectsExpanded ? View.VISIBLE : View.GONE);
        fxHdr.setOnClickListener(v -> {
            sAdvEffectsExpanded = !sAdvEffectsExpanded;
            fxBody.setVisibility(sAdvEffectsExpanded ? View.VISIBLE : View.GONE);
            fxTitle.setText((sAdvEffectsExpanded ? "\u25BC  " : "\u25B6  ") + Lang.t("Fine-Tune Effects"));
        });

        addToggle(act, fxBody, "PostFX Master",
            "Master switch for Bloom, Depth of Field, Blur, and Volumetric Light. Turning OFF bypasses the entire post-processing pass.",
            inGame, false, true, s.gfxPostFx(), v -> {
                s.setGfxPostFx(v);
                notifyLive(cb);
                refresh.run();
            });

        boolean postFxOn = s.gfxPostFx();
        if (!postFxOn) {
            TextView note = text(act, "PostFX Master is OFF \u2014 Bloom, DOF, Blur, and Volumetric Light are bypassed.",
                11f, WARN, false);
            note.setPadding(dp(act, 10), dp(act, 5), dp(act, 10), dp(act, 5));
            note.setBackground(roundBox(act, 0xFF252017, 8, 0x66FFC15A));
            LinearLayout.LayoutParams nlp = matchWrap();
            nlp.topMargin = dp(act, 4);
            fxBody.addView(note, nlp);
        }

        LinearLayout postChildren = new LinearLayout(act);
        postChildren.setOrientation(LinearLayout.VERTICAL);
        postChildren.setPadding(dp(act, 10), 0, 0, 0);
        addToggle(act, postChildren, "Bloom / Glare",
            "Soft glow around bright lights and magic effects.",
            inGame, false, false, postFxOn && s.gfxBloom(), v -> {
                if (!postFxOn) return;
                s.setGfxBloom(v); notifyLive(cb); refresh.run();
            });
        addToggle(act, postChildren, "Depth of Field",
            "Background blur in cutscenes & close-ups; disabling gives a big GPU boost on mobile.",
            inGame, false, false, postFxOn && s.gfxDof(), v -> {
                if (!postFxOn) return;
                s.setGfxDof(v); notifyLive(cb); refresh.run();
            });
        addToggle(act, postChildren, "Blur & Radial Blur",
            "Motion and radial impact blur filters; disabling saves fill-rate during heavy combat.",
            inGame, false, false, postFxOn && s.gfxBlur(), v -> {
                if (!postFxOn) return;
                s.setGfxBlur(v); notifyLive(cb); refresh.run();
            });
        addToggle(act, postChildren, "Volumetric Light",
            "Light shafts / god-ray filter; disabling helps low-end GPUs.",
            inGame, false, false, postFxOn && s.gfxVolLight(), v -> {
                if (!postFxOn) return;
                s.setGfxVolLight(v); notifyLive(cb); refresh.run();
            });
        setSectionEnabled(postChildren, postFxOn);
        fxBody.addView(postChildren, matchWrap());

        addToggle(act, fxBody, "Shadows",
            "Dynamic character and environment shadow maps. Turn OFF for a solid GPU boost on mid/low-end devices.",
            inGame, false, true, s.gfxShadows(), v -> {
                s.setGfxShadows(v); notifyLive(cb); refresh.run();
            });

        addToggle(act, fxBody, "VFX Particles",
            "Sparks, fire, magic trails, and environmental particles.",
            inGame, false, false, s.gfxParticles(), v -> {
                s.setGfxParticles(v); notifyLive(cb); refresh.run();
            });
        addToggle(act, fxBody, "Distance Fog",
            "Atmospheric haze in open corridors and fields.",
            inGame, false, false, s.gfxFog(), v -> {
                s.setGfxFog(v); notifyLive(cb); refresh.run();
            });

        sectionLabel(act, fxBody, "Dynamic Lighting",
            "No Point disables extra point lights; Simple keeps only base directional lighting for max speed (dark caves/ruins like Lake Bresha may look pitch black — use Full or No Point there).",
            inGame, false, false);
        addChipRow(act, fxBody, new String[] { "Full", "No Point", "Simple" }, s.gfxLightingMode(), idx -> {
            s.setGfxLightingMode(idx); notifyLive(cb); refresh.run();
        });

        sectionLabel(act, fxBody, "Texture Filtering",
            "Bilinear disables anisotropic filtering to reduce GPU texture bandwidth.",
            inGame, false, false);
        addChipRow(act, fxBody, new String[] { "Default", "Bilinear", "Fastest" }, s.gfxTexFilter(), idx -> {
            s.setGfxTexFilter(idx); notifyLive(cb); refresh.run();
        });

        sectionLabel(act, fxBody, "Texture Detail",
            "0 is the sharpest. +1 / +2 pick lower-res mip levels to save VRAM bandwidth on mobile GPUs.",
            inGame, false, false);
        addChipRow(act, fxBody, new String[] { "0", "+1", "+2" }, s.gfxMipLodBias(), idx -> {
            s.setGfxMipLodBias(idx); notifyLive(cb); refresh.run();
        });

        sectionLabel(act, fxBody, "Draw Distance",
            "Lightens the CPU most in wide areas. Safely culls distant decorative props while keeping floors, walls, skybox, and characters intact.",
            inGame, false, false);
        addChipRow(act, fxBody, new String[] { "Full", "High", "Med", "Low", "ULow" }, s.gfxDrawDistance(), idx -> {
            s.setGfxDrawDistance(idx); notifyLive(cb); refresh.run();
        });
        card.addView(fxBody, matchWrap());

        // Collapsible Frame Pacing & Heat (Expert — defaults already optimal: PacerUnlock=ON, FPS Cap=Unlimited)
        LinearLayout perfCard = card(act, body, "Frame Pacing & Heat", null);
        boolean pacingWarn = !s.unlockFramePacer() || (s.fpsCap() > 0 && s.fpsCap() <= 30 && s.lsfgMultiplier() <= 1);
        LinearLayout pcHdr = new LinearLayout(act);
        pcHdr.setOrientation(LinearLayout.HORIZONTAL);
        pcHdr.setGravity(Gravity.CENTER_VERTICAL);
        pcHdr.setPadding(dp(act, 10), dp(act, 9), dp(act, 10), dp(act, 9));
        pcHdr.setBackground(roundBox(act, CARD_ALT, 10, pacingWarn ? WARN : LINE));
        LinearLayout.LayoutParams pcLp = matchWrap();
        pcLp.topMargin = dp(act, 6);
        TextView pcTitle = text(act, (sAdvPacingExpanded ? "\u25BC  " : "\u25B6  ") + Lang.t("Pacing & FPS Cap"),
            12.5f, TEXT, true);
        pcHdr.addView(pcTitle, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        pcHdr.addView(badgePill(act, pacingWarn ? "CHECK" : "Auto-Tuned", pacingWarn ? WARN : OK), wrap());
        perfCard.addView(pcHdr, pcLp);

        LinearLayout pcBody = new LinearLayout(act);
        pcBody.setOrientation(LinearLayout.VERTICAL);
        pcBody.setPadding(dp(act, 4), dp(act, 6), dp(act, 4), dp(act, 2));
        pcBody.setVisibility((sAdvPacingExpanded || pacingWarn) ? View.VISIBLE : View.GONE);
        pcHdr.setOnClickListener(v -> {
            sAdvPacingExpanded = !sAdvPacingExpanded;
            pcBody.setVisibility(sAdvPacingExpanded ? View.VISIBLE : View.GONE);
            pcTitle.setText((sAdvPacingExpanded ? "\u25BC  " : "\u25B6  ") + Lang.t("Pacing & FPS Cap"));
        });

        addToggle(act, pcBody, "Unlock Engine Frame Pacer",
            "Breaks Crystal Tools 30/20/15 FPS quantization trap (+54-60% smoother FPS on mobile SoCs). Keep ON.",
            inGame, false, true, s.unlockFramePacer(), v -> {
                s.setUnlockFramePacer(v); notifyLive(cb); refresh.run();
            });

        sectionLabel(act, pcBody, "FPS Cap",
            "Caps frame rate to reduce heat & battery drain. Leave Unlimited when chasing max FPS.",
            inGame, false, false);
        addChipRow(act, pcBody, new String[] { "Unlimited", "30 FPS", "40 FPS", "60 FPS" }, s.fpsCapIndex(), idx -> {
            s.setFpsCap(AppSettings.FPS_CAPS[idx]); notifyLive(cb); refresh.run();
        });

        addToggle(act, pcBody, "Thermal Backoff Control",
            "Gently backs off background workers when phone temperature rises to avoid severe thermal throttling.",
            inGame, false, true, s.thermalControl(), v -> {
                s.setThermalControl(v); notifyLive(cb); refresh.run();
            });
        LinearLayout adpfWrap = new LinearLayout(act);
        adpfWrap.setOrientation(LinearLayout.VERTICAL);
        addToggle(act, adpfWrap, "Android Performance Hints",
            "ADPF. Reports game-thread and render-thread frame work to the Android 12+ Power HAL so it can raise CPU clocks. "
            + "Turn OFF to A/B test if FPS or heat is worse on your ROM (Unisoc/Transsion effect is unmeasured). Always OFF below Android 12.",
            inGame, true, s.adpfEnabled(), v -> {
                s.setAdpfEnabled(v); notifyRestart(act, inGame, cb, "ADPF"); refresh.run();
            });
        setSectionEnabled(adpfWrap, AppSettings.adpfSupported());
        pcBody.addView(adpfWrap, matchWrap());
        perfCard.addView(pcBody, matchWrap());
    }

    // ---- Section 4: Audio ----
    private static void buildAudioSection(Activity act, LinearLayout body, AppSettings s,
                                          boolean inGame, HostCallbacks cb, Runnable refresh) {
        LinearLayout audioCard = card(act, body, "Audio", null);
        addSlider(act, audioCard, "Master Volume", inGame, false, 0, 100, 5, s.masterVolume(), "%", val -> {
            s.setMasterVolume(val); notifyLive(cb);
        });
        addToggle(act, audioCard, "Mute Audio", null, inGame, false, false, s.audioMuted(), v -> {
            s.setAudioMuted(v); notifyLive(cb); refresh.run();
        });
        sectionLabel(act, audioCard, "Audio CPU Mode",
            "Normal = full 48 kHz mixer. Low-CPU reduces mixer wakeups on weak CPUs. Silent drains audio with ~0% CPU.",
            inGame, false, false);
        addChipRow(act, audioCard, new String[] { "Normal", "Low-CPU", "Silent" }, s.audioPerfMode(), idx -> {
            s.setAudioPerfMode(idx); notifyLive(cb); refresh.run();
        });
    }

    /** English / Indonesian switch: top of the launcher and System tab of the in-game menu. */
    public static void buildLanguageCard(Activity act, LinearLayout body, AppSettings s, HostCallbacks cb) {
        LinearLayout langCard = card(act, body, "Bahasa / Language", null);
        LinearLayout chips = new LinearLayout(act);
        chips.setOrientation(LinearLayout.VERTICAL);
        chips.setPadding(0, dp(act, 7), 0, 0);
        langCard.addView(chips, matchWrap());
        addChipRow(act, chips, new String[] { "Indonesia", "English" }, Lang.isIndonesianActive() ? 0 : 1, idx -> {
            s.setUiLanguage(idx == 0 ? Lang.INDONESIAN : Lang.ENGLISH);
            if (cb != null) cb.onLanguageChanged();
        });
    }

    // ---- Section 7: System (DXVK, Shaders, Diagnostics & Reset — RE4Wii style) ----
    private static void buildSystemSection(Activity act, LinearLayout body, AppSettings s,
                                           boolean inGame, HostCallbacks cb, Runnable refresh) {
        if (inGame) buildLanguageCard(act, body, s, cb);

        LinearLayout dxvkCard = card(act, body, "DXVK & Shader Pipeline", null);

        String detail = s.precompileDetail(act);
        sectionLabel(act, dxvkCard, Lang.f("Shader Cache: %s", s.gplPrecompileStatusLabel(act)),
            Lang.t("A needed compile runs automatically before Play.") + (detail.isEmpty() ? "" : "\n" + detail),
            false, false, false);

        if (!inGame && cb != null) {
            TextView preFull = pillBtn(act, "Pre-compile Shaders", false, 0);
            preFull.setOnClickListener(v -> cb.onRequestPrecompileFull());
            dxvkCard.addView(preFull, matchWrap());
        }

        addToggle(act, dxvkCard, "FP16 Pixel Shaders",
            "Computes pixel color/lighting in 16-bit half-precision for higher FPS on Mali/Adreno (UV, depth & math stay FP32). Triggers 1x shader re-compile.",
            inGame, true, false, s.dxvkFp16(), v -> {
                s.setDxvkFp16(v); notifyRestart(act, inGame, cb, "FP16 Shaders"); refresh.run();
            });

        // Collapsible Advanced DXVK Settings (keeps casual UI clean; defaults are already tuned per-GPU)
        LinearLayout advHeader = new LinearLayout(act);
        advHeader.setOrientation(LinearLayout.HORIZONTAL);
        advHeader.setGravity(Gravity.CENTER_VERTICAL);
        advHeader.setPadding(dp(act, 10), dp(act, 9), dp(act, 10), dp(act, 9));
        advHeader.setBackground(roundBox(act, CARD_ALT, 10, LINE));
        LinearLayout.LayoutParams ahLp = matchWrap();
        ahLp.topMargin = dp(act, 8);

        TextView advTitle = text(act, (sAdvDxvkExpanded ? "\u25BC  " : "\u25B6  ") + Lang.t("Advanced DXVK Settings"),
            12.5f, TEXT, true);
        advHeader.addView(advTitle, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        advHeader.addView(badgePill(act, "Auto-Tuned", SUB), wrap());
        dxvkCard.addView(advHeader, ahLp);

        LinearLayout advBody = new LinearLayout(act);
        advBody.setOrientation(LinearLayout.VERTICAL);
        advBody.setPadding(dp(act, 4), dp(act, 6), dp(act, 4), dp(act, 2));
        advBody.setVisibility(sAdvDxvkExpanded ? View.VISIBLE : View.GONE);

        advHeader.setOnClickListener(v -> {
            sAdvDxvkExpanded = !sAdvDxvkExpanded;
            advBody.setVisibility(sAdvDxvkExpanded ? View.VISIBLE : View.GONE);
            advTitle.setText((sAdvDxvkExpanded ? "\u25BC  " : "\u25B6  ") + Lang.t("Advanced DXVK Settings"));
        });

        addToggle(act, advBody, "Vulkan GPL Fast-Link",
            "Links shaders with VK_EXT_graphics_pipeline_library where the stock driver supports it. Turnip and all other drivers use the built-in shader cache, whatever is chosen here.",
            inGame, true, true, s.dxvkGpl(), v -> {
                s.setDxvkGpl(v); notifyRestart(act, inGame, cb, "Vulkan GPL"); refresh.run();
            });
        addToggle(act, advBody, "DXVK Async Pipelines",
            "Compiles new transparent VFX/particle shaders in the background without freezing frames, while keeping characters & world synchronous (zero blink-out).",
            inGame, true, true, s.dxvkAsync(), v -> {
                s.setDxvkAsync(v); notifyRestart(act, inGame, cb, "DXVK Async"); refresh.run();
            });
        addToggle(act, advBody, "DXVK TBDR RenderPass Opt",
            "Uses VK_KHR_load_store_op_none to save mobile tile-memory bandwidth for higher FPS and lower heat.",
            inGame, true, true, s.dxvkTbdrOpt(), v -> {
                s.setDxvkTbdrOpt(v); notifyRestart(act, inGame, cb, "DXVK TBDR"); refresh.run();
            });
        addToggle(act, advBody, "Lenient Clear",
            "Faster screen/depth buffer clears on mobile TBDR GPUs. Keep ON unless visual clear artifacts appear.",
            inGame, true, true, s.dxvkLenientClear(), v -> {
                s.setDxvkLenientClear(v); notifyRestart(act, inGame, cb, "Lenient Clear"); refresh.run();
            });
        addToggle(act, advBody, "VSync",
            "presentInterval=1. Locks frame output to display refresh to stop tearing, but may add input latency or limit FPS. Off is more responsive.",
            inGame, true, false, s.dxvkVsync(), v -> {
                s.setDxvkVsync(v); notifyRestart(act, inGame, cb, "VSync"); refresh.run();
            });
        addToggle(act, advBody, "Strict D3D9 Float Emulation",
            "Emulates strict PC DirectX 9 NaN/float rules. Slower on Adreno/Turnip; only enable if shaders glitch (Mali auto-enables it).",
            inGame, true, false, s.dxvkFloatEmu(), v -> {
                s.setDxvkFloatEmu(v); notifyRestart(act, inGame, cb, "Float Emulation"); refresh.run();
            });

        sectionLabel(act, advBody, "Max Frame Latency",
            "How many frames CPU can queue ahead of GPU. 1-2 = lower latency, 3 = best FPS stability on mobile (default).",
            inGame, true, false);
        addChipRow(act, advBody, new String[] { "1", "2", "3", "4" },
            Math.max(0, Math.min(3, s.dxvkMaxLatency() - 1)), idx -> {
                s.setDxvkMaxLatency(idx + 1);
                notifyRestart(act, inGame, cb, "Max Frame Latency");
                refresh.run();
            });

        sectionLabel(act, advBody, "Shader Compiler Threads",
            "CPU threads compiling shaders. Higher is faster; on 4 GB RAM devices, 2 threads reduces peak RAM.",
            inGame, true, false);
        int curThreads = s.dxvkCompilerThreads();
        int thIdx = curThreads <= 1 ? 0 : (curThreads == 2 ? 1 : (curThreads == 3 ? 2 : 3));
        addChipRow(act, advBody, new String[] { "1", "2", "3", "4" }, thIdx, idx -> {
            s.setDxvkCompilerThreads(idx + 1);
            notifyRestart(act, inGame, cb, "Compiler Threads");
            refresh.run();
        });

        sectionLabel(act, advBody, "Async Pipeline Mode",
            "For A/B tests. Auto = per-driver default (Safe). Off = every new pipeline compiles on the spot (stutter, no pop-in). "
            + "Safe = background compile for VFX/shadows only. Aggressive = also characters/world (may blink or smear).",
            inGame, true, false);
        addChipRow(act, advBody, new String[] { "Auto", "Off", "Safe", "Aggressive" },
            s.dxvkAsyncModeOverride() + 1, idx -> {
                s.setDxvkAsyncModeOverride(idx - 1);
                notifyRestart(act, inGame, cb, "Async Mode");
                refresh.run();
            });

        sectionLabel(act, advBody, "Gameplay Shader Workers",
            "For A/B tests. Background threads that pre-build cached pipelines during play. Auto = 0 (1 on Stock Adreno, 0 on <= 4.5 GB RAM). "
            + "More workers can cut zone-load hitches but cost FPS on 2-big-core phones.",
            inGame, true, false);
        addChipRow(act, advBody, new String[] { "Auto", "0", "1", "2" },
            Math.min(3, s.scWarmWorkersOverride() + 1), idx -> {
                s.setScWarmWorkersOverride(idx - 1);
                notifyRestart(act, inGame, cb, "Gameplay Shader Workers");
                refresh.run();
            });

        sectionLabel(act, advBody, "Buffer Lock Policy",
            "For A/B tests. How vertex/index buffer updates reach the GPU. Auto = per-driver default (Direct on Helio G99/Mali-G57, "
            + "Adreno and PowerVR; Hybrid on Dimensity Mali-G6xx/G7xx). Direct = Beta 14. Split = Beta 15-17 (slow battle HUD). "
            + "Hybrid = Direct plus whole-buffer refresh for small partial updates.",
            inGame, true, false);
        addChipRow(act, advBody, new String[] { "Auto", "Direct", "Split", "Hybrid" },
            s.bufferLockPolicyOverride() + 1, idx -> {
                s.setBufferLockPolicyOverride(idx - 1);
                notifyRestart(act, inGame, cb, "Buffer Lock Policy");
                refresh.run();
            });

        sectionLabel(act, advBody, "HUD Buffer Upload",
            "For A/B tests. FF13 redraws HUD, text and menus piece by piece. Range = send only the new piece. "
            + "Full = send the whole 350 KB buffer for every piece (Beta 26). Auto = per-driver default. Use Full if HUD or text looks broken.",
            inGame, true, false);
        addChipRow(act, advBody, new String[] { "Auto", "Full", "Range" },
            s.uiRangeUploadOverride() + 1, idx -> {
                s.setUiRangeUploadOverride(idx - 1);
                notifyRestart(act, inGame, cb, "HUD Buffer Upload");
                refresh.run();
            });

        sectionLabel(act, advBody, "Render Thread Big-Core Pin",
            "For A/B tests. Keeps DXVK's render thread on the big CPU cores (only on chips with 3+ big cores). "
            + "Auto = on for Dimensity Mali-G6xx/G7xx, off elsewhere (Beta 14 behaviour).",
            inGame, true, false);
        addChipRow(act, advBody, new String[] { "Auto", "Off", "On" },
            s.csBigCorePinOverride() + 1, idx -> {
                s.setCsBigCorePinOverride(idx - 1);
                notifyRestart(act, inGame, cb, "Render Thread Big-Core Pin");
                refresh.run();
            });

        dxvkCard.addView(advBody, matchWrap());

        LinearLayout cRow = new LinearLayout(act);
        cRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams cLp = matchWrap();
        cLp.topMargin = dp(act, 10);
        TextView clrDxvk = pillBtn(act, "Clear DXVK Cache", false, WARN);
        clrDxvk.setOnClickListener(v -> {
            File d = s.dxvkCacheDir();
            AppSettings.deleteRecursively(d);
            d.mkdirs();
            if (act.getCacheDir() != null) {
                AppSettings.deleteRecursively(new File(act.getCacheDir(), "mesa_shader_cache"));
                AppSettings.deleteRecursively(new File(act.getCacheDir(), "xdg_cache"));
            }
            if (cb != null) cb.onCacheCleared();
            Toast.makeText(act, Lang.t("DXVK, GPL & Mesa shader caches cleared."), Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        TextView clrLsfg = pillBtn(act, "Clear LSFG Cache", false, WARN);
        clrLsfg.setOnClickListener(v -> {
            File d = s.lsfgCacheDir();
            AppSettings.deleteRecursively(d);
            d.mkdirs();
            if (cb != null) cb.onCacheCleared();
            Toast.makeText(act, Lang.t("LSFG SPIR-V cache cleared."), Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        cRow.addView(clrDxvk, weight1(0));
        cRow.addView(clrLsfg, weight1(dp(act, 8)));
        dxvkCard.addView(cRow, cLp);

        // System & Diagnostics Card (RE4Wii style: build info, Share Log, Reset Settings)
        LinearLayout sysCard = card(act, body, "System & Diagnostics", null);
        TextView buildInfo = text(act,
            Lang.f("Build: %s\nPackage: %s\nWorkspace: %s", BetaGate.buildTag(), BuildConfig.APPLICATION_ID, s.gameDir()),
            11.5f, SUB, false);
        buildInfo.setPadding(0, dp(act, 4), 0, dp(act, 10));
        sysCard.addView(buildInfo, matchWrap());

        LinearLayout sysBtns = new LinearLayout(act);
        sysBtns.setOrientation(LinearLayout.HORIZONTAL);
        TextView shareBtn = pillBtn(act, "Share Log", false, ACCENT);
        shareBtn.setOnClickListener(v -> FF13Log.shareLogZip(act, s));
        sysBtns.addView(shareBtn, weight1(0));

        TextView resetBtn = pillBtn(act, "Reset Settings", false, ERR);
        resetBtn.setTextColor(ERR);
        resetBtn.setOnClickListener(v -> {
            s.resetAll();
            DeviceProfile prof = DeviceProfile.detect(act);
            prof.applyOptimal(act, s, true);
            notifyRestart(act, inGame, cb, "Reset Settings");
            Toast.makeText(act, Lang.f("Reset & Auto-Optimized for %s", prof.profileTitle), Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        sysBtns.addView(resetBtn, weight1(dp(act, 8)));
        sysCard.addView(sysBtns, matchWrap());
    }

    // ---- Section 4: LSFG ----
    private static void buildLsfgSection(Activity act, LinearLayout body, AppSettings s,
                                         boolean inGame, HostCallbacks cb, Runnable refresh) {
        LinearLayout card = card(act, body, "LSFG Frame Generation",
            "Vulkan Lossless Frame Generation. Uses Lossless.dll from your copy of Lossless Scaling.");

        String dll = s.resolveLsfgDll(act);
        boolean hasDll = !dll.isEmpty();
        TextView st = text(act, hasDll ? "\u25CF  Lossless.dll ready" : "\u25CB  Lossless.dll missing \u00B7 import it in the Launcher",
            13f, hasDll ? OK : WARN, true);
        st.setPadding(0, dp(act, 4), 0, dp(act, 8));
        card.addView(st);

        if (!inGame && cb != null) {
            TextView pick = pillBtn(act, hasDll ? "Change Lossless.dll" : "Pick Lossless.dll", false, 0);
            pick.setOnClickListener(v -> cb.onRequestPickLsfgDll());
            card.addView(pick, wrap());
        }

        if (inGame && hasDll) {
            float fps = 0f; // the game's own frames, kept while the menu pauses it
            try { fps = FF13Activity.nativeGetFps(); } catch (UnsatisfiedLinkError ignored) {}
            if (fps >= 1f && fps < LSFG_MIN_BASE_FPS) {
                TextView low = text(act, Lang.f("The game runs at %s FPS here. Below 20 FPS, LSFG usually lowers it further.",
                    String.valueOf(Math.round(fps))), 13f, WARN, false);
                low.setPadding(0, 0, 0, dp(act, 8));
                card.addView(low, matchWrap());
            }
        }

        LinearLayout multWrap = new LinearLayout(act);
        multWrap.setOrientation(LinearLayout.VERTICAL);
        sectionLabel(act, multWrap, "Multiplier", inGame, false);
        boolean adaptive = hasDll && s.lsfgTargetFps() > 0;
        int multIdx = !hasDll ? 0 : (adaptive ? 4 : Math.max(0, Math.min(3, s.lsfgMultiplier() - 1)));
        addChipRow(act, multWrap, new String[] { "Off", "2x", "3x", "4x", "Adaptive" }, multIdx, idx -> {
            if (!hasDll) return;
            s.setLsfgMultiplier(idx == 4 ? 2 : idx + 1);
            s.setLsfgTargetFps(idx == 4 ? LSFG_TARGETS[0] : 0);
            notifyLive(cb);
            refresh.run();
        });
        if (adaptive) {
            sectionLabel(act, multWrap, "Target FPS",
                "Adds only as many frames as the target needs, up to 4x, and rests when the game reaches it alone.", inGame, false, false);
            int count = 1; // more frames than the screen can show would only cost GPU time
            while (count < LSFG_TARGETS.length && LSFG_TARGETS[count] <= maxRefreshRate(act) + 1f) count++;
            String[] labels = new String[count];
            int sel = 0;
            for (int i = 0; i < count; i++) {
                labels[i] = LSFG_TARGETS[i] + " FPS";
                if (LSFG_TARGETS[i] == s.lsfgTargetFps()) sel = i;
            }
            addChipRow(act, multWrap, labels, sel, idx -> {
                s.setLsfgTargetFps(LSFG_TARGETS[idx]);
                notifyLive(cb);
                refresh.run();
            });
        }
        setSectionEnabled(multWrap, hasDll);
        card.addView(multWrap, matchWrap());

        boolean lsfgActive = hasDll && s.lsfgMultiplier() > 1;
        LinearLayout subWrap = new LinearLayout(act);
        subWrap.setOrientation(LinearLayout.VERTICAL);

        sectionLabel(act, subWrap, "Optical Flow Scale", "35-50% is best for 20-30 FPS; 75-100% can warp the UI.", inGame, false, false);
        int[] flowVals = new int[] { 25, 35, 50, 75, 100 };
        int curFlow = s.lsfgFlowScale();
        int flowIdx = curFlow <= 30 ? 0 : (curFlow <= 42 ? 1 : (curFlow <= 62 ? 2 : (curFlow <= 85 ? 3 : 4)));
        addChipRow(act, subWrap, new String[] { "25%", "35%", "50%", "75%", "100%" }, flowIdx, idx -> {
            if (!lsfgActive) return;
            s.setLsfgFlowScale(flowVals[idx]);
            notifyLive(cb);
            refresh.run();
        });

        sectionLabel(act, subWrap, "LSFG Compute Resolution", "Only affects generated frames; native frames stay crisp.", inGame, false, false);
        int[] maxHVals = new int[] { 432, 480, 540, 0 };
        int curMaxH = s.lsfgMaxHeight();
        int maxHIdx = (curMaxH == 0) ? 3 : (curMaxH <= 448 ? 0 : (curMaxH <= 500 ? 1 : 2));
        addChipRow(act, subWrap, new String[] { "432p", "480p", "540p", "Native" }, maxHIdx, idx -> {
            if (!lsfgActive) return;
            s.setLsfgMaxHeight(maxHVals[idx]);
            notifyLive(cb);
            refresh.run();
        });

        addToggle(act, subWrap, "LSFG Performance Mode",
            "Model 3.1P: ~2x less VRAM & GPU compute than 3.1; strongly recommended on mobile GPUs.",
            inGame, false, true, s.lsfgPerfMode(), v -> {
                if (!lsfgActive) return;
                s.setLsfgPerfMode(v); notifyLive(cb); refresh.run();
            });

        addToggle(act, subWrap, "Auto-Bypass during Bink2 FMV",
            "Automatically pauses frame generation during 60 FPS video cutscenes to avoid artifacts.",
            inGame, false, true, s.lsfgBypassFmv(), v -> {
                if (!lsfgActive) return;
                s.setLsfgBypassFmv(v); notifyLive(cb); refresh.run();
            });

        setSectionEnabled(subWrap, lsfgActive);
        card.addView(subWrap, matchWrap());
    }

    // ---- Section 5: Touch Controls & Gamepad ----
    private static void buildControlsSection(Activity act, LinearLayout body, AppSettings s,
                                             boolean inGame, HostCallbacks cb, Runnable refresh) {
        LinearLayout touchCard = card(act, body, "Touch Controls & Gamepad", null);

        sectionLabel(act, touchCard, "On-Screen Touch Gamepad", inGame, false);
        addChipRow(act, touchCard, new String[] { "Auto", "Always", "Hidden" }, s.touchShowMode(), idx -> {
            s.setTouchShowMode(idx); notifyLive(cb); refresh.run();
        });

        addSlider(act, touchCard, "Button Opacity", inGame, false, 15, 100, 5, Math.round(s.touchOpacity() * 100f), "%", val -> {
            s.setTouchOpacity(val / 100f); notifyLive(cb);
        });
        addSlider(act, touchCard, "Global Button Scale", inGame, false, 60, 160, 5, Math.round(s.touchScale() * 100f), "%", val -> {
            s.setTouchScale(val / 100f); notifyLive(cb);
        });
        addSlider(act, touchCard, "Camera Swipe Sensitivity", inGame, false, 25, 250, 15, Math.round(s.touchCameraSens() * 100f), "%", val -> {
            s.setTouchCameraSens(val / 100f); notifyLive(cb);
        });

        addToggle(act, touchCard, "Dynamic Left Stick", "The left stick appears where your thumb touches and follows it.", inGame, false, s.leftStickDynamic(), v -> {
            s.setLeftStickDynamic(v); notifyLive(cb); refresh.run();
        });

        TextView remapBtn = pillBtn(act, "Remap Buttons", false, 0);
        remapBtn.setOnClickListener(v -> showRemapDialog(act, s, cb));
        LinearLayout.LayoutParams rLp = matchWrap();
        rLp.topMargin = dp(act, 10);
        touchCard.addView(remapBtn, rLp);
    }

    // ---- 7. Cheats (Isolated Cheat Gate) ----
    private static void buildCheatsSection(Activity act, LinearLayout parent, AppSettings s,
                                           boolean inGame, HostCallbacks cb, Runnable refresh) {
        CheatGate cg = CheatGate.get(act);
        boolean gateOn = cg.masterEnabled();

        // Master Cheat Gate Card
        LinearLayout gateCard = card(act, parent, "Cheat Gate",
            "All cheats run through a single isolated gate and log under [cheat] / Logs/cheats.log for easy bug tracing.");
        if (gateOn) {
            gateCard.setBackground(roundBox(act, CARD, 14, WARN));
        }

        // Status badge row
        LinearLayout statusRow = new LinearLayout(act);
        statusRow.setOrientation(LinearLayout.HORIZONTAL);
        statusRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams srlp = matchWrap();
        srlp.bottomMargin = dp(act, 6);
        statusRow.addView(badgePill(act, gateOn ? "GATE ACTIVE" : "GATE OFF", gateOn ? WARN : SUB), wrap());
        TextView sumTv = text(act, "  " + cg.summary(), 11.5f, gateOn ? WARN : SUB, gateOn);
        sumTv.setSingleLine(true);
        statusRow.addView(sumTv, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        gateCard.addView(statusRow, srlp);

        addToggle(act, gateCard, "Enable Master Cheat Gate",
            "Master kill-switch. When OFF, zero guest memory is modified and all hooks pass through untouched.",
            true, false, gateOn, v -> {
                cg.setMasterEnabled(v);
                notifyLive(cb);
                refresh.run();
            });

        addToggle(act, gateCard, "Verbose Cheat Trace Log",
            "Records individual cheat hook hits ([cheat:trace]) to Logs/cheats.log & Logs/ff13.log for debugging.",
            true, false, cg.traceLog(), v -> {
                cg.setTraceLog(v);
                notifyLive(cb);
                refresh.run();
            });

        TextView warnNote = text(act,
            "Note: Max Gil / Max CP / Max Stats / Inf TP revert cleanly when turned OFF, but saving the game while Max Gil or Max CP is ON writes those values to your save file.",
            11f, WARN, false);
        warnNote.setPadding(0, dp(act, 6), 0, dp(act, 4));
        gateCard.addView(warnNote, matchWrap());

        // Combat Card
        LinearLayout combatCard = card(act, parent, "Combat Cheats",
            "Live battle hooks on verified Steam ffxiiiimg.exe functions.");
        addToggle(act, combatCard, "God Mode",
            "Blocks incoming HP damage on party members while keeping battle animations & scripts intact.",
            true, false, cg.godMode(), v -> {
                cg.setGodMode(v);
                notifyLive(cb);
                refresh.run();
            });

        boolean ohkOn = cg.oneHitKill();
        addToggle(act, combatCard, "One-Hit Kill",
            "Any damage drops enemies straight to their HP floor (preserves scripted story/tutorial boss floors).",
            true, false, ohkOn, v -> {
                cg.setOneHitKill(v);
                notifyLive(cb);
                refresh.run();
            });

        LinearLayout dmgWrap = new LinearLayout(act);
        dmgWrap.setOrientation(LinearLayout.VERTICAL);
        sectionLabel(act, dmgWrap, "Enemy Damage Multiplier", "Works only while One-Hit Kill is OFF.", true, false, false);
        final int[] dmgVals = new int[] { 1, 2, 5, 10 };
        String[] dmgLbls = new String[] { "1x", "2x", "5x", "10x" };
        int dmgSel = 0;
        for (int i = 0; i < dmgVals.length; i++) if (dmgVals[i] == cg.damageMult()) dmgSel = i;
        addChipRow(act, dmgWrap, dmgLbls, dmgSel, idx -> {
            cg.setDamageMult(dmgVals[idx]);
            notifyLive(cb);
            refresh.run();
        });
        combatCard.addView(dmgWrap, matchWrap());
        if (ohkOn) setSectionEnabled(dmgWrap, false);

        addToggle(act, combatCard, "Max Battle Stats",
            "99,999 HP and 9,999 STR/MAG during battle only; toggles cleanly mid-battle without altering Crystarium stats.",
            true, false, cg.maxStats(), v -> {
                cg.setMaxStats(v);
                notifyLive(cb);
                refresh.run();
            });

        addToggle(act, combatCard, "Infinite TP",
            "Locks Technical Points at full 5/5 for Libra, Quake, Renew, and Summons; restores real TP when OFF.",
            true, false, cg.infTp(), v -> {
                cg.setInfTp(v);
                notifyLive(cb);
                refresh.run();
            });
        if (!gateOn) setSectionEnabled(combatCard, false);

        // Economy & Progression Card
        LinearLayout ecoCard = card(act, parent, "Economy & Progression",
            "Reversible Gil/CP locks plus battle reward & item drop overrides.");
        addToggle(act, ecoCard, "Max Gil",
            "999,999,999 Gil. Shops & upgrades are free while ON; real Gil is tracked and restored when turned OFF.",
            true, false, cg.maxGil(), v -> {
                cg.setMaxGil(v);
                notifyLive(cb);
                refresh.run();
            });

        addToggle(act, ecoCard, "Max CP",
            "999,999 CP for all characters. Crystarium upgrades are free while ON; real per-character CP is tracked and restored when OFF.",
            true, false, cg.maxCp(), v -> {
                cg.setMaxCp(v);
                notifyLive(cb);
                refresh.run();
            });

        sectionLabel(act, ecoCard, "Battle CP Reward Multiplier", true, false);
        final int[] cpVals = new int[] { 1, 2, 4, 8 };
        String[] cpLbls = new String[] { "1x", "2x", "4x", "8x" };
        int cpSel = 0;
        for (int i = 0; i < cpVals.length; i++) if (cpVals[i] == cg.cpMult()) cpSel = i;
        addChipRow(act, ecoCard, cpLbls, cpSel, idx -> {
            cg.setCpMult(cpVals[idx]);
            notifyLive(cb);
            refresh.run();
        });

        sectionLabel(act, ecoCard, "Defeated Enemy Item Drops", true, false);
        String[] dropLbls = new String[] { "Default", "100% Common", "100% Rare" };
        addChipRow(act, ecoCard, dropLbls, cg.itemDrops(), idx -> {
            cg.setItemDrops(idx);
            notifyLive(cb);
            refresh.run();
        });
        if (!gateOn) setSectionEnabled(ecoCard, false);

        // Speed & QoL Card
        LinearLayout qolCard = card(act, parent, "Game Speed & Quality of Life",
            "Speeds up game logic only: videos and Play Time stay normal. Plus battle and camera comfort.");
        sectionLabel(act, qolCard, "Game Speed", true, false);
        final int[] spdVals = new int[] { 100, 150, 200, 300, 400 };
        String[] spdLbls = new String[] { "1.0x", "1.5x", "2.0x", "3.0x", "4.0x" };
        int spdSel = 0;
        int curSpd = cg.gameSpeedPct();
        for (int i = 0; i < spdVals.length; i++) if (spdVals[i] == curSpd) spdSel = i;
        addChipRow(act, qolCard, spdLbls, spdSel, idx -> {
            cg.setGameSpeedPct(spdVals[idx]);
            notifyLive(cb);
            refresh.run();
        });

        addToggle(act, qolCard, "Quick Paradigm Shift",
            "Uses the fast Paradigm Shift animation even on the first shift of each battle.",
            true, false, true, cg.quickShift(), v -> {
                cg.setQuickShift(v);
                notifyLive(cb);
                refresh.run();
            });

        addToggle(act, qolCard, "Better Field Camera",
            "Centers the party leader horizontally during field exploration (reversible live).",
            true, false, true, cg.betterCamera(), v -> {
                cg.setBetterCamera(v);
                notifyLive(cb);
                refresh.run();
            });

        addToggle(act, qolCard, "Seven Accessories",
            "Opens all four accessory slots and adds three more for each character. In the Equipment menu, tap the button at the top (L3 on a gamepad) to switch between slots 1-4 and 5-7. Turning this off puts the extra accessories back into your items the next time you open the menu.",
            true, false, false, cg.sevenAccessories(), v -> {
                cg.setSevenAccessories(v);
                notifyLive(cb);
                refresh.run();
            });
        if (!gateOn) setSectionEnabled(qolCard, false);

        // Reset All Cheats button card
        LinearLayout resetCard = card(act, parent, null, null);
        TextView resetBtn = pillBtn(act, "Reset All Cheats", false, ERR);
        resetBtn.setTextColor(ERR);
        resetBtn.setOnClickListener(v -> {
            cg.resetAll();
            notifyLive(cb);
            Toast.makeText(act, Lang.t("All cheats reset & Cheat Gate OFF"), Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        resetCard.addView(resetBtn, matchWrap());
    }

    private static void showRemapDialog(Activity act, AppSettings s, HostCallbacks cb) {
        int[] km = s.keyMap();
        String[] rows = new String[AppSettings.BTN_NAMES.length];
        for (int i = 0; i < rows.length; i++) {
            rows[i] = Lang.t(AppSettings.BTN_NAMES[i]) + "  ->  " + Lang.t(dikName(km[i]));
        }
        new AlertDialog.Builder(act)
            .setTitle(Lang.t("Remap Touch Button"))
            .setItems(rows, (d, which) -> {
                new AlertDialog.Builder(act)
                    .setTitle(Lang.f("Assign key for %s", Lang.t(AppSettings.BTN_NAMES[which])))
                    .setItems(Lang.t(REMAP_DIK_NAMES), (d2, kIdx) -> {
                        s.setKeyMap(which, REMAP_DIK_CODES[kIdx]);
                        notifyLive(cb);
                        showRemapDialog(act, s, cb);
                    })
                    .setNegativeButton(Lang.t("Cancel"), null)
                    .show();
            })
            .setNeutralButton(Lang.t("Reset Bindings"), (d, w) -> {
                s.resetKeyMap();
                notifyLive(cb);
                Toast.makeText(act, Lang.t("Button bindings reset."), Toast.LENGTH_SHORT).show();
            })
            .setNegativeButton(Lang.t("Close"), null)
            .show();
    }

    private static String dikName(int code) {
        for (int i = 0; i < REMAP_DIK_CODES.length; i++) {
            if (REMAP_DIK_CODES[i] == code) return REMAP_DIK_NAMES[i];
        }
        return String.format("DIK 0x%02X", code);
    }

    // ---- Shared High-Contrast UI Primitives ----

    private interface IntPick  { void onPick(int idx); }
    private interface BoolPick { void onToggle(boolean v); }

    private static LinearLayout card(Context ctx, LinearLayout into, String title, String sub) {
        LinearLayout c = new LinearLayout(ctx);
        c.setOrientation(LinearLayout.VERTICAL);
        c.setPadding(dp(ctx, 13), dp(ctx, 11), dp(ctx, 13), dp(ctx, 13));
        c.setBackground(roundBox(ctx, CARD, 14, LINE));
        LinearLayout.LayoutParams lp = matchWrap();
        lp.bottomMargin = dp(ctx, 11);
        into.addView(c, lp);
        if (title != null) c.addView(text(ctx, title, 14.5f, TEXT, true));
        if (sub != null) {
            TextView sv = text(ctx, sub, 11.5f, SUB, false);
            sv.setPadding(0, dp(ctx, 2), 0, dp(ctx, 6));
            c.addView(sv);
        }
        return c;
    }

    private static float maxRefreshRate(Activity act) {
        float max = 60f;
        for (android.view.Display.Mode m : act.getWindowManager().getDefaultDisplay().getSupportedModes()) {
            max = Math.max(max, m.getRefreshRate());
        }
        return max;
    }

    private static void sectionLabel(Context ctx, LinearLayout card, String labelText, boolean showTag, boolean needsRestart) {
        sectionLabel(ctx, card, labelText, null, showTag, needsRestart, false);
    }

    private static void sectionLabel(Context ctx, LinearLayout card, String labelText, String infoText,
                                     boolean showTag, boolean needsRestart, boolean recommended) {
        LinearLayout row = new LinearLayout(ctx);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, dp(ctx, 9), 0, dp(ctx, 5));

        TextView tv = text(ctx, labelText, 11.5f, SUB, true);
        row.addView(tv, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        if (showTag) {
            TextView tag = badgePill(ctx, needsRestart ? "RESTART" : "LIVE", needsRestart ? WARN : ACCENT);
            LinearLayout.LayoutParams tlp = wrap();
            tlp.leftMargin = dp(ctx, 5);
            row.addView(tag, tlp);
        }

        TextView infoBox = null;
        if (infoText != null && !infoText.isEmpty()) {
            infoBox = buildInfoDropdownBox(ctx, infoText);
            View infoBtn = buildInfoIconBtn(ctx, infoBox);
            LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(dp(ctx, 24), dp(ctx, 24));
            ilp.leftMargin = dp(ctx, 6);
            row.addView(infoBtn, ilp);
        }

        card.addView(row, matchWrap());
        if (infoBox != null) {
            card.addView(infoBox, matchWrap());
        }
    }

    private static TextView buildInfoDropdownBox(Context ctx, String infoText) {
        TextView box = text(ctx, infoText, 11f, SUB, false);
        box.setPadding(dp(ctx, 10), dp(ctx, 7), dp(ctx, 10), dp(ctx, 7));
        box.setBackground(roundBox(ctx, CARD_ALT, 9, LINE));
        box.setVisibility(View.GONE);
        LinearLayout.LayoutParams blp = matchWrap();
        blp.topMargin = dp(ctx, 2);
        blp.bottomMargin = dp(ctx, 6);
        box.setLayoutParams(blp);
        return box;
    }

    private static View buildInfoIconBtn(Context ctx, TextView infoBox) {
        InfoIconView btn = new InfoIconView(ctx);
        int sz = dp(ctx, 24);
        btn.setLayoutParams(new LinearLayout.LayoutParams(sz, sz));
        btn.setOnClickListener(v -> {
            if (!btn.isEnabled()) return;
            boolean show = (infoBox.getVisibility() != View.VISIBLE);
            infoBox.setVisibility(show ? View.VISIBLE : View.GONE);
            btn.setExpanded(show);
        });
        return btn;
    }

    /** Crisp vector-drawn info.circle icon (antialiased ring + top dot + rounded stem). */
    private static final class InfoIconView extends View {
        private final Paint fillPaint   = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint strokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint glyphPaint  = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF stemRect    = new RectF();
        private boolean expanded = false;

        InfoIconView(Context ctx) {
            super(ctx);
            fillPaint.setStyle(Paint.Style.FILL);
            strokePaint.setStyle(Paint.Style.STROKE);
            glyphPaint.setStyle(Paint.Style.FILL);
            setClickable(true);
            setFocusable(true);
        }

        void setExpanded(boolean exp) {
            if (expanded != exp) {
                expanded = exp;
                invalidate();
            }
        }

        @Override
        protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            float w = getWidth();
            float h = getHeight();
            float cx = w * 0.5f;
            float cy = h * 0.5f;
            float d = getResources().getDisplayMetrics().density;
            float sw = Math.max(1.3f * d, Math.min(w, h) * 0.068f);
            float r = Math.min(w, h) * 0.5f - sw;

            fillPaint.setColor(expanded ? 0x3338A4FF : 0xFF161C29);
            strokePaint.setColor(expanded ? ACCENT : 0xFF566682);
            strokePaint.setStrokeWidth(sw);
            glyphPaint.setColor(expanded ? 0xFFFFFFFF : ACCENT);

            canvas.drawCircle(cx, cy, r, fillPaint);
            canvas.drawCircle(cx, cy, r, strokePaint);

            // Top dot of info glyph
            float dotR = r * 0.135f;
            canvas.drawCircle(cx, cy - r * 0.36f, dotR, glyphPaint);

            // Rounded vertical stem of info glyph
            float halfW = r * 0.115f;
            float topY  = cy - r * 0.09f;
            float botY  = cy + r * 0.44f;
            stemRect.set(cx - halfW, topY, cx + halfW, botY);
            canvas.drawRoundRect(stemRect, halfW, halfW, glyphPaint);
        }
    }

    /** Convenience overload without Rekomendasi badge. */
    private static void addToggle(Context ctx, LinearLayout card, String title, String infoText,
                                  boolean showTag, boolean needsRestart, boolean checked, BoolPick cb) {
        addToggle(ctx, card, title, infoText, showTag, needsRestart, false, checked, cb);
    }

    /**
     * Unmistakable high-contrast custom toggle pill ("ON" green/white vs "OFF" dark-slate/grey)
     * paired with an optional circular (i) dropdown info button and Rekomendasi / LIVE / RESTART pills.
     */
    private static void addToggle(Context ctx, LinearLayout card, String title, String infoText,
                                  boolean showTag, boolean needsRestart, boolean recommended,
                                  boolean checked, BoolPick cb) {
        LinearLayout row = new LinearLayout(ctx);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(dp(ctx, 2), dp(ctx, 4), dp(ctx, 2), dp(ctx, 4));
        row.setMinimumHeight(dp(ctx, 52)); // the whole row switches, so a finger does not have to hit the pill

        LinearLayout titleRow = new LinearLayout(ctx);
        titleRow.setOrientation(LinearLayout.HORIZONTAL);
        titleRow.setGravity(Gravity.CENTER_VERTICAL);
        TextView tTv = text(ctx, title, 13f, TEXT, false);
        titleRow.addView(tTv, wrap());
        if (showTag) {
            TextView tag = badgePill(ctx, needsRestart ? "RESTART" : "LIVE", needsRestart ? WARN : ACCENT);
            LinearLayout.LayoutParams tlp = wrap();
            tlp.leftMargin = dp(ctx, 6);
            titleRow.addView(tag, tlp);
        }
        row.addView(titleRow, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        TextView infoBox = null;
        if (infoText != null && !infoText.isEmpty()) {
            infoBox = buildInfoDropdownBox(ctx, infoText);
            View infoBtn = buildInfoIconBtn(ctx, infoBox);
            LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(dp(ctx, 24), dp(ctx, 24));
            ilp.leftMargin = dp(ctx, 8);
            row.addView(infoBtn, ilp);
        }

        final boolean[] state = new boolean[] { checked };
        LinearLayout pill = buildTogglePill(ctx, state[0]);
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(dp(ctx, 72), dp(ctx, 34));
        plp.leftMargin = dp(ctx, 20); // away from the (i) button
        row.addView(pill, plp);

        View.OnClickListener flip = v -> {
            if (!row.isEnabled()) return;
            state[0] = !state[0];
            updateTogglePill(ctx, pill, state[0]);
            cb.onToggle(state[0]);
        };
        row.setOnClickListener(flip);
        pill.setOnClickListener(flip);
        card.addView(row, matchWrap());
        if (infoBox != null) {
            card.addView(infoBox, matchWrap());
        }
    }

    private static LinearLayout buildTogglePill(Context ctx, boolean on) {
        LinearLayout pill = new LinearLayout(ctx);
        pill.setOrientation(LinearLayout.HORIZONTAL);
        pill.setGravity(Gravity.CENTER_VERTICAL);
        pill.setPadding(dp(ctx, 4), dp(ctx, 3), dp(ctx, 4), dp(ctx, 3));
        updateTogglePill(ctx, pill, on);
        return pill;
    }

    private static void updateTogglePill(Context ctx, LinearLayout pill, boolean on) {
        pill.removeAllViews();
        GradientDrawable track = new GradientDrawable();
        track.setCornerRadius(dp(ctx, 14));
        track.setColor(on ? TOGGLE_ON_BG : TOGGLE_OFF_BG);
        track.setStroke(dp(ctx, on ? 2 : 1), on ? TOGGLE_ON_STROKE : TOGGLE_OFF_STROKE);
        pill.setBackground(track);

        View knob = new View(ctx);
        GradientDrawable kd = new GradientDrawable();
        kd.setShape(GradientDrawable.OVAL);
        kd.setColor(on ? 0xFFFFFFFF : TOGGLE_OFF_KNOB);
        knob.setBackground(kd);
        LinearLayout.LayoutParams klp = new LinearLayout.LayoutParams(dp(ctx, 18), dp(ctx, 18));

        TextView lbl = text(ctx, on ? "ON" : "OFF", 10.5f, on ? OK : SUB, true);
        lbl.setGravity(Gravity.CENTER);
        lbl.setSingleLine(true);
        LinearLayout.LayoutParams llp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);

        if (on) {
            pill.addView(lbl, llp);
            pill.addView(knob, klp);
        } else {
            pill.addView(knob, klp);
            pill.addView(lbl, llp);
        }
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
            ch.setPadding(dp(ctx, 6), dp(ctx, 8), dp(ctx, 6), dp(ctx, 8));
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
                ch.setPadding(dp(ctx, 6), dp(ctx, 8), dp(ctx, 6), dp(ctx, 8));
                ch.setBackground(roundBox(ctx, sel ? ACCENT : CARD_ALT, 11, sel ? ACCENT : LINE));
                ch.setOnClickListener(v -> cb.onPick(idx));
                row.addView(ch, weight1(i > start ? dp(ctx, 6) : 0));
            }
            card.addView(row, rlp);
        }
    }

    private static void addSlider(Context ctx, LinearLayout card, String title, boolean showTag, boolean needsRestart,
                                  int min, int max, int step, int cur, String unit, IntPick cb) {
        LinearLayout top = new LinearLayout(ctx);
        top.setOrientation(LinearLayout.HORIZONTAL);
        top.setGravity(Gravity.CENTER_VERTICAL);
        top.setPadding(0, dp(ctx, 8), 0, dp(ctx, 2));

        LinearLayout titleWrap = new LinearLayout(ctx);
        titleWrap.setOrientation(LinearLayout.HORIZONTAL);
        titleWrap.setGravity(Gravity.CENTER_VERTICAL);
        titleWrap.addView(text(ctx, title, 12.5f, TEXT, false), wrap());
        if (showTag) {
            TextView tag = badgePill(ctx, needsRestart ? "RESTART" : "LIVE", needsRestart ? WARN : ACCENT);
            LinearLayout.LayoutParams tlp = wrap();
            tlp.leftMargin = dp(ctx, 6);
            titleWrap.addView(tag, tlp);
        }
        top.addView(titleWrap, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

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

    private static TextView presetBtn(Context ctx, String label, boolean active) {
        TextView b = text(ctx, label, 12.5f, active ? 0xFF081018 : TEXT, true);
        b.setGravity(Gravity.CENTER);
        b.setSingleLine(true);
        b.setPadding(dp(ctx, 8), dp(ctx, 9), dp(ctx, 8), dp(ctx, 9));
        b.setBackground(roundBox(ctx, active ? ACCENT : CARD_ALT, 11, active ? ACCENT : LINE));
        return b;
    }

    public static TextView badgePill(Context ctx, String label, int color) {
        TextView b = text(ctx, label, 9.5f, color, true);
        b.setSingleLine(true);
        b.setPadding(dp(ctx, 6), dp(ctx, 2), dp(ctx, 6), dp(ctx, 2));
        int fill = (color & 0x00FFFFFF) | 0x22000000;
        b.setBackground(roundBox(ctx, fill, 6, color));
        return b;
    }

    public static TextView pillBtn(Context ctx, String label, boolean primary, int borderOverride) {
        int stroke = borderOverride != 0 ? borderOverride : (primary ? ACCENT : LINE);
        TextView b = text(ctx, label, 13f, primary ? 0xFF081018 : TEXT, true);
        b.setGravity(Gravity.CENTER);
        b.setSingleLine(true);
        b.setPadding(dp(ctx, 13), dp(ctx, 8), dp(ctx, 13), dp(ctx, 8));
        b.setBackground(roundBox(ctx, primary ? ACCENT : CARD_ALT, 12, stroke));
        return b;
    }

    public static void setSectionEnabled(View v, boolean enabled) {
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

    /** All panel text goes through here, so fixed English text is translated in one place. */
    public static TextView text(Context ctx, String s, float sp, int color, boolean bold) {
        TextView tv = new TextView(ctx);
        tv.setText(Lang.t(s));
        tv.setTextSize(sp);
        tv.setTextColor(color);
        if (bold) tv.setTypeface(Typeface.DEFAULT_BOLD);
        return tv;
    }

    public static GradientDrawable roundBox(Context ctx, int fill, int radiusDp, int stroke) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(dp(ctx, radiusDp));
        d.setStroke(dp(ctx, 1), stroke);
        return d;
    }

    public static LinearLayout.LayoutParams matchWrap() {
        return new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
    }

    public static LinearLayout.LayoutParams wrap() {
        return new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
    }

    public static LinearLayout.LayoutParams weight1(int leftMarginPx) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        lp.leftMargin = leftMarginPx;
        return lp;
    }

    public static int dp(Context ctx, int v) {
        return Math.round(v * ctx.getResources().getDisplayMetrics().density);
    }
}
