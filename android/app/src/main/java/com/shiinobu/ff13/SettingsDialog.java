package com.shiinobu.ff13;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.Dialog;
import android.content.Context;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.List;

/**
 * DOAX3S-style two-column landscape in-game quick menu & settings dialog.
 *
 * Delegates all 6 settings tabs directly to the single-gate SettingsPanel (identical controls,
 * high-contrast ON/OFF toggles, active preset indicators, and LIVE/RESTART badges as
 * LauncherActivity) and enforces a prominent Restart Required warning banner + Resume guard
 * whenever any restart-only setting differs from the active game session.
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

    private static final int BG      = SettingsPanel.BG;
    private static final int SIDEBAR = SettingsPanel.SIDEBAR;
    private static final int LINE    = SettingsPanel.LINE;
    private static final int ACCENT  = SettingsPanel.ACCENT;
    private static final int SEL_BG  = SettingsPanel.SEL_BG;
    private static final int TEXT    = SettingsPanel.TEXT;
    private static final int WARN    = SettingsPanel.WARN;
    private static final int ERR     = SettingsPanel.ERR;

    private SettingsDialog() {}

    public static Dialog show(Activity act, AppSettings settings, boolean inGame, Callbacks cb) {
        return show(act, settings, inGame, settings.captureRestartSnapshot(), cb);
    }

    public static Dialog show(Activity act, AppSettings settings, boolean inGame,
                              AppSettings.RestartSnapshot launchSnapshot, Callbacks cb) {
        settings.reloadIfChanged();
        Dialog dlg = new Dialog(act);
        dlg.requestWindowFeature(Window.FEATURE_NO_TITLE);
        dlg.setCancelable(true);

        LinearLayout outer = new LinearLayout(act);
        outer.setOrientation(LinearLayout.VERTICAL);
        outer.setBackground(SettingsPanel.roundBox(act, BG, 16, LINE));

        // 1. Header bar
        LinearLayout header = new LinearLayout(act);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);
        header.setPadding(dp(act, 16), dp(act, 11), dp(act, 16), dp(act, 10));

        // Header, footer and tabs are built once; these runnables re-label them when the language changes.
        final List<Runnable> relabel = new ArrayList<>();

        TextView title = SettingsPanel.text(act, "", 16f, TEXT, true);
        relabel.add(() -> title.setText(inGame ? Lang.t("FF13 Quick Menu")
            : Lang.f("FF13 Settings (%s)", BetaGate.displayVersion())));
        header.addView(title, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        TextView cheatBadge = SettingsPanel.text(act, "CHEATS ON", 11f, WARN, true);
        cheatBadge.setPadding(dp(act, 9), dp(act, 4), dp(act, 9), dp(act, 4));
        cheatBadge.setBackground(SettingsPanel.roundBox(act, 0xFF2D2212, 10, WARN));
        LinearLayout.LayoutParams cblp = SettingsPanel.wrap();
        cblp.rightMargin = dp(act, 8);
        relabel.add(() -> cheatBadge.setText(Lang.t("CHEATS ON")));
        cheatBadge.setVisibility(inGame && CheatGate.get(act).masterEnabled() ? View.VISIBLE : View.GONE);
        header.addView(cheatBadge, cblp);

        if (inGame) {
            TextView badge = SettingsPanel.text(act, "\u25CF  GAME PAUSED", 11.5f, WARN, true);
            badge.setPadding(dp(act, 10), dp(act, 4), dp(act, 10), dp(act, 4));
            badge.setBackground(SettingsPanel.roundBox(act, 0xFF282218, 10, WARN));
            header.addView(badge, SettingsPanel.wrap());
            relabel.add(() -> badge.setText(Lang.t("\u25CF  GAME PAUSED")));
        }
        outer.addView(header, SettingsPanel.matchWrap());
        outer.addView(divider(act));

        // 1b. Persistent Restart Required Warning Banner (visible across all tabs when any RESTART setting changed)
        LinearLayout restartBanner = new LinearLayout(act);
        restartBanner.setOrientation(LinearLayout.HORIZONTAL);
        restartBanner.setGravity(Gravity.CENTER_VERTICAL);
        restartBanner.setPadding(dp(act, 14), dp(act, 8), dp(act, 14), dp(act, 8));
        restartBanner.setBackgroundColor(0xFF2D2212);
        restartBanner.setVisibility(View.GONE);

        TextView restartBannerText = SettingsPanel.text(act, "", 12f, WARN, true);
        restartBanner.addView(restartBannerText,
            new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        TextView restartNowBtn = SettingsPanel.pillBtn(act, "Restart Now", false, WARN);
        restartNowBtn.setTextColor(0xFF081018);
        restartNowBtn.setBackground(SettingsPanel.roundBox(act, WARN, 10, WARN));
        restartNowBtn.setPadding(dp(act, 12), dp(act, 6), dp(act, 12), dp(act, 6));
        restartNowBtn.setTextSize(12f);
        LinearLayout.LayoutParams rnbLp = SettingsPanel.wrap();
        rnbLp.leftMargin = dp(act, 10);
        restartNowBtn.setOnClickListener(v -> {
            if (cb != null) {
                dlg.dismiss();
                cb.onRestartGame();
            }
        });
        restartBanner.addView(restartNowBtn, rnbLp);
        relabel.add(() -> restartNowBtn.setText(Lang.t("Restart Now")));
        outer.addView(restartBanner, SettingsPanel.matchWrap());

        View bannerDivider = divider(act);
        bannerDivider.setVisibility(View.GONE);
        outer.addView(bannerDivider);

        Runnable updateRestartBanner = () -> {
            cheatBadge.setVisibility(inGame && CheatGate.get(act).masterEnabled() ? View.VISIBLE : View.GONE);
            if (!inGame || launchSnapshot == null) {
                restartBanner.setVisibility(View.GONE);
                bannerDivider.setVisibility(View.GONE);
                return;
            }
            List<String> changed = settings.changedRestartLabels(launchSnapshot);
            if (ModsGate.get(act).restartNeeded()) changed.add("File Mods");
            if (changed.isEmpty()) {
                restartBanner.setVisibility(View.GONE);
                bannerDivider.setVisibility(View.GONE);
            } else {
                restartBannerText.setText(Lang.f("\u26A0  Restart required to apply: %s", joinLabels(changed)));
                restartBanner.setVisibility(View.VISIBLE);
                bannerDivider.setVisibility(View.VISIBLE);
            }
        };

        // 2. Main 2-column split (Left sidebar sections + Right scrollable settings cards)
        LinearLayout mid = new LinearLayout(act);
        mid.setOrientation(LinearLayout.HORIZONTAL);

        ScrollView sideScroll = new ScrollView(act);
        sideScroll.setBackgroundColor(SIDEBAR);
        LinearLayout sideList = new LinearLayout(act);
        sideList.setOrientation(LinearLayout.VERTICAL);
        sideList.setPadding(dp(act, 8), dp(act, 8), dp(act, 8), dp(act, 8));
        sideScroll.addView(sideList);
        mid.addView(sideScroll, new LinearLayout.LayoutParams(dp(act, 148), ViewGroup.LayoutParams.MATCH_PARENT));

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
            TextView layoutBtn = SettingsPanel.pillBtn(act, "Edit Layout", false, 0);
            layoutBtn.setOnClickListener(v -> {
                cb.onOpenLayoutEditor();
                dlg.dismiss();
            });
            footer.addView(layoutBtn, SettingsPanel.wrap());
            relabel.add(() -> layoutBtn.setText(Lang.t("Edit Layout")));

            TextView restartBtn = SettingsPanel.pillBtn(act, "Restart", false, WARN);
            restartBtn.setTextColor(WARN);
            LinearLayout.LayoutParams rlp = SettingsPanel.wrap();
            rlp.leftMargin = dp(act, 8);
            restartBtn.setOnClickListener(v -> {
                dlg.dismiss();
                cb.onRestartGame();
            });
            footer.addView(restartBtn, rlp);

            TextView exitBtn = SettingsPanel.pillBtn(act, "Exit Game", false, ERR);
            exitBtn.setTextColor(ERR);
            LinearLayout.LayoutParams elp = SettingsPanel.wrap();
            elp.leftMargin = dp(act, 8);
            exitBtn.setOnClickListener(v -> {
                dlg.dismiss();
                cb.onExitGame();
            });
            footer.addView(exitBtn, elp);
            relabel.add(() -> exitBtn.setText(Lang.t("Exit Game")));
        }

        View spacer = new View(act);
        footer.addView(spacer, new LinearLayout.LayoutParams(0, 1, 1f));

        TextView closeBtn = SettingsPanel.pillBtn(act, inGame ? "Resume" : "Done", true, 0);
        closeBtn.setPadding(dp(act, 22), dp(act, 9), dp(act, 22), dp(act, 9));
        closeBtn.setOnClickListener(v -> {
            if (cb != null) cb.onSettingsChanged();
            if (inGame && launchSnapshot != null && cb != null) {
                List<String> changed = settings.changedRestartLabels(launchSnapshot);
                if (ModsGate.get(act).restartNeeded()) changed.add("File Mods");
                if (!changed.isEmpty()) {
                    new AlertDialog.Builder(act)
                        .setTitle(Lang.t("Restart Required"))
                        .setMessage(Lang.f("The following settings require a restart to take effect:\n\n\u2022 %s"
                            + "\n\nRestart now or resume with current session settings?", joinLabels(changed)))
                        .setPositiveButton(Lang.t("Restart Now"), (d2, w) -> {
                            dlg.dismiss();
                            cb.onRestartGame();
                        })
                        .setNegativeButton(Lang.t("Resume Anyway"), (d2, w) -> dlg.dismiss())
                        .show();
                    return;
                }
            }
            dlg.dismiss();
        });
        footer.addView(closeBtn, SettingsPanel.wrap());
        relabel.add(() -> closeBtn.setText(Lang.t(inGame ? "Resume" : "Done")));
        outer.addView(footer, SettingsPanel.matchWrap());

        // Wire single-gate section switching (Cheats tab is in-game only; System is always last)
        final int[] visibleSections = inGame
            ? new int[] {
                SettingsPanel.SEC_DISPLAY, SettingsPanel.SEC_GRAPHICS, SettingsPanel.SEC_PERFORMANCE,
                SettingsPanel.SEC_LSFG, SettingsPanel.SEC_AUDIO, SettingsPanel.SEC_CONTROLS,
                SettingsPanel.SEC_CHEATS, SettingsPanel.SEC_MODS, SettingsPanel.SEC_SYSTEM
              }
            : new int[] {
                SettingsPanel.SEC_DISPLAY, SettingsPanel.SEC_GRAPHICS, SettingsPanel.SEC_PERFORMANCE,
                SettingsPanel.SEC_LSFG, SettingsPanel.SEC_AUDIO, SettingsPanel.SEC_CONTROLS,
                SettingsPanel.SEC_MODS, SettingsPanel.SEC_SYSTEM
              };
        TextView[] sideBtns = new TextView[visibleSections.length];
        final int[] activePos = new int[] { 0 };
        final Runnable[] rebuildAll = new Runnable[1];

        SettingsPanel.HostCallbacks hostCb = new SettingsPanel.HostCallbacks() {
            @Override public void onSettingsChanged() {
                if (cb != null) cb.onSettingsChanged();
                updateRestartBanner.run();
            }
            @Override public void onRestartSettingChanged(String label) {
                updateRestartBanner.run();
            }
            @Override public void onRequestSwitchDriver() {}
            @Override public void onRequestPickDriverZip() {
                if (cb != null) cb.onRequestPickDriverZip();
            }
            @Override public void onRequestPrecompileFull() {}
            @Override public void onRequestPickLsfgDll() {
                if (cb != null) cb.onRequestPickLsfgDll();
            }
            @Override public void onCacheCleared() {
                updateRestartBanner.run();
            }
            @Override public void onLanguageChanged() {
                rebuildAll[0].run();
            }
        };

        Runnable rebuildCurrent = new Runnable() {
            @Override public void run() {
                final int savedY = bodyScroll.getScrollY();
                for (int i = 0; i < sideBtns.length; i++) {
                    boolean sel = (i == activePos[0]);
                    sideBtns[i].setBackground(sel ? SettingsPanel.roundBox(act, SEL_BG, 10, ACCENT) : null);
                    sideBtns[i].setTextColor(sel ? ACCENT : TEXT);
                    sideBtns[i].setTypeface(sel ? Typeface.DEFAULT_BOLD : Typeface.DEFAULT);
                }
                body.removeAllViews();
                SettingsPanel.buildSection(act, body, visibleSections[activePos[0]], settings, inGame, hostCb, this);
                updateRestartBanner.run();
                if (savedY > 0) {
                    bodyScroll.post(() -> bodyScroll.scrollTo(0, savedY));
                }
            }
        };

        for (int i = 0; i < visibleSections.length; i++) {
            final int pos = i;
            TextView tv = SettingsPanel.text(act, SettingsPanel.SECTION_TITLES[visibleSections[i]], 12.5f, TEXT, false);
            tv.setPadding(dp(act, 12), dp(act, 5), dp(act, 10), dp(act, 5));
            tv.setSingleLine(true);
            tv.setOnClickListener(v -> {
                activePos[0] = pos;
                bodyScroll.scrollTo(0, 0);
                rebuildCurrent.run();
            });
            LinearLayout.LayoutParams lp = SettingsPanel.matchWrap();
            if (i > 0) lp.topMargin = dp(act, 1);
            sideList.addView(tv, lp);
            sideBtns[i] = tv;
            relabel.add(() -> tv.setText(Lang.t(SettingsPanel.SECTION_TITLES[visibleSections[pos]])));
        }

        rebuildAll[0] = () -> {
            for (Runnable r : relabel) r.run();
            rebuildCurrent.run();
        };
        rebuildAll[0].run();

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

    private static String joinLabels(List<String> items) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < items.size(); i++) {
            if (i > 0) sb.append(", ");
            sb.append(Lang.t(items.get(i)));
        }
        return sb.toString();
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

    private static View divider(Context ctx) {
        View v = new View(ctx);
        v.setBackgroundColor(LINE);
        v.setLayoutParams(new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 1));
        return v;
    }

    private static int dp(Context ctx, int v) {
        return SettingsPanel.dp(ctx, v);
    }
}
