package com.shiinobu.ff13;

import static com.shiinobu.ff13.SettingsPanel.*;

import android.app.Activity;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.util.HashSet;
import java.util.Set;
import java.util.function.Consumer;

/**
 * The settings of the launcher: one card for the picture quality, and everything technical folded into one line per
 * topic. What a player changes while playing (effects, sound, controls, cheats, saves) is in the in-game menu only.
 */
final class LauncherPanel {
    private LauncherPanel() {}

    interface Host {
        void onRequestSwitchDriver();
        void onRequestPickDriverZip();
        void onRequestPrecompile();
        void onRequestPickLsfgDll();
    }

    private static final String[] TIER_NAMES = { "Lite", "Fast", "Medium", "High" };

    /** Off, automatic, and the number of pictures left out after each one. */
    private static final String[] FRAME_SKIP_NAMES = { "Off", "Auto", "1", "2" };
    private static final int[] FRAME_SKIP_MODES = { 0, AppSettings.FRAME_SKIP_AUTO, 1, 2 };

    private static int frameSkipIndex(AppSettings s) {
        for (int i = 0; i < FRAME_SKIP_MODES.length; i++) if (FRAME_SKIP_MODES[i] == s.frameSkip()) return i;
        return 0;
    }

    /** Topics opened by the player. They stay open when the page is built again. */
    private static final Set<String> sOpen = new HashSet<>();

    /** One topic: a line with its title and present state, the content below it once it is opened. */
    static final class Fold {
        final TextView state;
        private final String key;
        private final TextView arrow;
        private final LinearLayout body;
        private final Consumer<LinearLayout> content;

        Fold(Activity act, LinearLayout into, String key, String title, String stateText, int stateColor,
             Consumer<LinearLayout> content) {
            this.key = key;
            this.content = content;
            LinearLayout box = card(act, into, null, null);
            box.setPadding(0, 0, 0, 0);

            LinearLayout head = new LinearLayout(act);
            head.setOrientation(LinearLayout.HORIZONTAL);
            head.setGravity(Gravity.CENTER_VERTICAL);
            head.setPadding(dp(act, 14), dp(act, 9), dp(act, 14), dp(act, 9));
            head.setMinimumHeight(dp(act, 56));
            LinearLayout names = new LinearLayout(act);
            names.setOrientation(LinearLayout.VERTICAL);
            names.addView(text(act, title, 14f, TEXT, true));
            state = text(act, stateText, 12f, stateColor, false);
            state.setSingleLine(true);
            state.setEllipsize(TextUtils.TruncateAt.END);
            names.addView(state);
            head.addView(names, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
            arrow = text(act, "", 13f, SUB, false);
            arrow.setPadding(dp(act, 10), 0, 0, 0);
            head.addView(arrow, wrap());
            box.addView(head, matchWrap());

            body = new LinearLayout(act);
            body.setOrientation(LinearLayout.VERTICAL);
            body.setPadding(dp(act, 14), 0, dp(act, 14), dp(act, 14));
            box.addView(body, matchWrap());
            head.setOnClickListener(v -> setOpen(!sOpen.contains(key)));
            setOpen(sOpen.contains(key));
        }

        void setOpen(boolean open) {
            if (open) sOpen.add(key);
            else sOpen.remove(key);
            arrow.setText(open ? "\u25BC" : "\u25B6");
            body.setVisibility(open ? View.VISIBLE : View.GONE);
            if (open && body.getChildCount() == 0) content.accept(body);
        }
    }

    static void build(Activity act, LinearLayout page, AppSettings s, Host host, Runnable refresh) {
        s.reloadIfChanged();
        DeviceProfile prof = DeviceProfile.detect(act);
        buildQualityCard(act, page, s, prof, refresh);

        int msaa = s.msaaSamples();
        new Fold(act, page, "graphics", "Resolution & Graphics",
            s.resHeight() + "p \u00B7 MSAA " + (msaa > 1 ? msaa + "x" : Lang.t("Off")) + " \u00B7 "
                + Lang.f("Shadows %s", s.shadowRes()), SUB,
            box -> buildGraphics(act, box, s, refresh));

        GpuDrivers.Driver driver = GpuDrivers.find(act, s.gpuDriverId());
        new Fold(act, page, "driver", "GPU Vulkan Driver", driver != null ? driver.label() : "System Stock Vulkan", SUB,
            box -> buildDriver(act, box, prof, host));

        new Fold(act, page, "pacing", "Frame Pacing & Heat",
            AppSettings.fpsCapLabel(s.fpsCap())
                + (s.frameSkip() != 0 ? " \u00B7 " + Lang.f("Frameskip %s", Lang.t(FRAME_SKIP_NAMES[frameSkipIndex(s)])) : "")
                + (s.unlockFramePacer() ? "" : " \u00B7 " + Lang.t("frame pacer locked")),
            s.unlockFramePacer() ? SUB : WARN,
            box -> buildPacing(act, box, s, refresh));

        boolean hasDll = !s.resolveLsfgDll(act).isEmpty();
        new Fold(act, page, "lsfg", "LSFG Frame Generation", hasDll ? "Lossless.dll ready" : "Lossless.dll missing", SUB,
            box -> buildLsfg(act, box, hasDll, host));

        ModsGate mods = ModsGate.get(act);
        final Fold[] modsFold = new Fold[1];
        Runnable modsState = () -> {
            if (modsFold[0] == null) return;
            modsFold[0].state.setText(mods.masterEnabled()
                ? Lang.f("File mods: %s \u00B7 Trainer switches on: %s", mods.filesOn(), mods.featuresOn()) : Lang.t("Off"));
        };
        modsFold[0] = new Fold(act, page, "mods", "Mods", "", SUB, box -> buildModsSection(act, box, false, null, modsState));
        modsState.run();

        new Fold(act, page, "system", "System & Shaders", Lang.f("Shader Cache: %s", s.gplPrecompileStatusLabel(act)), SUB,
            box -> buildSystem(act, box, s, host, refresh));
    }

    // ---- Quality: the automatic profile and four presets ----
    private static void buildQualityCard(Activity act, LinearLayout page, AppSettings s, DeviceProfile prof, Runnable refresh) {
        LinearLayout box = card(act, page, null, null);
        boolean tuned = prof.isOptimalActive(act, s);
        boolean own = !s.qualitySummary().equals(prof.summary());

        LinearLayout head = new LinearLayout(act);
        head.setOrientation(LinearLayout.HORIZONTAL);
        head.setGravity(Gravity.CENTER_VERTICAL);
        head.addView(text(act, "Quality", 14.5f, TEXT, true),
            new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        head.addView(badgePill(act, !tuned ? "CUSTOM / CHECK" : own ? "CUSTOM" : "AUTO-OPTIMIZED", !tuned ? WARN : own ? SUB : OK), wrap());
        TextView info = buildInfoDropdownBox(act,
            "Auto-Optimize sets everything for this phone: picture, FPS cap and the technical settings. It runs by itself on the "
            + "first start. After an app update only the technical settings are renewed, your picture and FPS cap stay.\n"
            + "Lite: the coolest phone and the longest battery.\nFast: the highest FPS.\nMedium: the best mix for most phones.\n"
            + "High: the best picture, for strong phones.\n"
            + "The four presets change only resolution, shadows, effects and FPS cap.");
        LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(dp(act, 24), dp(act, 24));
        ilp.leftMargin = dp(act, 8);
        head.addView(buildInfoIconBtn(act, info), ilp);
        box.addView(head, matchWrap());
        box.addView(info, matchWrap());

        box.addView(text(act, prof.hardwareLine(), 12f, SUB, false), matchWrap());
        TextView now = text(act, Lang.f("Now: %s", s.qualitySummary()), 13f, TEXT, true);
        now.setPadding(0, dp(act, 6), 0, 0);
        box.addView(now, matchWrap());
        TextView rec = text(act, Lang.f("Recommended: %s", prof.summary()), 12f, ACCENT, false);
        rec.setPadding(0, dp(act, 1), 0, dp(act, 9));
        box.addView(rec, matchWrap());

        for (String advice : prof.activeAdvisories(act, s)) {
            TextView tv = text(act, "\u26A0 " + Lang.msg(advice), 11f, WARN, false);
            tv.setPadding(dp(act, 9), dp(act, 5), dp(act, 9), dp(act, 5));
            tv.setBackground(roundBox(act, 0xFF252017, 8, 0x66FFC15A));
            LinearLayout.LayoutParams lp = matchWrap();
            lp.bottomMargin = dp(act, 8);
            box.addView(tv, lp);
        }

        TextView auto = pillBtn(act, "Auto-Optimize for This Device", true, 0);
        auto.setPadding(dp(act, 13), dp(act, 11), dp(act, 13), dp(act, 11));
        auto.setOnClickListener(v -> {
            prof.applyOptimal(act, s, true);
            Toast.makeText(act, Lang.f("Auto-Optimized for %s", prof.profileTitle), Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        box.addView(auto, matchWrap());

        int active = s.activeDevicePreset();
        for (int row = 0; row < 2; row++) {
            LinearLayout line = new LinearLayout(act);
            line.setOrientation(LinearLayout.HORIZONTAL);
            LinearLayout.LayoutParams lp = matchWrap();
            lp.topMargin = dp(act, 8);
            for (int col = 0; col < 2; col++) {
                int tier = row * 2 + col;
                line.addView(tierBtn(act, tier, active == tier, () -> {
                    s.applyDevicePreset(tier);
                    refresh.run();
                }), weight1(col * dp(act, 8)));
            }
            box.addView(line, lp);
        }
    }

    private static View tierBtn(Activity act, int tier, boolean active, Runnable pick) {
        LinearLayout b = new LinearLayout(act);
        b.setOrientation(LinearLayout.VERTICAL);
        b.setGravity(Gravity.CENTER);
        b.setPadding(dp(act, 6), dp(act, 8), dp(act, 6), dp(act, 8));
        b.setMinimumHeight(dp(act, 52));
        b.setBackground(roundBox(act, active ? SEL_BG : CARD_ALT, 11, active ? ACCENT : LINE));
        TextView name = text(act, TIER_NAMES[tier], 13f, active ? ACCENT : TEXT, true);
        name.setGravity(Gravity.CENTER);
        b.addView(name, matchWrap());
        TextView what = text(act, AppSettings.devicePresetLabel(tier), 11f, SUB, false);
        what.setGravity(Gravity.CENTER);
        what.setSingleLine(true);
        b.addView(what, matchWrap());
        b.setOnClickListener(v -> pick.run());
        return b;
    }

    // ---- Resolution & Graphics ----
    private static void buildGraphics(Activity act, LinearLayout box, AppSettings s, Runnable refresh) {
        sectionLabel(act, box, "Internal Resolution",
            "Render resolution of the 3D engine. FF13 is mostly limited by the CPU: in tester logs, 360p-480p gave no higher FPS than 540p-720p. Pick 240p/360p only if the GPU is the limit or the phone gets hot.");
        addChipGrid(act, box, new String[] { "240p", "360p", "480p", "540p", "720p", "1080p" },
            s.resPresetIndex(), 3, idx -> {
                s.setResolution(AppSettings.RES_PRESETS[idx][0], AppSettings.RES_PRESETS[idx][1]);
                refresh.run();
            });

        sectionLabel(act, box, "3D MSAA",
            "Keep Off (0x) on mobile GPUs for a large speedup; FF13 PC originally defaults to 4x MSAA.");
        addChipRow(act, box, new String[] { "Off", "2x MSAA", "4x MSAA" }, s.msaaIndex(), idx -> {
            s.setMsaaSamples(AppSettings.MSAA_VALUES[idx]);
            refresh.run();
        });

        sectionLabel(act, box, "Shadow Map Size",
            "Resolution of dynamic shadow maps. 512 is a good balance; 256 is fastest on low-end GPUs.");
        addChipRow(act, box, new String[] { "256", "512", "1024" }, s.shadowResIndex(), idx -> {
            s.setShadowRes(AppSettings.SHADOW_RES_VALUES[idx]);
            refresh.run();
        });
    }

    // ---- GPU driver ----
    private static void buildDriver(Activity act, LinearLayout box, DeviceProfile prof, Host host) {
        TextView note = text(act, prof.supportsTurnip
            ? Lang.t("A Turnip driver can fix picture errors and stutter on Snapdragon phones.")
            : Lang.f("Auto-tuned for %s: System Stock Vulkan is recommended for the lowest RAM use and best stability.", prof.profileTitle),
            12f, SUB, false);
        note.setPadding(0, 0, 0, dp(act, 9));
        box.addView(note, matchWrap());

        LinearLayout row = new LinearLayout(act);
        row.setOrientation(LinearLayout.HORIZONTAL);
        TextView pick = pillBtn(act, prof.supportsTurnip ? "Import Turnip .zip" : "Import Driver .zip", false, 0);
        pick.setOnClickListener(v -> host.onRequestPickDriverZip());
        row.addView(pick, weight1(0));
        TextView change = pillBtn(act, "Switch Driver", false, 0);
        change.setOnClickListener(v -> host.onRequestSwitchDriver());
        row.addView(change, weight1(dp(act, 8)));
        box.addView(row, matchWrap());
    }

    // ---- Frame Pacing & Heat ----
    private static void buildPacing(Activity act, LinearLayout box, AppSettings s, Runnable refresh) {
        addFpsCap(act, box, s, refresh);
        sectionLabel(act, box, "Frameskip (experimental)",
            "Leaves out pictures while the game goes on. It does not make the game smoother.\n"
            + "Auto: only below 15 FPS, where the game runs in slow motion. It keeps the real speed of the game, with about as many "
            + "pictures as before. Above 15 FPS it does nothing.\n"
            + "1 or 2: leaves out 1 or 2 pictures after each one. With a cap of 30 FPS you see 15 or 10 per second, and the phone "
            + "works a little less.\nIt needs Unlock Engine Frame Pacer. Movies are never skipped.");
        addChipRow(act, box, FRAME_SKIP_NAMES, frameSkipIndex(s), idx -> {
            s.setFrameSkip(FRAME_SKIP_MODES[idx]);
            refresh.run();
        });
        addToggle(act, box, "Unlock Engine Frame Pacer",
            "Breaks Crystal Tools 30/20/15 FPS quantization trap (+54-60% smoother FPS on mobile SoCs). Keep ON.",
            s.unlockFramePacer(), v -> {
                s.setUnlockFramePacer(v); refresh.run();
            });

        addToggle(act, box, "Thermal Backoff Control",
            "Gently backs off background workers when phone temperature rises to avoid severe thermal throttling.",
            s.thermalControl(), v -> {
                s.setThermalControl(v); refresh.run();
            });
        LinearLayout adpfWrap = new LinearLayout(act);
        adpfWrap.setOrientation(LinearLayout.VERTICAL);
        addToggle(act, adpfWrap, "Android Performance Hints",
            "ADPF. Reports game-thread and render-thread frame work to the Android 12+ Power HAL so it can raise CPU clocks. "
            + "Turn OFF to A/B test if FPS or heat is worse on your ROM (Unisoc/Transsion effect is unmeasured). Always OFF below Android 12.",
            s.adpfEnabled(), v -> {
                s.setAdpfEnabled(v); refresh.run();
            });
        setSectionEnabled(adpfWrap, AppSettings.adpfSupported());
        box.addView(adpfWrap, matchWrap());
    }

    // ---- LSFG: only the file, its settings are live in the game ----
    private static void buildLsfg(Activity act, LinearLayout box, boolean hasDll, Host host) {
        TextView note = text(act, "Uses Lossless.dll from your copy of Lossless Scaling. Multiplier and quality are in the in-game menu.",
            12f, SUB, false);
        note.setPadding(0, 0, 0, dp(act, 9));
        box.addView(note, matchWrap());
        TextView pick = pillBtn(act, hasDll ? "Change Lossless.dll" : "Pick Lossless.dll", false, 0);
        pick.setOnClickListener(v -> host.onRequestPickLsfgDll());
        box.addView(pick, matchWrap());
    }

    // ---- System: shaders, DXVK, caches, reset ----
    private static void buildSystem(Activity act, LinearLayout box, AppSettings s, Host host, Runnable refresh) {
        String detail = s.precompileDetail(act);
        TextView note = text(act, Lang.t("A needed compile runs automatically before Play.") + (detail.isEmpty() ? "" : "\n" + detail),
            12f, SUB, false);
        note.setPadding(0, 0, 0, dp(act, 9));
        box.addView(note, matchWrap());
        if (Updater.enabled()) {
            TextView update = pillBtn(act, "Check for Updates", false, 0);
            update.setOnClickListener(v -> Updater.check(act, true));
            LinearLayout.LayoutParams uLp = matchWrap();
            uLp.bottomMargin = dp(act, 8);
            box.addView(update, uLp);
        }
        TextView compile = pillBtn(act, "Pre-compile Shaders", false, 0);
        compile.setOnClickListener(v -> host.onRequestPrecompile());
        box.addView(compile, matchWrap());

        addToggle(act, box, "FP16 Pixel Shaders",
            "Computes pixel color/lighting in 16-bit half-precision for higher FPS on Mali/Adreno (UV, depth & math stay FP32). Triggers 1x shader re-compile.",
            s.dxvkFp16(), v -> {
                s.setDxvkFp16(v); refresh.run();
            });

        new Fold(act, box, "dxvk", "Advanced DXVK Settings", "Auto-Tuned", SUB, adv -> buildDxvk(act, adv, s, refresh));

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
            Toast.makeText(act, Lang.t("DXVK, GPL & Mesa shader caches cleared."), Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        TextView clrLsfg = pillBtn(act, "Clear LSFG Cache", false, WARN);
        clrLsfg.setOnClickListener(v -> {
            File d = s.lsfgCacheDir();
            AppSettings.deleteRecursively(d);
            d.mkdirs();
            Toast.makeText(act, Lang.t("LSFG SPIR-V cache cleared."), Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        cRow.addView(clrDxvk, weight1(0));
        cRow.addView(clrLsfg, weight1(dp(act, 8)));
        box.addView(cRow, cLp);

        TextView build = text(act,
            Lang.f("Build: %s\nPackage: %s\nWorkspace: %s", BetaGate.buildTag(), BuildConfig.APPLICATION_ID, s.gameDir()),
            11.5f, SUB, false);
        build.setPadding(0, dp(act, 12), 0, dp(act, 10));
        box.addView(build, matchWrap());
        TextView reset = pillBtn(act, "Reset Settings", false, ERR);
        reset.setTextColor(ERR);
        reset.setOnClickListener(v -> {
            s.resetAll();
            DeviceProfile prof = DeviceProfile.detect(act);
            prof.applyOptimal(act, s, true);
            Toast.makeText(act, Lang.f("Reset & Auto-Optimized for %s", prof.profileTitle), Toast.LENGTH_SHORT).show();
            refresh.run();
        });
        box.addView(reset, matchWrap());
    }

    private static void buildDxvk(Activity act, LinearLayout box, AppSettings s, Runnable refresh) {
        addToggle(act, box, "Vulkan GPL Fast-Link",
            "Links shaders with VK_EXT_graphics_pipeline_library where the stock driver supports it. Turnip and all other drivers use the built-in shader cache, whatever is chosen here.",
            s.dxvkGpl(), v -> {
                s.setDxvkGpl(v); refresh.run();
            });
        addToggle(act, box, "DXVK Async Pipelines",
            "Compiles new transparent VFX/particle shaders in the background without freezing frames, while keeping characters & world synchronous (zero blink-out).",
            s.dxvkAsync(), v -> {
                s.setDxvkAsync(v); refresh.run();
            });
        addToggle(act, box, "DXVK TBDR RenderPass Opt",
            "Uses VK_KHR_load_store_op_none to save mobile tile-memory bandwidth for higher FPS and lower heat.",
            s.dxvkTbdrOpt(), v -> {
                s.setDxvkTbdrOpt(v); refresh.run();
            });
        addToggle(act, box, "Lenient Clear",
            "Faster screen/depth buffer clears on mobile TBDR GPUs. Keep ON unless visual clear artifacts appear.",
            s.dxvkLenientClear(), v -> {
                s.setDxvkLenientClear(v); refresh.run();
            });
        addToggle(act, box, "VSync",
            "presentInterval=1. Locks frame output to display refresh to stop tearing, but may add input latency or limit FPS. Off is more responsive.",
            s.dxvkVsync(), v -> {
                s.setDxvkVsync(v); refresh.run();
            });
        addToggle(act, box, "Strict D3D9 Float Emulation",
            "Emulates strict PC DirectX 9 NaN/float rules. Slower on Adreno/Turnip; only enable if shaders glitch (Mali auto-enables it).",
            s.dxvkFloatEmu(), v -> {
                s.setDxvkFloatEmu(v); refresh.run();
            });

        sectionLabel(act, box, "Max Frame Latency",
            "How many frames CPU can queue ahead of GPU. 1-2 = lower latency, 3 = best FPS stability on mobile (default).");
        addChipRow(act, box, new String[] { "1", "2", "3", "4" },
            Math.max(0, Math.min(3, s.dxvkMaxLatency() - 1)), idx -> {
                s.setDxvkMaxLatency(idx + 1);
                refresh.run();
            });

        sectionLabel(act, box, "Shader Compiler Threads",
            "CPU threads compiling shaders. Higher is faster; on 4 GB RAM devices, 2 threads reduces peak RAM.");
        int curThreads = s.dxvkCompilerThreads();
        int thIdx = curThreads <= 1 ? 0 : (curThreads == 2 ? 1 : (curThreads == 3 ? 2 : 3));
        addChipRow(act, box, new String[] { "1", "2", "3", "4" }, thIdx, idx -> {
            s.setDxvkCompilerThreads(idx + 1);
            refresh.run();
        });

        sectionLabel(act, box, "Async Pipeline Mode",
            "For A/B tests. Auto = per-driver default (Safe). Off = every new pipeline compiles on the spot (stutter, no pop-in). "
            + "Safe = background compile for VFX/shadows only. Aggressive = also characters/world (may blink or smear).");
        addChipRow(act, box, new String[] { "Auto", "Off", "Safe", "Aggressive" },
            s.dxvkAsyncModeOverride() + 1, idx -> {
                s.setDxvkAsyncModeOverride(idx - 1);
                refresh.run();
            });

        sectionLabel(act, box, "Gameplay Shader Workers",
            "For A/B tests. Background threads that pre-build cached pipelines during play. Auto = 0 (1 on Stock Adreno, 0 on <= 4.5 GB RAM). "
            + "More workers can cut zone-load hitches but cost FPS on 2-big-core phones.");
        addChipRow(act, box, new String[] { "Auto", "0", "1", "2" },
            Math.min(3, s.scWarmWorkersOverride() + 1), idx -> {
                s.setScWarmWorkersOverride(idx - 1);
                refresh.run();
            });

        sectionLabel(act, box, "Buffer Lock Policy",
            "For A/B tests. How vertex/index buffer updates reach the GPU. Auto = per-driver default (Direct on Helio G99/Mali-G57, "
            + "Adreno and PowerVR; Hybrid on Dimensity Mali-G6xx/G7xx). Direct = Beta 14. Split = Beta 15-17 (slow battle HUD). "
            + "Hybrid = Direct plus whole-buffer refresh for small partial updates.");
        addChipRow(act, box, new String[] { "Auto", "Direct", "Split", "Hybrid" },
            s.bufferLockPolicyOverride() + 1, idx -> {
                s.setBufferLockPolicyOverride(idx - 1);
                refresh.run();
            });

        sectionLabel(act, box, "HUD Buffer Upload",
            "For A/B tests. FF13 redraws HUD, text and menus piece by piece. Range = send only the new piece. "
            + "Full = send the whole 350 KB buffer for every piece (Beta 26). Auto = per-driver default. Use Full if HUD or text looks broken.");
        addChipRow(act, box, new String[] { "Auto", "Full", "Range" },
            s.uiRangeUploadOverride() + 1, idx -> {
                s.setUiRangeUploadOverride(idx - 1);
                refresh.run();
            });

        sectionLabel(act, box, "Render Thread Big-Core Pin",
            "For A/B tests. Keeps DXVK's render thread on the big CPU cores (only on chips with 3+ big cores). "
            + "Auto = on for Dimensity Mali-G6xx/G7xx, off elsewhere (Beta 14 behaviour).");
        addChipRow(act, box, new String[] { "Auto", "Off", "On" },
            s.csBigCorePinOverride() + 1, idx -> {
                s.setCsBigCorePinOverride(idx - 1);
                refresh.run();
            });
    }
}
