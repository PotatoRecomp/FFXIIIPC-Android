package com.ff13recomp.app;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.os.Handler;
import android.os.Looper;
import android.view.MotionEvent;
import android.view.View;

/**
 * Lightweight native Android touch gamepad + live FPS HUD overlaid on top of SDLActivity.
 * Covers the full physical display (including 20:9 side margins) with zero D3D9/Vulkan overhead.
 */
public class TouchOverlayView extends View {
    private static final int BTN_A     = 1 << 0; // Enter (Confirm)
    private static final int BTN_B     = 1 << 1; // Backspace (Cancel)
    private static final int BTN_X     = 1 << 2; // X (Map / Gestalt)
    private static final int BTN_Y     = 1 << 3; // E (Menu / Execute)
    private static final int BTN_LB    = 1 << 4; // Tab (Paradigm Shift)
    private static final int BTN_RB    = 1 << 5; // C (Libra / Intel)
    private static final int BTN_SKIP  = 1 << 6; // 1 (Skip / Navi)
    private static final int BTN_PAUSE = 1 << 7; // 0 (Pause)

    private static final class Btn {
        final String label;
        final int bit;
        final int color;
        float cx, cy, r;
        Btn(String label, int bit, int color) {
            this.label = label;
            this.bit = bit;
            this.color = color;
        }
    }

    private final Btn[] buttons = new Btn[] {
        new Btn("A",     BTN_A,     0xFF38C858),
        new Btn("B",     BTN_B,     0xFFE84848),
        new Btn("X",     BTN_X,     0xFF4890F0),
        new Btn("Y",     BTN_Y,     0xFFF0C838),
        new Btn("LB",    BTN_LB,    0xFF9EB0CC),
        new Btn("RB",    BTN_RB,    0xFF9EB0CC),
        new Btn("SKIP",  BTN_SKIP,  0xFFBAC8DC),
        new Btn("PAUSE", BTN_PAUSE, 0xFFDCE6F4),
    };

    private float stickCx, stickCy, stickR;
    private float stickX = 0f, stickY = 0f;
    private int btnMask = 0;

    private final RectF hudToggleRect = new RectF();
    private final RectF fpsRect = new RectF();
    private boolean showControls = true;
    private float currentFps = 0f;

    // Active pointer tracking (up to 10 fingers)
    private static final int MAX_PTRS = 10;
    private final int[] ptrId = new int[MAX_PTRS];
    private final int[] ptrRole = new int[MAX_PTRS]; // 0=none, 1=stick, 2=btn, 3=camera
    private final int[] ptrBtn = new int[MAX_PTRS];
    private final float[] ptrX = new float[MAX_PTRS];
    private final float[] ptrY = new float[MAX_PTRS];
    private final float[] ptrPrevX = new float[MAX_PTRS];
    private final float[] ptrPrevY = new float[MAX_PTRS];

    private final Paint fillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint strokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint hudBgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint fpsTextPaint = new Paint(Paint.ANTI_ALIAS_FLAG);

    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Runnable fpsTicker = new Runnable() {
        @Override
        public void run() {
            currentFps = FF13Activity.nativeGetFps();
            invalidate();
            handler.postDelayed(this, 400);
        }
    };

    public TouchOverlayView(Context context) {
        super(context);
        for (int i = 0; i < MAX_PTRS; i++) ptrId[i] = -1;

        fillPaint.setStyle(Paint.Style.FILL);
        strokePaint.setStyle(Paint.Style.STROKE);
        textPaint.setColor(Color.WHITE);
        textPaint.setTextAlign(Paint.Align.CENTER);
        textPaint.setFakeBoldText(true);

        hudBgPaint.setStyle(Paint.Style.FILL);
        hudBgPaint.setColor(0xA00A101E);

        fpsTextPaint.setColor(0xFF60F080);
        fpsTextPaint.setFakeBoldText(true);
    }

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        handler.removeCallbacks(fpsTicker);
        handler.postDelayed(fpsTicker, 400);
    }

    @Override
    protected void onDetachedFromWindow() {
        handler.removeCallbacks(fpsTicker);
        super.onDetachedFromWindow();
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        if (w <= 0 || h <= 0) return;

        float u = (float) h; // base unit = screen height so all circles stay round
        float marginX = u * 0.14f;

        // Left virtual analog stick (bottom-left)
        stickR = u * 0.155f;
        stickCx = marginX + stickR * 0.72f;
        stickCy = h - u * 0.27f;

        // Right face buttons diamond (bottom-right)
        float br = u * 0.072f;
        float dcx = w - marginX - u * 0.14f;
        float dcy = h - u * 0.29f;
        float spread = u * 0.135f;
        setBtn(0, dcx,          dcy + spread, br); // A (bottom)
        setBtn(1, dcx + spread, dcy,          br); // B (right)
        setBtn(2, dcx - spread, dcy,          br); // X (left)
        setBtn(3, dcx,          dcy - spread, br); // Y (top)

        // Shoulders & system buttons (top bar)
        float sr = u * 0.056f;
        setBtn(4, marginX + sr * 0.5f,     u * 0.20f, sr); // LB
        setBtn(5, w - marginX - sr * 0.5f, u * 0.20f, sr); // RB

        float mr = u * 0.048f;
        setBtn(6, w * 0.5f - u * 0.14f, u * 0.085f, mr); // SKIP
        setBtn(7, w * 0.5f + u * 0.14f, u * 0.085f, mr); // PAUSE

        // Top-left FPS pill & top-right HUD toggle pill
        float pad = u * 0.02f;
        fpsRect.set(pad, pad, pad + u * 0.24f, pad + u * 0.068f);
        hudToggleRect.set(w - pad - u * 0.14f, pad, w - pad, pad + u * 0.068f);
        fpsTextPaint.setTextSize(u * 0.038f);
    }

    private void setBtn(int i, float cx, float cy, float r) {
        buttons[i].cx = cx;
        buttons[i].cy = cy;
        buttons[i].r = r;
    }

    private int hitButton(float x, float y) {
        if (!showControls) return -1;
        for (int i = 0; i < buttons.length; i++) {
            float dx = x - buttons[i].cx;
            float dy = y - buttons[i].cy;
            float hr = buttons[i].r * 1.30f;
            if (dx * dx + dy * dy <= hr * hr) return i;
        }
        return -1;
    }

    private boolean hitStick(float x, float y) {
        if (!showControls) return false;
        float dx = x - stickCx;
        float dy = y - stickCy;
        float hr = stickR * 1.45f;
        return dx * dx + dy * dy <= hr * hr;
    }

    private int findSlotById(int id) {
        for (int i = 0; i < MAX_PTRS; i++) if (ptrId[i] == id) return i;
        return -1;
    }

    private int allocSlot(int id) {
        int s = findSlotById(id);
        if (s >= 0) return s;
        for (int i = 0; i < MAX_PTRS; i++) {
            if (ptrId[i] == -1) { ptrId[i] = id; return i; }
        }
        return -1;
    }

    @Override
    public boolean onTouchEvent(MotionEvent ev) {
        int action = ev.getActionMasked();
        int idx = ev.getActionIndex();
        int id = ev.getPointerId(idx);
        int camDx = 0, camDy = 0;

        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                float x = ev.getX(idx), y = ev.getY(idx);
                if (hudToggleRect.contains(x, y)) {
                    showControls = !showControls;
                    if (!showControls) {
                        for (int i = 0; i < MAX_PTRS; i++) { ptrId[i] = -1; ptrRole[i] = 0; }
                        stickX = stickY = 0f;
                        btnMask = 0;
                        FF13Activity.nativeSetTouchInput(0f, 0f, 0, 0, 0);
                    }
                    invalidate();
                    return true;
                }
                int slot = allocSlot(id);
                if (slot >= 0) {
                    ptrX[slot] = ptrPrevX[slot] = x;
                    ptrY[slot] = ptrPrevY[slot] = y;
                    int bi = hitButton(x, y);
                    if (bi >= 0) {
                        ptrRole[slot] = 2;
                        ptrBtn[slot] = bi;
                    } else if (hitStick(x, y)) {
                        ptrRole[slot] = 1;
                        ptrBtn[slot] = -1;
                    } else {
                        ptrRole[slot] = 3;
                        ptrBtn[slot] = -1;
                    }
                }
                break;
            }
            case MotionEvent.ACTION_MOVE: {
                int count = ev.getPointerCount();
                for (int p = 0; p < count; p++) {
                    int slot = findSlotById(ev.getPointerId(p));
                    if (slot < 0) continue;
                    float x = ev.getX(p), y = ev.getY(p);
                    if (ptrRole[slot] == 3) {
                        camDx += (int) ((x - ptrX[slot]) * 0.35f);
                        camDy += (int) ((y - ptrY[slot]) * 0.35f);
                    }
                    ptrPrevX[slot] = ptrX[slot];
                    ptrPrevY[slot] = ptrY[slot];
                    ptrX[slot] = x;
                    ptrY[slot] = y;
                }
                break;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP: {
                int slot = findSlotById(id);
                if (slot >= 0) {
                    ptrId[slot] = -1;
                    ptrRole[slot] = 0;
                    ptrBtn[slot] = -1;
                }
                break;
            }
            case MotionEvent.ACTION_CANCEL: {
                for (int i = 0; i < MAX_PTRS; i++) {
                    ptrId[i] = -1;
                    ptrRole[i] = 0;
                    ptrBtn[i] = -1;
                }
                break;
            }
            default:
                break;
        }

        recomputeAndPush(camDx, camDy);
        invalidate();
        return true;
    }

    private void recomputeAndPush(int camDx, int camDy) {
        float sx = 0f, sy = 0f;
        int mask = 0;
        for (int i = 0; i < MAX_PTRS; i++) {
            if (ptrId[i] == -1) continue;
            if (ptrRole[i] == 1 && stickR > 1f) {
                float dx = (ptrX[i] - stickCx) / stickR;
                float dy = (ptrY[i] - stickCy) / stickR;
                float len = (float) Math.hypot(dx, dy);
                if (len > 1f) { dx /= len; dy /= len; }
                sx = dx;
                sy = dy;
            } else if (ptrRole[i] == 2) {
                int bi = hitButton(ptrX[i], ptrY[i]);
                if (bi >= 0) ptrBtn[i] = bi;
                if (ptrBtn[i] >= 0 && ptrBtn[i] < buttons.length) {
                    mask |= buttons[ptrBtn[i]].bit;
                }
            }
        }
        stickX = sx;
        stickY = sy;
        btnMask = mask;
        FF13Activity.nativeSetTouchInput(sx, sy, mask, camDx, camDy);
    }

    @Override
    protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        float h = getHeight();
        if (h <= 0f) return;

        // 1. Live FPS badge (always visible, top-left)
        float corner = h * 0.015f;
        canvas.drawRoundRect(fpsRect, corner, corner, hudBgPaint);
        if (currentFps >= 28f) fpsTextPaint.setColor(0xFF60F080);
        else if (currentFps >= 18f) fpsTextPaint.setColor(0xFFF0D050);
        else fpsTextPaint.setColor(0xFFFF7060);
        String fpsStr = String.format("FPS: %.1f", currentFps);
        float fpsBaseline = fpsRect.centerY() - (fpsTextPaint.descent() + fpsTextPaint.ascent()) * 0.5f;
        canvas.drawText(fpsStr, fpsRect.left + h * 0.022f, fpsBaseline, fpsTextPaint);

        // 2. HUD toggle pill (top-right)
        canvas.drawRoundRect(hudToggleRect, corner, corner, hudBgPaint);
        textPaint.setTextSize(h * 0.032f);
        textPaint.setColor(showControls ? 0xFFE8F0FF : 0xFF8899B0);
        float togBase = hudToggleRect.centerY() - (textPaint.descent() + textPaint.ascent()) * 0.5f;
        canvas.drawText(showControls ? "PAD" : "PAD OFF", hudToggleRect.centerX(), togBase, textPaint);

        if (!showControls) return;

        // 3. Left Virtual Analog Stick
        strokePaint.setStrokeWidth(Math.max(3f, h * 0.004f));
        fillPaint.setColor(0x38DCE8FF);
        strokePaint.setColor(0xA8DCE8FF);
        canvas.drawCircle(stickCx, stickCy, stickR, fillPaint);
        canvas.drawCircle(stickCx, stickCy, stickR, strokePaint);

        float kx = stickCx + stickX * stickR * 0.62f;
        float ky = stickCy + stickY * stickR * 0.62f;
        float kr = stickR * 0.40f;
        boolean stickActive = (stickX != 0f || stickY != 0f);
        fillPaint.setColor(stickActive ? 0xCCFFFFFF : 0x80C8DCFF);
        strokePaint.setColor(0xE0FFFFFF);
        canvas.drawCircle(kx, ky, kr, fillPaint);
        canvas.drawCircle(kx, ky, kr, strokePaint);

        // 4. Touch Buttons (A, B, X, Y, LB, RB, SKIP, PAUSE)
        for (Btn b : buttons) {
            boolean pressed = (btnMask & b.bit) != 0;
            int rgb = b.color & 0x00FFFFFF;
            fillPaint.setColor(((pressed ? 0xC8 : 0x58) << 24) | rgb);
            strokePaint.setColor(((pressed ? 0xFF : 0xC0) << 24) | rgb);
            canvas.drawCircle(b.cx, b.cy, b.r, fillPaint);
            canvas.drawCircle(b.cx, b.cy, b.r, strokePaint);

            float ts = b.r * (b.label.length() == 1 ? 0.95f : (b.label.length() <= 2 ? 0.68f : 0.44f));
            textPaint.setTextSize(ts);
            textPaint.setColor(pressed ? Color.WHITE : 0xEEFFFFFF);
            float base = b.cy - (textPaint.descent() + textPaint.ascent()) * 0.5f;
            canvas.drawText(b.label, b.cx, base, textPaint);
        }
    }
}
