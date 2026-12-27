package com.shiinobu.ff13;

import android.annotation.SuppressLint;
import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.os.SystemClock;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.TextView;

/**
 * The picture of the author while the game starts. It covers the seconds before the first frame of the game, which
 * would be black, and fades out as soon as that frame is there. The game never waits for it.
 */
@SuppressLint("ViewConstructor")
final class OpeningScreen extends FrameLayout {
    private static final long FADE_IN_MS = 450;
    private static final long FADE_OUT_MS = 400;
    /** On a phone that starts the game faster than this, the picture stays long enough to be seen. */
    private static final long MIN_SHOWN_MS = 1800;
    /** Never hide the game for longer, whatever happens. */
    private static final long MAX_MS = 20_000;
    private static final long POLL_MS = 40;

    private final Activity activity;
    private final ImageView picture;
    private final TextView note;
    private final float[] stats = new float[1];
    private final float[] frames = new float[1];
    private final long createdAt = SystemClock.elapsedRealtime();
    private Bitmap bitmap;
    private long shownAt;
    private boolean skipped;
    private boolean leaving;

    OpeningScreen(Activity activity) {
        super(activity);
        this.activity = activity;
        setBackgroundColor(Color.BLACK);
        picture = new ImageView(activity);
        picture.setScaleType(ImageView.ScaleType.CENTER_CROP);
        picture.setAlpha(0f);
        addView(picture, new LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        // the strip beside a front camera stays black, so the picture ends softly there
        addEdge(Gravity.LEFT, GradientDrawable.Orientation.LEFT_RIGHT);
        addEdge(Gravity.RIGHT, GradientDrawable.Orientation.RIGHT_LEFT);

        note = new TextView(activity);
        note.setText(Lang.t("Fan project, not a Square Enix product"));
        note.setTextColor(0x99C9D2E6);
        note.setTextSize(TypedValue.COMPLEX_UNIT_DIP, 11f);
        note.setAlpha(0f);
        LayoutParams lp = new LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        lp.bottomMargin = Math.round(12 * getResources().getDisplayMetrics().density);
        addView(note, lp);

        new Thread(this::load, "ff13-opening").start();
        postDelayed(this::poll, POLL_MS);
    }

    @SuppressLint("RtlHardcoded")
    private void addEdge(int side, GradientDrawable.Orientation from) {
        View v = new View(activity);
        v.setBackground(new GradientDrawable(from, new int[] { Color.BLACK, 0x99000000, 0x33000000, Color.TRANSPARENT }));
        addView(v, new LayoutParams(Math.round(120 * getResources().getDisplayMetrics().density),
            ViewGroup.LayoutParams.MATCH_PARENT, side));
    }

    private void load() {
        try {
            // by name: the class R has another package in Beta builds
            int id = getResources().getIdentifier("opening", "drawable", activity.getPackageName());
            Bitmap b = BitmapFactory.decodeResource(getResources(), id);
            activity.runOnUiThread(() -> show(b));
        } catch (Throwable t) { // no memory for a picture is no reason to stop the game
            Log.w("FF13Opening", "No opening picture: " + t);
        }
    }

    private void show(Bitmap b) {
        if (b == null || leaving) return;
        bitmap = b;
        shownAt = SystemClock.elapsedRealtime();
        picture.setImageBitmap(b);
        picture.animate().alpha(1f).setDuration(FADE_IN_MS).start();
        note.animate().alpha(1f).setDuration(FADE_IN_MS).start();
    }

    private static boolean gameHasPicture(float[] stats, float[] frames) {
        try {
            return FF13Activity.nativeGetTelemetry(stats, frames) > 0;
        } catch (UnsatisfiedLinkError e) {
            return true;
        }
    }

    private void poll() {
        if (leaving) return;
        long now = SystemClock.elapsedRealtime();
        boolean seen = shownAt == 0 || skipped || now - shownAt >= MIN_SHOWN_MS;
        if (now - createdAt > MAX_MS || (seen && gameHasPicture(stats, frames))) {
            leave();
        } else {
            postDelayed(this::poll, POLL_MS);
        }
    }

    private void leave() {
        leaving = true;
        animate().alpha(0f).setDuration(FADE_OUT_MS).withEndAction(() -> {
            ViewGroup parent = (ViewGroup) getParent();
            if (parent != null) parent.removeView(this);
            picture.setImageDrawable(null);
            if (bitmap != null) bitmap.recycle();
            bitmap = null;
        }).start();
    }

    /** A tap ends the minimum time. The buttons below get no touch until the picture is gone. */
    @SuppressLint("ClickableViewAccessibility")
    @Override
    public boolean onTouchEvent(MotionEvent e) {
        skipped = true;
        return true;
    }
}
