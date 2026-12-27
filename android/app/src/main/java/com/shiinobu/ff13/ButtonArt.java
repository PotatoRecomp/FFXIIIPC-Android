package com.shiinobu.ff13;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.ColorMatrix;
import android.graphics.ColorMatrixColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffXfermode;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;

/** Pictures of the touch buttons, and the small key caps that look like the key icons in the game's own prompts. */
final class ButtonArt {
    static final int GREEN = 0, RED = 1, BLUE = 2, GOLD = 3, SILVER = 4, STICK_BASE = 5, STICK_CAP = 6, DPAD = 7;

    private static final int CELL = 400, SIZE = 376, COLUMNS = 4;

    private static final int DIK_ESC = 0x01, DIK_1 = 0x02, DIK_0 = 0x0B, DIK_BACKSPACE = 0x0E, DIK_TAB = 0x0F,
        DIK_ENTER = 0x1C, DIK_CTRL = 0x1D, DIK_SHIFT = 0x2A, DIK_ALT = 0x38, DIK_SPACE = 0x39,
        DIK_UP = 0xC8, DIK_LEFT = 0xCB, DIK_RIGHT = 0xCD, DIK_DOWN = 0xD0;
    private static final String ROW_Q = "QWERTYUIOP", ROW_A = "ASDFGHJKL", ROW_Z = "ZXCVBNM";

    private final Bitmap atlas;
    private final Rect src = new Rect();
    private final RectF dst = new RectF();
    private final Path path = new Path();
    private final Paint picture = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
    private final Paint lit = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
    private final Paint fade = new Paint();
    private final Paint cap = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint ink = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint line = new Paint(Paint.ANTI_ALIAS_FLAG);

    ButtonArt(Context context) {
        Bitmap b = null;
        try {
            // by name: the class R has another package in Beta builds
            int id = context.getResources().getIdentifier("touch_buttons", "drawable", context.getPackageName());
            b = BitmapFactory.decodeResource(context.getResources(), id);
            if (b != null) b.setHasMipMap(true);
        } catch (OutOfMemoryError ignored) {
        }
        atlas = b;
        lit.setColorFilter(new ColorMatrixColorFilter(new ColorMatrix(new float[] {
            1.55f, 0, 0, 0, 18,
            0, 1.65f, 0, 0, 26,
            0, 0, 1.80f, 0, 38,
            0, 0, 0, 1, 0 })));
        fade.setXfermode(new PorterDuffXfermode(PorterDuff.Mode.DST_IN));
        ink.setTextAlign(Paint.Align.CENTER);
        ink.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD));
        line.setStyle(Paint.Style.STROKE);
        line.setStrokeCap(Paint.Cap.ROUND);
        line.setStrokeJoin(Paint.Join.ROUND);
    }

    boolean ready() { return atlas != null; }

    void draw(Canvas canvas, int cell, float cx, float cy, float r, int alpha) {
        draw(canvas, cell, cx, cy, r, alpha, picture);
    }

    /** The same picture with its crystal lit up. */
    void drawLit(Canvas canvas, int cell, float cx, float cy, float r, int alpha) {
        draw(canvas, cell, cx, cy, r, alpha, lit);
    }

    /** Lights up one arm of the D-pad. The light fades towards the middle of the cross. */
    void drawLitArm(Canvas canvas, float cx, float cy, float r, int dx, int dy, int alpha) {
        // the light starts where the arm leaves the middle, so it has no edge there
        fade.setShader(new LinearGradient(cx + dx * r * 0.36f, cy + dy * r * 0.36f, cx + dx * r * 0.70f, cy + dy * r * 0.70f,
            0x00000000, 0xFF000000, Shader.TileMode.CLAMP));
        float all = (float) Math.ceil(r * 1.05f);
        int layer = canvas.saveLayer(cx - all, cy - all, cx + all, cy + all, null);
        draw(canvas, DPAD, cx, cy, r, alpha, lit);
        canvas.drawPaint(fade);
        canvas.restoreToCount(layer);
    }

    private void draw(Canvas canvas, int cell, float cx, float cy, float r, int alpha, Paint paint) {
        int left = cell % COLUMNS * CELL + (CELL - SIZE) / 2, top = cell / COLUMNS * CELL + (CELL - SIZE) / 2;
        src.set(left, top, left + SIZE, top + SIZE);
        dst.set(cx - r, cy - r, cx + r, cy + r);
        paint.setAlpha(alpha);
        canvas.drawBitmap(atlas, src, dst, paint);
    }

    /** Name on the key cap, "" for the keys with a drawn sign, null for a key without a cap. */
    static String keyName(int dik) {
        switch (dik) {
            case DIK_ENTER: case DIK_BACKSPACE: case DIK_UP: case DIK_DOWN: case DIK_LEFT: case DIK_RIGHT: return "";
            case DIK_ESC:   return "Esc";
            case DIK_TAB:   return "Tab";
            case DIK_CTRL:  return "Ctrl";
            case DIK_SHIFT: return "Shift";
            case DIK_ALT:   return "Alt";
            case DIK_SPACE: return "Space";
            case DIK_0:     return "0";
            default:        break;
        }
        if (dik >= DIK_1 && dik < DIK_0) return String.valueOf(dik - DIK_1 + 1);
        if (dik >= 0x10 && dik < 0x10 + ROW_Q.length()) return ROW_Q.substring(dik - 0x10, dik - 0x0F);
        if (dik >= 0x1E && dik < 0x1E + ROW_A.length()) return ROW_A.substring(dik - 0x1E, dik - 0x1D);
        if (dik >= 0x2C && dik < 0x2C + ROW_Z.length()) return ROW_Z.substring(dik - 0x2C, dik - 0x2B);
        return null;
    }

    /** A key cap of height h around (cx, cy). */
    void drawKey(Canvas canvas, int dik, float cx, float cy, float h, int alpha) {
        String name = keyName(dik);
        if (name == null) return;
        ink.setTextSize(h * (name.length() > 1 ? 0.46f : 0.66f));
        float w = Math.max(h, ink.measureText(name) + h * 0.46f);
        float l = cx - w / 2f, t = cy - h / 2f, corner = h * 0.20f;
        int a = alpha << 24;
        cap.setColor(a | 0x23272E);
        canvas.drawRoundRect(l - h * 0.05f, t - h * 0.05f, l + w + h * 0.05f, t + h * 1.05f, corner, corner, cap);
        cap.setColor(a | 0x8D949D);
        canvas.drawRoundRect(l, t, l + w, t + h, corner, corner, cap);
        cap.setColor(a | 0xEEF1F4);
        canvas.drawRoundRect(l + h * 0.07f, t + h * 0.04f, l + w - h * 0.07f, t + h * 0.84f, corner * 0.8f, corner * 0.8f, cap);

        ink.setColor(a | 0x22262C);
        line.setColor(a | 0x22262C);
        line.setStrokeWidth(h * 0.085f);
        float my = t + h * 0.44f;
        if (!name.isEmpty()) {
            canvas.drawText(name, cx, my - (ink.descent() + ink.ascent()) / 2f, ink);
            return;
        }
        path.rewind();
        switch (dik) {
            case DIK_ENTER:
                path.moveTo(cx + h * 0.22f, my - h * 0.20f);
                path.lineTo(cx + h * 0.22f, my + h * 0.10f);
                path.lineTo(cx - h * 0.22f, my + h * 0.10f);
                head(cx - h * 0.22f, my + h * 0.10f, -1, 0, h * 0.13f);
                break;
            case DIK_BACKSPACE:
                ink.setTextSize(h * 0.38f);
                canvas.drawText("BS", cx, t + h * 0.41f, ink);
                arrow(cx, t + h * 0.62f, -1, 0, h * 0.24f, h * 0.11f);
                break;
            case DIK_UP:    arrow(cx, my, 0, -1, h * 0.22f, h * 0.15f); break;
            case DIK_DOWN:  arrow(cx, my, 0, 1, h * 0.22f, h * 0.15f);  break;
            case DIK_LEFT:  arrow(cx, my, -1, 0, h * 0.22f, h * 0.15f); break;
            default:        arrow(cx, my, 1, 0, h * 0.22f, h * 0.15f);  break;
        }
        canvas.drawPath(path, line);
    }

    private void arrow(float cx, float cy, int dx, int dy, float half, float size) {
        path.moveTo(cx - dx * half, cy - dy * half);
        path.lineTo(cx + dx * half, cy + dy * half);
        head(cx + dx * half, cy + dy * half, dx, dy, size);
    }

    private void head(float x, float y, int dx, int dy, float size) {
        path.moveTo(x - dx * size - dy * size, y - dy * size - dx * size);
        path.lineTo(x, y);
        path.lineTo(x - dx * size + dy * size, y - dy * size + dx * size);
    }
}
