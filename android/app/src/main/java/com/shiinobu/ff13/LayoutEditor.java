package com.shiinobu.ff13;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;
import java.util.HashMap;
import java.util.Map;

/**
 * Interactive floating Touch Layout Editor toolbar overlaid on TouchOverlayView.
 * Lets the player drag controls, pinch or slide to resize, adjust opacity, hide/show
 * individual buttons, switch presets, toggle Fixed/Dynamic left stick, and save/cancel.
 */
public final class LayoutEditor {
    public interface Host {
        void onEditorClosed();
    }

    private static final int SIZE_MIN = 55;
    private static final int SIZE_MAX = 175;
    private static final int OP_MIN = 15;
    private static final int OP_MAX = 100;
    private static final String[] PRESETS = new String[] { "full", "compact", "minimal" };

    private final Activity activity;
    private final TouchOverlayView touch;
    private final AppSettings settings;
    private final Host host;

    private final Map<TextView, String> labels = new HashMap<>();
    private final FrameLayout root;
    private final LinearLayout panel;
    private final TextView selectionChip;
    private final TextView hideChip;
    private final TextView sizeValue;
    private final TextView opacityValue;
    private final TextView presetChip;
    private final TextView stickChip;
    private final TextView snapChip;
    private final SeekBar sizeSeek;
    private final SeekBar opacitySeek;

    private boolean open = false;
    private boolean atBottom = false;
    private boolean quiet = false;
    private int presetIdx = 0;

    private String backupLayout = "";
    private float backupScale = 1.0f;
    private float backupOpacity = 0.72f;
    private boolean backupDyn = false;

    public LayoutEditor(Activity activity, TouchOverlayView touch, AppSettings settings, Host host) {
        this.activity = activity;
        this.touch = touch;
        this.settings = settings;
        this.host = host;

        root = new FrameLayout(activity);
        root.setVisibility(View.GONE);

        panel = new LinearLayout(activity);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setPadding(dp(12), dp(8), dp(12), dp(8));
        panel.setBackground(makeBox(0xF0101828, 0xFF3A5278, dp(12)));
        panel.setClickable(true);

        // Row 1: Title, selection badge, Hide chip, hint, top/bottom flip
        LinearLayout r1 = new LinearLayout(activity);
        r1.setGravity(Gravity.CENTER_VERTICAL);

        TextView title = makeText("Layout Editor", 13, 0xFFFFFFFF, true);
        r1.addView(title);

        selectionChip = makeChip("All Controls", 0xFF1F3354, null);
        r1.addView(selectionChip, margins(dp(8), 0));

        hideChip = makeChip("Hide", 0xFF283448, v -> {
            String key = touch.selectedKey();
            if (touch.canHide(key)) {
                touch.setHidden(key, !touch.isHidden(key));
                refreshHideChip(key, touch.isHidden(key), true);
            }
        });
        hideChip.setVisibility(View.GONE);
        r1.addView(hideChip, margins(dp(6), 0));

        TextView hint = makeText("Drag to move \u00B7 Pinch to resize", 11, 0xFF9EB0CC, false);
        hint.setGravity(Gravity.END);
        r1.addView(hint, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        TextView flip = makeChip("\u21C5", 0xFF283448, v -> place(!atBottom));
        r1.addView(flip, margins(dp(8), 0));
        panel.addView(r1);

        // Row 2: Size and Opacity sliders
        LinearLayout r2 = new LinearLayout(activity);
        r2.setGravity(Gravity.CENTER_VERTICAL);
        r2.setPadding(0, dp(6), 0, dp(6));

        sizeSeek = new SeekBar(activity);
        sizeSeek.setMax((SIZE_MAX - SIZE_MIN) / 5);
        sizeValue = makeText("100%", 11, 0xFFE0ECFF, true);

        opacitySeek = new SeekBar(activity);
        opacitySeek.setMax((OP_MAX - OP_MIN) / 5);
        opacityValue = makeText("72%", 11, 0xFFE0ECFF, true);

        r2.addView(makeSliderGroup("Size", sizeSeek, sizeValue), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        LinearLayout.LayoutParams opLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        opLp.leftMargin = dp(14);
        r2.addView(makeSliderGroup("Opacity", opacitySeek, opacityValue), opLp);
        panel.addView(r2);

        sizeSeek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar sb, int p, boolean fromUser) {
                int pct = SIZE_MIN + p * 5;
                sizeValue.setText(pct + "%");
                if (fromUser && !quiet) touch.setSelectedOrGlobalScale(pct / 100f);
            }
            @Override public void onStartTrackingTouch(SeekBar sb) {}
            @Override public void onStopTrackingTouch(SeekBar sb) {}
        });

        opacitySeek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar sb, int p, boolean fromUser) {
                int pct = OP_MIN + p * 5;
                opacityValue.setText(pct + "%");
                if (fromUser && !quiet) touch.setOpacity(pct / 100f);
            }
            @Override public void onStartTrackingTouch(SeekBar sb) {}
            @Override public void onStopTrackingTouch(SeekBar sb) {}
        });

        // Row 3: Preset, Stick mode, Reset, spacer, Cancel, Save
        LinearLayout r3 = new LinearLayout(activity);
        r3.setGravity(Gravity.CENTER_VERTICAL);

        presetChip = makeChip("Preset: Full", 0xFF283448, null);
        presetChip.setOnClickListener(v -> {
            presetIdx = (presetIdx + 1) % PRESETS.length;
            String p = PRESETS[presetIdx];
            touch.applyPreset(p);
            presetChip.setText(Lang.f("Preset: %s", Lang.t(cap(p))));
        });
        r3.addView(presetChip);

        stickChip = makeChip("L-Stick: Fixed", 0xFF283448, null);
        stickChip.setOnClickListener(v -> {
            boolean next = !touch.isLeftStickDynamic();
            touch.setLeftStickDynamic(next);
            stickChip.setText(Lang.t(next ? "L-Stick: Dynamic" : "L-Stick: Fixed"));
        });
        r3.addView(stickChip, margins(dp(6), 0));

        snapChip = makeChip("Snap: On", 0xFF283448, null);
        snapChip.setOnClickListener(v -> {
            settings.setTouchSnap(!settings.touchSnap());
            showSnap();
        });
        r3.addView(snapChip, margins(dp(6), 0));

        TextView resetChip = makeChip("Reset", 0xFF3C2830, v -> touch.resetSelectedOrAll());
        r3.addView(resetChip, margins(dp(6), 0));

        View spacer = new View(activity);
        r3.addView(spacer, new LinearLayout.LayoutParams(0, 1, 1f));

        TextView cancelChip = makeChip("Cancel", 0xFF303846, v -> cancel());
        r3.addView(cancelChip, margins(dp(6), 0));

        TextView saveChip = makeChip("Save", 0xFF256B3E, v -> save());
        r3.addView(saveChip, margins(dp(6), 0));

        panel.addView(r3);
        place(false);
    }

    public View view() { return root; }
    public boolean isOpen() { return open; }

    public void open() {
        if (open) return;
        open = true;
        // Built once with the activity: re-label in case the language changed since then.
        for (Map.Entry<TextView, String> e : labels.entrySet()) e.getKey().setText(Lang.t(e.getValue()));
        backupLayout = touch.exportLayoutJson();
        backupScale = settings.touchScale();
        backupOpacity = touch.getOpacity();
        backupDyn = touch.isLeftStickDynamic();

        String curPreset = settings.touchPreset();
        presetIdx = 0;
        for (int i = 0; i < PRESETS.length; i++) if (PRESETS[i].equals(curPreset)) presetIdx = i;
        presetChip.setText(Lang.f("Preset: %s", Lang.t(cap(PRESETS[presetIdx]))));
        stickChip.setText(Lang.t(backupDyn ? "L-Stick: Dynamic" : "L-Stick: Fixed"));
        showSnap();

        syncSliders(touch.currentEditScale(), touch.getOpacity());
        touch.setEditMode(true);
        root.setVisibility(View.VISIBLE);
        root.bringToFront();
    }

    public void onSelectionChanged(String key, String label, float scale, boolean hidden, boolean canHide) {
        if (!open) return;
        selectionChip.setText(Lang.t(label));
        refreshHideChip(key, hidden, canHide);
        syncSliders(scale, touch.getOpacity());
    }

    public void onDragStateChanged(boolean dragging) {
        if (!open) return;
        panel.setAlpha(dragging ? 0.35f : 1.0f);
    }

    private void showSnap() {
        boolean on = settings.touchSnap();
        snapChip.setText(Lang.t(on ? "Snap: On" : "Snap: Off"));
        touch.setSnap(on);
    }

    private void refreshHideChip(String key, boolean hidden, boolean canHide) {
        if (canHide) {
            hideChip.setVisibility(View.VISIBLE);
            hideChip.setText(Lang.t(hidden ? "Show" : "Hide"));
        } else {
            hideChip.setVisibility(View.GONE);
        }
    }

    private void syncSliders(float scale, float op) {
        quiet = true;
        int sp = Math.max(0, Math.min((SIZE_MAX - SIZE_MIN) / 5, Math.round((scale * 100f - SIZE_MIN) / 5f)));
        int opp = Math.max(0, Math.min((OP_MAX - OP_MIN) / 5, Math.round((op * 100f - OP_MIN) / 5f)));
        sizeSeek.setProgress(sp);
        sizeValue.setText((SIZE_MIN + sp * 5) + "%");
        opacitySeek.setProgress(opp);
        opacityValue.setText((OP_MIN + opp * 5) + "%");
        quiet = false;
    }

    private void save() {
        settings.setTouchLayoutJson(touch.exportLayoutJson());
        settings.setTouchOpacity(touch.getOpacity());
        settings.setLeftStickDynamic(touch.isLeftStickDynamic());
        settings.setTouchPreset(PRESETS[presetIdx]);
        close();
    }

    public void cancel() {
        touch.loadLayoutJson(backupLayout);
        touch.setOpacity(backupOpacity);
        touch.setLeftStickDynamic(backupDyn);
        settings.setTouchScale(backupScale);
        close();
    }

    private void close() {
        open = false;
        panel.setAlpha(1.0f);
        touch.setEditMode(false);
        root.setVisibility(View.GONE);
        if (host != null) host.onEditorClosed();
    }

    private void place(boolean bottom) {
        atBottom = bottom;
        root.removeAllViews();
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.WRAP_CONTENT,
            bottom ? Gravity.BOTTOM : Gravity.TOP
        );
        int m = dp(10);
        lp.setMargins(m, m, m, m);
        root.addView(panel, lp);
    }

    private LinearLayout makeSliderGroup(String label, SeekBar bar, TextView val) {
        LinearLayout row = new LinearLayout(activity);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.addView(makeText(label, 11, 0xFFC0D0E8, false));
        row.addView(bar, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        row.addView(val);
        return row;
    }

    private TextView makeText(String s, int sp, int color, boolean bold) {
        TextView tv = new TextView(activity);
        labels.put(tv, s);
        tv.setTextSize(sp);
        tv.setTextColor(color);
        if (bold) tv.setTypeface(Typeface.DEFAULT_BOLD);
        return tv;
    }

    private TextView makeChip(String s, int bg, View.OnClickListener l) {
        TextView tv = makeText(s, 12, 0xFFFFFFFF, true);
        tv.setPadding(dp(10), dp(5), dp(10), dp(5));
        tv.setBackground(makeBox(bg, 0xFF4D668F, dp(8)));
        if (l != null) tv.setOnClickListener(l);
        return tv;
    }

    private static GradientDrawable makeBox(int fill, int stroke, int radius) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setStroke(2, stroke);
        d.setCornerRadius(radius);
        return d;
    }

    private LinearLayout.LayoutParams margins(int left, int top) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.leftMargin = left;
        lp.topMargin = top;
        return lp;
    }

    private int dp(int v) {
        return Math.round(v * activity.getResources().getDisplayMetrics().density);
    }

    private static String cap(String s) {
        return s.isEmpty() ? s : (Character.toUpperCase(s.charAt(0)) + s.substring(1));
    }
}
