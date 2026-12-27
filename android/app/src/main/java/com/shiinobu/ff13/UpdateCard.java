package com.shiinobu.ff13;

import static com.shiinobu.ff13.SettingsPanel.*;

import android.app.Activity;
import android.content.res.ColorStateList;
import android.view.View;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;
import android.widget.Toast;

/** The card at the top of the launcher while there is a newer version. */
final class UpdateCard {
    private final Activity activity;
    private final LinearLayout card;
    private Updater.State shown;
    private TextView progressText;
    private ProgressBar progress;

    UpdateCard(Activity activity, LinearLayout page) {
        this.activity = activity;
        card = card(activity, page, null, null);
        card.setBackground(roundBox(activity, 0xFF14263A, 16, ACCENT));
        refresh();
    }

    void refresh() {
        Updater.State state = Updater.state();
        ReleaseInfo release = Updater.release();
        if (state == shown) {
            if (state == Updater.State.DOWNLOADING) showProgress();
            return;
        }
        boolean first = shown == null;
        shown = state;
        if (state == Updater.State.DOWNLOADING) activity.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else activity.getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (!first && Updater.askedByHand()) {
            if (state == Updater.State.LATEST) toast(Lang.f("You have the latest version (%s).", BuildConfig.VERSION_NAME));
            else if (state == Updater.State.AVAILABLE) toast(Lang.f("Version %s is available", release.version));
            else if (state == Updater.State.FAILED && release == null) toast(Lang.t(Updater.error()));
        }

        card.removeAllViews();
        progress = null;
        boolean visible = release != null && state != Updater.State.IDLE && state != Updater.State.CHECKING
            && state != Updater.State.LATEST;
        card.setVisibility(visible ? View.VISIBLE : View.GONE);
        if (!visible) return;

        card.addView(text(activity, Lang.f("Version %s is available", release.version), 15f, TEXT, true), matchWrap());
        switch (state) {
            case DOWNLOADING:
                progressText = line("", SUB);
                progress = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
                progress.setProgressTintList(ColorStateList.valueOf(ACCENT));
                card.addView(progress, matchWrap());
                showProgress();
                button("Cancel", false, v -> Updater.cancel());
                break;
            case INSTALLING:
                line(Lang.t("Confirm the installation. The app closes when it is done, then open it again."), TEXT);
                button("Install", true, v -> Updater.openConfirmation(activity));
                break;
            default:
                if (state == Updater.State.FAILED) line(Lang.t(Updater.error()), WARN);
                line(Lang.f("You have %s. Your game files, saves and settings stay.", BuildConfig.VERSION_NAME), SUB);
                if (!release.notes.isEmpty()) line(release.notes, TEXT);
                String label = Lang.t(state == Updater.State.FAILED ? "Try Again" : "Update Now");
                if (release.size > 0) label += " (" + (release.size + 500_000) / 1_000_000 + " MB)";
                button(label, true, v -> Updater.start(activity));
                break;
        }
    }

    private void showProgress() {
        if (progress == null) return;
        progress.setProgress(Updater.percent());
        progressText.setText(Lang.f("Downloading: %d%%", Updater.percent()));
    }

    private TextView line(String s, int color) {
        TextView view = text(activity, s, 13f, color, false);
        LinearLayout.LayoutParams lp = matchWrap();
        lp.topMargin = dp(activity, 6);
        card.addView(view, lp);
        return view;
    }

    private void button(String label, boolean primary, View.OnClickListener click) {
        TextView view = pillBtn(activity, label, primary, 0);
        view.setOnClickListener(click);
        LinearLayout.LayoutParams lp = matchWrap();
        lp.topMargin = dp(activity, 10);
        card.addView(view, lp);
    }

    private void toast(String s) { Toast.makeText(activity, s, Toast.LENGTH_LONG).show(); }
}
