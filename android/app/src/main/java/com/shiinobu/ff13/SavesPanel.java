package com.shiinobu.ff13;

import static com.shiinobu.ff13.SettingsPanel.*;

import android.app.Activity;
import android.app.AlertDialog;
import android.net.Uri;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.text.SimpleDateFormat;
import java.util.Collections;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * The Saves tab of the in-game menu: backup, restore, import and share, and one line per save, newest first.
 * The game keeps its saves in memory and could write over a changed file, so restore and import restart it.
 */
final class SavesPanel {
    private static final int SHORT_LIST = 4;
    private static final long MAX_IMPORT = 64L * 1024L * 1024L;
    private static boolean sShowAll = false;

    private SavesPanel() {}

    static void build(Activity act, LinearLayout parent, AppSettings s, HostCallbacks cb, Runnable refresh) {
        LinearLayout box = card(act, parent, "Save Games", "Restore and Import restart the game. Backups are in Saves_Backup.");

        TextView backup = pillBtn(act, "Back Up", false, 0);
        backup.setOnClickListener(v -> run(act, s, "Backup", () -> {
            File zip = s.saveStore(act).backup("");
            toast(act, zip == null ? Lang.t("No saves yet.") : Lang.f("Backed up to Saves_Backup/%s", zip.getName()));
            return zip == null ? "no saves" : zip.getName();
        }, null));
        TextView restore = pillBtn(act, "Restore", false, 0);
        restore.setOnClickListener(v -> chooseBackup(act, s, cb));
        TextView imp = pillBtn(act, "Import", false, 0);
        imp.setOnClickListener(v -> new AlertDialog.Builder(act)
            .setTitle(Lang.t("Import a save?"))
            .setMessage(Lang.t("Pick a save (.dat) or a backup (.zip). The present saves are backed up first.") + "\n\n" + restartWarning())
            .setPositiveButton(Lang.t("Import"), (d, w) -> cb.onRequestImportSave())
            .setNegativeButton(Lang.t("Cancel"), null)
            .show());
        TextView share = pillBtn(act, "Share", false, 0);
        share.setOnClickListener(v -> run(act, s, "Share", () -> {
            File zip = new SaveStore(s.savesDir(act), FF13Log.emptyShareDir(act)).backup("");
            if (zip == null) toast(act, Lang.t("No saves yet."));
            else FF13Log.shareZip(act, zip, "FF13 Saves", Lang.t("Share FF13 saves"));
            return zip == null ? "no saves" : zip.getName();
        }, null));
        LinearLayout buttons = new LinearLayout(act);
        buttons.setOrientation(LinearLayout.HORIZONTAL);
        TextView[] all = { backup, restore, imp, share };
        for (int i = 0; i < all.length; i++) buttons.addView(all[i], weight1(i > 0 ? dp(act, 6) : 0));
        LinearLayout.LayoutParams blp = matchWrap();
        blp.bottomMargin = dp(act, 6);
        box.addView(buttons, blp);

        List<SaveStore.Slot> slots = s.saveStore(act).slots();
        Collections.sort(slots, (a, b) -> Long.compare(b.modified, a.modified));
        if (slots.isEmpty()) box.addView(text(act, "No saves yet.", 12.5f, SUB, false));
        int shown = sShowAll ? slots.size() : Math.min(SHORT_LIST, slots.size());
        for (SaveStore.Slot slot : slots.subList(0, shown)) box.addView(row(act, slot), matchWrap());
        if (slots.size() <= SHORT_LIST) return;
        TextView more = pillBtn(act, sShowAll ? Lang.t("Show Fewer") : Lang.f("Show All (%s)", slots.size()), false, 0);
        more.setOnClickListener(v -> {
            sShowAll = !sShowAll;
            refresh.run();
        });
        LinearLayout.LayoutParams mlp = matchWrap();
        mlp.topMargin = dp(act, 6);
        box.addView(more, mlp);
    }

    private static LinearLayout row(Activity act, SaveStore.Slot slot) {
        boolean readable = slot.chapter != null;
        LinearLayout row = new LinearLayout(act);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(dp(act, 2), dp(act, 6), dp(act, 2), dp(act, 6));
        TextView number = text(act, Lang.f("Slot %s", slot.number()), 12.5f, TEXT, true);
        number.setMinWidth(dp(act, 58));
        row.addView(number, wrap());
        TextView place = text(act, !readable ? "This file cannot be read as a save."
            : slot.chapter + (slot.place.isEmpty() ? "" : " \u00B7 " + slot.place), 12f, readable ? SUB : WARN, false);
        place.setSingleLine(true);
        place.setEllipsize(TextUtils.TruncateAt.END);
        row.addView(place, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        TextView when = text(act, (readable ? slot.playTime + "  \u00B7  " : "") + formatTime(slot.modified), 12f, SUB, false);
        when.setPadding(dp(act, 10), 0, 0, 0);
        row.addView(when, wrap());
        return row;
    }

    private static void chooseBackup(Activity act, AppSettings s, HostCallbacks cb) {
        List<File> zips = s.saveStore(act).backups();
        if (zips.isEmpty()) {
            toast(act, Lang.t("No backups in Saves_Backup yet."));
            return;
        }
        String[] labels = new String[zips.size()];
        for (int i = 0; i < labels.length; i++) {
            File zip = zips.get(i);
            labels[i] = formatTime(zip.lastModified())
                + (zip.getName().contains("-before-") ? "\n" + Lang.t("automatic, before a restore or import") : "");
        }
        new AlertDialog.Builder(act)
            .setTitle(Lang.t("Restore which backup?"))
            .setItems(labels, (list, which) -> new AlertDialog.Builder(act)
                .setTitle(labels[which])
                .setMessage(Lang.t("The slots in this backup replace the present ones. The present saves are backed up first.")
                    + "\n\n" + restartWarning())
                .setPositiveButton(Lang.t("Restore"), (d, w) -> run(act, s, "Restore " + zips.get(which).getName(),
                    () -> s.saveStore(act).restore(zips.get(which)).toString(), cb::onRestartGame))
                .setNegativeButton(Lang.t("Cancel"), null)
                .show())
            .setNegativeButton(Lang.t("Cancel"), null)
            .show();
    }

    private static String restartWarning() {
        return Lang.t("The game restarts. Progress since your last save is lost.");
    }

    /** Copies the picked file and puts its saves in place. {@code done} runs only when that worked. */
    static void importSave(Activity act, AppSettings s, Uri uri, Runnable done) {
        run(act, s, "Import", () -> {
            File tmp = new File(act.getCacheDir(), "import-save.tmp");
            try {
                try (InputStream in = act.getContentResolver().openInputStream(uri);
                     FileOutputStream out = new FileOutputStream(tmp)) {
                    if (in == null) throw new IOException("Unable to open selected file");
                    byte[] buf = new byte[65536];
                    long total = 0;
                    for (int n; (n = in.read(buf)) > 0; ) {
                        total += n;
                        if (total > MAX_IMPORT) throw new IOException("This file is too large for saves");
                        out.write(buf, 0, n);
                    }
                }
                return s.saveStore(act).importFile(tmp, displayName(act, uri)).toString();
            } finally {
                tmp.delete();
            }
        }, done);
    }

    /** Returns what happened, for the log. */
    private interface Action { String run() throws Exception; }

    /** {@code then} follows only when the action worked. */
    private static void run(Activity act, AppSettings s, String name, Action action, Runnable then) {
        try {
            FF13Log.logEvent(act, s, "SAVES", name + ": " + action.run());
        } catch (Exception e) {
            FF13Log.logEvent(act, s, "SAVES ERROR", name + ": " + e.getMessage());
            toast(act, Lang.f("Failed: %s", Lang.msg(e.getMessage())));
            return;
        }
        if (then != null) then.run();
    }

    private static void toast(Activity act, String text) {
        Toast.makeText(act, text, Toast.LENGTH_LONG).show();
    }

    private static String formatTime(long ms) {
        return new SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.US).format(new Date(ms));
    }

    /** The file name of something picked with the system file picker. */
    static String displayName(Activity act, Uri uri) {
        String name = "";
        try (android.database.Cursor cur = act.getContentResolver().query(
                uri, new String[] { android.provider.OpenableColumns.DISPLAY_NAME }, null, null, null)) {
            if (cur != null && cur.moveToFirst() && cur.getString(0) != null) name = cur.getString(0);
        } catch (Exception ignored) {}
        if (name.isEmpty() && uri.getLastPathSegment() != null) name = new File(uri.getLastPathSegment()).getName();
        return name;
    }
}
