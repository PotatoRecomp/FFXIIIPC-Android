package com.ff13recomp.app;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.os.Handler;
import android.os.Looper;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import java.util.Locale;
import org.json.JSONObject;

/**
 * Full native Android touch gamepad + live FPS/LSFG telemetry HUD + interactive Layout Editor surface.
 * Covers the full physical display (including 20:9 side margins) with zero D3D9/Vulkan overhead.
 */
public class TouchOverlayView extends View {
    public interface Listener {
        void onOpenMenu();
        void onEditSelectionChanged(String key, String label, float scale, boolean hidden, boolean canHide);
        void onEditDragStateChanged(boolean dragging);
    }

    public static final float MIN_SCALE = 0.55f;
    public static final float MAX_SCALE = 1.75f;

    // Button bit indices (must match runtime/platform/touch_layout.h)
    public static final int BIT_A          = 0;
    public static final int BIT_B          = 1;
    public static final int BIT_X          = 2;
    public static final int BIT_Y          = 3;
    public static final int BIT_LB         = 4;
    public static final int BIT_RB         = 5;
    public static final int BIT_SELECT     = 6;
    public static final int BIT_START      = 7;
    public static final int BIT_DPAD_UP    = 8;
    public static final int BIT_DPAD_DOWN  = 9;
    public static final int BIT_DPAD_LEFT  = 10;
    public static final int BIT_DPAD_RIGHT = 11;
    public static final int BIT_LT         = 12;
    public static final int BIT_RT         = 13;
    public static final int BIT_L3         = 14;
    public static final int BIT_R3         = 15;

    static final int KIND_LSTICK = 0;
    static final int KIND_RSTICK = 1;
    static final int KIND_DPAD   = 2;
    static final int KIND_BUTTON = 3;

    static final class Control {
        final String key;
        final String label;
        final int kind;
        final int bit; // valid when kind == KIND_BUTTON
        final int color;
        final float defX, defY, defR; // normalized: x in [0..1] of width, y in [0..1] of height, r in fraction of height
        float nx, ny;   // current normalized center
        float scale = 1.0f;
        boolean hidden = false;

        // Cached pixel geometry
        float cx, cy, r;

        Control(String key, String label, int kind, int bit, int color, float defX, float defY, float defR) {
            this.key = key;
            this.label = label;
            this.kind = kind;
            this.bit = bit;
            this.color = color;
            this.defX = defX;
            this.defY = defY;
            this.defR = defR;
            this.nx = defX;
            this.ny = defY;
        }
    }

    private final Control[] controls = new Control[] {
        // Sticks & D-Pad cluster
        new Control("lstick", "L-Stick", KIND_LSTICK, -1, 0xDCE8FF, 0.12f, 0.72f, 0.145f),
        new Control("rstick", "R-Stick", KIND_RSTICK, -1, 0xB8D4F8, 0.72f, 0.80f, 0.115f),
        new Control("dpad",   "D-Pad",   KIND_DPAD,   -1, 0xC8D6EA, 0.27f, 0.80f, 0.125f),

        // Face buttons diamond
        new Control("btn_a", "A", KIND_BUTTON, BIT_A, 0x38C858, 0.875f, 0.78f, 0.068f),
        new Control("btn_b", "B", KIND_BUTTON, BIT_B, 0xE84848, 0.940f, 0.65f, 0.068f),
        new Control("btn_x", "X", KIND_BUTTON, BIT_X, 0x4890F0, 0.810f, 0.65f, 0.068f),
        new Control("btn_y", "Y", KIND_BUTTON, BIT_Y, 0xF0C838, 0.875f, 0.52f, 0.068f),

        // Shoulders & Triggers
        new Control("btn_lb", "LB", KIND_BUTTON, BIT_LB, 0x9EB0CC, 0.08f, 0.25f, 0.056f),
        new Control("btn_lt", "LT", KIND_BUTTON, BIT_LT, 0x7A94BA, 0.16f, 0.25f, 0.052f),
        new Control("btn_rb", "RB", KIND_BUTTON, BIT_RB, 0x9EB0CC, 0.92f, 0.25f, 0.056f),
        new Control("btn_rt", "RT", KIND_BUTTON, BIT_RT, 0x7A94BA, 0.84f, 0.25f, 0.052f),

        // Stick clicks
        new Control("btn_l3", "L3", KIND_BUTTON, BIT_L3, 0x98A8BE, 0.06f, 0.45f, 0.044f),
        new Control("btn_r3", "R3", KIND_BUTTON, BIT_R3, 0x98A8BE, 0.94f, 0.45f, 0.044f),

        // System buttons (top center)
        new Control("btn_skip",  "SKIP",  KIND_BUTTON, BIT_SELECT, 0xBAC8DC, 0.43f, 0.09f, 0.046f),
        new Control("btn_pause", "PAUSE", KIND_BUTTON, BIT_START,  0xDCE6F4, 0.57f, 0.09f, 0.046f),
    };

    private final AppSettings settings;
    private Listener listener;

    private float globalScale = 1.0f;
    private float globalOpacity = 0.72f;
    private float cameraSens = 1.0f;
    private int   touchShowMode = AppSettings.TOUCH_MODE_AUTO;
    private boolean showFpsHud = true;
    private boolean leftStickDynamic = false;
    private int manualPadOverride = 0; // 0=follow settings, 1=force show, -1=force hide
    private boolean physicalPadActive = false;

    // Live input state
    private float lstickX = 0f, lstickY = 0f;
    private float lstickDynCx = 0f, lstickDynCy = 0f;
    private boolean lstickDynActive = false;
    private float rstickX = 0f, rstickY = 0f;
    private int btnMask = 0;

    // Telemetry state
    private float currentFps = 0f;
    private float currentFrameMs = 0f;
    private float lsfgOutFps = 0f;
    private String gpuTag = "";
    private String lsfgStatus = "";
    private float deviceTempC = 0f;
    private int   thermalLevel = 0;

    // Top HUD rects
    private final RectF fpsRect = new RectF();
    private final RectF lsfgRect = new RectF();
    private final RectF padToggleRect = new RectF();
    private final RectF menuBtnRect = new RectF();

    // Active pointer tracking
    private static final int MAX_PTRS = 10;
    private final int[] ptrId = new int[MAX_PTRS];
    private final int[] ptrRole = new int[MAX_PTRS]; // 0=none, 1=lstick, 2=rstick, 3=dpad, 4=btn, 5=camera
    private final int[] ptrCtrl = new int[MAX_PTRS];
    private final float[] ptrX = new float[MAX_PTRS];
    private final float[] ptrY = new float[MAX_PTRS];

    // Layout editor state
    private boolean editMode = false;
    private int selectedIdx = -1;
    private int editDragPtr = -1;
    private int editPinchPtr = -1;
    private float editOffsetX = 0f, editOffsetY = 0f;
    private float editPinchStartDist = 0f;
    private float editPinchStartScale = 1f;

    private final Paint fillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint strokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint hudBgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint lsfgBgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint fpsTextPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint lsfgTextPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint subTextPaint = new Paint(Paint.ANTI_ALIAS_FLAG);

    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Runnable telemetryTicker = new Runnable() {
        @Override
        public void run() {
            currentFps = FF13Activity.nativeGetFps();
            currentFrameMs = FF13Activity.nativeGetFrameTimeMs();
            lsfgOutFps = FF13Activity.nativeGetLsfgOutputFps();
            lsfgStatus = FF13Activity.nativeGetLsfgStatus();
            if (gpuTag.isEmpty()) {
                gpuTag = FF13Activity.nativeGetGpuDriverName();
            }
            physicalPadActive = detectPhysicalGamepad();
            invalidate();
            handler.postDelayed(this, 400);
        }
    };

    public TouchOverlayView(Context context, AppSettings settings) {
        super(context);
        this.settings = settings;
        for (int i = 0; i < MAX_PTRS; i++) ptrId[i] = -1;

        fillPaint.setStyle(Paint.Style.FILL);
        strokePaint.setStyle(Paint.Style.STROKE);
        textPaint.setColor(Color.WHITE);
        textPaint.setTextAlign(Paint.Align.CENTER);
        textPaint.setFakeBoldText(true);

        hudBgPaint.setStyle(Paint.Style.FILL);
        hudBgPaint.setColor(0xA80A101E);

        lsfgBgPaint.setStyle(Paint.Style.FILL);
        lsfgBgPaint.setColor(0xB80B2034);

        fpsTextPaint.setColor(0xFF60F080);
        fpsTextPaint.setFakeBoldText(true);

        lsfgTextPaint.setColor(0xFF40E8FF);
        lsfgTextPaint.setFakeBoldText(true);

        subTextPaint.setColor(0xFFC0D4EE);

        reloadFromSettings();
    }

    public void setListener(Listener l) {
        this.listener = l;
    }

    public void setThermalInfo(float tempC, int level) {
        this.deviceTempC = tempC;
        this.thermalLevel = level;
    }

    public void clearTouchState() {
        clearAllPointers();
        invalidate();
    }

    public void reloadFromSettings() {
        globalScale = settings.touchScale();
        globalOpacity = settings.touchOpacity();
        cameraSens = settings.touchCameraSens();
        touchShowMode = settings.touchShowMode();
        showFpsHud = settings.showFps();
        leftStickDynamic = settings.leftStickDynamic();
        String json = settings.touchLayoutJson();
        if (json != null && !json.isEmpty()) {
            loadLayoutJson(json);
        } else {
            applyPreset(settings.touchPreset());
        }
        recomputeGeometry(getWidth(), getHeight());
        invalidate();
    }

    public boolean isControlsVisible() {
        if (editMode) return true;
        if (manualPadOverride > 0) return true;
        if (manualPadOverride < 0) return false;
        if (touchShowMode == AppSettings.TOUCH_MODE_HIDDEN) return false;
        if (touchShowMode == AppSettings.TOUCH_MODE_AUTO && physicalPadActive) return false;
        return true;
    }

    private boolean detectPhysicalGamepad() {
        if (FF13Activity.nativeHasPhysicalGamepad() != 0) return true;
        try {
            int[] ids = InputDevice.getDeviceIds();
            for (int id : ids) {
                InputDevice dev = InputDevice.getDevice(id);
                if (dev == null || dev.isVirtual()) continue;
                String nm = dev.getName() != null ? dev.getName().toLowerCase(Locale.US) : "";
                if (nm.contains("fpc") || nm.contains("fingerprint") || nm.contains("sensor")
                        || nm.contains("gpio") || nm.contains("headset") || nm.contains("pwrkey")) {
                    continue;
                }
                int src = dev.getSources();
                boolean isPad = (src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD;
                if (isPad) {
                    boolean[] has = dev.hasKeys(KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_BUTTON_B);
                    if (has.length >= 2 && has[0] && has[1]) return true;
                }
            }
        } catch (Exception ignored) {
        }
        return false;
    }

    // ---- Layout Presets & JSON persistence ----

    public void applyPreset(String preset) {
        for (Control c : controls) {
            c.nx = c.defX;
            c.ny = c.defY;
            c.scale = 1.0f;
            c.hidden = false;
        }
        if ("compact".equals(preset)) {
            setHidden("rstick", true);
            setHidden("btn_l3", true);
            setHidden("btn_r3", true);
        } else if ("minimal".equals(preset)) {
            setHidden("rstick", true);
            setHidden("dpad", true);
            setHidden("btn_lt", true);
            setHidden("btn_rt", true);
            setHidden("btn_l3", true);
            setHidden("btn_r3", true);
        }
        recomputeGeometry(getWidth(), getHeight());
        invalidate();
    }

    public String exportLayoutJson() {
        try {
            JSONObject root = new JSONObject();
            for (Control c : controls) {
                JSONObject o = new JSONObject();
                o.put("x", Math.round(c.nx * 10000f) / 10000.0);
                o.put("y", Math.round(c.ny * 10000f) / 10000.0);
                o.put("s", Math.round(c.scale * 1000f) / 1000.0);
                o.put("h", c.hidden);
                root.put(c.key, o);
            }
            return root.toString();
        } catch (Exception e) {
            return "";
        }
    }

    public void loadLayoutJson(String json) {
        for (Control c : controls) {
            c.nx = c.defX;
            c.ny = c.defY;
            c.scale = 1.0f;
            c.hidden = false;
        }
        if (json == null || json.isEmpty()) return;
        try {
            JSONObject root = new JSONObject(json);
            for (Control c : controls) {
                JSONObject o = root.optJSONObject(c.key);
                if (o == null) continue;
                c.nx = clamp((float) o.optDouble("x", c.defX), 0.03f, 0.97f);
                c.ny = clamp((float) o.optDouble("y", c.defY), 0.05f, 0.95f);
                c.scale = clamp((float) o.optDouble("s", 1.0), MIN_SCALE, MAX_SCALE);
                c.hidden = o.optBoolean("h", false);
            }
        } catch (Exception ignored) {
        }
        recomputeGeometry(getWidth(), getHeight());
        invalidate();
    }

    // ---- Layout Editor API ----

    public void setEditMode(boolean enabled) {
        editMode = enabled;
        editDragPtr = -1;
        editPinchPtr = -1;
        clearAllPointers();
        if (enabled) {
            selectedIdx = -1;
            notifySelection();
        }
        invalidate();
    }

    public boolean isEditMode() { return editMode; }

    public String selectedKey() {
        return (selectedIdx >= 0 && selectedIdx < controls.length) ? controls[selectedIdx].key : "";
    }

    public void setOpacity(float op) {
        globalOpacity = clamp(op, 0.15f, 1.0f);
        invalidate();
    }

    public float getOpacity() { return globalOpacity; }

    public void setLeftStickDynamic(boolean dyn) {
        leftStickDynamic = dyn;
        invalidate();
    }

    public boolean isLeftStickDynamic() { return leftStickDynamic; }

    public void setSelectedOrGlobalScale(float sc) {
        sc = clamp(sc, MIN_SCALE, MAX_SCALE);
        if (selectedIdx >= 0 && selectedIdx < controls.length) {
            controls[selectedIdx].scale = sc;
        } else {
            globalScale = sc;
        }
        recomputeGeometry(getWidth(), getHeight());
        invalidate();
    }

    public float currentEditScale() {
        if (selectedIdx >= 0 && selectedIdx < controls.length) {
            return controls[selectedIdx].scale;
        }
        return globalScale;
    }

    public boolean isHidden(String key) {
        for (Control c : controls) if (c.key.equals(key)) return c.hidden;
        return false;
    }

    public void setHidden(String key, boolean hidden) {
        for (Control c : controls) {
            if (c.key.equals(key)) {
                if ("lstick".equals(key) || "btn_a".equals(key)) return; // never hide core confirm/move
                c.hidden = hidden;
                break;
            }
        }
        invalidate();
    }

    public boolean canHide(String key) {
        return key != null && !key.isEmpty() && !"lstick".equals(key) && !"btn_a".equals(key);
    }

    public void resetSelectedOrAll() {
        if (selectedIdx >= 0 && selectedIdx < controls.length) {
            Control c = controls[selectedIdx];
            c.nx = c.defX;
            c.ny = c.defY;
            c.scale = 1.0f;
            c.hidden = false;
        } else {
            globalScale = 1.0f;
            globalOpacity = 0.72f;
            applyPreset("full");
        }
        recomputeGeometry(getWidth(), getHeight());
        notifySelection();
        invalidate();
    }

    private void notifySelection() {
        if (listener == null) return;
        if (selectedIdx >= 0 && selectedIdx < controls.length) {
            Control c = controls[selectedIdx];
            listener.onEditSelectionChanged(c.key, c.label, c.scale, c.hidden, canHide(c.key));
        } else {
            listener.onEditSelectionChanged("", "All Controls", globalScale, false, false);
        }
    }

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        handler.removeCallbacks(telemetryTicker);
        handler.postDelayed(telemetryTicker, 400);
    }

    @Override
    protected void onDetachedFromWindow() {
        handler.removeCallbacks(telemetryTicker);
        super.onDetachedFromWindow();
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        recomputeGeometry(w, h);
    }

    private void recomputeGeometry(int w, int h) {
        if (w <= 0 || h <= 0) return;
        float u = (float) h;
        for (Control c : controls) {
            c.cx = c.nx * w;
            c.cy = c.ny * h;
            c.r = c.defR * u * globalScale * c.scale;
        }
        float pad = u * 0.018f;
        float pillH = u * 0.072f;
        fpsRect.set(pad, pad, pad + u * 0.40f, pad + pillH);
        lsfgRect.set(fpsRect.right + pad * 0.45f, pad, fpsRect.right + pad * 0.45f + u * 0.25f, pad + pillH);
        float menuW = u * 0.095f;
        float padW = u * 0.135f;
        menuBtnRect.set(w - pad - menuW, pad, w - pad, pad + pillH);
        padToggleRect.set(menuBtnRect.left - pad * 0.7f - padW, pad, menuBtnRect.left - pad * 0.7f, pad + pillH);
        fpsTextPaint.setTextSize(u * 0.033f);
        lsfgTextPaint.setTextSize(u * 0.033f);
        subTextPaint.setTextSize(u * 0.023f);
    }

    private void clearAllPointers() {
        for (int i = 0; i < MAX_PTRS; i++) {
            ptrId[i] = -1;
            ptrRole[i] = 0;
            ptrCtrl[i] = -1;
        }
        lstickX = lstickY = 0f;
        rstickX = rstickY = 0f;
        lstickDynActive = false;
        btnMask = 0;
        FF13Activity.nativeSetTouchInput(0f, 0f, 0f, 0f, 0, 0, 0);
    }

    private int hitControl(float x, float y, boolean includeHidden) {
        for (int i = controls.length - 1; i >= 0; i--) {
            Control c = controls[i];
            if (!includeHidden && c.hidden) continue;
            float dx = x - c.cx;
            float dy = y - c.cy;
            float mult = (c.kind == KIND_LSTICK || c.kind == KIND_RSTICK || c.kind == KIND_DPAD) ? 1.25f : 1.28f;
            float hr = c.r * mult;
            if (dx * dx + dy * dy <= hr * hr) return i;
        }
        return -1;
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
        if (editMode) {
            return handleEditTouch(ev);
        }
        int action = ev.getActionMasked();
        int idx = ev.getActionIndex();
        int id = ev.getPointerId(idx);
        int camDx = 0, camDy = 0;

        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                float x = ev.getX(idx), y = ev.getY(idx);
                if (menuBtnRect.contains(x, y)) {
                    clearAllPointers();
                    if (listener != null) listener.onOpenMenu();
                    return true;
                }
                if (padToggleRect.contains(x, y)) {
                    boolean nextVis = !isControlsVisible();
                    manualPadOverride = nextVis ? 1 : -1;
                    if (!nextVis) clearAllPointers();
                    invalidate();
                    return true;
                }
                int slot = allocSlot(id);
                if (slot >= 0) {
                    ptrX[slot] = x;
                    ptrY[slot] = y;
                    int ci = isControlsVisible() ? hitControl(x, y, false) : -1;
                    if (ci >= 0) {
                        Control c = controls[ci];
                        ptrCtrl[slot] = ci;
                        if (c.kind == KIND_LSTICK) {
                            ptrRole[slot] = 1;
                            if (leftStickDynamic) {
                                lstickDynCx = x;
                                lstickDynCy = y;
                                lstickDynActive = true;
                            }
                        } else if (c.kind == KIND_RSTICK) {
                            ptrRole[slot] = 2;
                        } else if (c.kind == KIND_DPAD) {
                            ptrRole[slot] = 3;
                        } else {
                            ptrRole[slot] = 4;
                        }
                    } else if (isControlsVisible() && leftStickDynamic && x < getWidth() * 0.42f && y > getHeight() * 0.30f) {
                        ptrRole[slot] = 1;
                        ptrCtrl[slot] = 0;
                        lstickDynCx = x;
                        lstickDynCy = y;
                        lstickDynActive = true;
                    } else {
                        ptrRole[slot] = 5; // free-screen camera swipe
                        ptrCtrl[slot] = -1;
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
                    if (ptrRole[slot] == 5) {
                        camDx += (int) ((x - ptrX[slot]) * 0.35f * cameraSens);
                        camDy += (int) ((y - ptrY[slot]) * 0.35f * cameraSens);
                    }
                    ptrX[slot] = x;
                    ptrY[slot] = y;
                }
                break;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP: {
                int slot = findSlotById(id);
                if (slot >= 0) {
                    if (ptrRole[slot] == 1) lstickDynActive = false;
                    ptrId[slot] = -1;
                    ptrRole[slot] = 0;
                    ptrCtrl[slot] = -1;
                }
                break;
            }
            case MotionEvent.ACTION_CANCEL:
                clearAllPointers();
                break;
            default:
                break;
        }

        recomputeAndPush(camDx, camDy);
        invalidate();
        return true;
    }

    private boolean handleEditTouch(MotionEvent ev) {
        int action = ev.getActionMasked();
        int idx = ev.getActionIndex();
        int id = ev.getPointerId(idx);
        float w = Math.max(1f, (float) getWidth());
        float h = Math.max(1f, (float) getHeight());

        switch (action) {
            case MotionEvent.ACTION_DOWN: {
                float x = ev.getX(idx), y = ev.getY(idx);
                int hit = hitControl(x, y, true);
                selectedIdx = hit;
                editDragPtr = (hit >= 0) ? id : -1;
                editPinchPtr = -1;
                if (hit >= 0) {
                    editOffsetX = controls[hit].cx - x;
                    editOffsetY = controls[hit].cy - y;
                    if (listener != null) listener.onEditDragStateChanged(true);
                }
                notifySelection();
                invalidate();
                return true;
            }
            case MotionEvent.ACTION_POINTER_DOWN: {
                if (selectedIdx >= 0 && editDragPtr >= 0 && editPinchPtr < 0 && ev.getPointerCount() >= 2) {
                    int p0 = ev.findPointerIndex(editDragPtr);
                    if (p0 >= 0) {
                        editPinchPtr = id;
                        editPinchStartDist = (float) Math.hypot(ev.getX(idx) - ev.getX(p0), ev.getY(idx) - ev.getY(p0));
                        editPinchStartScale = controls[selectedIdx].scale;
                    }
                }
                return true;
            }
            case MotionEvent.ACTION_MOVE: {
                if (selectedIdx >= 0) {
                    Control c = controls[selectedIdx];
                    if (editDragPtr >= 0 && editPinchPtr >= 0) {
                        int p0 = ev.findPointerIndex(editDragPtr);
                        int p1 = ev.findPointerIndex(editPinchPtr);
                        if (p0 >= 0 && p1 >= 0 && editPinchStartDist > 10f) {
                            float dist = (float) Math.hypot(ev.getX(p1) - ev.getX(p0), ev.getY(p1) - ev.getY(p0));
                            c.scale = clamp(editPinchStartScale * (dist / editPinchStartDist), MIN_SCALE, MAX_SCALE);
                            recomputeGeometry(getWidth(), getHeight());
                            notifySelection();
                            invalidate();
                        }
                    } else if (editDragPtr >= 0) {
                        int p0 = ev.findPointerIndex(editDragPtr);
                        if (p0 >= 0) {
                            c.nx = clamp((ev.getX(p0) + editOffsetX) / w, 0.03f, 0.97f);
                            c.ny = clamp((ev.getY(p0) + editOffsetY) / h, 0.05f, 0.95f);
                            recomputeGeometry(getWidth(), getHeight());
                            invalidate();
                        }
                    }
                }
                return true;
            }
            case MotionEvent.ACTION_POINTER_UP:
                if (id == editPinchPtr) editPinchPtr = -1;
                else if (id == editDragPtr) editDragPtr = -1;
                return true;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL:
                editDragPtr = -1;
                editPinchPtr = -1;
                if (listener != null) listener.onEditDragStateChanged(false);
                invalidate();
                return true;
            default:
                return true;
        }
    }

    private void recomputeAndPush(int camDx, int camDy) {
        float lsx = 0f, lsy = 0f;
        float rsx = 0f, rsy = 0f;
        int mask = 0;

        for (int i = 0; i < MAX_PTRS; i++) {
            if (ptrId[i] == -1) continue;
            int role = ptrRole[i];
            if (role == 1) {
                Control c = controls[0];
                float cx = lstickDynActive ? lstickDynCx : c.cx;
                float cy = lstickDynActive ? lstickDynCy : c.cy;
                if (c.r > 1f) {
                    float dx = (ptrX[i] - cx) / c.r;
                    float dy = (ptrY[i] - cy) / c.r;
                    float len = (float) Math.hypot(dx, dy);
                    if (len > 1f) { dx /= len; dy /= len; }
                    lsx = dx;
                    lsy = dy;
                }
            } else if (role == 2) {
                Control c = controls[1];
                if (c.r > 1f) {
                    float dx = (ptrX[i] - c.cx) / c.r;
                    float dy = (ptrY[i] - c.cy) / c.r;
                    float len = (float) Math.hypot(dx, dy);
                    if (len > 1f) { dx /= len; dy /= len; }
                    rsx = dx;
                    rsy = dy;
                }
            } else if (role == 3) {
                Control c = controls[2];
                float dx = ptrX[i] - c.cx;
                float dy = ptrY[i] - c.cy;
                float dead = c.r * 0.22f;
                if (dy < -dead) mask |= (1 << BIT_DPAD_UP);
                if (dy >  dead) mask |= (1 << BIT_DPAD_DOWN);
                if (dx < -dead) mask |= (1 << BIT_DPAD_LEFT);
                if (dx >  dead) mask |= (1 << BIT_DPAD_RIGHT);
            } else if (role == 4) {
                int ci = ptrCtrl[i];
                if (ci >= 0 && ci < controls.length && controls[ci].kind == KIND_BUTTON) {
                    mask |= (1 << controls[ci].bit);
                }
            }
        }
        lstickX = lsx;
        lstickY = lsy;
        rstickX = rsx;
        rstickY = rsy;
        btnMask = mask;
        FF13Activity.nativeSetTouchInput(lsx, lsy, rsx, rsy, mask, camDx, camDy);
    }

    @Override
    protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        float h = getHeight();
        if (h <= 0f) return;

        float corner = h * 0.015f;

        // 1. Live Native FPS / frametime / GPU badge (top-left) + separate "| LSFG xx" badge when LSFG is active
        if (showFpsHud && !editMode) {
            canvas.drawRoundRect(fpsRect, corner, corner, hudBgPaint);
            if (currentFps >= 28f) fpsTextPaint.setColor(0xFF60F080);
            else if (currentFps >= 18f) fpsTextPaint.setColor(0xFFF0D050);
            else fpsTextPaint.setColor(0xFFFF7060);

            String line1 = String.format(Locale.US, "FPS %.1f (%.1fms)", currentFps, currentFrameMs);
            canvas.drawText(line1, fpsRect.left + h * 0.016f, fpsRect.top + h * 0.036f, fpsTextPaint);

            String tag = gpuTag.isEmpty() ? "Vulkan" : gpuTag;
            if (tag.length() > 14) tag = tag.substring(0, 14);
            int fsrM = settings.fsrMode();
            if (fsrM == AppSettings.FSR_RCAS) tag += " · RCAS";
            else if (fsrM == AppSettings.FSR_EASU_RCAS) tag += " · FSR";
            if (deviceTempC >= 15.0f) {
                tag += String.format(Locale.US, " · %.0f\u00B0C", deviceTempC);
                if (thermalLevel >= 2) tag += "!";
            }
            subTextPaint.setColor(thermalLevel >= 2 ? 0xFFFF8866 : (thermalLevel == 1 ? 0xFFF0D060 : 0xFFC0D4EE));
            canvas.drawText(tag, fpsRect.left + h * 0.016f, fpsRect.bottom - h * 0.011f, subTextPaint);
            subTextPaint.setColor(0xFFC0D4EE);

            boolean lsfgActive = lsfgStatus != null && lsfgStatus.startsWith("Active");
            boolean lsfgFmv = lsfgStatus != null && lsfgStatus.startsWith("Paused (FMV");
            if (lsfgActive || lsfgFmv) {
                canvas.drawRoundRect(lsfgRect, corner, corner, lsfgBgPaint);
                if (lsfgFmv) {
                    lsfgTextPaint.setColor(0xFF90D8FF);
                    canvas.drawText("| LSFG FMV", lsfgRect.left + h * 0.014f, lsfgRect.top + h * 0.036f, lsfgTextPaint);
                    canvas.drawText("FMV bypassed", lsfgRect.left + h * 0.014f, lsfgRect.bottom - h * 0.011f, subTextPaint);
                } else {
                    lsfgTextPaint.setColor(0xFF40E8FF);
                    String lsfgLine = (lsfgOutFps > 1f)
                        ? String.format(Locale.US, "| LSFG %.0f", lsfgOutFps)
                        : "| LSFG ON";
                    canvas.drawText(lsfgLine, lsfgRect.left + h * 0.014f, lsfgRect.top + h * 0.036f, lsfgTextPaint);
                    String modeTag = lsfgStatus.replace("Active ", "").replace("(", "").replace(")", "");
                    canvas.drawText(modeTag, lsfgRect.left + h * 0.014f, lsfgRect.bottom - h * 0.011f, subTextPaint);
                }
            }
        }

        // 2. Top-right quick buttons: PAD toggle & Settings Gear
        if (!editMode) {
            canvas.drawRoundRect(padToggleRect, corner, corner, hudBgPaint);
            textPaint.setTextSize(h * 0.028f);
            boolean vis = isControlsVisible();
            textPaint.setColor(vis ? 0xFFE8F0FF : 0xFF8899B0);
            float tb = padToggleRect.centerY() - (textPaint.descent() + textPaint.ascent()) * 0.5f;
            canvas.drawText(vis ? "PAD" : (physicalPadActive ? "GAMEPAD" : "PAD OFF"), padToggleRect.centerX(), tb, textPaint);

            canvas.drawRoundRect(menuBtnRect, corner, corner, hudBgPaint);
            textPaint.setTextSize(h * 0.034f);
            textPaint.setColor(0xFFFFFFFF);
            float mb = menuBtnRect.centerY() - (textPaint.descent() + textPaint.ascent()) * 0.5f;
            canvas.drawText("\u2699", menuBtnRect.centerX(), mb, textPaint);
        }

        if (!isControlsVisible()) return;

        float sw = Math.max(2.5f, h * 0.0038f);
        strokePaint.setStrokeWidth(sw);

        for (int i = 0; i < controls.length; i++) {
            Control c = controls[i];
            if (c.hidden && !editMode) continue;
            float op = c.hidden ? (globalOpacity * 0.25f) : globalOpacity;
            boolean sel = editMode && (i == selectedIdx);

            if (c.kind == KIND_LSTICK || c.kind == KIND_RSTICK) {
                float cx = (c.kind == KIND_LSTICK && lstickDynActive && !editMode) ? lstickDynCx : c.cx;
                float cy = (c.kind == KIND_LSTICK && lstickDynActive && !editMode) ? lstickDynCy : c.cy;
                float sx = (c.kind == KIND_LSTICK) ? lstickX : rstickX;
                float sy = (c.kind == KIND_LSTICK) ? lstickY : rstickY;
                drawStick(canvas, cx, cy, c.r, sx, sy, c.color, op, sel, c.kind == KIND_LSTICK ? "L" : "R");
            } else if (c.kind == KIND_DPAD) {
                drawDpad(canvas, c.cx, c.cy, c.r, op, sel);
            } else {
                boolean pressed = !editMode && ((btnMask & (1 << c.bit)) != 0);
                drawButton(canvas, c.cx, c.cy, c.r, c.label, c.color, pressed, op, sel);
            }
        }
    }

    private void drawStick(Canvas canvas, float cx, float cy, float r, float sx, float sy,
                           int rgb, float op, boolean selected, String tag) {
        int aFill = clampAlpha(op * 0.34f);
        int aStroke = clampAlpha(op * 0.92f);
        fillPaint.setColor((aFill << 24) | rgb);
        strokePaint.setColor(selected ? 0xFF40E0FF : ((aStroke << 24) | rgb));
        canvas.drawCircle(cx, cy, r, fillPaint);
        canvas.drawCircle(cx, cy, r, strokePaint);

        float kx = cx + sx * r * 0.58f;
        float ky = cy + sy * r * 0.58f;
        float kr = r * 0.40f;
        boolean active = (sx != 0f || sy != 0f);
        fillPaint.setColor((clampAlpha(op * (active ? 0.95f : 0.65f)) << 24) | 0xD8E8FF);
        strokePaint.setColor((clampAlpha(op) << 24) | 0xFFFFFF);
        canvas.drawCircle(kx, ky, kr, fillPaint);
        canvas.drawCircle(kx, ky, kr, strokePaint);

        textPaint.setTextSize(kr * 0.85f);
        textPaint.setColor((clampAlpha(op) << 24) | 0xFFFFFF);
        float base = ky - (textPaint.descent() + textPaint.ascent()) * 0.5f;
        canvas.drawText(tag, kx, base, textPaint);
    }

    private void drawDpad(Canvas canvas, float cx, float cy, float r, float op, boolean selected) {
        float arm = r * 0.92f;
        float halfW = r * 0.32f;
        float corner = r * 0.12f;

        boolean up = !editMode && (btnMask & (1 << BIT_DPAD_UP)) != 0;
        boolean dn = !editMode && (btnMask & (1 << BIT_DPAD_DOWN)) != 0;
        boolean lt = !editMode && (btnMask & (1 << BIT_DPAD_LEFT)) != 0;
        boolean rt = !editMode && (btnMask & (1 << BIT_DPAD_RIGHT)) != 0;

        drawDpadArm(canvas, cx - halfW, cy - arm, cx + halfW, cy - halfW * 0.5f, corner, "\u25B2", up, op, selected);
        drawDpadArm(canvas, cx - halfW, cy + halfW * 0.5f, cx + halfW, cy + arm, corner, "\u25BC", dn, op, selected);
        drawDpadArm(canvas, cx - arm, cy - halfW, cx - halfW * 0.5f, cy + halfW, corner, "\u25C0", lt, op, selected);
        drawDpadArm(canvas, cx + halfW * 0.5f, cy - halfW, cx + arm, cy + halfW, corner, "\u25B6", rt, op, selected);
    }

    private void drawDpadArm(Canvas canvas, float l, float t, float r, float b, float corner,
                             String glyph, boolean pressed, float op, boolean selected) {
        int aFill = clampAlpha(op * (pressed ? 0.92f : 0.40f));
        int aStroke = clampAlpha(op * 0.90f);
        fillPaint.setColor((aFill << 24) | 0xC8D6EA);
        strokePaint.setColor(selected ? 0xFF40E0FF : ((aStroke << 24) | 0xE0ECFF));
        canvas.drawRoundRect(l, t, r, b, corner, corner, fillPaint);
        canvas.drawRoundRect(l, t, r, b, corner, corner, strokePaint);
        textPaint.setTextSize(Math.min(r - l, b - t) * 0.52f);
        textPaint.setColor((clampAlpha(op) << 24) | 0xFFFFFF);
        float base = (t + b) * 0.5f - (textPaint.descent() + textPaint.ascent()) * 0.5f;
        canvas.drawText(glyph, (l + r) * 0.5f, base, textPaint);
    }

    private void drawButton(Canvas canvas, float cx, float cy, float r, String label,
                            int rgb, boolean pressed, float op, boolean selected) {
        int aFill = clampAlpha(op * (pressed ? 0.96f : 0.45f));
        int aStroke = clampAlpha(op * (pressed ? 1.0f : 0.92f));
        fillPaint.setColor((aFill << 24) | rgb);
        strokePaint.setColor(selected ? 0xFF40E0FF : ((aStroke << 24) | rgb));
        canvas.drawCircle(cx, cy, r, fillPaint);
        canvas.drawCircle(cx, cy, r, strokePaint);

        float ts = r * (label.length() == 1 ? 0.95f : (label.length() <= 2 ? 0.68f : 0.44f));
        textPaint.setTextSize(ts);
        textPaint.setColor((clampAlpha(op * 1.15f) << 24) | 0xFFFFFF);
        float base = cy - (textPaint.descent() + textPaint.ascent()) * 0.5f;
        canvas.drawText(label, cx, base, textPaint);
    }

    private static int clampAlpha(float v) {
        return Math.max(0, Math.min(255, Math.round(v * 255f)));
    }

    private static float clamp(float v, float lo, float hi) {
        return Math.max(lo, Math.min(hi, v));
    }
}
