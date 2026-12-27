package com.shiinobu.ff13;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.os.Debug;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.widget.Toast;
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

        // System buttons (top center, flanking the centered Settings icon at x=0.50)
        new Control("btn_skip",  "SKIP",  KIND_BUTTON, BIT_SELECT, 0xBAC8DC, 0.415f, 0.09f, 0.046f),
        new Control("btn_pause", "PAUSE", KIND_BUTTON, BIT_START,  0xDCE6F4, 0.585f, 0.09f, 0.046f),
    };

    private final AppSettings settings;
    private final ButtonArt art;
    private int[] keys = AppSettings.DEFAULT_DIK; // by button bit
    private Listener listener;

    private float globalScale = 1.0f;
    private float globalOpacity = 0.72f;
    private float cameraSens = 1.0f;
    private int   touchShowMode = AppSettings.TOUCH_MODE_AUTO;
    private int   hudMode = AppSettings.HUD_COMPACT;
    private boolean leftStickDynamic = false;
    private int manualPadOverride = 0; // 0=follow settings, 1=force show, -1=force hide
    private boolean physicalPadActive = false;

    // Live input state
    private float lstickX = 0f, lstickY = 0f;
    private float lstickDynCx = 0f, lstickDynCy = 0f;
    private boolean lstickDynActive = false;
    private float rstickX = 0f, rstickY = 0f;
    private int btnMask = 0;
    private boolean userPausedDummyFmv = false;

    // Live 2 Hz hardware telemetry state (zero double-smoothing; direct from native 500 ms window + 60-frame ring)
    private static final int HUD_SAMPLES = 4; // of 500 ms
    private final float[] hudSum = new float[7];
    private float hudMaxFrameMs = 0f;
    private int   hudSamples = 0;
    private int   dispFps = 0;
    private int   dispOnePctLow = 0;
    private float dispFrameMs = 0f;
    private float dispMaxFrameMs = 0f;
    private int   dispLsfgFps = 0;
    private int   dispCpuPct = -1;
    private int   dispMainCpuPct = -1;
    private volatile int dispRamMb = 0;
    private int   batteryPct = -1;
    private String gpuTag = "";
    private String lsfgStatus = "";
    private float deviceTempC = 0f;
    private int   thermalLevel = 0;

    // Zero-allocation buffers for batched nativeGetTelemetry() + real 60-frame frametime graph
    private final float[] telStats = new float[7];
    private static final int FT_HIST_LEN = 60;
    private final float[] ftHist = new float[FT_HIST_LEN];
    private int ftHistCount = 0;

    // Background thread for real process Total PSS RAM (Debug.getMemoryInfo includes GPU/Vulkan memtrack)
    private HandlerThread memThread = null;
    private Handler memHandler = null;
    private final Debug.MemoryInfo memInfoBuf = new Debug.MemoryInfo();
    private final Runnable memSampler = new Runnable() {
        @Override
        public void run() {
            if (hudMode >= AppSettings.HUD_COMPACT) {
                sampleRealRamPss();
            }
            Handler h = memHandler;
            // Debug.getMemoryInfo walks the whole process smaps (incl. the 4 GiB guest window): sample rarely.
            if (h != null) h.postDelayed(this, 10000);
        }
    };

    // Top HUD rects
    private final RectF fpsRect = new RectF();
    private final RectF lsfgRect = new RectF();
    private final RectF padToggleRect = new RectF();
    private final RectF menuBtnRect = new RectF();
    private final RectF hintRect = new RectF();
    private final RectF accessoryRect = new RectF();
    private int accessoryPage = -1; // -1: the Equipment screen is not up
    private String lastLsfgWarnShown = "";
    private int binkDummyTicks = 0;
    private int shaderPending = 0;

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
    private boolean snap = true;
    private float guideX = Float.NaN, guideY = Float.NaN; // lines shown while a control sits on them

    private final Paint fillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint strokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint hudBgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint lsfgBgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint fpsTextPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint lsfgTextPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint subTextPaint = new Paint(Paint.ANTI_ALIAS_FLAG);

    private final Paint hudBorderPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint hudDivPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint hudArrowPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint hudLabelPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint graphBgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint graphPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint graphRefPaint = new Paint(Paint.ANTI_ALIAS_FLAG);

    private final Handler handler = new Handler(Looper.getMainLooper());

    /**
     * FF13 requires PAUSE (START) -> SKIP (SELECT) to skip an FMV. When Lite Edition plays a
     * dummy missing-FMV stream, a single tap on SKIP or the Lite hint pill runs that sequence.
     * The runtime does it frame by frame, because the PAUSED menu ignores SKIP while it opens.
     */
    private void skipDummyFmv() {
        try { FF13Activity.nativeSkipDummyFmv(userPausedDummyFmv); } catch (UnsatisfiedLinkError ignored) {}
        userPausedDummyFmv = false;
    }

    private final Runnable telemetryTicker = new Runnable() {
        @Override
        public void run() {
            int nFt = 0;
            try {
                nFt = FF13Activity.nativeGetTelemetry(telStats, ftHist);
            } catch (UnsatisfiedLinkError ignored) {
                telStats[0] = FF13Activity.nativeGetFps();
                telStats[1] = FF13Activity.nativeGetFrameTimeMs();
                telStats[2] = telStats[1];
                telStats[3] = telStats[0];
                telStats[4] = -1f;
                telStats[5] = -1f;
                telStats[6] = FF13Activity.nativeGetLsfgOutputFps();
            }
            lsfgStatus = FF13Activity.nativeGetLsfgStatus();
            if (gpuTag.isEmpty()) {
                gpuTag = FF13Activity.nativeGetGpuDriverName();
            }

            int binkDummy = 0;
            try { binkDummy = FF13Activity.nativeIsBinkDummy(); } catch (UnsatisfiedLinkError ignored) {}
            if (binkDummy != 0) {
                if (binkDummyTicks < 120) binkDummyTicks++;
            } else {
                if (binkDummyTicks > 0) userPausedDummyFmv = false;
                binkDummyTicks = 0;
            }
            try { accessoryPage = FF13Activity.nativeAccessoryPage(); } catch (UnsatisfiedLinkError ignored) {}
            try { shaderPending = Math.max(0, FF13Activity.nativeGetShaderCompilePending()); }
            catch (UnsatisfiedLinkError ignored) { shaderPending = 0; }

            // One-time visible toast when user enabled LSFG but active driver cannot run it
            if (settings.lsfgMultiplier() > 1 && lsfgStatus != null
                    && (lsfgStatus.startsWith("Unavailable:") || lsfgStatus.startsWith("Error:"))) {
                if (!lsfgStatus.equals(lastLsfgWarnShown)) {
                    lastLsfgWarnShown = lsfgStatus;
                    String detail = lsfgStatus.replaceFirst("^(Unavailable|Error):\\s*", "");
                    if (detail.contains("timelineSemaphore") || detail.contains("vulkanMemoryModel")) {
                        detail += Lang.t(". Select a Turnip driver in Settings.");
                    }
                    Toast.makeText(getContext(), Lang.f("Frame Gen inactive: %s", detail), Toast.LENGTH_LONG).show();
                }
            } else if (settings.lsfgMultiplier() <= 1 || (lsfgStatus != null && lsfgStatus.startsWith("Active"))) {
                lastLsfgWarnShown = "";
            }

            updateHudNumbers();
            ftHistCount    = Math.max(0, Math.min(FT_HIST_LEN, nFt));

            physicalPadActive = detectPhysicalGamepad();
            invalidate();
            handler.postDelayed(this, 500);
        }
    };

    /** The numbers change every 2 seconds and are the mean of that time, so they can be read. The graph stays live. */
    private void updateHudNumbers() {
        for (int i = 0; i < hudSum.length; i++) hudSum[i] += telStats[i];
        hudMaxFrameMs = Math.max(hudMaxFrameMs, telStats[2]);
        hudSamples++;
        // the first value, and LSFG going on or off, show at once
        boolean changed = dispFps == 0 || (telStats[6] > 1f) != (dispLsfgFps > 1);
        if (hudSamples < HUD_SAMPLES && !changed) return;

        float n = changed ? 1f : hudSamples;
        float[] v = changed ? telStats : hudSum;
        dispFps        = Math.max(0, Math.min(999, Math.round(v[0] / n)));
        dispFrameMs    = Math.max(0f, Math.min(999f, v[1] / n));
        dispMaxFrameMs = Math.max(dispFrameMs, Math.min(999f, changed ? telStats[2] : hudMaxFrameMs));
        dispOnePctLow  = Math.max(0, Math.min(dispFps, Math.round(v[3] / n)));
        dispCpuPct     = (telStats[4] >= 0f) ? Math.max(0, Math.min(100, Math.round(v[4] / n))) : -1;
        dispMainCpuPct = (telStats[5] >= 0f) ? Math.max(0, Math.min(100, Math.round(v[5] / n))) : -1;
        dispLsfgFps    = Math.max(0, Math.min(999, Math.round(v[6] / n)));
        java.util.Arrays.fill(hudSum, 0f);
        hudMaxFrameMs = 0f;
        hudSamples = 0;
    }

    private void sampleRealRamPss() {
        // Real process Total PSS (includes Native + Dalvik + Graphics/Vulkan memtrack, matching dumpsys meminfo)
        try {
            Debug.getMemoryInfo(memInfoBuf);
            int pssKb = memInfoBuf.getTotalPss();
            if (pssKb > 0) {
                dispRamMb = Math.round(pssKb / 1024f);
                return;
            }
        } catch (Throwable ignored) {}

        // Fallback to /proc/self/statm RSS only if Debug.getMemoryInfo returned 0
        try (java.io.BufferedReader br = new java.io.BufferedReader(new java.io.FileReader("/proc/self/statm"))) {
            String line = br.readLine();
            if (line != null) {
                String[] p = line.trim().split("\\s+");
                if (p.length >= 2) {
                    long rssPages = Long.parseLong(p[1]);
                    dispRamMb = (int) ((rssPages * 4096L) / (1024L * 1024L));
                }
            }
        } catch (Throwable ignored) {}
    }

    private static String formatRam(int mb) {
        if (mb >= 1024) {
            return String.format(Locale.US, "%.2fGB", mb / 1024.0f);
        }
        return mb + "MB";
    }

    private static String shortGpuName(String raw) {
        if (raw == null || raw.isEmpty()) return "Vulkan";
        String low = raw.toLowerCase(Locale.US);
        if (low.contains("turnip") || low.contains("purple")) return "Turnip";
        if (low.contains("adreno")) return "Adreno";
        if (low.contains("mali")) return "Mali";
        if (low.contains("xclipse")) return "Xclipse";
        if (low.contains("system")) return "Vulkan";
        return raw.length() > 10 ? raw.substring(0, 10).trim() : raw;
    }

    public TouchOverlayView(Context context, AppSettings settings) {
        super(context);
        this.settings = settings;
        this.art = new ButtonArt(context);
        for (int i = 0; i < MAX_PTRS; i++) ptrId[i] = -1;

        fillPaint.setStyle(Paint.Style.FILL);
        strokePaint.setStyle(Paint.Style.STROKE);
        textPaint.setColor(Color.WHITE);
        textPaint.setTextAlign(Paint.Align.CENTER);
        textPaint.setFakeBoldText(true);

        hudBgPaint.setStyle(Paint.Style.FILL);
        hudBgPaint.setColor(0xE40B1018);

        hudBorderPaint.setStyle(Paint.Style.STROKE);
        hudBorderPaint.setColor(0xFF334460);

        hudDivPaint.setStyle(Paint.Style.STROKE);
        hudDivPaint.setColor(0x554E6282);

        hudArrowPaint.setStyle(Paint.Style.STROKE);
        hudArrowPaint.setStrokeCap(Paint.Cap.ROUND);
        hudArrowPaint.setStrokeJoin(Paint.Join.ROUND);

        hudLabelPaint.setColor(0xFF8C9BB2);
        hudLabelPaint.setFakeBoldText(true);

        graphBgPaint.setStyle(Paint.Style.FILL);
        graphBgPaint.setColor(0xCC060910);

        graphPaint.setStyle(Paint.Style.STROKE);
        graphPaint.setStrokeCap(Paint.Cap.ROUND);
        graphPaint.setStrokeJoin(Paint.Join.ROUND);

        graphRefPaint.setStyle(Paint.Style.STROKE);
        graphRefPaint.setColor(0x40FFFFFF);

        lsfgBgPaint.setStyle(Paint.Style.FILL);
        lsfgBgPaint.setColor(0xB80B2034);

        fpsTextPaint.setColor(0xFF5AD882);
        fpsTextPaint.setFakeBoldText(true);
        fpsTextPaint.setFontFeatureSettings("tnum");

        lsfgTextPaint.setColor(0xFF38D4FF);
        lsfgTextPaint.setFakeBoldText(true);
        lsfgTextPaint.setFontFeatureSettings("tnum");

        subTextPaint.setColor(0xFFE6EEF8);
        subTextPaint.setFontFeatureSettings("tnum");

        reloadFromSettings();
    }

    public void setListener(Listener l) {
        this.listener = l;
    }

    public void setThermalInfo(float tempC, int level, int batPct) {
        this.deviceTempC = tempC;
        this.thermalLevel = level;
        this.batteryPct = batPct;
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
        hudMode = settings.hudMode();
        leftStickDynamic = settings.leftStickDynamic();
        keys = settings.keyMap();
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

    public void setSnap(boolean on) { snap = on; }

    /** The target nearest to v, or NaN when none is within reach. */
    static float nearest(float v, float[] targets, int count, float reach) {
        float best = Float.NaN;
        for (int i = 0; i < count; i++) {
            float d = Math.abs(targets[i] - v);
            if (d <= reach) { reach = d; best = targets[i]; }
        }
        return best;
    }

    /** Moves a dragged control onto the middle of the screen, the line of another control, or the mirror image of one. */
    private void dragTo(Control c, float x, float y, float w, float h) {
        guideX = guideY = Float.NaN;
        if (snap) {
            float[] xs = new float[1 + 2 * controls.length], ys = new float[1 + controls.length];
            int nx = 0, ny = 0;
            xs[nx++] = w * 0.5f;
            ys[ny++] = h * 0.5f;
            for (Control o : controls) {
                if (o == c || o.hidden) continue;
                xs[nx++] = o.cx;
                xs[nx++] = w - o.cx;
                ys[ny++] = o.cy;
            }
            float reach = h * 0.018f;
            guideX = nearest(x, xs, nx, reach);
            guideY = nearest(y, ys, ny, reach);
            if (!Float.isNaN(guideX)) x = guideX;
            if (!Float.isNaN(guideY)) y = guideY;
        }
        c.nx = clamp(x / w, 0.03f, 0.97f);
        c.ny = clamp(y / h, 0.05f, 0.95f);
    }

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
        handler.postDelayed(telemetryTicker, 300);
        if (memThread == null) {
            memThread = new HandlerThread("ff13-mem");
            memThread.start();
            memHandler = new Handler(memThread.getLooper());
            memHandler.postDelayed(memSampler, 500);
        }
    }

    @Override
    protected void onDetachedFromWindow() {
        handler.removeCallbacks(telemetryTicker);
        if (memHandler != null) {
            memHandler.removeCallbacks(memSampler);
            memHandler = null;
        }
        if (memThread != null) {
            memThread.quitSafely();
            memThread = null;
        }
        super.onDetachedFromWindow();
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        recomputeGeometry(w, h);
    }

    private float topCenterBtnY() {
        if (hudMode == AppSettings.HUD_FULL) return 0.222f;
        if (hudMode == AppSettings.HUD_COMPACT || hudMode == AppSettings.HUD_MINIMAL) return 0.142f;
        return 0.090f;
    }

    private void recomputeGeometry(int w, int h) {
        if (w <= 0 || h <= 0) return;
        float u = (float) h;
        float sysY = topCenterBtnY();
        for (Control c : controls) {
            c.cx = c.nx * w;
            boolean isDefaultTopSys = ("btn_skip".equals(c.key) || "btn_pause".equals(c.key))
                && Math.abs(c.ny - c.defY) < 0.005f;
            c.cy = (isDefaultTopSys ? sysY : c.ny) * h;
            c.r = c.defR * u * globalScale * c.scale;
        }
        // Centered Settings icon matching SKIP / PAUSE geometry cleanly below the top-center HUD pill
        float menuR = 0.046f * u * globalScale;
        float menuCx = 0.50f * w;
        float menuCy = sysY * h;
        menuBtnRect.set(menuCx - menuR * 1.25f, menuCy - menuR * 1.25f,
                        menuCx + menuR * 1.25f, menuCy + menuR * 1.25f);
        padToggleRect.setEmpty();
        fpsTextPaint.setTextSize(u * 0.032f);
        lsfgTextPaint.setTextSize(u * 0.032f);
        subTextPaint.setTextSize(u * 0.026f);
        hudLabelPaint.setTextSize(u * 0.021f);
        hudBorderPaint.setStrokeWidth(Math.max(1.5f, u * 0.0022f));
        hudDivPaint.setStrokeWidth(Math.max(1.2f, u * 0.0018f));
        hudArrowPaint.setStrokeWidth(Math.max(1.8f, u * 0.0026f));
        graphPaint.setStrokeWidth(Math.max(2.2f, u * 0.0032f));
        graphRefPaint.setStrokeWidth(Math.max(1.0f, u * 0.0014f));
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
                if (accessoryPage >= 0 && accessoryRect.contains(x, y)) {
                    try { FF13Activity.nativeSwitchAccessoryPage(); } catch (UnsatisfiedLinkError ignored) {}
                    accessoryPage ^= 1;
                    invalidate();
                    return true;
                }
                if (binkDummyTicks >= 4 && hintRect.contains(x, y)) {
                    skipDummyFmv();
                    return true;
                }
                int slot = allocSlot(id);
                if (slot >= 0) {
                    ptrX[slot] = x;
                    ptrY[slot] = y;
                    int ci = isControlsVisible() ? hitControl(x, y, false) : -1;
                    if (ci >= 0) {
                        Control c = controls[ci];
                        boolean inDummyFmv = binkDummyTicks >= 1;
                        if (!inDummyFmv && c.kind == KIND_BUTTON && (c.bit == BIT_SELECT || c.bit == BIT_START)) {
                            try { inDummyFmv = FF13Activity.nativeIsBinkDummy() != 0; } catch (UnsatisfiedLinkError ignored) {}
                        }
                        if (inDummyFmv && c.kind == KIND_BUTTON && c.bit == BIT_SELECT) {
                            ptrId[slot] = -1;
                            ptrRole[slot] = 0;
                            ptrCtrl[slot] = -1;
                            skipDummyFmv();
                            return true;
                        }
                        if (inDummyFmv && c.kind == KIND_BUTTON && c.bit == BIT_START) {
                            userPausedDummyFmv = !userPausedDummyFmv;
                        }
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
                            dragTo(c, ev.getX(p0) + editOffsetX, ev.getY(p0) + editOffsetY, w, h);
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
                guideX = guideY = Float.NaN;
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

        // 1. MangoHud-style Glass Pill Performance Overlay (Top-Center, integer-only 1 Hz smoothed)
        if (hudMode != AppSettings.HUD_OFF && !editMode) {
            drawPerformanceOverlay(canvas, getWidth(), h);
        }

        // 1b. Subtle Lite Edition hint when a missing FMV falls back to dummy Bink2 handle for >= 2s (4 ticks @ 2 Hz)
        if (!editMode && binkDummyTicks >= 4) {
            drawPill(canvas, Lang.t("Lite Edition \u00B7 Tap SKIP"), hintRect, h * 0.86f, h * 0.050f, h);
        }
        if (!editMode && accessoryPage >= 0) {
            String slots = accessoryPage == 0 ? "Accessories 1-4  \u21C4" : "Accessories 5-7  \u21C4";
            drawPill(canvas, Lang.t(slots), accessoryRect, h * 0.24f, h * 0.085f, h);
        }

        float sw = Math.max(2.5f, h * 0.0038f);
        strokePaint.setStrokeWidth(sw);
        if (editMode) {
            strokePaint.setColor(0xC038D4FF);
            if (!Float.isNaN(guideX)) canvas.drawLine(guideX, 0f, guideX, h, strokePaint);
            if (!Float.isNaN(guideY)) canvas.drawLine(0f, guideY, getWidth(), guideY, strokePaint);
        }

        // 2. Centered Settings icon (matching SKIP & PAUSE style; always reachable even when pad is hidden; PAD toggle hidden)
        if (!editMode) {
            float menuR = 0.046f * h * globalScale;
            drawButton(canvas, menuBtnRect.centerX(), menuBtnRect.centerY(), menuR,
                       "\u2699", 0x90C4FF, false, Math.max(0.55f, globalOpacity), false);
        }

        if (!isControlsVisible()) return;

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
                float keyH = c.r * 0.30f + h * 0.016f;
                art.drawKey(canvas, keys[c.bit], c.cx + c.r * 0.72f, c.cy + c.r * 0.74f, keyH, clampAlpha(op * 1.25f));
            }
        }
    }

    /** Text in a box in the middle of the screen; rect receives where it is. */
    private void drawPill(Canvas canvas, String text, RectF rect, float topY, float pillH, float h) {
        subTextPaint.setColor(0xFFFFD88A);
        float padX = h * 0.022f;
        float pillW = subTextPaint.measureText(text) + padX * 2f;
        float leftX = (getWidth() - pillW) * 0.5f;
        float corner = h * 0.018f;
        rect.set(leftX, topY, leftX + pillW, topY + pillH);
        canvas.drawRoundRect(rect, corner, corner, hudBgPaint);
        canvas.drawRoundRect(rect, corner, corner, hudBorderPaint);
        float cy = topY + pillH * 0.5f;
        float baseY = cy - (subTextPaint.descent() + subTextPaint.ascent()) * 0.5f;
        canvas.drawText(text, leftX + padX, baseY, subTextPaint);
    }

    private void drawPerformanceOverlay(Canvas canvas, float w, float h) {
        boolean isFull = (hudMode == AppSettings.HUD_FULL);
        boolean isCompact = (hudMode >= AppSettings.HUD_COMPACT);

        // Structured label+value cells for instant glanceability on any bright or dark scene
        String[] cellLbl = new String[9];
        String[] cellVal = new String[9];
        int[]    cellCol = new int[9];
        boolean[] cellBig = new boolean[9];
        int nCell = 0;

        int fpsColor = dispFps >= 30 ? 0xFF5AD882 : (dispFps >= 20 ? 0xFFFFC15A : 0xFFFF6B78);
        boolean lsfgActive = lsfgStatus != null && lsfgStatus.startsWith("Active");
        boolean lsfgFmv = lsfgStatus != null && lsfgStatus.startsWith("Paused (FMV");
        boolean lsfgErr = (settings.lsfgMultiplier() > 1) && lsfgStatus != null
            && (lsfgStatus.startsWith("Unavailable:") || lsfgStatus.startsWith("Error:"));

        boolean lsfgPair = lsfgActive && dispLsfgFps > 1;
        String lsfgOutStr = lsfgPair ? String.valueOf(dispLsfgFps) : null;
        if (lsfgPair) {
            cellLbl[nCell] = "FPS";
            cellVal[nCell] = String.valueOf(dispFps);
            cellCol[nCell] = 0xFF38D4FF;
            cellBig[nCell] = true;
            nCell++;
        } else {
            cellLbl[nCell] = "FPS";
            cellVal[nCell] = String.valueOf(dispFps);
            cellCol[nCell] = fpsColor;
            cellBig[nCell] = true;
            nCell++;
        }

        if (isFull && dispFps > 0) {
            int lowCol = dispOnePctLow >= 25 ? 0xFF9DE6B4 : (dispOnePctLow >= 15 ? 0xFFFFC15A : 0xFFFF6B78);
            cellLbl[nCell] = "1%L";
            cellVal[nCell] = String.valueOf(dispOnePctLow);
            cellCol[nCell] = lowCol;
            cellBig[nCell] = false;
            nCell++;
        }

        int ftRound = Math.round(dispFrameMs);
        int ftCol = (dispFrameMs <= 0.1f || dispFrameMs <= 34f) ? 0xFFE8F0FA
            : (dispFrameMs <= 50f ? 0xFFFFC15A : 0xFFFF6B78);
        cellLbl[nCell] = "FT";
        cellVal[nCell] = ftRound + "ms";
        cellCol[nCell] = ftCol;
        cellBig[nCell] = false;
        nCell++;

        if (lsfgFmv) {
            cellLbl[nCell] = "LSFG";
            cellVal[nCell] = "FMV";
            cellCol[nCell] = 0xFF8CD0FF;
            cellBig[nCell] = false;
            nCell++;
        } else if (lsfgErr) {
            cellLbl[nCell] = "LSFG";
            cellVal[nCell] = "N/A";
            cellCol[nCell] = 0xFFFF7A5A;
            cellBig[nCell] = false;
            nCell++;
        }

        if (shaderPending > 0) {
            cellLbl[nCell] = "SHD";
            cellVal[nCell] = String.valueOf(shaderPending);
            cellCol[nCell] = 0xFFFFD88A;
            cellBig[nCell] = false;
            nCell++;
        }

        if (isCompact) {
            if (dispCpuPct >= 0) {
                int cpuCol = (dispMainCpuPct >= 90) ? 0xFFFFC15A : 0xFFE4ECF7;
                cellLbl[nCell] = "CPU";
                cellVal[nCell] = isFull && dispMainCpuPct >= 0
                    ? (dispCpuPct + "% (T1 " + dispMainCpuPct + "%)")
                    : (dispCpuPct + "%");
                cellCol[nCell] = cpuCol;
                cellBig[nCell] = false;
                nCell++;
            }
            if (dispRamMb > 0) {
                int ramCol = dispRamMb >= 2048 ? 0xFFFF6B78 : (dispRamMb >= 1536 ? 0xFFFFC15A : 0xFFE4ECF7);
                cellLbl[nCell] = "RAM";
                cellVal[nCell] = formatRam(dispRamMb);
                cellCol[nCell] = ramCol;
                cellBig[nCell] = false;
                nCell++;
            }
            if (deviceTempC >= 15f) {
                int tc = Math.round(deviceTempC);
                cellLbl[nCell] = "";
                cellVal[nCell] = tc + "\u00B0C" + (thermalLevel >= 2 ? "!" : "");
                cellCol[nCell] = thermalLevel >= 2 ? 0xFFFF6B78 : (thermalLevel == 1 ? 0xFFFFC15A : 0xFF9ED4FF);
                cellBig[nCell] = thermalLevel >= 1;
                nCell++;
            }
        }

        float padX = h * 0.020f;
        float lblValGap = h * 0.007f;
        float sepGap = h * 0.016f;
        float row1H = h * 0.056f;
        float topY = h * 0.018f;

        float row1W = 0f;
        float[] lblW = new float[nCell];
        float[] valW = new float[nCell];
        float arrowW = fpsTextPaint.getTextSize() * 0.56f;
        float arrowGap = fpsTextPaint.getTextSize() * 0.20f;
        float lsfgNativeW = 0f;
        for (int i = 0; i < nCell; i++) {
            lblW[i] = cellLbl[i].isEmpty() ? 0f : hudLabelPaint.measureText(cellLbl[i]);
            Paint vp = cellBig[i] ? fpsTextPaint : subTextPaint;
            if (i == 0 && lsfgPair) {
                lsfgNativeW = vp.measureText(cellVal[0]);
                valW[0] = lsfgNativeW + arrowGap + arrowW + arrowGap + vp.measureText(lsfgOutStr);
            } else {
                valW[i] = vp.measureText(cellVal[i]);
            }
            row1W += valW[i];
            if (lblW[i] > 0f) row1W += lblW[i] + lblValGap;
            if (i > 0) row1W += sepGap * 2f;
        }

        float contentW = row1W;
        float graphW = h * 0.30f;
        float axisW = h * 0.032f;
        String metaTop = null;
        String metaBot = null;
        float metaW = 0f;
        if (isFull) {
            StringBuilder mt = new StringBuilder();
            mt.append(settings.resHeight()).append("p \u00B7 ").append(shortGpuName(gpuTag));
            int fsrM = settings.fsrMode();
            if (fsrM == AppSettings.FSR_RCAS) mt.append(" \u00B7 RCAS");
            else if (fsrM == AppSettings.FSR_EASU_RCAS) mt.append(" \u00B7 FSR");
            if (lsfgActive) mt.append(" \u00B7 LSFG ").append(settings.lsfgTargetFps() > 0
                ? settings.lsfgTargetFps() + " FPS" : settings.lsfgMultiplier() + "x");
            metaTop = mt.toString();

            StringBuilder mb = new StringBuilder();
            mb.append(String.format(Locale.US, "AVG %.1fms \u00B7 MAX %.0fms", dispFrameMs, dispMaxFrameMs));
            if (batteryPct >= 0) mb.append(" \u00B7 BAT ").append(batteryPct).append("%");
            metaBot = mb.toString();

            metaW = Math.max(hudLabelPaint.measureText(metaTop), hudLabelPaint.measureText(metaBot));
            contentW = Math.max(contentW, axisW + graphW + sepGap * 1.4f + metaW);
        }

        float r2BlockH = isFull ? (h * 0.068f) : 0f;
        float pillW = Math.min(w * 0.96f, contentW + padX * 2f);
        float pillH = row1H + r2BlockH;
        float leftX = (w - pillW) * 0.5f;
        float corner = h * 0.018f;
        fpsRect.set(leftX, topY, leftX + pillW, topY + pillH);

        canvas.drawRoundRect(fpsRect, corner, corner, hudBgPaint);
        canvas.drawRoundRect(fpsRect, corner, corner, hudBorderPaint);

        // Draw row 1 labeled cells centered inside the pill
        float curX = leftX + (pillW - row1W) * 0.5f;
        float row1Cy = topY + row1H * 0.5f;
        float divTop = topY + row1H * 0.25f;
        float divBot = topY + row1H * 0.75f;
        for (int i = 0; i < nCell; i++) {
            if (i > 0) {
                float dx = curX + sepGap;
                canvas.drawLine(dx, divTop, dx, divBot, hudDivPaint);
                curX += sepGap * 2f;
            }
            if (lblW[i] > 0f) {
                hudLabelPaint.setColor(0xFF8C9BB2);
                float lBaseY = row1Cy - (hudLabelPaint.descent() + hudLabelPaint.ascent()) * 0.5f;
                canvas.drawText(cellLbl[i], curX, lBaseY, hudLabelPaint);
                curX += lblW[i] + lblValGap;
            }
            Paint vp = cellBig[i] ? fpsTextPaint : subTextPaint;
            vp.setColor(cellCol[i]);
            float vBaseY = row1Cy - (vp.descent() + vp.ascent()) * 0.5f;
            if (i == 0 && lsfgPair) {
                // Draw vector right-arrow directly on Canvas so OEM fonts / tnum never garble U+2192
                canvas.drawText(cellVal[0], curX, vBaseY, vp);
                float ax0 = curX + lsfgNativeW + arrowGap;
                float ax1 = ax0 + arrowW;
                float head = arrowW * 0.36f;
                hudArrowPaint.setColor(cellCol[0]);
                canvas.drawLine(ax0, row1Cy, ax1, row1Cy, hudArrowPaint);
                canvas.drawLine(ax1 - head, row1Cy - head, ax1, row1Cy, hudArrowPaint);
                canvas.drawLine(ax1 - head, row1Cy + head, ax1, row1Cy, hudArrowPaint);
                canvas.drawText(lsfgOutStr, ax1 + arrowGap, vBaseY, vp);
            } else {
                canvas.drawText(cellVal[i], curX, vBaseY, vp);
            }
            curX += valW[i];
        }

        // Draw Full+Graph row 2: real 60-frame frametime graph (color-coded per segment) + hardware/spike summary
        if (isFull) {
            float sepY = topY + row1H;
            canvas.drawLine(leftX + padX * 0.6f, sepY, leftX + pillW - padX * 0.6f, sepY, hudDivPaint);

            float r2Top = sepY + h * 0.008f;
            float r2H = r2BlockH - h * 0.016f;
            float r2Bot = r2Top + r2H;
            float r2TotalW = axisW + graphW + sepGap * 1.4f + metaW;
            float ax0 = leftX + (pillW - r2TotalW) * 0.5f;
            float gx0 = ax0 + axisW;
            float gx1 = gx0 + graphW;

            // Recessed graph background box
            canvas.drawRoundRect(gx0, r2Top, gx1, r2Bot, h * 0.007f, h * 0.007f, graphBgPaint);

            // 16.6 ms (60 FPS) & 33.3 ms (30 FPS) reference guides (scale 0..66 ms)
            float y33 = r2Bot - (33.3f / 66.6f) * r2H;
            float y16 = r2Bot - (16.6f / 66.6f) * r2H;
            graphRefPaint.setColor(0x45FFC15A);
            canvas.drawLine(gx0, y33, gx1, y33, graphRefPaint);
            graphRefPaint.setColor(0x455AD882);
            canvas.drawLine(gx0, y16, gx1, y16, graphRefPaint);

            // Subtle axis labels ("33", "16") aligned to guides
            float oldLblSz = hudLabelPaint.getTextSize();
            hudLabelPaint.setTextSize(h * 0.016f);
            hudLabelPaint.setColor(0xAAFFC15A);
            canvas.drawText("33", ax0, y33 - (hudLabelPaint.descent() + hudLabelPaint.ascent()) * 0.5f, hudLabelPaint);
            hudLabelPaint.setColor(0xAA5AD882);
            canvas.drawText("16", ax0, y16 - (hudLabelPaint.descent() + hudLabelPaint.ascent()) * 0.5f, hudLabelPaint);
            hudLabelPaint.setTextSize(oldLblSz);

            if (ftHistCount >= 2) {
                float stepX = (graphW - 4f) / (float) (FT_HIST_LEN - 1);
                float px = gx0 + 2f, py = r2Bot;
                for (int k = 0; k < ftHistCount; k++) {
                    float ms = ftHist[k];
                    float frac = Math.max(0f, Math.min(1f, ms / 66.6f));
                    float cx = gx0 + 2f + (k + (FT_HIST_LEN - ftHistCount)) * stepX;
                    float cy = r2Bot - frac * (r2H - 2f) - 1f;
                    if (k > 0) {
                        float segPeak = Math.max(ms, ftHist[k - 1]);
                        graphPaint.setColor(segPeak <= 22f ? 0xFF5AD882 : (segPeak <= 38f ? 0xFFFFC15A : 0xFFFF6B78));
                        canvas.drawLine(px, py, cx, cy, graphPaint);
                    }
                    px = cx;
                    py = cy;
                }
            }

            float mx = gx1 + sepGap * 1.4f;
            hudLabelPaint.setColor(0xFFD0DCF0);
            float mtCy = r2Top + r2H * 0.28f;
            canvas.drawText(metaTop, mx, mtCy - (hudLabelPaint.descent() + hudLabelPaint.ascent()) * 0.5f, hudLabelPaint);

            hudLabelPaint.setColor(dispMaxFrameMs > 40f ? 0xFFFFC15A : 0xFF93A5C0);
            float mbCy = r2Top + r2H * 0.74f;
            canvas.drawText(metaBot, mx, mbCy - (hudLabelPaint.descent() + hudLabelPaint.ascent()) * 0.5f, hudLabelPaint);
        }
    }

    private void drawStick(Canvas canvas, float cx, float cy, float r, float sx, float sy,
                           int rgb, float op, boolean selected, String tag) {
        if (art.ready()) {
            boolean moved = sx != 0f || sy != 0f;
            art.draw(canvas, ButtonArt.STICK_BASE, cx, cy, r, clampAlpha(op * 0.85f));
            float capX = cx + sx * r * 0.50f, capY = cy + sy * r * 0.50f, capR = r * 0.50f;
            art.draw(canvas, ButtonArt.STICK_CAP, capX, capY, capR, clampAlpha(op * (moved ? 1.35f : 1.10f)));
            drawLabel(canvas, tag, capX, capY, capR * 0.62f, op);
            if (selected) drawSelection(canvas, cx, cy, r);
            return;
        }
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
        if (art.ready()) {
            art.draw(canvas, ButtonArt.DPAD, cx, cy, r, clampAlpha(op));
            drawArm(canvas, cx, cy, r, 0, -1, "\u25B2", BIT_DPAD_UP, op);
            drawArm(canvas, cx, cy, r, 0, 1, "\u25BC", BIT_DPAD_DOWN, op);
            drawArm(canvas, cx, cy, r, -1, 0, "\u25C0", BIT_DPAD_LEFT, op);
            drawArm(canvas, cx, cy, r, 1, 0, "\u25B6", BIT_DPAD_RIGHT, op);
            if (selected) drawSelection(canvas, cx, cy, r);
            return;
        }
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

    private static int pictureOf(String label) {
        switch (label) {
            case "A": return ButtonArt.GREEN;
            case "B": return ButtonArt.RED;
            case "X": return ButtonArt.BLUE;
            case "Y": return ButtonArt.GOLD;
            default:  return ButtonArt.SILVER;
        }
    }

    private void drawLabel(Canvas canvas, String label, float cx, float cy, float size, float op) {
        textPaint.setTextSize(size);
        textPaint.setColor((clampAlpha(op * 1.35f) << 24) | 0xFFFFFF);
        textPaint.setShadowLayer(size * 0.14f, 0f, size * 0.05f, 0xE0000000);
        canvas.drawText(label, cx, cy - (textPaint.descent() + textPaint.ascent()) * 0.5f, textPaint);
        textPaint.clearShadowLayer();
    }

    private void drawArm(Canvas canvas, float cx, float cy, float r, int dx, int dy, String glyph, int bit, float op) {
        boolean pressed = !editMode && (btnMask & (1 << bit)) != 0;
        if (pressed) art.drawLitArm(canvas, cx, cy, r, dx, dy, clampAlpha(op * 1.4f));
        drawLabel(canvas, glyph, cx + dx * r * 0.66f, cy + dy * r * 0.66f, r * (pressed ? 0.32f : 0.27f), op);
    }

    private void drawSelection(Canvas canvas, float cx, float cy, float r) {
        strokePaint.setColor(0xFF40E0FF);
        canvas.drawCircle(cx, cy, r * 1.06f, strokePaint);
    }

    private void drawButton(Canvas canvas, float cx, float cy, float r, String label,
                            int rgb, boolean pressed, float op, boolean selected) {
        if (art.ready()) {
            float size = pressed ? r * 0.94f : r;
            int picture = pictureOf(label);
            art.draw(canvas, picture, cx, cy, size, clampAlpha(op * (pressed ? 1.4f : 1.0f)));
            // silver is bright already, the white letter has to stay readable
            if (pressed) art.drawLit(canvas, picture, cx, cy, size, clampAlpha(op * (picture == ButtonArt.SILVER ? 0.55f : 1.4f)));
            float text = label.length() == 1 ? 0.92f : (label.length() <= 2 ? 0.66f : 0.42f);
            drawLabel(canvas, label, cx, cy, size * text, op);
            if (selected) drawSelection(canvas, cx, cy, r);
            return;
        }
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
