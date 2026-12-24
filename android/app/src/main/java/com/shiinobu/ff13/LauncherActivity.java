package com.shiinobu.ff13;

import android.Manifest;
import android.app.Activity;
import android.app.ActivityManager;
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
    private static final int REQ_PICK_SAVE   = 1005;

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
        settings.applyAutoProfileIfFirstRun(this);
        File logDir = FF13Log.resolveLogDir(this, settings);
        FF13Log.mergePendingNativeSession(logDir);
        FF13Log.recordProcessExitReasons(this, settings);
        autoTuneAfterUpdate();
        FF13Log.prependBlock(logDir, "LAUNCHER START", FF13Log.deviceBanner(this, settings));

        driverGuardMsg = GpuDrivers.checkLastStart(this, settings);
        if (driverGuardMsg != null) {
            FF13Log.logEvent(this, settings, "DRIVER GUARD", driverGuardMsg);
        }

        buildPage();
        checkBetaGate();
        refreshVerify();
        if (!blockedByCpu()) suggestNormalApk();
    }

    /** True, with a message, when this APK cannot run on the phone's CPU. */
    private boolean blockedByCpu() {
        if (CpuCheck.isSupported()) return false;
        FF13Log.logEvent(this, settings, "CPU CHECK", "ARMv8.0 CPU, this APK needs " + BuildConfig.CPU_BASELINE);
        new AlertDialog.Builder(this)
            .setTitle(Lang.t("This phone needs the ARMv8.0 APK"))
            .setMessage(Lang.t("This APK is built for newer CPUs and would close itself on this phone. Install the APK "
                + "with \"armv80\" in its name. Your saves and settings stay."))
            .setPositiveButton("OK", null)
            .show();
        return true;
    }

    /** Advice only, once per app version: the ARMv8.0 APK also runs on newer CPUs, just slower. */
    private void suggestNormalApk() {
        if (BuildConfig.VERSION_NAME.equals(settings.normalApkHintVersion()) || !CpuCheck.canUseNormalApk()) return;
        FF13Log.logEvent(this, settings, "CPU CHECK", "ARMv8.0 APK on a newer CPU, the normal APK is faster");
        new AlertDialog.Builder(this)
            .setTitle(Lang.t("This phone can use the faster APK"))
            .setMessage(Lang.t("This APK is made for older CPUs. It works here, but the normal APK (without \"armv80\" "
                + "in its name) is a little faster. Your saves and settings stay."))
            .setPositiveButton("OK", null)
            .setOnDismissListener(d -> settings.setNormalApkHintVersion(BuildConfig.VERSION_NAME))
            .show();
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (getIntent().getBooleanExtra(EXTRA_RESTART, false)) return;
        settings.reloadIfChanged();
        if (hasStoragePermission()) {
            settings.ensureWorkspaceDirs(this);
        }
        FF13Log.mergePendingNativeSession(FF13Log.resolveLogDir(this, settings));
        FF13Log.recordProcessExitReasons(this, settings);
        autoTuneAfterUpdate();
        buildPage();
        refreshVerify();
    }

    /** Detects the GPU again and re-tunes once per installed build (also after storage access is granted). */
    private void autoTuneAfterUpdate() {
        if (!hasStoragePermission()) return;
        String result = settings.autoTuneAfterUpdate(this);
        if (result == null) return;
        FF13Log.logEvent(this, settings, "AUTO TUNE", result);
        Toast.makeText(this, Lang.f("Auto-tuned for %s", DeviceProfile.detect(this).profileTitle), Toast.LENGTH_SHORT).show();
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
                    Toast.makeText(this, Lang.msg(betaLockReason != null ? betaLockReason : "Beta is locked."), Toast.LENGTH_LONG).show();
                } else if (!hasStoragePermission()) {
                    Toast.makeText(this, Lang.t("Grant Storage Permission first."), Toast.LENGTH_SHORT).show();
                    requestStoragePermission();
                } else {
                    Toast.makeText(this, Lang.t("Place CLEAN Steam White_Data/ in your workspace folder first."), Toast.LENGTH_LONG).show();
                }
            });
            bottomBar.addView(playBtn, matchWrap());
            root.addView(bottomBar, matchWrap());

            setContentView(root);
        } else {
            pageList.removeAllViews();
        }
        playBtn.setText(Lang.t("Play"));

        // 2. Centered subtitle
        TextView subtitle = text("Final Fantasy XIII  \u00B7  Android  \u00B7  " + BetaGate.buildTag(), 12.5f, SUB, false);
        subtitle.setGravity(Gravity.CENTER_HORIZONTAL);
        subtitle.setPadding(0, dp(2), 0, dp(6));
        pageList.addView(subtitle, matchWrap());
        SettingsPanel.buildLanguageCard(this, pageList, settings, launcherSettingsCb);

        // 3. Conditional BetaGate Lock Card
        betaBannerCard = makeCard(pageList, "Beta Channel Locked", null);
        betaBannerCard.setBackground(roundBox(0xFF2B1820, 16, ERR));
        betaBannerBody = text("", 13f, 0xFFFFD0D4, false);
        betaBannerCard.addView(betaBannerBody);
        betaBannerCard.setVisibility(betaLocked ? View.VISIBLE : View.GONE);
        if (betaLockReason != null) betaBannerBody.setText(Lang.msg(betaLockReason));

        // 4. Conditional Driver Safety Guard Card
        driverGuardCard = makeCard(pageList, "Driver Safety Guard", null);
        driverGuardCard.setBackground(roundBox(0xFF2B2218, 16, WARN));
        driverGuardBody = text(driverGuardMsg != null ? Lang.msg(driverGuardMsg) : "", 13f, WARN, false);
        driverGuardCard.addView(driverGuardBody);
        driverGuardCard.setVisibility(driverGuardMsg != null ? View.VISIBLE : View.GONE);

        // 5. Conditional Storage Access Card
        permCard = makeCard(pageList, "Storage Permission Required",
            Lang.f("Grant All Files Access so FF13 can read White_Data/ and keep Saves/, Cache/, Config/, Logs/ff13.log, Mods/, and Texture/ inside %s.",
                AppSettings.DEFAULT_GAME_DIR));
        permCard.setBackground(roundBox(0xFF2B1A20, 16, WARN));
        TextView permBtn = pillButton("Grant All Files Access", true);
        permBtn.setOnClickListener(v -> requestStoragePermission());
        LinearLayout.LayoutParams pbLp = wrap();
        pbLp.topMargin = dp(10);
        permCard.addView(permBtn, pbLp);
        permCard.setVisibility(hasStoragePermission() ? View.GONE : View.VISIBLE);

        // 6. Card: Game Data & CLEAN Build Verification
        buildGameDataCard(pageList);
        if (hasStoragePermission()) buildSavesCard(pageList);

        // 7..12. Unified Single-Gate Settings Cards (exact same controls & storage as In-Game Quick Menu)
        SettingsPanel.buildAllSections(this, pageList, settings, false, launcherSettingsCb, this::buildPage);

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
            DeviceProfile prof = DeviceProfile.detect(this);
            prof.applyOptimal(this, settings, true);
            Toast.makeText(this, Lang.f("Reset & Auto-Optimized for %s", prof.profileTitle), Toast.LENGTH_SHORT).show();
            buildPage();
            refreshVerify();
        });
        LinearLayout.LayoutParams rLp = wrap();
        rLp.leftMargin = dp(10);
        utilRow.addView(resetBtn, rLp);
        pageList.addView(utilRow, urLp);

        TextView pkgNote = text(Lang.f("%s  \u00B7  Logs/ff13.log", BuildConfig.APPLICATION_ID), 11f, 0xFF6B778F, false);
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
        LinearLayout card = makeCard(parent, "Game Data",
            Lang.f("Workspace: %s", AppSettings.DEFAULT_GAME_DIR));

        String initBadge = (lastVerifySummary != null && !lastVerifySummary.isEmpty())
            ? lastVerifySummary : "\u25CB  Checking CLEAN build...";
        cleanBadgeView = text(Lang.msg(initBadge), 13.5f,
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

    private void buildSavesCard(LinearLayout parent) {
        LinearLayout card = makeCard(parent, "Save Games", null);
        List<SaveStore.Slot> slots = settings.saveStore(this).slots();
        if (slots.isEmpty()) card.addView(text("No saves yet.", 12.5f, SUB, false));
        for (SaveStore.Slot s : slots) {
            TextView head = text(Lang.f("Slot %s", s.number()) + (s.playTime != null ? "  \u00B7  " + s.playTime : ""),
                13f, TEXT, true);
            head.setPadding(0, dp(6), 0, 0);
            card.addView(head);
            String body = s.chapter == null ? Lang.t("This file cannot be read as a save.")
                : s.chapter + (s.place.isEmpty() ? "" : "\n" + s.place);
            card.addView(text(body + "\n" + formatTime(s.modified), 12f, s.chapter == null ? WARN : SUB, false));
        }

        TextView backup = pillButton("Back Up", false);
        backup.setOnClickListener(v -> saveAction("Backup", () -> {
            File zip = settings.saveStore(this).backup("");
            return zip == null ? Lang.t("No saves yet.") : Lang.f("Backed up to Saves_Backup/%s", zip.getName());
        }));
        TextView restore = pillButton("Restore", false);
        restore.setOnClickListener(v -> openRestoreChooser());
        TextView imp = pillButton("Import", false);
        imp.setOnClickListener(v -> {
            if (gameStillRunning()) return;
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            startActivityForResult(i, REQ_PICK_SAVE);
        });
        TextView share = pillButton("Share", false);
        share.setOnClickListener(v -> saveAction("Share", () -> {
            File dir = FF13Log.emptyShareDir(this);
            File zip = new SaveStore(settings.savesDir(this), dir).backup("");
            if (zip == null) return Lang.t("No saves yet.");
            FF13Log.shareZip(this, zip, "FF13 Saves", Lang.t("Share FF13 saves"));
            return null;
        }));
        TextView[][] rows = { { backup, restore }, { imp, share } };
        for (TextView[] r : rows) {
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            LinearLayout.LayoutParams lp = matchWrap();
            lp.topMargin = dp(r == rows[0] ? 10 : 8);
            row.addView(r[0], weight1(0));
            row.addView(r[1], weight1(dp(8)));
            card.addView(row, lp);
        }
    }

    private interface SaveAction { String run() throws Exception; }

    /** Runs a save operation, shows its result and refreshes the list. */
    private void saveAction(String name, SaveAction action) {
        String result;
        try {
            result = action.run();
            FF13Log.logEvent(this, settings, "SAVES", name + (result != null ? ": " + result : ""));
        } catch (Exception e) {
            FF13Log.logEvent(this, settings, "SAVES ERROR", name + ": " + e.getMessage());
            result = Lang.f("Failed: %s", Lang.msg(e.getMessage()));
        }
        if (result != null) Toast.makeText(this, result, Toast.LENGTH_LONG).show();
        buildPage();
    }

    private void openRestoreChooser() {
        if (gameStillRunning()) return;
        List<File> zips = settings.saveStore(this).backups();
        if (zips.isEmpty()) {
            Toast.makeText(this, Lang.t("No backups in Saves_Backup yet."), Toast.LENGTH_LONG).show();
            return;
        }
        String[] labels = new String[zips.size()];
        for (int i = 0; i < labels.length; i++) {
            String n = zips.get(i).getName();
            labels[i] = formatTime(zips.get(i).lastModified())
                + (n.contains("-before-") ? "\n" + Lang.t("automatic, before a restore or import") : "");
        }
        new AlertDialog.Builder(this)
            .setTitle(Lang.t("Restore which backup?"))
            .setItems(labels, (dlg, which) -> new AlertDialog.Builder(this)
                .setTitle(labels[which])
                .setMessage(Lang.t("The slots in this backup replace the present ones. The present saves are backed up first."))
                .setPositiveButton(Lang.t("Restore"), (d, w) -> {
                    if (gameStillRunning()) return;
                    saveAction("Restore " + zips.get(which).getName(), () ->
                        Lang.f("Restored %s save(s)", settings.saveStore(this).restore(zips.get(which)).size()));
                })
                .setNegativeButton(Lang.t("Cancel"), null)
                .show())
            .setNegativeButton(Lang.t("Cancel"), null)
            .show();
    }

    private void importSave(Uri uri) {
        if (gameStillRunning()) return;
        saveAction("Import", () -> {
            File tmp = new File(getCacheDir(), "import-save.tmp");
            try {
                try (InputStream in = getContentResolver().openInputStream(uri);
                     java.io.FileOutputStream out = new java.io.FileOutputStream(tmp)) {
                    if (in == null) throw new java.io.IOException("Unable to open selected file");
                    byte[] buf = new byte[65536];
                    long total = 0;
                    for (int n; (n = in.read(buf)) > 0; ) {
                        total += n;
                        if (total > 64L * 1024L * 1024L) throw new java.io.IOException("This file is too large for saves");
                        out.write(buf, 0, n);
                    }
                }
                return Lang.f("Imported %s save(s)", settings.saveStore(this).importFile(tmp, displayName(uri)).size());
            } finally {
                tmp.delete();
            }
        });
    }

    /** The game keeps its saves in memory and could write over a restored file. */
    private boolean gameStillRunning() {
        ActivityManager am = (ActivityManager) getSystemService(Context.ACTIVITY_SERVICE);
        List<ActivityManager.RunningAppProcessInfo> all = am != null ? am.getRunningAppProcesses() : null;
        if (all != null) {
            for (ActivityManager.RunningAppProcessInfo p : all) {
                if (!p.processName.endsWith(":game")) continue;
                Toast.makeText(this, Lang.t("Close the game first."), Toast.LENGTH_LONG).show();
                return true;
            }
        }
        return false;
    }

    private static String formatTime(long ms) {
        return new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.US).format(new java.util.Date(ms));
    }

    private String displayName(Uri uri) {
        String name = "";
        try (android.database.Cursor cur = getContentResolver().query(
                uri, new String[] { android.provider.OpenableColumns.DISPLAY_NAME }, null, null, null)) {
            if (cur != null && cur.moveToFirst() && cur.getString(0) != null) name = cur.getString(0);
        } catch (Exception ignored) {}
        if (name.isEmpty() && uri.getLastPathSegment() != null) name = new File(uri.getLastPathSegment()).getName();
        return name;
    }

    private final SettingsPanel.HostCallbacks launcherSettingsCb = new SettingsPanel.HostCallbacks() {
        @Override public void onSettingsChanged() {}
        @Override public void onRestartSettingChanged(String label) {}
        @Override public void onRequestSwitchDriver() { openDriverChooser(); }
        @Override public void onRequestPickDriverZip() {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            startActivityForResult(i, REQ_PICK_DRIVER);
        }
        @Override public void onRequestPrecompileFull() { launchPrecompile(false); }
        @Override public void onRequestPickLsfgDll() {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            startActivityForResult(i, REQ_PICK_LSFG);
        }
        @Override public void onCacheCleared() { buildPage(); }
        @Override public void onLanguageChanged() {
            buildPage();
            refreshVerify();
        }
    };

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
            .setTitle(Lang.t("Select Vulkan GPU Driver"))
            .setItems(labels.toArray(new String[0]), (dlg, which) -> {
                if (which == 0) {
                    settings.setGpuDriverId("");
                } else {
                    settings.setGpuDriverId(installed.get(which - 1).id);
                }
                buildPage();
            })
            .setNegativeButton(Lang.t("Cancel"), null)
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
            if (betaBannerBody != null) betaBannerBody.setText(Lang.msg(betaLockReason));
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
        if (betaBannerBody != null) betaBannerBody.setText(Lang.msg(reason));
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
        if (current.getParentFile() != null) labels.add(Lang.t(".. Parent folder"));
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
            .setPositiveButton(Lang.t("Use This Folder"), (dlg, w) -> applySelectedDir(current.getAbsolutePath()))
            .setNegativeButton(Lang.t("Cancel"), null)
            .show();
    }

    private void autoDetectGameDir() {
        for (String cand : AUTO_DETECT_CANDIDATES) {
            String norm = AppSettings.normalizeGameDir(cand);
            File wd = AppSettings.resolveWhiteDataDir(new File(norm));
            if (new File(wd, "prog/win/bin/ffxiiiimg.exe").isFile()) {
                applySelectedDir(norm);
                Toast.makeText(this, Lang.f("Found FF13 workspace: %s", norm), Toast.LENGTH_SHORT).show();
                return;
            }
        }
        Toast.makeText(this, Lang.t("No White_Data/prog/win/bin/ffxiiiimg.exe found in common folders."), Toast.LENGTH_LONG).show();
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
            .setTitle(Lang.t("Logs/ff13.log"))
            .setView(sv)
            .setPositiveButton(Lang.t("Share Log"), (d, w) -> FF13Log.shareLogZip(this, settings))
            .setNeutralButton(Lang.t("Copy Log"), (d, w) -> {
                ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
                if (cm != null) {
                    cm.setPrimaryClip(ClipData.newPlainText("ff13.log", logText));
                    Toast.makeText(this, Lang.t("Copied newest log entries to clipboard."), Toast.LENGTH_SHORT).show();
                }
            })
            .setNegativeButton(Lang.t("Close"), null)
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
                GpuDrivers.Driver d = GpuDrivers.install(this, in, displayName(uri));
                settings.setGpuDriverId(d.id);
                FF13Log.logEvent(this, settings, "GPU DRIVER",
                    "Installed & selected [" + d.kindLabel() + "]: " + d.label());
                Toast.makeText(this, Lang.f("Installed [%s]: %s", d.kindLabel(), d.label()), Toast.LENGTH_LONG).show();
                buildPage();
                refreshVerify();
            } catch (Exception e) {
                FF13Log.logEvent(this, settings, "GPU DRIVER ERROR", "Install failed: " + e.getMessage());
                Toast.makeText(this, Lang.f("Driver import failed: %s", Lang.msg(e.getMessage())), Toast.LENGTH_LONG).show();
            }
        } else if (reqCode == REQ_PICK_SAVE) {
            importSave(uri);
        } else if (reqCode == REQ_PICK_LSFG) {
            try (InputStream in = getContentResolver().openInputStream(uri)) {
                if (in == null) throw new Exception("Unable to open selected file");
                File dst = SettingsDialog.importLsfgDll(this, in);
                settings.setLsfgDllPath(dst.getAbsolutePath());
                FF13Log.logEvent(this, settings, "LSFG", "Imported Lossless.dll (" + (dst.length() / 1024) + " KB)");
                Toast.makeText(this, Lang.f("Imported Lossless.dll, %s KB", dst.length() / 1024), Toast.LENGTH_LONG).show();
                buildPage();
                refreshVerify();
            } catch (Exception e) {
                FF13Log.logEvent(this, settings, "LSFG ERROR", "Import failed: " + e.getMessage());
                Toast.makeText(this, Lang.f("Lossless.dll import failed: %s", Lang.msg(e.getMessage())), Toast.LENGTH_LONG).show();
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
            cleanBadgeView.setText(Lang.t("\u25CB  Verifying CLEAN SHA-256..."));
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
                    cleanBadgeView.setText(Lang.msg(r.badgeText));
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
            r.badgeText = "\u25CB  SteamStub DRM detected \u00B7 use the CLEAN exe";
            r.badgeColor = ERR;
        } else if (!r.exeClean) {
            r.badgeText = "\u25CB  Invalid ffxiiiimg.exe \u00B7 SHA-256 mismatch";
            r.badgeColor = ERR;
        } else if (!r.sysOk || r.zoneCount == 0) {
            r.badgeText = "\u25CB  Incomplete CLEAN data \u00B7 sys/ or zone/ missing";
            r.badgeColor = WARN;
        } else if (r.moviePackCount >= 18 && r.binkClean) {
            r.badgeText = "\u25CF  CLEAN Verified \u00B7 Full Edition";
            r.badgeColor = OK;
        } else if (r.moviePackCount > 0 && r.binkClean) {
            r.badgeText = "\u25CF  CLEAN Verified \u00B7 Partial FMV " + r.moviePackCount + "/18";
            r.badgeColor = OK;
        } else if (r.zoneCount < 99) {
            r.badgeText = "\u25CF  CLEAN Verified \u00B7 Partial Zones " + r.zoneCount + "/99";
            r.badgeColor = WARN;
        } else {
            r.badgeText = "\u25CF  CLEAN Verified \u00B7 Lite Edition";
            r.badgeColor = OK;
        }

        String exeState = !r.exeExists ? Lang.t("MISSING")
            : (r.exeClean ? ("CLEAN OK \u00B7 " + r.exeShaShort)
                : (r.exeIsSteamStub ? ("STEAMSTUB \u00B7 " + r.exeShaShort)
                    : Lang.f("MISMATCH \u00B7 %s", r.exeShaShort)));
        String binkState = !r.binkExists ? Lang.t("Missing \u00B7 FMV skipped")
            : (r.binkClean ? "CLEAN OK" : Lang.t("Mismatch \u00B7 FMV skipped"));
        String sysState = r.sysOk ? "4/4 OK" : Lang.f("Missing: %s", r.missingSys);
        String movieState = r.moviePackCount >= 18 ? Lang.t("18/18 packs")
            : (r.moviePackCount > 0 ? Lang.f("%d/18 packs", r.moviePackCount) : Lang.t("0 \u00B7 FMV skipped"));

        StringBuilder sb = new StringBuilder();
        sb.append("exe   : ").append(exeState).append("\n");
        sb.append("bink2 : ").append(binkState).append("\n");
        sb.append("sys   : ").append(sysState).append("\n");
        sb.append(Lang.f("zone  : %d/99 files\nmovie : %s", r.zoneCount, movieState));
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
                    pi.putExtra(ShaderPrecompileActivity.EXTRA_ALLOW_DELTA, true);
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
        if (blockedByCpu()) return;
        if (!lastVerifyCanLaunch) {
            Toast.makeText(this, Lang.t("Place CLEAN Steam White_Data/ in your workspace folder first."), Toast.LENGTH_LONG).show();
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
        // launchAfter == true only for the mandatory pre-compile before Play.
        intent.putExtra(ShaderPrecompileActivity.EXTRA_ALLOW_DELTA, launchAfter);
        startActivity(intent);
        if (launchAfter) finish();
    }

    private void launchGame() {
        if (blockedByCpu()) return;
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
        lp.bottomMargin = dp(11); // same spacing as SettingsPanel.card(), which shares this page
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
        tv.setText(Lang.t(s));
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
