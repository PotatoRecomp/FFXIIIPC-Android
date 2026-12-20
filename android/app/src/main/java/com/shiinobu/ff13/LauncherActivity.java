package com.shiinobu.ff13;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.provider.Settings;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.EditText;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;
import java.io.BufferedInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * DOAX3S-style Portrait Launcher for Final Fantasy XIII Static Recompilation.
 *
 * Layout: full-width hero banner fading into dark BG, centered version subtitle, scrollable
 * Game Data (CLEAN SHA-256 verification + workspace picker) and direct settings cards
 * (Graphics, Effects, Performance, GPU/DXVK, LSFG), Share Log / Reset buttons, and a sticky
 * bottom Play bar. Launches landscape FF13Activity (:game).
 */
public class LauncherActivity extends Activity {
    public static final String EXTRA_RESTART  = "ff13_restart_game";
    public static final String EXTRA_OLD_PID  = "ff13_old_game_pid";

    private static final int REQ_STORAGE     = 1001;
    private static final int REQ_PICK_DRIVER = 1002;
    private static final int REQ_PICK_LSFG   = 1003;
    private static final int REQ_PICK_FOLDER = 1004;

    // DOAX3S card aesthetics tuned to FF XIII Cocoon dark-blue palette
    private static final int BG       = 0xFF0F1219;
    private static final int CARD     = 0xFF1A1F2B;
    private static final int CARD_ALT = 0xFF141824;
    private static final int LINE     = 0xFF2B3448;
    private static final int ACCENT   = 0xFF38A4FF;
    private static final int TEXT     = 0xFFF2F4F8;
    private static final int SUB      = 0xFF9AA6BC;
    private static final int OK       = 0xFF5AD882;
    private static final int WARN     = 0xFFFFC15A;
    private static final int ERR      = 0xFFFF6B78;

    private static final String[] AUTO_DETECT_CANDIDATES = new String[] {
        AppSettings.DEFAULT_GAME_DIR,
        "/sdcard/FF13-Recomp-Beta",
        "/sdcard/FF13-Recomp",
        "/sdcard/ff13",
        "/sdcard/FF13",
        "/sdcard/Games/FF13-Recomp",
        "/sdcard/Games/FF13",
        "/sdcard/Download/FF13-Recomp",
        "/sdcard/Download/ff13",
    };

    private AppSettings settings;
    private EditText pathInput;
    private TextView cleanBadgeView;
    private TextView statusView;
    private TextView gplStatView;
    private TextView playBtn;
    private LinearLayout betaBannerCard;
    private TextView betaBannerBody;
    private LinearLayout driverGuardCard;
    private TextView driverGuardBody;
    private LinearLayout permCard;
    private ScrollView mainScroll;
    private LinearLayout pageList;

    private final ExecutorService verifyExec = Executors.newSingleThreadExecutor();
    private volatile int verifySeq = 0;
    private volatile boolean betaLocked = false;
    private volatile String betaLockReason = null;
    private volatile boolean privateTrackOpen = false;
    private volatile boolean lastVerifyCanLaunch = false;
    private volatile String lastVerifySummary = "";
    private volatile int lastVerifyBadgeColor = SUB;
    private volatile String lastVerifyDetails = "";
    private String driverGuardMsg = null;

    // In-memory SHA-256 cache keyed by (path, length, mtime)
    private String cachedExeKey = "";
    private String cachedExeSha = "";
    private String cachedBinkKey = "";
    private String cachedBinkSha = "";
    private String lastLoggedVerifyKey = "";

    private static final class VerifyResult {
        String rootDir;
        boolean permGranted;
        boolean exeExists;
        boolean exeClean;
        boolean exeIsSteamStub;
        String exeShaShort = "";
        boolean binkExists;
        boolean binkClean;
        boolean sysOk;
        String missingSys = "";
        int zoneCount;
        int moviePackCount;
        boolean canLaunch;
        String badgeText;
        int badgeColor;
        String details;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        FF13Log.installCrashHandler(this, "LAUNCHER");
        settings = new AppSettings(this);

        if (Build.VERSION.SDK_INT >= 21) {
            getWindow().setStatusBarColor(BG);
            getWindow().setNavigationBarColor(BG);
        }

        if (getIntent().getBooleanExtra(EXTRA_RESTART, false)) {
            handleRestartHandoff();
            return;
        }

        if (hasStoragePermission()) {
            settings.ensureWorkspaceDirs(this);
        }
        File logDir = FF13Log.resolveLogDir(this, settings);
        FF13Log.mergePendingNativeSession(logDir);
        FF13Log.recordProcessExitReasons(this, settings);
        FF13Log.prependBlock(logDir, "LAUNCHER START", FF13Log.deviceBanner(this, settings));

        driverGuardMsg = GpuDrivers.checkLastStart(this, settings);
        if (driverGuardMsg != null) {
            FF13Log.logEvent(this, settings, "DRIVER GUARD", driverGuardMsg);
        }

        buildPage();
        checkBetaGate();
        refreshVerify();
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (getIntent().getBooleanExtra(EXTRA_RESTART, false)) return;
        if (hasStoragePermission()) {
            settings.ensureWorkspaceDirs(this);
        }
        FF13Log.mergePendingNativeSession(FF13Log.resolveLogDir(this, settings));
        FF13Log.recordProcessExitReasons(this, settings);
        if (permCard != null) {
            permCard.setVisibility(hasStoragePermission() ? View.GONE : View.VISIBLE);
        }
        if (gplStatView != null) {
            gplStatView.setText("Shader Cache: " + settings.gplPrecompileStatusLabel(this));
        }
        refreshVerify();
    }

    @Override
    protected void onDestroy() {
        verifyExec.shutdownNow();
        super.onDestroy();
    }

    /** Build or refresh the DOAX3S-style scrollable portrait launcher in-place without resetting scroll position. */
    private void buildPage() {
        final int savedY = (mainScroll != null) ? mainScroll.getScrollY() : 0;
        final boolean firstBuild = (mainScroll == null);

        if (firstBuild) {
            LinearLayout root = new LinearLayout(this);
            root.setOrientation(LinearLayout.VERTICAL);
            root.setBackgroundColor(BG);

            mainScroll = new ScrollView(this);
            mainScroll.setBackgroundColor(BG);
            LinearLayout page = new LinearLayout(this);
            page.setOrientation(LinearLayout.VERTICAL);
            // Prevent top EditText (pathInput) from stealing focus and snapping ScrollView back to top
            page.setDescendantFocusability(ViewGroup.FOCUS_BEFORE_DESCENDANTS);
            page.setFocusableInTouchMode(true);
            mainScroll.addView(page);

            // 1. Full-width Hero Banner (fades seamlessly into BG at bottom)
            int bannerRes = getResources().getIdentifier("ff13_banner", "drawable", getPackageName());
            if (bannerRes != 0) {
                ImageView header = new ImageView(this);
                header.setImageResource(bannerRes);
                header.setAdjustViewBounds(true);
                header.setScaleType(ImageView.ScaleType.FIT_CENTER);
                header.setContentDescription("Final Fantasy XIII");
                page.addView(header, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            }

            pageList = new LinearLayout(this);
            pageList.setOrientation(LinearLayout.VERTICAL);
            pageList.setPadding(dp(16), dp(4), dp(16), dp(28));
            page.addView(pageList);
            root.addView(mainScroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));

            // 13. Sticky Bottom Bar: Play
            LinearLayout bottomBar = new LinearLayout(this);
            bottomBar.setOrientation(LinearLayout.VERTICAL);
            bottomBar.setPadding(dp(16), dp(10), dp(16), dp(16));
            bottomBar.setBackgroundColor(BG);

            View sep = new View(this);
            sep.setBackgroundColor(LINE);
            LinearLayout.LayoutParams sepLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 1);
            sepLp.bottomMargin = dp(10);
            bottomBar.addView(sep, sepLp);

            playBtn = pillButton("Play", true);
            playBtn.setTextSize(16f);
            playBtn.setPadding(dp(18), dp(13), dp(18), dp(13));
            playBtn.setGravity(Gravity.CENTER);
            playBtn.setOnClickListener(v -> {
                if (lastVerifyCanLaunch && !betaLocked) {
                    launchGame();
                } else if (betaLocked) {
                    Toast.makeText(this, betaLockReason != null ? betaLockReason : "Beta is locked.", Toast.LENGTH_LONG).show();
                } else if (!hasStoragePermission()) {
                    Toast.makeText(this, "Grant Storage Permission first.", Toast.LENGTH_SHORT).show();
                    requestStoragePermission();
                } else {
                    Toast.makeText(this, "Place CLEAN Steam White_Data/ in your workspace folder first.", Toast.LENGTH_LONG).show();
                }
            });
            bottomBar.addView(playBtn, matchWrap());
            root.addView(bottomBar, matchWrap());

            setContentView(root);
        } else {
            pageList.removeAllViews();
        }

        // 2. Centered subtitle
        TextView subtitle = text("Final Fantasy XIII  \u00B7  Android  \u00B7  " + BetaGate.buildTag(), 12.5f, SUB, false);
        subtitle.setGravity(Gravity.CENTER_HORIZONTAL);
        subtitle.setPadding(0, dp(2), 0, dp(6));
        pageList.addView(subtitle, matchWrap());

        // 3. Conditional BetaGate Lock Card
        betaBannerCard = makeCard(pageList, "Beta Channel Locked", null);
        betaBannerCard.setBackground(roundBox(0xFF2B1820, 16, ERR));
        betaBannerBody = text("", 13f, 0xFFFFD0D4, false);
        betaBannerCard.addView(betaBannerBody);
        betaBannerCard.setVisibility(betaLocked ? View.VISIBLE : View.GONE);
        if (betaLockReason != null) betaBannerBody.setText(betaLockReason);

        // 4. Conditional Driver Safety Guard Card
        driverGuardCard = makeCard(pageList, "Driver Safety Guard", null);
        driverGuardCard.setBackground(roundBox(0xFF2B2218, 16, WARN));
        driverGuardBody = text(driverGuardMsg != null ? driverGuardMsg : "", 13f, WARN, false);
        driverGuardCard.addView(driverGuardBody);
        driverGuardCard.setVisibility(driverGuardMsg != null ? View.VISIBLE : View.GONE);

        // 5. Conditional Storage Access Card
        permCard = makeCard(pageList, "Storage Permission Required",
            "Grant All Files Access so FF13 can read White_Data/ and keep Saves/, Cache/, Config/, Logs/ff13.log, Mods/, and Texture/ inside " + AppSettings.DEFAULT_GAME_DIR + ".");
        permCard.setBackground(roundBox(0xFF2B1A20, 16, WARN));
        TextView permBtn = pillButton("Grant All Files Access", true);
        permBtn.setOnClickListener(v -> requestStoragePermission());
        LinearLayout.LayoutParams pbLp = wrap();
        pbLp.topMargin = dp(10);
        permCard.addView(permBtn, pbLp);
        permCard.setVisibility(hasStoragePermission() ? View.GONE : View.VISIBLE);

        // 6. Card: Game Data & CLEAN Build Verification
        buildGameDataCard(pageList);

        // 7. Card: Graphics & Resolution
        buildGraphicsCard(pageList);

        // 8. Card: Effects & Raw Performance
        buildEffectsCard(pageList);

        // 9. Card: Performance & Audio
        buildPerfAudioCard(pageList);

        // 10. Card: GPU Driver & DXVK
        buildGpuDxvkCard(pageList);

        // 11. Card: Frame Generation (LSFG 3.1)
        buildLsfgCard(pageList);

        // 12. Centered footer utility buttons (DOAX3S style)
        LinearLayout utilRow = new LinearLayout(this);
        utilRow.setOrientation(LinearLayout.HORIZONTAL);
        utilRow.setGravity(Gravity.CENTER_HORIZONTAL);
        LinearLayout.LayoutParams urLp = matchWrap();
        urLp.topMargin = dp(18);

        TextView logBtn = pillButton("View / Share Log", false);
        logBtn.setOnClickListener(v -> openLogViewer());
        utilRow.addView(logBtn, wrap());

        TextView resetBtn = pillButton("Reset Settings", false);
        resetBtn.setOnClickListener(v -> {
            settings.resetAll();
            Toast.makeText(this, "All settings reset to defaults.", Toast.LENGTH_SHORT).show();
            buildPage();
            refreshVerify();
        });
        LinearLayout.LayoutParams rLp = wrap();
        rLp.leftMargin = dp(10);
        utilRow.addView(resetBtn, rLp);
        pageList.addView(utilRow, urLp);

        TextView pkgNote = text(BuildConfig.APPLICATION_ID + "  \u00B7  Logs/ff13.log (newest first)", 11f, 0xFF6B778F, false);
        pkgNote.setGravity(Gravity.CENTER_HORIZONTAL);
        pkgNote.setPadding(0, dp(12), 0, 0);
        pageList.addView(pkgNote, matchWrap());

        updatePlayButtonState();
        if (!firstBuild && savedY > 0 && mainScroll != null) {
            mainScroll.getViewTreeObserver().addOnPreDrawListener(
                new android.view.ViewTreeObserver.OnPreDrawListener() {
                    @Override
                    public boolean onPreDraw() {
                        if (mainScroll != null) {
                            mainScroll.getViewTreeObserver().removeOnPreDrawListener(this);
                            mainScroll.scrollTo(0, savedY);
                        }
                        return true;
                    }
                });
            mainScroll.post(() -> {
                if (mainScroll != null) mainScroll.scrollTo(0, savedY);
            });
        }
    }

    private void buildGameDataCard(LinearLayout parent) {
        LinearLayout card = makeCard(parent, "Game Data (CLEAN Steam)",
            "Workspace: " + AppSettings.DEFAULT_GAME_DIR + "  (White_Data/, Saves/, Cache/, Config/, Logs/, Mods/, Texture/)");

        String initBadge = (lastVerifySummary != null && !lastVerifySummary.isEmpty())
            ? lastVerifySummary : "\u25CB  Checking CLEAN build...";
        cleanBadgeView = text(initBadge, 13.5f,
            (lastVerifySummary != null && !lastVerifySummary.isEmpty()) ? lastVerifyBadgeColor : SUB, true);
        cleanBadgeView.setPadding(0, dp(6), 0, dp(4));
        card.addView(cleanBadgeView);

        statusView = text(lastVerifyDetails != null ? lastVerifyDetails : "", 12f, SUB, false);
        statusView.setTypeface(Typeface.MONOSPACE);
        statusView.setPadding(0, dp(2), 0, dp(10));
        card.addView(statusView);

        pathInput = new EditText(this);
        pathInput.setText(settings.gameDir());
        pathInput.setTextColor(TEXT);
        pathInput.setTextSize(13f);
        pathInput.setBackground(roundBox(CARD_ALT, 10, LINE));
        pathInput.setPadding(dp(11), dp(9), dp(11), dp(9));
        pathInput.setSingleLine(true);
        card.addView(pathInput, matchWrap());

        LinearLayout btnRow = new LinearLayout(this);
        btnRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams brLp = matchWrap();
        brLp.topMargin = dp(10);

        TextView browse = pillButton("Browse", false);
        browse.setOnClickListener(v -> openFolderPicker());
        btnRow.addView(browse, weight1(0));

        TextView auto = pillButton("Auto-Detect", false);
        auto.setOnClickListener(v -> autoDetectGameDir());
        btnRow.addView(auto, weight1(dp(8)));

        TextView reverify = pillButton("Re-Verify", false);
        reverify.setOnClickListener(v -> {
            cachedExeKey = "";
            cachedBinkKey = "";
            refreshVerify();
        });
        btnRow.addView(reverify, weight1(dp(8)));
        card.addView(btnRow, brLp);
    }

    private void buildGraphicsCard(LinearLayout parent) {
        LinearLayout card = makeCard(parent, "Graphics & Display",
            "Resolution, MSAA, and shadow map size apply on launch. Lowering resolution or disabling MSAA gives huge TBDR gains.");

        sectionLabel(card, "Internal Resolution");
        String[] resShort = new String[] { "240p", "360p", "480p", "540p", "576p FSR Q", "720p", "1080p" };
        addChipGrid(card, resShort, settings.resPresetIndex(), 3, idx -> {
            settings.setResolution(AppSettings.RES_PRESETS[idx][0], AppSettings.RES_PRESETS[idx][1]);
            buildPage();
        });

        sectionLabel(card, "3D MSAA (FF13 default is 4x)");
        addChipRow(card, new String[] { "Off (0x)", "2x MSAA", "4x MSAA" }, settings.msaaIndex(), idx -> {
            settings.setMsaaSamples(AppSettings.MSAA_VALUES[idx]);
            buildPage();
        });

        sectionLabel(card, "Shadow Map Size");
        addChipRow(card, new String[] { "256", "512", "1024" }, settings.shadowResIndex(), idx -> {
            settings.setShadowRes(AppSettings.SHADOW_RES_VALUES[idx]);
            buildPage();
        });

        sectionLabel(card, "Aspect Ratio");
        addChipRow(card, new String[] { "16:9 Fit", "Fill / Stretch" }, settings.aspectMode(), idx -> {
            settings.setAspectMode(idx);
            buildPage();
        });

        sectionLabel(card, "AMD FSR 1.0 Upscaling");
        addChipRow(card, new String[] { "Off", "RCAS", "EASU+RCAS" }, settings.fsrMode(), idx -> {
            settings.setFsrMode(idx);
            buildPage();
        });
    }

    private void buildEffectsCard(LinearLayout parent) {
        LinearLayout card = makeCard(parent, "Effects & Raw Performance",
            "Live reversible engine-level effect toggles (also editable in-game via \u2699).");

        sectionLabel(card, "1-Click Preset");
        LinearLayout presetRow = new LinearLayout(this);
        presetRow.setOrientation(LinearLayout.HORIZONTAL);
        TextView pDef = pillButton("Default", false);
        pDef.setTextSize(12.5f); pDef.setSingleLine(true); pDef.setPadding(dp(8), dp(10), dp(8), dp(10));
        pDef.setOnClickListener(v -> { settings.applyGfxPreset(0); buildPage(); });
        TextView pPerf = pillButton("Performance", false);
        pPerf.setTextSize(12.5f); pPerf.setSingleLine(true); pPerf.setPadding(dp(8), dp(10), dp(8), dp(10));
        pPerf.setOnClickListener(v -> { settings.applyGfxPreset(1); buildPage(); });
        TextView pUltra = pillButton("Ultra Raw", false);
        pUltra.setTextSize(12.5f); pUltra.setSingleLine(true); pUltra.setPadding(dp(8), dp(10), dp(8), dp(10));
        pUltra.setOnClickListener(v -> { settings.applyGfxPreset(2); buildPage(); });
        presetRow.addView(pDef, weight1(0));
        presetRow.addView(pPerf, weight1(dp(6)));
        presetRow.addView(pUltra, weight1(dp(6)));
        card.addView(presetRow, matchWrap());

        addSwitchRow(card, "PostFX Master (Glare / DOF / Blur)", null, settings.gfxPostFx(), v -> settings.setGfxPostFx(v));
        sectionLabel(card, "Shadows (Half-Rate cuts shadow GPU cost 50%)");
        int[] shModes = new int[] { 1, 2, 0 };
        int shIdx = settings.gfxShadowsMode() == 1 ? 0 : (settings.gfxShadowsMode() == 2 ? 1 : 2);
        addChipRow(card, new String[] { "Full", "Half-Rate", "Off" }, shIdx, idx -> {
            settings.setGfxShadowsMode(shModes[idx]);
            buildPage();
        });
        addSwitchRow(card, "Bloom / Glare", null, settings.gfxBloom(), v -> settings.setGfxBloom(v));
        addSwitchRow(card, "Depth of Field (DOF)", null, settings.gfxDof(), v -> settings.setGfxDof(v));
        addSwitchRow(card, "Blur & Radial Blur", null, settings.gfxBlur(), v -> settings.setGfxBlur(v));
        addSwitchRow(card, "Volumetric Light", null, settings.gfxVolLight(), v -> settings.setGfxVolLight(v));
        addSwitchRow(card, "VFX Particles", null, settings.gfxParticles(), v -> settings.setGfxParticles(v));
        addSwitchRow(card, "Distance Fog", null, settings.gfxFog(), v -> settings.setGfxFog(v));

        sectionLabel(card, "Dynamic Lighting");
        addChipRow(card, new String[] { "Full", "No Point", "Simple" }, settings.gfxLightingMode(), idx -> {
            settings.setGfxLightingMode(idx);
            buildPage();
        });

        sectionLabel(card, "Texture Filtering");
        addChipRow(card, new String[] { "Default", "Bilinear", "Fastest" }, settings.gfxTexFilter(), idx -> {
            settings.setGfxTexFilter(idx);
            buildPage();
        });

        sectionLabel(card, "Texture Detail (Mipmap LOD Bias)");
        addChipRow(card, new String[] { "0 (Sharp)", "+1", "+2 (Max Save)" }, settings.gfxMipLodBias(), idx -> {
            settings.setGfxMipLodBias(idx);
            buildPage();
        });

        sectionLabel(card, "Draw Distance (Safe Prop/Object Culling)");
        addChipRow(card, new String[] { "Full", "High", "Med", "Low", "ULow" }, settings.gfxDrawDistance(), idx -> {
            settings.setGfxDrawDistance(idx);
            buildPage();
        });
    }

    private void buildPerfAudioCard(LinearLayout parent) {
        LinearLayout card = makeCard(parent, "Performance, Pacing & Audio", null);

        addSwitchRow(card, "Unlock Engine Frame Pacer",
            "Breaks Crystal Tools 30/20/15 FPS quantization trap (+54-60% FPS on mid-range SoCs).",
            settings.unlockFramePacer(), v -> settings.setUnlockFramePacer(v));

        sectionLabel(card, "FPS Cap");
        addChipRow(card, new String[] { "Unlimited", "30", "40", "60" }, settings.fpsCapIndex(), idx -> {
            settings.setFpsCap(AppSettings.FPS_CAPS[idx]);
            buildPage();
        });

        sectionLabel(card, "Performance Overlay");
        addChipRow(card, new String[] { "Off", "Minimal", "Compact", "Full+Graph" }, settings.hudMode(), idx -> {
            settings.setHudMode(idx);
            buildPage();
        });
        addSwitchRow(card, "Thermal Backoff Control", "Adaptive worker backoff when device heats up.",
            settings.thermalControl(), v -> settings.setThermalControl(v));

        sectionLabel(card, "Audio CPU Mode");
        addChipRow(card, new String[] { "Normal", "Low-CPU", "Silent" }, settings.audioPerfMode(), idx -> {
            settings.setAudioPerfMode(idx);
            buildPage();
        });
    }

    private void buildGpuDxvkCard(LinearLayout parent) {
        LinearLayout card = makeCard(parent, "GPU Driver & DXVK", null);

        GpuDrivers.Driver active = GpuDrivers.find(this, settings.gpuDriverId());
        String drvLabel = active != null ? ("\u25CF  " + active.label()) : "\u25CB  System Stock Vulkan";
        TextView drvTxt = text(drvLabel, 13.5f, active != null ? OK : TEXT, true);
        drvTxt.setPadding(0, dp(4), 0, dp(8));
        card.addView(drvTxt);

        LinearLayout drvBtns = new LinearLayout(this);
        drvBtns.setOrientation(LinearLayout.HORIZONTAL);
        TextView pickDrv = pillButton("Import Turnip .zip", false);
        pickDrv.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            startActivityForResult(i, REQ_PICK_DRIVER);
        });
        drvBtns.addView(pickDrv, weight1(0));

        TextView switchDrv = pillButton("Switch Driver", false);
        switchDrv.setOnClickListener(v -> openDriverChooser());
        drvBtns.addView(switchDrv, weight1(dp(8)));
        card.addView(drvBtns, matchWrap());

        addSwitchRow(card, "Vulkan GPL Fast-Link (Auto Hybrid Fallback)",
            "Uses VK_EXT_graphics_pipeline_library on Vulkan 1.3 / custom Turnip drivers; falls back to Hybrid Cache on Stock 1.1/1.2.",
            settings.dxvkGpl(), v -> { settings.setDxvkGpl(v); buildPage(); });

        gplStatView = text("Shader Cache: " + settings.gplPrecompileStatusLabel(this), 11.5f, SUB, false);
        gplStatView.setPadding(0, dp(4), 0, dp(6));
        card.addView(gplStatView);

        TextView preFull = pillButton("Pre-compile Shaders (Full)", false);
        preFull.setOnClickListener(v -> launchPrecompile(false));
        card.addView(preFull, matchWrap());

        addSwitchRow(card, "DXVK Async Pipelines (Flicker-Free)",
            "Compiles blended VFX pipelines off-thread while keeping 3D characters/world synchronous.",
            settings.dxvkAsync(), v -> settings.setDxvkAsync(v));
        addSwitchRow(card, "DXVK TBDR RenderPass Opt",
            "Uses VK_KHR_load_store_op_none on tile-based mobile GPUs.",
            settings.dxvkTbdrOpt(), v -> settings.setDxvkTbdrOpt(v));
        addSwitchRow(card, "FP16 Pixel Shaders (Experimental Mali Boost)",
            "Relaxes pixel color/lighting math to FP16 (UV/depth stay FP32). Triggers 1x shader re-compile.",
            settings.dxvkFp16(), v -> { settings.setDxvkFp16(v); buildPage(); });
        addSwitchRow(card, "VSync (presentInterval=1)", null, settings.dxvkVsync(), v -> settings.setDxvkVsync(v));

        LinearLayout cacheRow = new LinearLayout(this);
        cacheRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams crLp = matchWrap();
        crLp.topMargin = dp(8);
        TextView clrDxvk = pillButton("Clear DXVK Cache", false);
        clrDxvk.setOnClickListener(v -> {
            File d = settings.dxvkCacheDir();
            AppSettings.deleteRecursively(d);
            d.mkdirs();
            if (getCacheDir() != null) {
                AppSettings.deleteRecursively(new File(getCacheDir(), "mesa_shader_cache"));
                AppSettings.deleteRecursively(new File(getCacheDir(), "xdg_cache"));
            }
            buildPage();
            Toast.makeText(this, "DXVK, GPL & Mesa shader caches cleared.", Toast.LENGTH_SHORT).show();
        });
        TextView clrLsfg = pillButton("Clear LSFG Cache", false);
        clrLsfg.setOnClickListener(v -> {
            File d = settings.lsfgCacheDir();
            AppSettings.deleteRecursively(d);
            d.mkdirs();
            Toast.makeText(this, "LSFG SPIR-V cache cleared.", Toast.LENGTH_SHORT).show();
        });
        cacheRow.addView(clrDxvk, weight1(0));
        cacheRow.addView(clrLsfg, weight1(dp(8)));
        card.addView(cacheRow, crLp);
    }

    private void buildLsfgCard(LinearLayout parent) {
        LinearLayout card = makeCard(parent, "Frame Generation (Lossless)",
            "Requires Lossless.dll from your own copy of Lossless Scaling.");

        String dll = settings.resolveLsfgDll(this);
        boolean hasDll = !dll.isEmpty();
        TextView dllTxt = text(hasDll ? "\u25CF  Lossless.dll ready" : "\u25CB  Lossless.dll missing",
            13f, hasDll ? OK : WARN, true);
        dllTxt.setPadding(0, dp(4), 0, dp(8));
        card.addView(dllTxt);

        TextView pickDll = pillButton(hasDll ? "Change Lossless.dll" : "Pick Lossless.dll", false);
        pickDll.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            startActivityForResult(i, REQ_PICK_LSFG);
        });
        card.addView(pickDll, wrap());

        // Multiplier row: disabled & dimmed when Lossless.dll is missing
        LinearLayout multWrap = new LinearLayout(this);
        multWrap.setOrientation(LinearLayout.VERTICAL);
        sectionLabel(multWrap, "Multiplier");
        int multIdx = hasDll ? Math.max(0, Math.min(3, settings.lsfgMultiplier() - 1)) : 0;
        addChipRow(multWrap, new String[] { "Off", "2x", "3x", "4x" }, multIdx, idx -> {
            if (!hasDll) return;
            settings.setLsfgMultiplier(idx + 1);
            buildPage();
        });
        setSectionEnabled(multWrap, hasDll);
        card.addView(multWrap, matchWrap());

        // Sub-options below Multiplier: disabled & dimmed when Lossless.dll is missing OR Multiplier is Off
        boolean lsfgActive = hasDll && settings.lsfgMultiplier() > 1;
        LinearLayout subWrap = new LinearLayout(this);
        subWrap.setOrientation(LinearLayout.VERTICAL);
        sectionLabel(subWrap, "Flow Scale (25-35% recommended for mobile GPU)");
        int[] flowVals = new int[] { 25, 35, 50, 75, 100 };
        int curFlow = settings.lsfgFlowScale();
        int flowIdx = curFlow <= 30 ? 0 : (curFlow <= 42 ? 1 : (curFlow <= 62 ? 2 : (curFlow <= 85 ? 3 : 4)));
        addChipRow(subWrap, new String[] { "25%", "35%", "50%", "75%", "100%" }, flowIdx, idx -> {
            if (!lsfgActive) return;
            settings.setLsfgFlowScale(flowVals[idx]);
            buildPage();
        });
        sectionLabel(subWrap, "LSFG Compute Resolution (keeps native frames crisp)");
        int[] maxHVals = new int[] { 432, 480, 540, 0 };
        int curMaxH = settings.lsfgMaxHeight();
        int maxHIdx = (curMaxH == 0) ? 3 : (curMaxH <= 448 ? 0 : (curMaxH <= 500 ? 1 : 2));
        addChipRow(subWrap, new String[] { "432p", "480p", "540p", "Native" }, maxHIdx, idx -> {
            if (!lsfgActive) return;
            settings.setLsfgMaxHeight(maxHVals[idx]);
            buildPage();
        });
        addSwitchRow(subWrap, "Auto-Bypass during Bink2 FMV", null, settings.lsfgBypassFmv(), v -> {
            if (lsfgActive) settings.setLsfgBypassFmv(v);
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

    private void openDriverChooser() {
        List<GpuDrivers.Driver> installed = GpuDrivers.installed(this);
        List<String> labels = new ArrayList<>();
        String sysBadge = GpuDrivers.formatCapsBadge(GpuDrivers.systemCaps(this));
        labels.add(sysBadge.isEmpty() ? "System Stock Vulkan" : ("System Stock Vulkan\n" + sysBadge));
        for (GpuDrivers.Driver d : installed) {
            String badge = GpuDrivers.formatCapsBadge(GpuDrivers.caps(d));
            labels.add(badge.isEmpty() ? d.label() : (d.label() + "\n" + badge));
        }

        new AlertDialog.Builder(this)
            .setTitle("Select Vulkan GPU Driver")
            .setItems(labels.toArray(new String[0]), (dlg, which) -> {
                if (which == 0) {
                    settings.setGpuDriverId("");
                } else {
                    settings.setGpuDriverId(installed.get(which - 1).id);
                }
                buildPage();
            })
            .setNegativeButton("Cancel", null)
            .show();
    }

    private void checkBetaGate() {
        if (!BetaGate.isBeta()) return;
        String persisted = settings.betaEnded();
        if (persisted != null && !BetaGate.isPrivateTrack()) {
            applyBetaLock(persisted);
            return;
        }
        if (BetaGate.isPrivateTrack() && !privateTrackOpen) {
            betaLocked = true;
            betaLockReason = "Checking closed test channel (" + BuildConfig.BETA_TRACK + ")...";
            if (betaBannerBody != null) betaBannerBody.setText(betaLockReason);
            if (betaBannerCard != null) betaBannerCard.setVisibility(View.VISIBLE);
            updatePlayButtonState();
        }
        new Thread(() -> {
            String reason = null;
            String netErr = null;
            try {
                reason = BetaGate.check();
            } catch (Exception e) {
                netErr = e.getMessage();
            }
            final String fReason = reason;
            final String fErr = netErr;
            runOnUiThread(() -> {
                if (isFinishing()) return;
                if (fReason != null) {
                    settings.setBetaEnded(fReason);
                    applyBetaLock(fReason);
                    FF13Log.logEvent(this, settings, "BETA GATE", "Locked: " + fReason);
                } else if (BetaGate.isPrivateTrack()) {
                    if (fErr != null) {
                        applyBetaLock("Closed test (" + BuildConfig.BETA_TRACK + ") requires internet: " + fErr);
                    } else {
                        privateTrackOpen = true;
                        betaLocked = false;
                        betaLockReason = null;
                        settings.clearBetaEnded();
                        if (betaBannerCard != null) betaBannerCard.setVisibility(View.GONE);
                        updatePlayButtonState();
                    }
                }
            });
        }, "ff13-betagate").start();
    }

    private void applyBetaLock(String reason) {
        betaLocked = true;
        betaLockReason = reason;
        if (betaBannerBody != null) betaBannerBody.setText(reason);
        if (betaBannerCard != null) betaBannerCard.setVisibility(View.VISIBLE);
        updatePlayButtonState();
    }

    private void updatePlayButtonState() {
        if (playBtn == null) return;
        boolean ready = lastVerifyCanLaunch && !betaLocked;
        playBtn.setAlpha(ready ? 1.0f : 0.38f);
    }

    private void openFolderPicker() {
        try {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            startActivityForResult(i, REQ_PICK_FOLDER);
        } catch (Exception e) {
            openBuiltInDirectoryChooser(new File(pathInput != null ? pathInput.getText().toString().trim() : settings.gameDir()));
        }
    }

    private void openBuiltInDirectoryChooser(File startDir) {
        File dir = (startDir != null && startDir.isDirectory()) ? startDir : Environment.getExternalStorageDirectory();
        if (dir == null || !dir.isDirectory()) dir = new File("/sdcard");
        final File current = dir;
        List<File> dirs = new ArrayList<>();
        File[] children = current.listFiles();
        if (children != null) {
            for (File c : children) {
                if (c.isDirectory() && !c.getName().startsWith(".")) dirs.add(c);
            }
        }
        Collections.sort(dirs, (a, b) -> a.getName().compareToIgnoreCase(b.getName()));

        List<String> labels = new ArrayList<>();
        if (current.getParentFile() != null) labels.add(".. (Parent folder)");
        for (File d : dirs) labels.add(d.getName() + "/");

        new AlertDialog.Builder(this)
            .setTitle(current.getAbsolutePath())
            .setItems(labels.toArray(new String[0]), (dlg, which) -> {
                if (current.getParentFile() != null) {
                    if (which == 0) openBuiltInDirectoryChooser(current.getParentFile());
                    else openBuiltInDirectoryChooser(dirs.get(which - 1));
                } else {
                    openBuiltInDirectoryChooser(dirs.get(which));
                }
            })
            .setPositiveButton("Use This Folder", (dlg, w) -> applySelectedDir(current.getAbsolutePath()))
            .setNegativeButton("Cancel", null)
            .show();
    }

    private void autoDetectGameDir() {
        for (String cand : AUTO_DETECT_CANDIDATES) {
            String norm = AppSettings.normalizeGameDir(cand);
            File wd = AppSettings.resolveWhiteDataDir(new File(norm));
            if (new File(wd, "prog/win/bin/ffxiiiimg.exe").isFile()) {
                applySelectedDir(norm);
                Toast.makeText(this, "Found FF13 workspace: " + norm, Toast.LENGTH_SHORT).show();
                return;
            }
        }
        Toast.makeText(this, "No White_Data/prog/win/bin/ffxiiiimg.exe found in common folders.", Toast.LENGTH_LONG).show();
    }

    private void applySelectedDir(String rawPath) {
        String norm = AppSettings.normalizeGameDir(rawPath);
        if (pathInput != null) pathInput.setText(norm);
        settings.setGameDir(norm);
        if (hasStoragePermission()) {
            settings.ensureWorkspaceDirs(this);
        }
        FF13Log.logEvent(this, settings, "WORKSPACE", "Selected game workspace: " + norm);
        refreshVerify();
    }

    private String resolveTreeUriToPath(Uri treeUri) {
        if (treeUri == null) return null;
        try {
            String docId = DocumentsContract.getTreeDocumentId(treeUri);
            if (docId == null || docId.isEmpty()) return null;
            int colon = docId.indexOf(':');
            String vol = colon >= 0 ? docId.substring(0, colon) : docId;
            String rel = colon >= 0 ? docId.substring(colon + 1) : "";
            if ("primary".equalsIgnoreCase(vol)) {
                String base = Environment.getExternalStorageDirectory().getAbsolutePath();
                return rel.isEmpty() ? base : (base + "/" + rel);
            }
            if ("home".equalsIgnoreCase(vol)) {
                String base = Environment.getExternalStorageDirectory().getAbsolutePath() + "/Documents";
                return rel.isEmpty() ? base : (base + "/" + rel);
            }
            File sd = new File("/storage/" + vol + (rel.isEmpty() ? "" : ("/" + rel)));
            if (sd.exists()) return sd.getAbsolutePath();
        } catch (Exception ignored) {}
        return null;
    }

    private void openLogViewer() {
        File logDir = FF13Log.resolveLogDir(this, settings);
        FF13Log.mergePendingNativeSession(logDir);
        final String logText = FF13Log.readHead(logDir, 32 * 1024);

        ScrollView sv = new ScrollView(this);
        sv.setBackgroundColor(BG);
        sv.setPadding(dp(12), dp(10), dp(12), dp(10));
        TextView tv = text(logText, 10.5f, 0xFFD0E2F8, false);
        tv.setTypeface(Typeface.MONOSPACE);
        tv.setTextIsSelectable(true);
        sv.addView(tv);

        new AlertDialog.Builder(this)
            .setTitle("Logs/ff13.log (Newest First)")
            .setView(sv)
            .setPositiveButton("Share Log (.zip)", (d, w) -> FF13Log.shareLogZip(this, settings))
            .setNeutralButton("Copy Log", (d, w) -> {
                ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
                if (cm != null) {
                    cm.setPrimaryClip(ClipData.newPlainText("ff13.log", logText));
                    Toast.makeText(this, "Copied newest log entries to clipboard.", Toast.LENGTH_SHORT).show();
                }
            })
            .setNegativeButton("Close", null)
            .show();
    }

    @Override
    protected void onActivityResult(int reqCode, int resCode, Intent data) {
        super.onActivityResult(reqCode, resCode, data);
        if (resCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        if (reqCode == REQ_PICK_FOLDER) {
            String resolved = resolveTreeUriToPath(uri);
            if (resolved != null && !resolved.isEmpty()) {
                applySelectedDir(resolved);
            } else {
                openBuiltInDirectoryChooser(new File(settings.gameDir()));
            }
        } else if (reqCode == REQ_PICK_DRIVER) {
            try (InputStream in = getContentResolver().openInputStream(uri)) {
                if (in == null) throw new Exception("Unable to open selected file");
                GpuDrivers.Driver d = GpuDrivers.install(this, in);
                settings.setGpuDriverId(d.id);
                FF13Log.logEvent(this, settings, "GPU DRIVER", "Installed & selected driver: " + d.label());
                Toast.makeText(this, "Installed & selected driver: " + d.label(), Toast.LENGTH_LONG).show();
                buildPage();
                refreshVerify();
            } catch (Exception e) {
                FF13Log.logEvent(this, settings, "GPU DRIVER ERROR", "Install failed: " + e.getMessage());
                Toast.makeText(this, "Driver import failed: " + e.getMessage(), Toast.LENGTH_LONG).show();
            }
        } else if (reqCode == REQ_PICK_LSFG) {
            try (InputStream in = getContentResolver().openInputStream(uri)) {
                if (in == null) throw new Exception("Unable to open selected file");
                File dst = SettingsDialog.importLsfgDll(this, in);
                settings.setLsfgDllPath(dst.getAbsolutePath());
                FF13Log.logEvent(this, settings, "LSFG", "Imported Lossless.dll (" + (dst.length() / 1024) + " KB)");
                Toast.makeText(this, "Imported Lossless.dll (" + (dst.length() / 1024) + " KB)", Toast.LENGTH_LONG).show();
                buildPage();
                refreshVerify();
            } catch (Exception e) {
                FF13Log.logEvent(this, settings, "LSFG ERROR", "Import failed: " + e.getMessage());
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

    private void refreshVerify() {
        String raw = pathInput != null ? pathInput.getText().toString().trim() : settings.gameDir();
        String norm = AppSettings.normalizeGameDir(raw);
        if (pathInput != null && !norm.equals(raw) && !raw.isEmpty()) {
            pathInput.setText(norm);
        }
        settings.setGameDir(norm);

        boolean perm = hasStoragePermission();
        if (permCard != null) permCard.setVisibility(perm ? View.GONE : View.VISIBLE);

        final int seq = ++verifySeq;
        if (cleanBadgeView != null) {
            cleanBadgeView.setText("\u25CB  Verifying CLEAN SHA-256...");
            cleanBadgeView.setTextColor(SUB);
        }
        lastVerifyCanLaunch = false;
        updatePlayButtonState();

        final String dirToVerify = norm;
        verifyExec.execute(() -> {
            VerifyResult r = runVerifySync(dirToVerify, perm);
            runOnUiThread(() -> {
                if (seq != verifySeq || isFinishing()) return;
                if (cleanBadgeView != null) {
                    cleanBadgeView.setText(r.badgeText);
                    cleanBadgeView.setTextColor(r.badgeColor);
                }
                if (statusView != null) statusView.setText(r.details);
                lastVerifyCanLaunch = r.canLaunch;
                lastVerifySummary = r.badgeText;
                lastVerifyBadgeColor = r.badgeColor;
                lastVerifyDetails = r.details;
                updatePlayButtonState();

                String logKey = r.rootDir + "|" + r.badgeText + "|" + r.exeShaShort + "|" + r.zoneCount + "|" + r.moviePackCount;
                if (!logKey.equals(lastLoggedVerifyKey)) {
                    lastLoggedVerifyKey = logKey;
                    FF13Log.logEvent(this, settings, "VERIFY",
                        r.badgeText + " | root=" + r.rootDir
                        + " | exeClean=" + r.exeClean + (r.exeIsSteamStub ? "(SteamStub)" : "")
                        + " | binkClean=" + r.binkClean
                        + " | sysOk=" + r.sysOk
                        + " | zones=" + r.zoneCount + "/99"
                        + " | movies=" + r.moviePackCount + "/18");
                }
            });
        });
    }

    private VerifyResult runVerifySync(String dir, boolean perm) {
        VerifyResult r = new VerifyResult();
        r.rootDir = dir;
        r.permGranted = perm;
        if (perm) settings.ensureWorkspaceDirs(this);

        File wd = AppSettings.resolveWhiteDataDir(new File(dir));
        File exe = new File(wd, "prog/win/bin/ffxiiiimg.exe");
        File bink = new File(wd, "prog/win/bin/bink2w32.dll");
        r.exeExists = exe.isFile();
        r.binkExists = bink.isFile();

        if (r.exeExists) {
            String key = exe.getAbsolutePath() + ":" + exe.length() + ":" + exe.lastModified();
            String sha = key.equals(cachedExeKey) ? cachedExeSha : sha256Upper(exe);
            if (!sha.isEmpty()) {
                cachedExeKey = key;
                cachedExeSha = sha;
                r.exeShaShort = sha.length() >= 12 ? sha.substring(0, 12) : sha;
                r.exeClean = AppSettings.CLEAN_EXE_SHA256.equals(sha);
                r.exeIsSteamStub = AppSettings.STEAMSTUB_SHA256.equals(sha);
            }
        }
        if (r.binkExists) {
            String key = bink.getAbsolutePath() + ":" + bink.length() + ":" + bink.lastModified();
            String sha = key.equals(cachedBinkKey) ? cachedBinkSha : sha256Upper(bink);
            if (!sha.isEmpty()) {
                cachedBinkKey = key;
                cachedBinkSha = sha;
                r.binkClean = AppSettings.CLEAN_BINK2_SHA256.equals(sha);
            }
        }

        String[] reqSys = new String[] {
            "filelistu.win32.bin", "filelist_scru.win32.bin", "white_imgu.win32.bin", "white_scru.win32.bin"
        };
        List<String> miss = new ArrayList<>();
        for (String s : reqSys) {
            if (!new File(wd, "sys/" + s).isFile()) miss.add(s);
        }
        r.sysOk = miss.isEmpty();
        if (!r.sysOk) {
            StringBuilder msb = new StringBuilder();
            for (int i = 0; i < miss.size(); i++) {
                if (i > 0) msb.append(", ");
                msb.append(miss.get(i));
            }
            r.missingSys = msb.toString();
        }

        File zoneDir = new File(wd, "zone");
        if (zoneDir.isDirectory()) {
            File[] zf = zoneDir.listFiles();
            if (zf != null) {
                for (File f : zf) {
                    if (f.isFile() && f.getName().toLowerCase(Locale.US).endsWith(".bin")) r.zoneCount++;
                }
            }
        }

        File movieDir = new File(wd, "movie");
        if (movieDir.isDirectory()) {
            File[] mf = movieDir.listFiles();
            if (mf != null) {
                for (File f : mf) {
                    if (f.isFile() && f.length() > 1024 * 1024
                        && f.getName().toLowerCase(Locale.US).endsWith(".win32.wmp")) {
                        r.moviePackCount++;
                    }
                }
            }
        }

        r.canLaunch = perm && r.exeClean && r.sysOk && r.zoneCount > 0;

        if (!perm) {
            r.badgeText = "\u25CB  Storage permission required";
            r.badgeColor = WARN;
        } else if (!r.exeExists) {
            r.badgeText = "\u25CB  Missing White_Data/prog/win/bin/ffxiiiimg.exe";
            r.badgeColor = ERR;
        } else if (r.exeIsSteamStub) {
            r.badgeText = "\u25CB  SteamStub DRM detected (CLEAN unpacked exe required)";
            r.badgeColor = ERR;
        } else if (!r.exeClean) {
            r.badgeText = "\u25CB  Invalid ffxiiiimg.exe (SHA-256 mismatch)";
            r.badgeColor = ERR;
        } else if (!r.sysOk || r.zoneCount == 0) {
            r.badgeText = "\u25CB  Incomplete CLEAN data (missing sys/ or zone/)";
            r.badgeColor = WARN;
        } else if (r.moviePackCount >= 18 && r.binkClean) {
            r.badgeText = "\u25CF  CLEAN Verified \u00B7 Full Edition (18/18 FMV)";
            r.badgeColor = OK;
        } else if (r.moviePackCount > 0 && r.binkClean) {
            r.badgeText = "\u25CF  CLEAN Verified \u00B7 Partial FMV (" + r.moviePackCount + "/18)";
            r.badgeColor = OK;
        } else if (r.zoneCount < 99) {
            r.badgeText = "\u25CF  CLEAN Verified \u00B7 Partial Zones (" + r.zoneCount + "/99)";
            r.badgeColor = WARN;
        } else {
            r.badgeText = "\u25CF  CLEAN Verified \u00B7 Lite Edition (FMV Auto-Skip)";
            r.badgeColor = OK;
        }

        String exeState = !r.exeExists ? "MISSING"
            : (r.exeClean ? ("CLEAN OK (" + r.exeShaShort + "...)")
                : (r.exeIsSteamStub ? ("STEAMSTUB (" + r.exeShaShort + "...)")
                    : ("MISMATCH (" + r.exeShaShort + "...)")));
        String binkState = !r.binkExists ? "Missing (FMV skip)"
            : (r.binkClean ? "CLEAN OK" : "Mismatch (FMV skip)");
        String sysState = r.sysOk ? "4/4 OK" : ("Missing: " + r.missingSys);
        String movieState = r.moviePackCount >= 18 ? "18/18 packs (Full)"
            : (r.moviePackCount > 0 ? (r.moviePackCount + "/18 packs") : "0 (Lite auto-skip)");

        StringBuilder sb = new StringBuilder();
        sb.append("exe   : ").append(exeState).append("\n");
        sb.append("bink2 : ").append(binkState).append("\n");
        sb.append("sys   : ").append(sysState).append("\n");
        sb.append("zone  : ").append(r.zoneCount).append("/99 files   movie: ").append(movieState);
        r.details = sb.toString();
        return r;
    }

    private static String sha256Upper(File file) {
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] buf = new byte[128 * 1024];
            try (BufferedInputStream in = new BufferedInputStream(new FileInputStream(file))) {
                int n;
                while ((n = in.read(buf)) > 0) md.update(buf, 0, n);
            }
            byte[] dig = md.digest();
            char[] hex = new char[dig.length * 2];
            final char[] LUT = "0123456789ABCDEF".toCharArray();
            for (int i = 0; i < dig.length; i++) {
                int v = dig[i] & 0xFF;
                hex[i * 2] = LUT[v >>> 4];
                hex[i * 2 + 1] = LUT[v & 0x0F];
            }
            return new String(hex);
        } catch (Exception e) {
            return "";
        }
    }

    private void handleRestartHandoff() {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER);
        box.setBackgroundColor(BG);
        box.addView(text("Restarting Final Fantasy XIII...", 15f, TEXT, true), wrap());
        setContentView(box);

        final int oldPid = getIntent().getIntExtra(EXTRA_OLD_PID, -1);
        new Thread(() -> {
            long deadline = System.currentTimeMillis() + 2500L;
            if (oldPid > 0) {
                while (System.currentTimeMillis() < deadline && new File("/proc/" + oldPid).exists()) {
                    try { Thread.sleep(60); } catch (InterruptedException ignored) { break; }
                }
            } else {
                try { Thread.sleep(400); } catch (InterruptedException ignored) {}
            }
            runOnUiThread(() -> {
                if (isFinishing()) return;
                String dir = settings.gameDir();
                settings.ensureWorkspaceDirs(this);
                String saveDir = settings.savesDir(this).getAbsolutePath();
                if (settings.needsFirstTimePrecompile(this)) {
                    FF13Log.logEvent(this, settings, "PRECOMPILE",
                        "Mandatory 1x Full pre-compile after restart for driver " + settings.driverCacheHash(this));
                    Intent pi = new Intent(this, ShaderPrecompileActivity.class);
                    pi.putExtra(ShaderPrecompileActivity.EXTRA_GAME_DIR, dir);
                    pi.putExtra(ShaderPrecompileActivity.EXTRA_SAVE_DIR, saveDir);
                    pi.putExtra(ShaderPrecompileActivity.EXTRA_LAUNCH_AFTER, true);
                    pi.putExtra(ShaderPrecompileActivity.EXTRA_MODE, 0);
                    startActivity(pi);
                    finish();
                    return;
                }
                FF13Log.logEvent(this, settings, "RESTART",
                    "Restarting FF13Activity | " + FF13Log.deviceBanner(this, settings));
                Intent intent = new Intent(this, FF13Activity.class);
                intent.putExtra("game_dir", dir);
                intent.putExtra("save_dir", saveDir);
                startActivity(intent);
                finish();
            });
        }, "ff13-restart").start();
    }

    private void launchPrecompile(boolean launchAfter) {
        if (!lastVerifyCanLaunch) {
            Toast.makeText(this, "Place CLEAN Steam White_Data/ in your workspace folder first.", Toast.LENGTH_LONG).show();
            return;
        }
        String dir = AppSettings.normalizeGameDir(pathInput != null ? pathInput.getText().toString().trim() : settings.gameDir());
        if (pathInput != null) pathInput.setText(dir);
        settings.setGameDir(dir);
        settings.ensureWorkspaceDirs(this);
        String saveDir = settings.savesDir(this).getAbsolutePath();

        Intent intent = new Intent(this, ShaderPrecompileActivity.class);
        intent.putExtra(ShaderPrecompileActivity.EXTRA_GAME_DIR, dir);
        intent.putExtra(ShaderPrecompileActivity.EXTRA_SAVE_DIR, saveDir);
        intent.putExtra(ShaderPrecompileActivity.EXTRA_LAUNCH_AFTER, launchAfter);
        intent.putExtra(ShaderPrecompileActivity.EXTRA_MODE, 0);
        startActivity(intent);
        if (launchAfter) finish();
    }

    private void launchGame() {
        String dir = AppSettings.normalizeGameDir(pathInput != null ? pathInput.getText().toString().trim() : settings.gameDir());
        if (pathInput != null) pathInput.setText(dir);
        settings.setGameDir(dir);
        settings.ensureWorkspaceDirs(this);
        String saveDir = settings.savesDir(this).getAbsolutePath();

        if (settings.needsFirstTimePrecompile(this)) {
            FF13Log.logEvent(this, settings, "PRECOMPILE",
                "Mandatory 1x Full pre-compile for driver " + settings.driverCacheHash(this));
            launchPrecompile(true);
            return;
        }

        FF13Log.logEvent(this, settings, "LAUNCH",
            "Launching FF13Activity | " + FF13Log.deviceBanner(this, settings));

        Intent intent = new Intent(this, FF13Activity.class);
        intent.putExtra("game_dir", dir);
        intent.putExtra("save_dir", saveDir);
        startActivity(intent);
        // Finish Launcher so Exit Game exits cleanly to Home instead of returning to Launcher.
        finish();
    }

    // ---- DOAX3S-style UI builders ----

    private LinearLayout makeCard(LinearLayout into, String title, String sub) {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(14), dp(12), dp(14), dp(14));
        card.setBackground(roundBox(CARD, 16, LINE));
        LinearLayout.LayoutParams lp = matchWrap();
        lp.topMargin = dp(12);
        into.addView(card, lp);

        if (title != null) {
            TextView tv = text(title, 15.5f, TEXT, true);
            card.addView(tv);
        }
        if (sub != null) {
            TextView sv = text(sub, 12f, SUB, false);
            sv.setPadding(0, dp(3), 0, dp(6));
            card.addView(sv);
        }
        return card;
    }

    private void sectionLabel(LinearLayout card, String lbl) {
        TextView tv = text(lbl, 12f, SUB, true);
        tv.setPadding(0, dp(10), 0, dp(5));
        card.addView(tv);
    }

    private interface IntPick { void onPick(int idx); }
    private interface BoolPick { void onToggle(boolean checked); }

    private void addChipRow(LinearLayout card, String[] labels, int selectedIdx, IntPick cb) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < labels.length; i++) {
            final int idx = i;
            boolean sel = (i == selectedIdx);
            TextView chip = text(labels[i], 12.5f, sel ? 0xFF0A1018 : TEXT, sel);
            chip.setGravity(Gravity.CENTER);
            chip.setSingleLine(true);
            chip.setPadding(dp(8), dp(8), dp(8), dp(8));
            chip.setBackground(roundBox(sel ? ACCENT : CARD_ALT, 12, sel ? ACCENT : LINE));
            chip.setOnClickListener(v -> cb.onPick(idx));
            row.addView(chip, weight1(i > 0 ? dp(6) : 0));
        }
        card.addView(row, matchWrap());
    }

    private void addChipGrid(LinearLayout card, String[] labels, int selectedIdx, int cols, IntPick cb) {
        for (int start = 0; start < labels.length; start += cols) {
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            LinearLayout.LayoutParams rLp = matchWrap();
            if (start > 0) rLp.topMargin = dp(6);
            int end = Math.min(labels.length, start + cols);
            for (int i = start; i < end; i++) {
                final int idx = i;
                boolean sel = (i == selectedIdx);
                TextView chip = text(labels[i], 12.5f, sel ? 0xFF0A1018 : TEXT, sel);
                chip.setGravity(Gravity.CENTER);
                chip.setSingleLine(true);
                chip.setPadding(dp(8), dp(8), dp(8), dp(8));
                chip.setBackground(roundBox(sel ? ACCENT : CARD_ALT, 12, sel ? ACCENT : LINE));
                chip.setOnClickListener(v -> cb.onPick(idx));
                row.addView(chip, weight1(i > start ? dp(6) : 0));
            }
            card.addView(row, rLp);
        }
    }

    private void addSwitchRow(LinearLayout card, String label, String sub, boolean checked, BoolPick cb) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, dp(7), 0, dp(3));

        LinearLayout texts = new LinearLayout(this);
        texts.setOrientation(LinearLayout.VERTICAL);
        texts.addView(text(label, 13.5f, TEXT, false));
        if (sub != null && !sub.isEmpty()) {
            TextView sv = text(sub, 11.5f, SUB, false);
            sv.setPadding(0, dp(1), 0, 0);
            texts.addView(sv);
        }
        row.addView(texts, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Switch sw = new Switch(this);
        sw.setChecked(checked);
        sw.setOnCheckedChangeListener((b, isChecked) -> cb.onToggle(isChecked));
        row.addView(sw, wrap());
        card.addView(row, matchWrap());
    }

    private TextView pillButton(String label, boolean primary) {
        TextView b = text(label, 13.5f, primary ? 0xFF081018 : TEXT, true);
        b.setGravity(Gravity.CENTER);
        b.setPadding(dp(14), dp(10), dp(14), dp(10));
        b.setBackground(roundBox(primary ? ACCENT : CARD_ALT, 14, primary ? ACCENT : LINE));
        return b;
    }

    private TextView text(String s, float sp, int color, boolean bold) {
        TextView tv = new TextView(this);
        tv.setText(s);
        tv.setTextSize(sp);
        tv.setTextColor(color);
        if (bold) tv.setTypeface(Typeface.DEFAULT_BOLD);
        return tv;
    }

    private GradientDrawable roundBox(int fill, int radiusDp, int strokeColor) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(dp(radiusDp));
        d.setStroke(dp(1), strokeColor);
        return d;
    }

    private LinearLayout.LayoutParams matchWrap() {
        return new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
    }

    private LinearLayout.LayoutParams wrap() {
        return new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
    }

    private LinearLayout.LayoutParams weight1(int leftMarginPx) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        lp.leftMargin = leftMarginPx;
        return lp;
    }

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }
}
