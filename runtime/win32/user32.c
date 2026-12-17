/* USER32.dll HLE implementation covering all 52 static imports of ffxiiiimg.exe.
 *
 * For M2 host validation, windows are tracked in a lightweight guest window table so
 * RegisterClassExA / CreateWindowExA / ShowWindow / UpdateWindow / GetClientRect /
 * EnumDisplaySettingsA succeed cleanly without deadlocking cross-thread message pumps.
 */
#include "rt.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

#define MAX_WND_CLASSES 32
#define MAX_WINDOWS     32

typedef struct {
    char name[128];
    uint32_t wndproc;
    uint32_t style;
    uint32_t hinstance;
    int used;
} GuestWndClass;

typedef struct {
    uint32_t hwnd;
    uint32_t wndproc;
    uint32_t style;
    uint32_t ex_style;
    uint32_t user_data;
    int32_t  x, y, w, h;
    int      visible;
    int      iconic;
    int      used;
    char     title[256];
} GuestWindow;

static GuestWndClass g_classes[MAX_WND_CLASSES];
static GuestWindow   g_windows[MAX_WINDOWS];
static uint32_t      g_next_hwnd = 0x00100100u;
static int           g_quit_posted = 0;
static uint32_t      g_quit_code = 0;

static GuestWindow *find_window(uint32_t hwnd) {
    for (int i = 0; i < MAX_WINDOWS; ++i) {
        if (g_windows[i].used && g_windows[i].hwnd == hwnd) return &g_windows[i];
    }
    return NULL;
}

static GuestWndClass *find_class(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < MAX_WND_CLASSES; ++i) {
        if (g_classes[i].used && strcasecmp(g_classes[i].name, name) == 0) return &g_classes[i];
    }
    return NULL;
}

SHIM(RegisterClassExA) {
    uint32_t wc = ARG(0);
    if (!wc) RET(0, 1);
    uint32_t style = M32(wc + 4u);
    uint32_t wndproc = M32(wc + 8u);
    uint32_t hinst = M32(wc + 20u);
    uint32_t cls_ptr = M32(wc + 40u);
    const char *cls_name = GSTR(cls_ptr);
    if (!cls_name) cls_name = "FF13Class";

    for (int i = 0; i < MAX_WND_CLASSES; ++i) {
        if (!g_classes[i].used) {
            g_classes[i].used = 1;
            snprintf(g_classes[i].name, sizeof(g_classes[i].name), "%s", cls_name);
            g_classes[i].wndproc = wndproc;
            g_classes[i].style = style;
            g_classes[i].hinstance = hinst;
            LOG("[user32] RegisterClassExA(\"%s\", wndproc=0x%08X) -> atom=0x%04X",
                cls_name, wndproc, 0xC000u + (uint32_t)i);
            RET(0xC000u + (uint32_t)i, 1);
        }
    }
    RET(0, 1);
}

SHIM(CreateWindowExA) {
    uint32_t ex_style = ARG(0);
    const char *cls = GSTR(ARG(1));
    const char *title = GSTR(ARG(2));
    uint32_t style = ARG(3);
    int32_t x = (int32_t)ARG(4);
    int32_t y = (int32_t)ARG(5);
    int32_t w = (int32_t)ARG(6);
    int32_t h = (int32_t)ARG(7);
    uint32_t lparam = ARG(11);

    if (w <= 0 || w == (int32_t)0x80000000u) w = 1280;
    if (h <= 0 || h == (int32_t)0x80000000u) h = 720;
    if (x == (int32_t)0x80000000u) x = 0;
    if (y == (int32_t)0x80000000u) y = 0;

    GuestWndClass *gc = find_class(cls);
    for (int i = 0; i < MAX_WINDOWS; ++i) {
        if (!g_windows[i].used) {
            GuestWindow *gw = &g_windows[i];
            memset(gw, 0, sizeof(*gw));
            gw->used = 1;
            gw->hwnd = g_next_hwnd;
            g_next_hwnd += 4u;
            gw->wndproc = gc ? gc->wndproc : 0u;
            gw->style = style;
            gw->ex_style = ex_style;
            gw->x = x;
            gw->y = y;
            gw->w = w;
            gw->h = h;
            gw->visible = (style & 0x10000000u /* WS_VISIBLE */) ? 1 : 0;
            if (title) snprintf(gw->title, sizeof(gw->title), "%s", title);

            LOG("[user32] CreateWindowExA(class=\"%s\", title=\"%s\", %dx%d) -> HWND=0x%08X",
                cls ? cls : "?", title ? title : "", w, h, gw->hwnd);

            /* Notify guest WndProc with WM_CREATE (0x0001) if registered. */
            if (gw->wndproc) {
                uint32_t cs = gmalloc(48u);
                if (cs) {
                    memset(MEM + cs, 0, 48u);
                    M32(cs + 0u) = lparam;
                    M32(cs + 16u) = (uint32_t)h;
                    M32(cs + 20u) = (uint32_t)w;
                    M32(cs + 24u) = (uint32_t)y;
                    M32(cs + 28u) = (uint32_t)x;
                    M32(cs + 32u) = style;
                    M32(cs + 44u) = ex_style;
                    uint32_t args[4] = { gw->hwnd, 0x0001u /* WM_CREATE */, 0u, cs };
                    rt_invoke(c, gw->wndproc, 4, args);
                    gfree(cs);
                }
            }
            RET(gw->hwnd, 12);
        }
    }
    RET(0, 12);
}

SHIM(DestroyWindow) {
    GuestWindow *gw = find_window(ARG(0));
    if (gw) gw->used = 0;
    RET(1, 1);
}

SHIM(DefWindowProcA) {
    uint32_t msg = ARG(1);
    if (msg == 0x0081u /* WM_NCCREATE */) RET(1, 4);
    RET(0, 4);
}

SHIM(ShowWindow) {
    GuestWindow *gw = find_window(ARG(0));
    uint32_t cmd = ARG(1);
    int prev = gw ? gw->visible : 0;
    if (gw) gw->visible = (cmd != 0u);
    RET((uint32_t)prev, 2);
}

SHIM(UpdateWindow)    { RET(1, 1); }
SHIM(IsWindow)        { RET(find_window(ARG(0)) ? 1u : 0u, 1); }
SHIM(IsWindowVisible) { GuestWindow *gw = find_window(ARG(0)); RET(gw && gw->visible ? 1u : 0u, 1); }
SHIM(IsIconic)        { GuestWindow *gw = find_window(ARG(0)); RET(gw && gw->iconic ? 1u : 0u, 1); }
SHIM(GetParent)       { RET(0, 1); }
SHIM(InvalidateRect)  { RET(1, 3); }

SHIM(GetClientRect) {
    GuestWindow *gw = find_window(ARG(0));
    uint32_t rc = ARG(1);
    if (!rc) RET(0, 2);
    M32(rc + 0u) = 0u;
    M32(rc + 4u) = 0u;
    M32(rc + 8u) = (uint32_t)(gw ? gw->w : 1280);
    M32(rc + 12u) = (uint32_t)(gw ? gw->h : 720);
    RET(1, 2);
}

SHIM(GetWindowRect) {
    GuestWindow *gw = find_window(ARG(0));
    uint32_t rc = ARG(1);
    if (!rc) RET(0, 2);
    int32_t x = gw ? gw->x : 0;
    int32_t y = gw ? gw->y : 0;
    int32_t w = gw ? gw->w : 1280;
    int32_t h = gw ? gw->h : 720;
    M32(rc + 0u)  = (uint32_t)x;
    M32(rc + 4u)  = (uint32_t)y;
    M32(rc + 8u)  = (uint32_t)(x + w);
    M32(rc + 12u) = (uint32_t)(y + h);
    RET(1, 2);
}

SHIM(AdjustWindowRectEx) {
    (void)ARG(0); (void)ARG(1); (void)ARG(2); (void)ARG(3);
    RET(1, 4);
}

SHIM(SetRect) {
    uint32_t rc = ARG(0);
    if (!rc) RET(0, 5);
    M32(rc + 0u)  = ARG(1);
    M32(rc + 4u)  = ARG(2);
    M32(rc + 8u)  = ARG(3);
    M32(rc + 12u) = ARG(4);
    RET(1, 5);
}

SHIM(SetWindowPos) {
    GuestWindow *gw = find_window(ARG(0));
    int32_t x = (int32_t)ARG(2), y = (int32_t)ARG(3);
    int32_t cx = (int32_t)ARG(4), cy = (int32_t)ARG(5);
    uint32_t flags = ARG(6);
    if (gw) {
        if (!(flags & 2u /* SWP_NOMOVE */)) { gw->x = x; gw->y = y; }
        if (!(flags & 1u /* SWP_NOSIZE */) && cx > 0 && cy > 0) { gw->w = cx; gw->h = cy; }
    }
    RET(1, 7);
}

SHIM(GetWindowPlacement) {
    GuestWindow *gw = find_window(ARG(0));
    uint32_t wp = ARG(1);
    if (!wp) RET(0, 2);
    memset(MEM + wp, 0, 44);
    M32(wp + 0u) = 44u;
    M32(wp + 8u) = 1u; /* SW_SHOWNORMAL */
    M32(wp + 28u) = (uint32_t)(gw ? gw->x : 0);
    M32(wp + 32u) = (uint32_t)(gw ? gw->y : 0);
    M32(wp + 36u) = (uint32_t)(gw ? gw->x + gw->w : 1280);
    M32(wp + 40u) = (uint32_t)(gw ? gw->y + gw->h : 720);
    RET(1, 2);
}

SHIM(SetWindowPlacement) { RET(1, 2); }

SHIM(GetWindowLongA) {
    GuestWindow *gw = find_window(ARG(0));
    int32_t idx = (int32_t)ARG(1);
    if (!gw) RET(0, 2);
    if (idx == -16 /* GWL_STYLE */) RET(gw->style, 2);
    if (idx == -20 /* GWL_EXSTYLE */) RET(gw->ex_style, 2);
    if (idx == -21 /* GWL_USERDATA */) RET(gw->user_data, 2);
    if (idx == -4  /* GWL_WNDPROC */) RET(gw->wndproc, 2);
    RET(0, 2);
}

SHIM(SetWindowLongA) {
    GuestWindow *gw = find_window(ARG(0));
    int32_t idx = (int32_t)ARG(1);
    uint32_t val = ARG(2);
    if (!gw) RET(0, 3);
    uint32_t prev = 0;
    if (idx == -16)      { prev = gw->style;     gw->style = val; }
    else if (idx == -20) { prev = gw->ex_style;  gw->ex_style = val; }
    else if (idx == -21) { prev = gw->user_data; gw->user_data = val; }
    else if (idx == -4)  { prev = gw->wndproc;   gw->wndproc = val; }
    RET(prev, 3);
}

SHIM(SetClassLongA)  { RET(0, 3); }

SHIM(SetWindowTextA) {
    GuestWindow *gw = find_window(ARG(0));
    const char *s = GSTR(ARG(1));
    if (gw && s) snprintf(gw->title, sizeof(gw->title), "%s", s);
    RET(1, 2);
}

SHIM(EnumWindows) { RET(1, 2); }

SHIM(EnumDisplaySettingsA) {
    uint32_t mode_num = ARG(1);
    uint32_t dm = ARG(2);
    if (!dm) RET(0, 3);
    /* Support ENUM_CURRENT_SETTINGS (-1), ENUM_REGISTRY_SETTINGS (-2), and mode 0 (1280x720@60). */
    if (mode_num != 0xFFFFFFFFu && mode_num != 0xFFFFFFFEu && mode_num != 0u) {
        RET(0, 3);
    }
    memset(MEM + dm, 0, 156);
    M16(dm + 36u)  = 156u;              /* dmSize (DEVMODEA) */
    M32(dm + 40u)  = 0x005C0000u;       /* DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY */
    M32(dm + 104u) = 32u;               /* dmBitsPerPel */
    M32(dm + 108u) = 1280u;             /* dmPelsWidth */
    M32(dm + 112u) = 720u;              /* dmPelsHeight */
    M32(dm + 120u) = 60u;               /* dmDisplayFrequency */
    RET(1, 3);
}

SHIM(EnumDisplayDevicesA) {
    uint32_t dev_num = ARG(1);
    uint32_t dd = ARG(2);
    if (!dd || dev_num > 0u) RET(0, 4);
    uint32_t cb = M32(dd);
    if (cb < 424u) cb = 424u;
    memset(MEM + dd + 4u, 0, cb - 4u);
    memcpy(MEM + dd + 4u, "\\\\.\\DISPLAY1", 13);
    memcpy(MEM + dd + 36u, "FF13 Host Display", 18);
    M32(dd + 164u) = 0x00000005u; /* DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | PRIMARY_DEVICE */
    RET(1, 4);
}

SHIM(ChangeDisplaySettingsExA) { RET(0 /* DISP_CHANGE_SUCCESSFUL */, 5); }
SHIM(MonitorFromWindow)        { RET(0x00200001u, 2); }

SHIM(GetMonitorInfoA) {
    uint32_t mi = ARG(1);
    if (!mi) RET(0, 2);
    uint32_t cb = M32(mi);
    M32(mi + 4u)  = 0u;    M32(mi + 8u)  = 0u;
    M32(mi + 12u) = 1280u; M32(mi + 16u) = 720u;
    M32(mi + 20u) = 0u;    M32(mi + 24u) = 0u;
    M32(mi + 28u) = 1280u; M32(mi + 32u) = 720u;
    M32(mi + 36u) = 1u;    /* MONITORINFOF_PRIMARY */
    if (cb >= 72u) memcpy(MEM + mi + 40u, "\\\\.\\DISPLAY1", 13);
    RET(1, 2);
}

SHIM(LoadIconA)   { RET(0x00300001u, 2); }
SHIM(LoadCursorA) { RET(0x00300002u, 2); }

SHIM(PeekMessageA) {
    uint32_t msg = ARG(0);
    if (g_quit_posted && msg) {
        memset(MEM + msg, 0, 28);
        M32(msg + 4u) = 0x0012u; /* WM_QUIT */
        M32(msg + 8u) = g_quit_code;
        g_quit_posted = 0;
        RET(1, 5);
    }
    RET(0, 5);
}

SHIM(TranslateMessage) { RET(0, 1); }
SHIM(DispatchMessageA) { RET(0, 1); }
SHIM(WaitMessage)      { RET(1, 0); }

SHIM(SendMessageA) {
    uint32_t hwnd = ARG(0), msg = ARG(1), wp = ARG(2), lp = ARG(3);
    GuestWindow *gw = find_window(hwnd);
    if (gw && gw->wndproc) {
        uint32_t args[4] = { hwnd, msg, wp, lp };
        uint32_t res = rt_invoke(c, gw->wndproc, 4, args);
        RET(res, 4);
    }
    RET(0, 4);
}

SHIM(PostMessageA)    { RET(1, 4); }
SHIM(PostQuitMessage) { g_quit_posted = 1; g_quit_code = ARG(0); RET(0, 1); }

SHIM(GetGUIThreadInfo) {
    uint32_t dst = ARG(1);
    if (dst) {
        uint32_t cb = M32(dst);
        if (cb >= 48u) memset(MEM + dst + 4u, 0, cb - 4u);
    }
    RET(1, 2);
}

SHIM(GetCursorPos) {
    uint32_t pt = ARG(0);
    if (pt) { M32(pt) = 640u; M32(pt + 4u) = 360u; }
    RET(1, 1);
}

SHIM(SetCursorPos)   { RET(1, 2); }
SHIM(ScreenToClient) { RET(1, 2); }
SHIM(ShowCursor)     { RET(0, 1); }
SHIM(ClipCursor)     { RET(1, 1); }
SHIM(SetCapture)     { RET(0, 1); }
SHIM(GetAsyncKeyState) { RET(0, 1); }

SHIM(IsClipboardFormatAvailable) { RET(0, 1); }
SHIM(OpenClipboard)              { RET(0, 1); }
SHIM(GetClipboardData)           { RET(0, 1); }
SHIM(CloseClipboard)             { RET(1, 0); }

SHIM(MessageBoxA) {
    const char *text = GSTR(ARG(1));
    const char *cap  = GSTR(ARG(2));
    rt_log("[user32] MessageBoxA(caption=\"%s\", text=\"%s\") -> IDOK",
           cap ? cap : "", text ? text : "");
    RET(1u /* IDOK */, 4);
}

SHIM(MessageBoxW) {
    const uint16_t *wt = GWSTR(ARG(1));
    const uint16_t *wc = GWSTR(ARG(2));
    char text[512], cap[256];
    size_t i = 0;
    if (wt) { while (wt[i] && i + 1 < sizeof(text)) { text[i] = wt[i] < 128u ? (char)wt[i] : '?'; i++; } }
    text[i] = '\0';
    i = 0;
    if (wc) { while (wc[i] && i + 1 < sizeof(cap)) { cap[i] = wc[i] < 128u ? (char)wc[i] : '?'; i++; } }
    cap[i] = '\0';
    rt_log("[user32] MessageBoxW(caption=\"%s\", text=\"%s\") -> IDOK", cap, text);
    RET(1u /* IDOK */, 4);
}

/* wsprintfA is __cdecl (variadic — caller cleans stack). */
SHIM(wsprintfA) {
    uint32_t dst_va = ARG(0);
    const char *fmt = GSTR(ARG(1));
    if (!dst_va || !fmt) RETC(0);

    char out[2048];
    size_t o = 0;
    uint32_t arg_idx = 2u;

    for (const char *p = fmt; *p && o + 1 < sizeof(out); ) {
        if (*p != '%') {
            out[o++] = *p++;
            continue;
        }
        p++;
        if (*p == '%') { out[o++] = '%'; p++; continue; }

        char spec[32];
        size_t si = 0;
        spec[si++] = '%';
        while (*p && (strchr("-+ #0", *p) != NULL) && si + 2 < sizeof(spec)) spec[si++] = *p++;
        while (*p && *p >= '0' && *p <= '9' && si + 2 < sizeof(spec)) spec[si++] = *p++;
        if (*p == '.' && si + 2 < sizeof(spec)) {
            spec[si++] = *p++;
            while (*p && *p >= '0' && *p <= '9' && si + 2 < sizeof(spec)) spec[si++] = *p++;
        }
        if (*p == 'l' || *p == 'h') p++;
        char conv = *p ? *p++ : '\0';
        if (!conv) break;

        spec[si++] = conv;
        spec[si] = '\0';

        uint32_t v = ARG(arg_idx++);
        int written = 0;
        if (conv == 's' || conv == 'S') {
            const char *s = GSTR(v);
            spec[si - 1] = 's';
            written = snprintf(out + o, sizeof(out) - o, spec, s ? s : "(null)");
        } else if (conv == 'c' || conv == 'C') {
            spec[si - 1] = 'c';
            written = snprintf(out + o, sizeof(out) - o, spec, (int)(v & 0xFFu));
        } else if (conv == 'd' || conv == 'i') {
            written = snprintf(out + o, sizeof(out) - o, spec, (int32_t)v);
        } else {
            written = snprintf(out + o, sizeof(out) - o, spec, (unsigned)v);
        }
        if (written > 0) {
            o += (size_t)written;
            if (o >= sizeof(out)) o = sizeof(out) - 1;
        }
    }
    out[o] = '\0';
    memcpy(MEM + dst_va, out, o + 1);
    RETC((uint32_t)o);
}

#define U32(name) { "USER32.dll", #name, shim_##name }

static const ShimDef g_u32_shims[] = {
    U32(EnumDisplaySettingsA),
    U32(SetClassLongA),
    U32(SetCapture),
    U32(GetGUIThreadInfo),
    U32(ScreenToClient),
    U32(GetCursorPos),
    U32(GetParent),
    U32(SendMessageA),
    U32(MessageBoxW),
    U32(ClipCursor),
    U32(ShowCursor),
    U32(DestroyWindow),
    U32(WaitMessage),
    U32(DispatchMessageA),
    U32(LoadIconA),
    U32(GetWindowLongA),
    U32(SetWindowTextA),
    U32(GetClientRect),
    U32(TranslateMessage),
    U32(PeekMessageA),
    U32(ShowWindow),
    U32(UpdateWindow),
    U32(RegisterClassExA),
    U32(LoadCursorA),
    U32(AdjustWindowRectEx),
    U32(SetRect),
    U32(CreateWindowExA),
    U32(EnumWindows),
    U32(GetWindowPlacement),
    U32(SetWindowPlacement),
    U32(IsWindow),
    U32(DefWindowProcA),
    U32(InvalidateRect),
    U32(SetWindowPos),
    U32(SetWindowLongA),
    U32(ChangeDisplaySettingsExA),
    U32(GetMonitorInfoA),
    U32(MonitorFromWindow),
    U32(EnumDisplayDevicesA),
    U32(PostMessageA),
    U32(PostQuitMessage),
    U32(IsClipboardFormatAvailable),
    U32(OpenClipboard),
    U32(GetClipboardData),
    U32(CloseClipboard),
    U32(wsprintfA),
    U32(GetAsyncKeyState),
    U32(MessageBoxA),
    U32(IsWindowVisible),
    U32(IsIconic),
    U32(SetCursorPos),
    U32(GetWindowRect),
    { NULL, NULL, NULL }
};

void rt_register_user32(void) {
    rt_register_shims(g_u32_shims);
}
