package com.shiinobu.ff13;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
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
    public static final int SEC_DISPLAY    = 0;
    public static final int SEC_EFFECTS    = 1;
    public static final int SEC_PERF_AUDIO = 2;
    public static final int SEC_GPU_DXVK   = 3;
    public static final int SEC_LSFG       = 4;
    public static final int SEC_CONTROLS   = 5;
    public static final int SECTION_COUNT  = 6;

    public static final String[] SECTION_TITLES = new String[] {
        "Display", "Effects", "Perf & Audio", "GPU & DXVK", "LSFG", "Controls"
    };

    public interface HostCallbacks {
        void onSettingsChanged();
        void onRestartSettingChanged(String label);
        void onRequestSwitchDriver();
        void onRequestPickDriverZip();
        void onRequestPrecompileFull();
        void onRequestPickLsfgDll();
        void onCacheCleared();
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

    private SettingsPanel() {}

    /** Render all 6 sections sequentially (used by portrait LauncherActivity). */
    public static void buildAllSections(Activity act, LinearLayout parent, AppSettings s,
                                        boolean inGame, HostCallbacks cb, Runnable refresh) {
        s.reloadIfChanged();
        for (int i = 0; i < SECTION_COUNT; i++) {
            buildSection(act, parent, i, s, inGame, cb, refresh);
        }
    }

    /** Render a single section by index (used by both LauncherActivity and SettingsDialog). */
    public static void buildSection(Activity act, LinearLayout parent, int section, AppSettings s,
                                    boolean inGame, HostCallbacks cb, Runnable refresh) {
        s.reloadIfChanged();
        switch (section) {
            case SEC_DISPLAY:    buildDisplaySection(act, parent, s, inGame, cb, refresh); break;
            case SEC_EFFECTS:    buildEffectsSection(act, parent, s, inGame, cb, refresh); break;
            case SEC_PERF_AUDIO: buildPerfAudioSection(act, parent, s, inGame, cb, refresh); break;
            case SEC_GPU_DXVK:   buildGpuDxvkSection(act, parent, s, inGame, cb, refresh); break;
            case SEC_LSFG:       buildLsfgSection(act, parent, s, inGame, cb, refresh); break;
            case SEC_CONTROLS:   buildControlsSection(act, parent, s, inGame, cb, refresh); break;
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
            Toast.makeText(act, "Restart required to apply " + label, Toast.LENGTH_SHORT).show();
        }
    }

    // ---- Section 0: Display & Resolution ----
    private static void buildDisplaySection(Activity act, LinearLayout body, AppSettings s,
                                            boolean inGame, HostCallbacks cb, Runnable refresh) {
        LinearLayout card = card(act, body, "Display & Resolution",
            inGame ? "Items tagged RESTART apply after restarting the game; LIVE items apply immediately."
                   : "Lower resolution or keep MSAA Off for maximum mobile GPU performance.");

        sectionLabel(act, card, "Internal Resolution", inGame, true);
        addChipGrid(act, card, new String[] { "240p", "360p", "480p", "540p", "576p FSR Q", "720p", "1080p" },
            s.resPresetIndex(), 3, idx -> {
                s.setResolution(AppSettings.RES_PRESETS[idx][0], AppSettings.RES_PRESETS[idx][1]);
                notifyRestart(act, inGame, cb, "Resolution");
                refresh.run();
            });

        sectionLabel(act, card, "3D MSAA (FF13 default is 4x)", inGame, true);
        addChipRow(act, card, new String[] { "Off (0x)", "2x MSAA", "4x MSAA" }, s.msaaIndex(), idx -> {
            s.setMsaaSamples(AppSettings.MSAA_VALUES[idx]);
            notifyRestart(act, inGame, cb, "MSAA");
            refresh.run();
        });

        sectionLabel(act, card, "Shadow Map Size", inGame, true);
        addChipRow(act, card, new String[] { "256", "512", "1024" }, s.shadowResIndex(), idx -> {
            s.setShadowRes(AppSettings.SHADOW_RES_VALUES[idx]);
            notifyRestart(act, inGame, cb, "Shadow Map Size");
            refresh.run();
        });

        sectionLabel(act, card, "Aspect Ratio", inGame, false);
        addChipRow(act, card, new String[] { "16:9 Fit", "Fill / Stretch" }, s.aspectMode(), idx -> {
            s.setAspectMode(idx);
            notifyLive(cb);
            refresh.run();
        });

        sectionLabel(act, card, "AMD FSR 1.0 Upscaling", inGame, false);
        addChipRow(act, card, new String[] { "Off", "RCAS", "EASU+RCAS" }, s.fsrMode(), idx -> {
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
        card.addView(fsrWrap, matchWrap());

        sectionLabel(act, card, "Performance Overlay", inGame, false);
        addChipRow(act, card, new String[] { "Off", "Minimal", "Compact", "Full+Graph" }, s.hudMode(), idx -> {
            s.setHudMode(idx);
            notifyLive(cb);
            refresh.run();
        });
    }

    // ---- Section 1: Effects & Raw Performance ----
    private static void buildEffectsSection(Activity act, LinearLayout body, AppSettings s,
                                            boolean inGame, HostCallbacks cb, Runnable refresh) {
        LinearLayout card = card(act, body, "Effects & Raw Performance",
            "Live reversible engine-level toggles (applies on the next frame with zero restart).");

        int activePreset = s.activeGfxPreset();
        LinearLayout presetHeader = new LinearLayout(act);
        presetHeader.setOrientation(LinearLayout.HORIZONTAL);
        presetHeader.setGravity(Gravity.CENTER_VERTICAL);
        presetHeader.setPadding(0, dp(act, 8), 0, dp(act, 5));
        TextView pLbl = text(act, "1-Click Preset", 11.5f, SUB, true);
        presetHeader.addView(pLbl, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        String activeText = activePreset == 0 ? "ACTIVE: DEFAULT"
                          : activePreset == 1 ? "ACTIVE: PERFORMANCE"
                          : activePreset == 2 ? "ACTIVE: ULTRA RAW"
                          : "CUSTOM";
        TextView pBadge = badgePill(act, activeText, activePreset >= 0 ? OK : WARN);
        presetHeader.addView(pBadge, wrap());
        card.addView(presetHeader, matchWrap());

        LinearLayout prow = new LinearLayout(act);
        prow.setOrientation(LinearLayout.HORIZONTAL);
        TextView pDef = presetBtn(act, "Default", activePreset == 0);
        pDef.setOnClickListener(v -> {
            int prevShadow = s.shadowRes();
            s.applyGfxPreset(0);
            notifyLive(cb);
            if (inGame && prevShadow != s.shadowRes() && cb != null) {
                cb.onRestartSettingChanged("Shadow Map Size");
            }
            Toast.makeText(act, "Preset: Default Visual applied.", Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        TextView pPerf = presetBtn(act, "Performance", activePreset == 1);
        pPerf.setOnClickListener(v -> {
            int prevShadow = s.shadowRes();
            s.applyGfxPreset(1);
            notifyLive(cb);
            if (inGame && prevShadow != s.shadowRes() && cb != null) {
                cb.onRestartSettingChanged("Shadow Map Size");
            }
            Toast.makeText(act, "Preset: Performance applied.", Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        TextView pUltra = presetBtn(act, "Ultra Raw", activePreset == 2);
        pUltra.setOnClickListener(v -> {
            int prevShadow = s.shadowRes();
            s.applyGfxPreset(2);
            notifyLive(cb);
            if (inGame && prevShadow != s.shadowRes() && cb != null) {
                cb.onRestartSettingChanged("Shadow Map Size");
            }
            Toast.makeText(act, "Preset: Ultra Raw FPS applied.", Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        prow.addView(pDef, weight1(0));
        prow.addView(pPerf, weight1(dp(act, 6)));
        prow.addView(pUltra, weight1(dp(act, 6)));
        card.addView(prow, matchWrap());

        addToggle(act, card, "PostFX Master (Glare / DOF / Blur)",
            "Master gate for Bloom, Depth of Field, Blur, and Volumetric Light.",
            inGame, false, s.gfxPostFx(), v -> {
                s.setGfxPostFx(v);
                notifyLive(cb);
                refresh.run();
            });

        boolean postFxOn = s.gfxPostFx();
        if (!postFxOn) {
            TextView note = text(act, "PostFX Master is OFF \u2014 Bloom, DOF, Blur, and Volumetric Light are all bypassed.",
                11f, WARN, false);
            note.setPadding(dp(act, 10), dp(act, 5), dp(act, 10), dp(act, 5));
            note.setBackground(roundBox(act, 0xFF252017, 8, 0x66FFC15A));
            LinearLayout.LayoutParams nlp = matchWrap();
            nlp.topMargin = dp(act, 4);
            card.addView(note, nlp);
        }

        LinearLayout postChildren = new LinearLayout(act);
        postChildren.setOrientation(LinearLayout.VERTICAL);
        postChildren.setPadding(dp(act, 10), 0, 0, 0);
        addToggle(act, postChildren, "Bloom / Glare", null, inGame, false, postFxOn && s.gfxBloom(), v -> {
            if (!postFxOn) return;
            s.setGfxBloom(v); notifyLive(cb); refresh.run();
        });
        addToggle(act, postChildren, "Depth of Field (DOF)", null, inGame, false, postFxOn && s.gfxDof(), v -> {
            if (!postFxOn) return;
            s.setGfxDof(v); notifyLive(cb); refresh.run();
        });
        addToggle(act, postChildren, "Blur & Radial Blur", null, inGame, false, postFxOn && s.gfxBlur(), v -> {
            if (!postFxOn) return;
            s.setGfxBlur(v); notifyLive(cb); refresh.run();
        });
        addToggle(act, postChildren, "Volumetric Light", null, inGame, false, postFxOn && s.gfxVolLight(), v -> {
            if (!postFxOn) return;
            s.setGfxVolLight(v); notifyLive(cb); refresh.run();
        });
        setSectionEnabled(postChildren, postFxOn);
        card.addView(postChildren, matchWrap());

        sectionLabel(act, card, "Shadows (Half-Rate cuts shadow GPU cost 50%)", inGame, false);
        int[] shModes = new int[] { 1, 2, 0 };
        int shIdx = s.gfxShadowsMode() == 1 ? 0 : (s.gfxShadowsMode() == 2 ? 1 : 2);
        addChipRow(act, card, new String[] { "Full", "Half-Rate", "Off" }, shIdx, idx -> {
            s.setGfxShadowsMode(shModes[idx]);
            notifyLive(cb);
            refresh.run();
        });

        addToggle(act, card, "VFX Particles", null, inGame, false, s.gfxParticles(), v -> {
            s.setGfxParticles(v); notifyLive(cb); refresh.run();
        });
        addToggle(act, card, "Distance Fog", null, inGame, false, s.gfxFog(), v -> {
            s.setGfxFog(v); notifyLive(cb); refresh.run();
        });

        sectionLabel(act, card, "Dynamic Lighting", inGame, false);
        addChipRow(act, card, new String[] { "Full", "No Point", "Simple" }, s.gfxLightingMode(), idx -> {
            s.setGfxLightingMode(idx); notifyLive(cb); refresh.run();
        });

        sectionLabel(act, card, "Texture Filtering", inGame, false);
        addChipRow(act, card, new String[] { "Default", "Bilinear", "Fastest" }, s.gfxTexFilter(), idx -> {
            s.setGfxTexFilter(idx); notifyLive(cb); refresh.run();
        });

        sectionLabel(act, card, "Texture Detail (Mipmap LOD Bias)", inGame, false);
        addChipRow(act, card, new String[] { "0 (Sharp)", "+1", "+2 (Max Save)" }, s.gfxMipLodBias(), idx -> {
            s.setGfxMipLodBias(idx); notifyLive(cb); refresh.run();
        });

        sectionLabel(act, card, "Draw Distance (Safe Prop/Object Culling)", inGame, false);
        addChipRow(act, card, new String[] { "Full", "High", "Med", "Low", "ULow" }, s.gfxDrawDistance(), idx -> {
            s.setGfxDrawDistance(idx); notifyLive(cb); refresh.run();
        });
    }

    // ---- Section 2: Performance, Pacing & Audio ----
    private static void buildPerfAudioSection(Activity act, LinearLayout body, AppSettings s,
                                              boolean inGame, HostCallbacks cb, Runnable refresh) {
        LinearLayout perfCard = card(act, body, "Performance & Frame Pacing", null);

        addToggle(act, perfCard, "Unlock Engine Frame Pacer",
            "Breaks Crystal Tools 30/20/15 FPS quantization trap (+54-60% FPS on mid-range SoCs).",
            inGame, false, s.unlockFramePacer(), v -> {
                s.setUnlockFramePacer(v); notifyLive(cb); refresh.run();
            });

        sectionLabel(act, perfCard, "FPS Cap", inGame, false);
        addChipRow(act, perfCard, new String[] { "Unlimited", "30 FPS", "40 FPS", "60 FPS" }, s.fpsCapIndex(), idx -> {
            s.setFpsCap(AppSettings.FPS_CAPS[idx]); notifyLive(cb); refresh.run();
        });

        addToggle(act, perfCard, "Thermal Backoff Control",
            "Adaptive background worker backoff when device temperature climbs.",
            inGame, false, s.thermalControl(), v -> {
                s.setThermalControl(v); notifyLive(cb); refresh.run();
            });

        LinearLayout audioCard = card(act, body, "Audio", null);
        addSlider(act, audioCard, "Master Volume", inGame, false, 0, 100, 5, s.masterVolume(), "%", val -> {
            s.setMasterVolume(val); notifyLive(cb);
        });
        addToggle(act, audioCard, "Mute Audio", null, inGame, false, s.audioMuted(), v -> {
            s.setAudioMuted(v); notifyLive(cb); refresh.run();
        });
        sectionLabel(act, audioCard, "Audio CPU Mode", inGame, false);
        addChipRow(act, audioCard, new String[] { "Normal", "Low-CPU", "Silent" }, s.audioPerfMode(), idx -> {
            s.setAudioPerfMode(idx); notifyLive(cb); refresh.run();
        });
    }

    // ---- Section 3: GPU Driver & DXVK ----
    private static void buildGpuDxvkSection(Activity act, LinearLayout body, AppSettings s,
                                            boolean inGame, HostCallbacks cb, Runnable refresh) {
        LinearLayout gpuCard = card(act, body, "Custom Vulkan Driver",
            "Driver changes apply on next game launch. Auto crash-guard reverts faulty drivers.");

        GpuDrivers.Driver active = GpuDrivers.find(act, s.gpuDriverId());
        TextView drvTxt = text(act, active != null ? ("\u25CF  " + active.label()) : "\u25CB  System Stock Vulkan",
            13f, active != null ? OK : TEXT, true);
        drvTxt.setPadding(0, dp(act, 4), 0, dp(act, 8));
        gpuCard.addView(drvTxt);

        if (!inGame && cb != null) {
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
            List<GpuDrivers.Driver> installed = GpuDrivers.installed(act);
            if (!installed.isEmpty()) {
                sectionLabel(act, gpuCard, "Select Installed Driver", true, true);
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

        LinearLayout dxvkCard = card(act, body, "DXVK & Shader Pipeline",
            inGame ? "All DXVK & Shader tweaks require Restart to take effect."
                   : "Changes apply on next launch (FP16 / shader flags trigger 1x re-compile).");

        addToggle(act, dxvkCard, "Vulkan GPL Fast-Link (Auto Hybrid Fallback)",
            "Uses VK_EXT_graphics_pipeline_library on Vulkan 1.3 / Turnip; Hybrid Cache on Stock 1.1/1.2.",
            inGame, true, s.dxvkGpl(), v -> {
                s.setDxvkGpl(v); notifyRestart(act, inGame, cb, "Vulkan GPL"); refresh.run();
            });

        TextView gplStat = text(act, "Shader Cache: " + s.gplPrecompileStatusLabel(act), 11.5f, SUB, false);
        gplStat.setPadding(0, dp(act, 4), 0, dp(act, 6));
        dxvkCard.addView(gplStat);

        if (!inGame && cb != null) {
            TextView preFull = pillBtn(act, "Pre-compile Shaders (Full)", false, 0);
            preFull.setOnClickListener(v -> cb.onRequestPrecompileFull());
            dxvkCard.addView(preFull, matchWrap());
        }

        addToggle(act, dxvkCard, "DXVK Async Pipelines (Flicker-Free)",
            "Offloads blended VFX compiles while keeping characters/world synchronous.",
            inGame, true, s.dxvkAsync(), v -> {
                s.setDxvkAsync(v); notifyRestart(act, inGame, cb, "DXVK Async"); refresh.run();
            });
        addToggle(act, dxvkCard, "DXVK TBDR RenderPass Opt",
            "Uses VK_KHR_load_store_op_none to cut mobile tile memory bandwidth.",
            inGame, true, s.dxvkTbdrOpt(), v -> {
                s.setDxvkTbdrOpt(v); notifyRestart(act, inGame, cb, "DXVK TBDR"); refresh.run();
            });
        addToggle(act, dxvkCard, "FP16 Pixel Shaders (Experimental)",
            "Relaxes pixel color/lighting ALU to FP16 on Mali/mobile GPUs (UV/depth/EFU stay FP32; triggers 1x re-compile).",
            inGame, true, s.dxvkFp16(), v -> {
                s.setDxvkFp16(v); notifyRestart(act, inGame, cb, "FP16 Shaders"); refresh.run();
            });
        addToggle(act, dxvkCard, "VSync (presentInterval=1)", null, inGame, true, s.dxvkVsync(), v -> {
            s.setDxvkVsync(v); notifyRestart(act, inGame, cb, "VSync"); refresh.run();
        });
        addToggle(act, dxvkCard, "Lenient Clear (faster TBDR clears)", null, inGame, true, s.dxvkLenientClear(), v -> {
            s.setDxvkLenientClear(v); notifyRestart(act, inGame, cb, "Lenient Clear"); refresh.run();
        });
        addToggle(act, dxvkCard, "Strict D3D9 Float Emulation", null, inGame, true, s.dxvkFloatEmu(), v -> {
            s.setDxvkFloatEmu(v); notifyRestart(act, inGame, cb, "Float Emulation"); refresh.run();
        });

        sectionLabel(act, dxvkCard, "Max Frame Latency", inGame, true);
        addChipRow(act, dxvkCard, new String[] { "1", "2", "3", "4" },
            Math.max(0, Math.min(3, s.dxvkMaxLatency() - 1)), idx -> {
                s.setDxvkMaxLatency(idx + 1);
                notifyRestart(act, inGame, cb, "Max Frame Latency");
                refresh.run();
            });

        sectionLabel(act, dxvkCard, "Shader Compiler Threads", inGame, true);
        int curThreads = s.dxvkCompilerThreads();
        int thIdx = curThreads <= 1 ? 0 : (curThreads == 2 ? 1 : (curThreads == 3 ? 2 : 3));
        addChipRow(act, dxvkCard, new String[] { "1", "2", "3", "4" }, thIdx, idx -> {
            s.setDxvkCompilerThreads(idx + 1);
            notifyRestart(act, inGame, cb, "Compiler Threads");
            refresh.run();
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
            if (act.getCacheDir() != null) {
                AppSettings.deleteRecursively(new File(act.getCacheDir(), "mesa_shader_cache"));
                AppSettings.deleteRecursively(new File(act.getCacheDir(), "xdg_cache"));
            }
            if (cb != null) cb.onCacheCleared();
            Toast.makeText(act, "DXVK, GPL & Mesa shader caches cleared.", Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        TextView clrLsfg = pillBtn(act, "Clear LSFG Cache", false, WARN);
        clrLsfg.setOnClickListener(v -> {
            File d = s.lsfgCacheDir();
            AppSettings.deleteRecursively(d);
            d.mkdirs();
            if (cb != null) cb.onCacheCleared();
            Toast.makeText(act, "LSFG SPIR-V cache cleared.", Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        cRow.addView(clrDxvk, weight1(0));
        cRow.addView(clrLsfg, weight1(dp(act, 8)));
        dxvkCard.addView(cRow, cLp);
    }

    // ---- Section 4: LSFG ----
    private static void buildLsfgSection(Activity act, LinearLayout body, AppSettings s,
                                         boolean inGame, HostCallbacks cb, Runnable refresh) {
        LinearLayout card = card(act, body, "Frame Generation (LSFG)",
            "Vulkan Lossless Frame Generation. Uses Lossless.dll from your copy of Lossless Scaling.");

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

        LinearLayout multWrap = new LinearLayout(act);
        multWrap.setOrientation(LinearLayout.VERTICAL);
        sectionLabel(act, multWrap, "Multiplier", inGame, false);
        int multIdx = hasDll ? Math.max(0, Math.min(3, s.lsfgMultiplier() - 1)) : 0;
        addChipRow(act, multWrap, new String[] { "Off", "2x", "3x", "4x" }, multIdx, idx -> {
            if (!hasDll) return;
            s.setLsfgMultiplier(idx + 1);
            notifyLive(cb);
            refresh.run();
        });
        setSectionEnabled(multWrap, hasDll);
        card.addView(multWrap, matchWrap());

        boolean lsfgActive = hasDll && s.lsfgMultiplier() > 1;
        LinearLayout subWrap = new LinearLayout(act);
        subWrap.setOrientation(LinearLayout.VERTICAL);

        sectionLabel(act, subWrap, "Optical Flow Scale (25-35% recommended for mobile GPU)", inGame, false);
        int[] flowVals = new int[] { 25, 35, 50, 75, 100 };
        int curFlow = s.lsfgFlowScale();
        int flowIdx = curFlow <= 30 ? 0 : (curFlow <= 42 ? 1 : (curFlow <= 62 ? 2 : (curFlow <= 85 ? 3 : 4)));
        addChipRow(act, subWrap, new String[] { "25%", "35%", "50%", "75%", "100%" }, flowIdx, idx -> {
            if (!lsfgActive) return;
            s.setLsfgFlowScale(flowVals[idx]);
            notifyLive(cb);
            refresh.run();
        });

        sectionLabel(act, subWrap, "LSFG Compute Resolution (keeps native frames crisp)", inGame, false);
        int[] maxHVals = new int[] { 432, 480, 540, 0 };
        int curMaxH = s.lsfgMaxHeight();
        int maxHIdx = (curMaxH == 0) ? 3 : (curMaxH <= 448 ? 0 : (curMaxH <= 500 ? 1 : 2));
        addChipRow(act, subWrap, new String[] { "432p", "480p", "540p", "Native" }, maxHIdx, idx -> {
            if (!lsfgActive) return;
            s.setLsfgMaxHeight(maxHVals[idx]);
            notifyLive(cb);
            refresh.run();
        });

        addToggle(act, subWrap, "LSFG Performance Mode (3.1P)",
            "Recommended on mobile GPUs (~2x lower VRAM & compute cost than 3.1).",
            inGame, false, s.lsfgPerfMode(), v -> {
                if (!lsfgActive) return;
                s.setLsfgPerfMode(v); notifyLive(cb); refresh.run();
            });

        addToggle(act, subWrap, "Auto-Bypass during Bink2 FMV", null, inGame, false, s.lsfgBypassFmv(), v -> {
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

        addToggle(act, touchCard, "Dynamic Left Stick (follows thumb)", null, inGame, false, s.leftStickDynamic(), v -> {
            s.setLeftStickDynamic(v); notifyLive(cb); refresh.run();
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
            notifyRestart(act, inGame, cb, "Reset Settings");
            Toast.makeText(act, "All settings reset to defaults.", Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        btnRow.addView(resetBtn, weight1(dp(act, 8)));
        touchCard.addView(btnRow, brLp);
    }

    private static void showRemapDialog(Activity act, AppSettings s, HostCallbacks cb) {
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
                        notifyLive(cb);
                        showRemapDialog(act, s, cb);
                    })
                    .setNegativeButton("Cancel", null)
                    .show();
            })
            .setNeutralButton("Reset Bindings", (d, w) -> {
                s.resetKeyMap();
                notifyLive(cb);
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

    private static void sectionLabel(Context ctx, LinearLayout card, String labelText, boolean showTag, boolean needsRestart) {
        LinearLayout row = new LinearLayout(ctx);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, dp(ctx, 9), 0, dp(ctx, 5));

        TextView tv = text(ctx, labelText, 11.5f, SUB, true);
        row.addView(tv, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        if (showTag) {
            row.addView(badgePill(ctx, needsRestart ? "RESTART" : "LIVE", needsRestart ? WARN : ACCENT), wrap());
        }
        card.addView(row, matchWrap());
    }

    /**
     * Unmistakable high-contrast custom toggle pill ("ON" green/white vs "OFF" dark-slate/grey).
     * Never relies on OEM-inconsistent android.widget.Switch styling.
     */
    private static void addToggle(Context ctx, LinearLayout card, String title, String sub,
                                  boolean showTag, boolean needsRestart, boolean checked, BoolPick cb) {
        LinearLayout row = new LinearLayout(ctx);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(dp(ctx, 2), dp(ctx, 7), dp(ctx, 2), dp(ctx, 5));

        LinearLayout col = new LinearLayout(ctx);
        col.setOrientation(LinearLayout.VERTICAL);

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
        col.addView(titleRow, matchWrap());

        if (sub != null && !sub.isEmpty()) {
            TextView sv = text(ctx, sub, 11f, SUB, false);
            sv.setPadding(0, dp(ctx, 1), dp(ctx, 8), 0);
            col.addView(sv);
        }
        row.addView(col, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        final boolean[] state = new boolean[] { checked };
        LinearLayout pill = buildTogglePill(ctx, state[0]);
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(dp(ctx, 64), dp(ctx, 28));
        plp.leftMargin = dp(ctx, 10);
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

    public static TextView text(Context ctx, String s, float sp, int color, boolean bold) {
        TextView tv = new TextView(ctx);
        tv.setText(s);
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
