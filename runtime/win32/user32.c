/* USER32.dll HLE implementation covering all 52 static imports of ffxiiiimg.exe.
 *
 * M3 Windows host layer:
 *   - Creates real Win32 HWNDs for guest windows so native d3d9.dll renders directly
 *     to an OS window without deadlocking cross-thread calls.
 *   - HostWndProc never re-enters guest code directly; instead it enqueues relevant
 *     events into a thread-safe guest message ring drained by PeekMessageA/DispatchMessageA.
 *   - Cross-thread ShowWindow/SetWindowPos/SetWindowTextA avoid synchronous Win32
 *     SendMessage deadlocks (ARCHITECTURE.md section 6.3).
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
#define GUEST_MSG_CAP   256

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
    int      is_main;
    int      used;
    char     title[256];
#ifdef _WIN32
    HWND     host_hwnd;
    DWORD    owner_tid;
#endif
} GuestWindow;

typedef struct {
    uint32_t hwnd;
    uint32_t message;
    uint32_t wparam;
    uint32_t lparam;
    uint32_t time;
    int32_t  pt_x;
    int32_t  pt_y;
} GuestMsg;

static rt_mutex_t    g_u32_lock;
static int           g_u32_lock_ready = 0;
static GuestWndClass g_classes[MAX_WND_CLASSES];
static GuestWindow   g_windows[MAX_WINDOWS];
static uint32_t      g_next_hwnd = 0x00100100u;
static uint32_t      g_main_guest_hwnd = 0;

static GuestMsg      g_msg_q[GUEST_MSG_CAP];
static uint32_t      g_msg_head = 0;
static uint32_t      g_msg_tail = 0;
static int           g_quit_posted = 0;
static uint32_t      g_quit_code = 0;

static void ensure_u32_lock(void) {
    if (!g_u32_lock_ready) {
        rt_mutex_init(&g_u32_lock);
        g_u32_lock_ready = 1;
    }
}

static void enqueue_guest_msg(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp,
                              uint32_t time_ms, int32_t px, int32_t py) {
    ensure_u32_lock();
    rt_mutex_lock(&g_u32_lock);
    uint32_t next_tail = (g_msg_tail + 1u) % GUEST_MSG_CAP;
    if (next_tail == g_msg_head) {
        /* Drop oldest message when queue overflows rather than blocking UI thread. */
        g_msg_head = (g_msg_head + 1u) % GUEST_MSG_CAP;
    }
    GuestMsg *m = &g_msg_q[g_msg_tail];
    m->hwnd = hwnd;
    m->message = msg;
    m->wparam = wp;
    m->lparam = lp;
    m->time = time_ms;
    m->pt_x = px;
    m->pt_y = py;
    g_msg_tail = next_tail;
    rt_mutex_unlock(&g_u32_lock);
}

static GuestWindow *find_window_locked(uint32_t hwnd) {
    for (int i = 0; i < MAX_WINDOWS; ++i) {
        if (g_windows[i].used && g_windows[i].hwnd == hwnd) return &g_windows[i];
    }
    return NULL;
}

static GuestWindow *find_window(uint32_t hwnd) {
    ensure_u32_lock();
    rt_mutex_lock(&g_u32_lock);
    GuestWindow *gw = find_window_locked(hwnd);
    rt_mutex_unlock(&g_u32_lock);
    return gw;
}

#ifdef _WIN32
static uint32_t find_guest_hwnd_by_host(HWND h) {
    if (!h) return g_main_guest_hwnd;
    uint32_t g = (uint32_t)(uintptr_t)GetWindowLongPtrA(h, GWLP_USERDATA);
    if (g) return g;
    ensure_u32_lock();
    rt_mutex_lock(&g_u32_lock);
    for (int i = 0; i < MAX_WINDOWS; ++i) {
        if (g_windows[i].used && g_windows[i].host_hwnd == h) {
            g = g_windows[i].hwnd;
            break;
        }
    }
    rt_mutex_unlock(&g_u32_lock);
    return g ? g : g_main_guest_hwnd;
}

static int g_host_class_registered = 0;
static const char *k_host_class_name = "FF13RecompHostWindow";

static LRESULT CALLBACK host_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    uint32_t ghwnd = (uint32_t)(uintptr_t)GetWindowLongPtrA(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_CLOSE:
        LOG("[user32] Host WM_CLOSE received -> queuing guest WM_CLOSE & quit");
        if (ghwnd) enqueue_guest_msg(ghwnd, WM_CLOSE, 0, 0, GetTickCount(), 0, 0);
        g_quit_posted = 1;
        g_quit_code = 0;
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        if (ghwnd) {
            int32_t nw = (int32_t)(lp & 0xFFFFu);
            int32_t nh = (int32_t)((lp >> 16) & 0xFFFFu);
            ensure_u32_lock();
            rt_mutex_lock(&g_u32_lock);
            GuestWindow *gw = find_window_locked(ghwnd);
            if (gw) {
                if (nw > 0 && nh > 0) { gw->w = nw; gw->h = nh; }
                gw->iconic = (wp == SIZE_MINIMIZED) ? 1 : 0;
            }
            rt_mutex_unlock(&g_u32_lock);
            enqueue_guest_msg(ghwnd, WM_SIZE, (uint32_t)wp, (uint32_t)lp, GetTickCount(), 0, 0);
        }
        return 0;
    case WM_ACTIVATE:
    case WM_ACTIVATEAPP:
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        if (ghwnd) {
            enqueue_guest_msg(ghwnd, (uint32_t)msg, (uint32_t)wp, (uint32_t)lp, GetTickCount(), 0, 0);
        }
        break;
    default:
        break;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void ensure_host_window_class(void) {
    if (g_host_class_registered) return;
    WNDCLASSEXA wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    wc.lpfnWndProc = host_wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = k_host_class_name;
    if (RegisterClassExA(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
        g_host_class_registered = 1;
    }
}

static void pump_host_queue_current_thread(void) {
    MSG hmsg;
    int budget = 64;
    while (budget-- > 0 && PeekMessageA(&hmsg, NULL, 0, 0, PM_REMOVE)) {
        if (hmsg.message == WM_QUIT) {
            g_quit_posted = 1;
            g_quit_code = (uint32_t)hmsg.wParam;
            break;
        }
        uint32_t ghwnd = find_guest_hwnd_by_host(hmsg.hwnd);
        switch (hmsg.message) {
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
            TranslateMessage(&hmsg);
            if (ghwnd) {
                enqueue_guest_msg(ghwnd, (uint32_t)hmsg.message, (uint32_t)hmsg.wParam,
                                  (uint32_t)hmsg.lParam, (uint32_t)hmsg.time,
                                  (int32_t)hmsg.pt.x, (int32_t)hmsg.pt.y);
            }
            break;
        case WM_CHAR:
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_MOUSEWHEEL:
            if (ghwnd) {
                enqueue_guest_msg(ghwnd, (uint32_t)hmsg.message, (uint32_t)hmsg.wParam,
                                  (uint32_t)hmsg.lParam, (uint32_t)hmsg.time,
                                  (int32_t)hmsg.pt.x, (int32_t)hmsg.pt.y);
            }
            break;
        default:
            TranslateMessage(&hmsg);
            DispatchMessageA(&hmsg);
            break;
        }
    }
}
#endif

/* ---- Public runtime bridge helpers ---- */
void *rt_user32_get_host_hwnd(uint32_t guest_hwnd) {
#ifdef _WIN32
    ensure_u32_lock();
    rt_mutex_lock(&g_u32_lock);
    HWND res = NULL;
    if (guest_hwnd) {
        GuestWindow *gw = find_window_locked(guest_hwnd);
        if (gw && gw->host_hwnd) res = gw->host_hwnd;
    }
    if (!res && g_main_guest_hwnd) {
        GuestWindow *gw = find_window_locked(g_main_guest_hwnd);
        if (gw && gw->host_hwnd) res = gw->host_hwnd;
    }
    if (!res) {
        for (int i = 0; i < MAX_WINDOWS; ++i) {
            if (g_windows[i].used && g_windows[i].host_hwnd) {
                res = g_windows[i].host_hwnd;
                break;
            }
        }
    }
    rt_mutex_unlock(&g_u32_lock);
    return (void *)res;
#elif defined(FF13_USE_SDL2)
    (void)guest_hwnd;
    return rt_platform_window();
#else
    (void)guest_hwnd;
    return NULL;
#endif
}

uint32_t rt_user32_get_main_guest_hwnd(void) {
    return g_main_guest_hwnd;
}

void rt_user32_get_client_size(uint32_t guest_hwnd, uint32_t *w, uint32_t *h) {
    uint32_t rw = 1280u, rh = 720u;
    ensure_u32_lock();
    rt_mutex_lock(&g_u32_lock);
    GuestWindow *gw = guest_hwnd ? find_window_locked(guest_hwnd) : find_window_locked(g_main_guest_hwnd);
    if (gw) {
#ifdef _WIN32
        if (gw->host_hwnd && IsWindow(gw->host_hwnd)) {
            RECT rc;
            if (GetClientRect(gw->host_hwnd, &rc) && rc.right > 0 && rc.bottom > 0) {
                gw->w = (int32_t)rc.right;
                gw->h = (int32_t)rc.bottom;
            }
        }
#elif defined(FF13_USE_SDL2)
        /* Keep the guest window dimensions requested by FF13 (-Width / -Height) so
         * internal render resolution scaling (360p/480p/540p/720p/1080p) works cleanly
         * while DXVK hardware-upscales the backbuffer to the physical SDL2 surface. */
        if (gw->w <= 0 || gw->h <= 0) {
            const char *ew = getenv("FF13_WIDTH");
            const char *eh = getenv("FF13_HEIGHT");
            gw->w = (ew && atoi(ew) > 0) ? atoi(ew) : 1280;
            gw->h = (eh && atoi(eh) > 0) ? atoi(eh) : 720;
        }
#endif
        if (gw->w > 0) rw = (uint32_t)gw->w;
        if (gw->h > 0) rh = (uint32_t)gw->h;
    }
    rt_mutex_unlock(&g_u32_lock);
    if (w) *w = rw;
    if (h) *h = rh;
}

void rt_user32_pump_host_messages(void) {
#ifdef _WIN32
    pump_host_queue_current_thread();
#elif defined(FF13_USE_SDL2)
    rt_platform_pump();
    if (rt_platform_quit_requested()) g_quit_posted = 1;
#endif
}

int rt_user32_quit_requested(void) {
    return g_quit_posted;
}

static GuestWndClass *find_class(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < MAX_WND_CLASSES; ++i) {
        if (g_classes[i].used && strcasecmp(g_classes[i].name, name) == 0) return &g_classes[i];
    }
    return NULL;
}

/* ---- USER32.dll shims ---- */
SHIM(RegisterClassExA) {
    uint32_t wc = ARG(0);
    if (!wc) RET(0, 1);
    uint32_t style = M32(wc + 4u);
    uint32_t wndproc = M32(wc + 8u);
    uint32_t hinst = M32(wc + 20u);
    uint32_t cls_ptr = M32(wc + 40u);
    const char *cls_name = GSTR(cls_ptr);
    if (!cls_name) cls_name = "FF13Class";

    ensure_u32_lock();
    rt_mutex_lock(&g_u32_lock);
    GuestWndClass *existing = find_class(cls_name);
    if (existing) {
        existing->wndproc = wndproc;
        existing->style = style;
        existing->hinstance = hinst;
        uint32_t atom = 0xC000u + (uint32_t)(existing - g_classes);
        rt_mutex_unlock(&g_u32_lock);
        RET(atom, 1);
    }
    for (int i = 0; i < MAX_WND_CLASSES; ++i) {
        if (!g_classes[i].used) {
            g_classes[i].used = 1;
            snprintf(g_classes[i].name, sizeof(g_classes[i].name), "%s", cls_name);
            g_classes[i].wndproc = wndproc;
            g_classes[i].style = style;
            g_classes[i].hinstance = hinst;
            rt_mutex_unlock(&g_u32_lock);
            LOG("[user32] RegisterClassExA(\"%s\", wndproc=0x%08X) -> atom=0x%04X",
                cls_name, wndproc, 0xC000u + (uint32_t)i);
            RET(0xC000u + (uint32_t)i, 1);
        }
    }
    rt_mutex_unlock(&g_u32_lock);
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
    if (x == (int32_t)0x80000000u) x = 64;
    if (y == (int32_t)0x80000000u) y = 64;

    int is_probe = (cls && strcasecmp(cls, "STATIC") == 0);

    ensure_u32_lock();
    rt_mutex_lock(&g_u32_lock);
    GuestWndClass *gc = find_class(cls);
    GuestWindow *gw = NULL;
    for (int i = 0; i < MAX_WINDOWS; ++i) {
        if (!g_windows[i].used) {
            gw = &g_windows[i];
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
            gw->is_main = !is_probe;
            gw->visible = (!is_probe && (style & 0x10000000u /* WS_VISIBLE */)) ? 1 : 0;
            if (title && title[0]) {
                snprintf(gw->title, sizeof(gw->title), "%s", title);
            } else if (!is_probe) {
                snprintf(gw->title, sizeof(gw->title), "FINAL FANTASY XIII (ff13-recomp)");
            }
            if (gw->is_main) g_main_guest_hwnd = gw->hwnd;
            break;
        }
    }
    rt_mutex_unlock(&g_u32_lock);

    if (!gw) RET(0, 12);

#ifdef _WIN32
    ensure_host_window_class();
    DWORD host_style = is_probe ? WS_POPUP : (style & ~(WS_CHILD | WS_VISIBLE));
    if (!is_probe && host_style == 0u) host_style = WS_OVERLAPPEDWINDOW;
    int outer_w = w;
    int outer_h = h;
    int wx = is_probe ? 0 : CW_USEDEFAULT;
    int wy = is_probe ? 0 : CW_USEDEFAULT;

    HWND host_hwnd = CreateWindowExA(
        is_probe ? 0 : ex_style,
        k_host_class_name,
        gw->title[0] ? gw->title : "FINAL FANTASY XIII (ff13-recomp)",
        host_style,
        wx, wy, outer_w, outer_h,
        NULL, NULL, GetModuleHandleA(NULL), NULL);

    if (host_hwnd) {
        SetWindowLongPtrA(host_hwnd, GWLP_USERDATA, (LONG_PTR)(uintptr_t)gw->hwnd);
        gw->host_hwnd = host_hwnd;
        gw->owner_tid = GetCurrentThreadId();
        RECT crc;
        if (GetClientRect(host_hwnd, &crc) && crc.right > 0 && crc.bottom > 0) {
            gw->w = (int32_t)crc.right;
            gw->h = (int32_t)crc.bottom;
        }
        if (!is_probe && gw->visible) {
            ShowWindow(host_hwnd, SW_SHOW);
            UpdateWindow(host_hwnd);
        }
    } else {
        rt_log("[user32] warning: host CreateWindowExA failed (err=%lu)", (unsigned long)GetLastError());
    }
#endif

    LOG("[user32] CreateWindowExA(class=\"%s\", title=\"%s\", %dx%d) -> HWND=0x%08X (host=%p)",
        cls ? cls : "?", gw->title, w, h, gw->hwnd,
#ifdef _WIN32
        (void *)gw->host_hwnd
#else
        NULL
#endif
    );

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
#ifndef _WIN32
    /* If the main guest window was created initially visible (WS_VISIBLE), enqueue Win32
     * activation & focus messages immediately so FF13's WndProc sets *(uint8_t*)0x283EAD0 = 1
     * and polls DirectInput SysMouse (used by both touchscreen drag and gamepad right-stick camera). */
    if (gw->is_main && gw->visible) {
        enqueue_guest_msg(gw->hwnd, 0x001Cu /* WM_ACTIVATEAPP */, 1u, 0u, 0u, 0, 0);
        enqueue_guest_msg(gw->hwnd, 0x0006u /* WM_ACTIVATE */,    1u /* WA_ACTIVE */, 0u, 0u, 0, 0);
        enqueue_guest_msg(gw->hwnd, 0x0007u /* WM_SETFOCUS */,    0u, 0u, 0u, 0, 0);
    }
#endif
    RET(gw->hwnd, 12);
}

SHIM(DestroyWindow) {
    uint32_t hwnd = ARG(0);
    GuestWindow *gw = find_window(hwnd);
    if (gw) {
#ifdef _WIN32
        if (gw->host_hwnd) {
            if (GetCurrentThreadId() == gw->owner_tid) {
                DestroyWindow(gw->host_hwnd);
            } else {
                PostMessageA(gw->host_hwnd, WM_CLOSE, 0, 0);
            }
            gw->host_hwnd = NULL;
        }
#endif
        if (g_main_guest_hwnd == hwnd) g_main_guest_hwnd = 0;
        gw->used = 0;
    }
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
    if (gw) {
        gw->visible = (cmd != 0u);
#ifdef _WIN32
        if (gw->host_hwnd && gw->is_main) {
            if (GetCurrentThreadId() == gw->owner_tid) {
                ShowWindow(gw->host_hwnd, (int)cmd);
            } else {
                ShowWindowAsync(gw->host_hwnd, (int)cmd);
            }
        }
#else
        if (gw->is_main && !prev && gw->visible) {
            enqueue_guest_msg(gw->hwnd, 0x001Cu /* WM_ACTIVATEAPP */, 1u, 0u, 0u, 0, 0);
            enqueue_guest_msg(gw->hwnd, 0x0006u /* WM_ACTIVATE */,    1u /* WA_ACTIVE */, 0u, 0u, 0, 0);
            enqueue_guest_msg(gw->hwnd, 0x0007u /* WM_SETFOCUS */,    0u, 0u, 0u, 0, 0);
        }
#endif
    }
    RET((uint32_t)prev, 2);
}

SHIM(UpdateWindow) {
#ifdef _WIN32
    GuestWindow *gw = find_window(ARG(0));
    if (gw && gw->host_hwnd && gw->is_main && GetCurrentThreadId() == gw->owner_tid) {
        UpdateWindow(gw->host_hwnd);
    }
#endif
    RET(1, 1);
}

SHIM(IsWindow)        { RET(find_window(ARG(0)) ? 1u : 0u, 1); }
SHIM(IsWindowVisible) { GuestWindow *gw = find_window(ARG(0)); RET(gw && gw->visible ? 1u : 0u, 1); }
SHIM(IsIconic)        { GuestWindow *gw = find_window(ARG(0)); RET(gw && gw->iconic ? 1u : 0u, 1); }
SHIM(GetParent)       { RET(0, 1); }
SHIM(InvalidateRect)  { RET(1, 3); }

SHIM(GetClientRect) {
    uint32_t hwnd = ARG(0);
    uint32_t rc = ARG(1);
    if (!rc) RET(0, 2);
    uint32_t w = 1280u, h = 720u;
    rt_user32_get_client_size(hwnd, &w, &h);
    M32(rc + 0u) = 0u;
    M32(rc + 4u) = 0u;
    M32(rc + 8u) = w;
    M32(rc + 12u) = h;
    RET(1, 2);
}

SHIM(GetWindowRect) {
    GuestWindow *gw = find_window(ARG(0));
    uint32_t rc = ARG(1);
    if (!rc) RET(0, 2);
#ifdef _WIN32
    if (gw && gw->host_hwnd && IsWindow(gw->host_hwnd)) {
        RECT r;
        if (GetWindowRect(gw->host_hwnd, &r)) {
            M32(rc + 0u)  = (uint32_t)(int32_t)r.left;
            M32(rc + 4u)  = (uint32_t)(int32_t)r.top;
            M32(rc + 8u)  = (uint32_t)(int32_t)r.right;
            M32(rc + 12u) = (uint32_t)(int32_t)r.bottom;
            RET(1, 2);
        }
    }
#endif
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
    uint32_t rc = ARG(0);
#ifdef _WIN32
    if (rc) {
        RECT r;
        r.left   = (LONG)(int32_t)M32(rc + 0u);
        r.top    = (LONG)(int32_t)M32(rc + 4u);
        r.right  = (LONG)(int32_t)M32(rc + 8u);
        r.bottom = (LONG)(int32_t)M32(rc + 12u);
        AdjustWindowRectEx(&r, ARG(1), ARG(2) ? TRUE : FALSE, ARG(3));
        M32(rc + 0u)  = (uint32_t)(int32_t)r.left;
        M32(rc + 4u)  = (uint32_t)(int32_t)r.top;
        M32(rc + 8u)  = (uint32_t)(int32_t)r.right;
        M32(rc + 12u) = (uint32_t)(int32_t)r.bottom;
    }
#else
    (void)rc;
#endif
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
#ifdef _WIN32
        /* Only call host SetWindowPos on the owning thread to prevent cross-thread deadlocks. */
        if (gw->host_hwnd && gw->is_main && GetCurrentThreadId() == gw->owner_tid) {
            if (!(flags & 1u) && cx > 0 && cy > 0) {
                RECT rc = { 0, 0, cx, cy };
                DWORD hs = (DWORD)GetWindowLongA(gw->host_hwnd, GWL_STYLE);
                AdjustWindowRectEx(&rc, hs, FALSE, 0);
                SetWindowPos(gw->host_hwnd, NULL, x, y, rc.right - rc.left, rc.bottom - rc.top,
                             (flags & (SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW)) | SWP_NOZORDER);
            }
        }
#endif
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
    if (gw && s) {
        snprintf(gw->title, sizeof(gw->title), "%s", s);
#ifdef _WIN32
        if (gw->host_hwnd && gw->is_main && GetCurrentThreadId() == gw->owner_tid) {
            SetWindowTextA(gw->host_hwnd, gw->title);
        }
#endif
    }
    RET(1, 2);
}

SHIM(EnumWindows) { RET(1, 2); }

SHIM(EnumDisplaySettingsA) {
    uint32_t mode_num = ARG(1);
    uint32_t dm = ARG(2);
    if (!dm) RET(0, 3);
    static const struct { uint32_t w, h, hz; } k_modes[] = {
        { 1280u, 720u,  60u },
        { 1920u, 1080u, 60u },
        { 1600u, 900u,  60u },
        { 1024u, 768u,  60u },
        { 1024u, 576u,  60u },
        { 960u,  540u,  60u },
        { 854u,  480u,  60u },
        { 800u,  600u,  60u },
        { 640u,  360u,  60u },
        { 424u,  240u,  60u },
    };
    uint32_t w = 1280u, h = 720u, hz = 60u;
    if (mode_num == 0xFFFFFFFFu || mode_num == 0xFFFFFFFEu) {
#ifdef _WIN32
        DEVMODEA hdm;
        memset(&hdm, 0, sizeof(hdm));
        hdm.dmSize = sizeof(hdm);
        if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &hdm) && hdm.dmPelsWidth > 0) {
            w = (uint32_t)hdm.dmPelsWidth;
            h = (uint32_t)hdm.dmPelsHeight;
            hz = hdm.dmDisplayFrequency ? (uint32_t)hdm.dmDisplayFrequency : 60u;
        }
#endif
    } else if (mode_num < (uint32_t)(sizeof(k_modes) / sizeof(k_modes[0]))) {
        w = k_modes[mode_num].w;
        h = k_modes[mode_num].h;
        hz = k_modes[mode_num].hz;
    } else {
        RET(0, 3);
    }
    memset(MEM + dm, 0, 156);
    M16(dm + 36u)  = 156u;              /* dmSize (DEVMODEA) */
    M32(dm + 40u)  = 0x005C0000u;       /* DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY */
    M32(dm + 104u) = 32u;               /* dmBitsPerPel */
    M32(dm + 108u) = w;                 /* dmPelsWidth */
    M32(dm + 112u) = h;                 /* dmPelsHeight */
    M32(dm + 120u) = hz;                /* dmDisplayFrequency */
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
    int32_t mw = 1920, mh = 1080;
#ifdef _WIN32
    mw = GetSystemMetrics(SM_CXSCREEN);
    mh = GetSystemMetrics(SM_CYSCREEN);
    if (mw <= 0) mw = 1920;
    if (mh <= 0) mh = 1080;
#endif
    M32(mi + 4u)  = 0u;           M32(mi + 8u)  = 0u;
    M32(mi + 12u) = (uint32_t)mw; M32(mi + 16u) = (uint32_t)mh;
    M32(mi + 20u) = 0u;           M32(mi + 24u) = 0u;
    M32(mi + 28u) = (uint32_t)mw; M32(mi + 32u) = (uint32_t)mh;
    M32(mi + 36u) = 1u;           /* MONITORINFOF_PRIMARY */
    if (cb >= 72u) memcpy(MEM + mi + 40u, "\\\\.\\DISPLAY1", 13);
    RET(1, 2);
}

SHIM(LoadIconA)   { RET(0x00300001u, 2); }
SHIM(LoadCursorA) { RET(0x00300002u, 2); }

SHIM(PeekMessageA) {
    uint32_t msg_va = ARG(0);
    uint32_t remove_flags = ARG(4);

#ifdef _WIN32
    pump_host_queue_current_thread();
#endif

    ensure_u32_lock();
    rt_mutex_lock(&g_u32_lock);
    if (g_msg_head != g_msg_tail) {
        GuestMsg m = g_msg_q[g_msg_head];
        if (remove_flags & 1u /* PM_REMOVE */) {
            g_msg_head = (g_msg_head + 1u) % GUEST_MSG_CAP;
        }
        rt_mutex_unlock(&g_u32_lock);
        if (msg_va) {
            M32(msg_va + 0u)  = m.hwnd;
            M32(msg_va + 4u)  = m.message;
            M32(msg_va + 8u)  = m.wparam;
            M32(msg_va + 12u) = m.lparam;
            M32(msg_va + 16u) = m.time;
            M32(msg_va + 20u) = (uint32_t)m.pt_x;
            M32(msg_va + 24u) = (uint32_t)m.pt_y;
        }
        RET(1, 5);
    }
    rt_mutex_unlock(&g_u32_lock);

    if (g_quit_posted && msg_va) {
        memset(MEM + msg_va, 0, 28);
        M32(msg_va + 4u) = 0x0012u; /* WM_QUIT */
        M32(msg_va + 8u) = g_quit_code;
        if (remove_flags & 1u) g_quit_posted = 0;
        RET(1, 5);
    }
    RET(0, 5);
}

SHIM(TranslateMessage) { RET(0, 1); }

SHIM(DispatchMessageA) {
    uint32_t msg_va = ARG(0);
    if (!msg_va) RET(0, 1);
    uint32_t hwnd = M32(msg_va + 0u);
    uint32_t msg  = M32(msg_va + 4u);
    uint32_t wp   = M32(msg_va + 8u);
    uint32_t lp   = M32(msg_va + 12u);
    GuestWindow *gw = find_window(hwnd ? hwnd : g_main_guest_hwnd);
    if (gw && gw->wndproc) {
        uint32_t args[4] = { gw->hwnd, msg, wp, lp };
        uint32_t res = rt_invoke(c, gw->wndproc, 4, args);
        RET(res, 1);
    }
    RET(0, 1);
}

SHIM(WaitMessage) {
#ifdef _WIN32
    Sleep(1);
#endif
    RET(1, 0);
}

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

SHIM(PostMessageA) {
    enqueue_guest_msg(ARG(0), ARG(1), ARG(2), ARG(3),
#ifdef _WIN32
                      GetTickCount(),
#else
                      0u,
#endif
                      0, 0);
    RET(1, 4);
}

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
    if (pt) {
#ifdef _WIN32
        POINT p;
        if (GetCursorPos(&p)) {
            M32(pt) = (uint32_t)(int32_t)p.x;
            M32(pt + 4u) = (uint32_t)(int32_t)p.y;
            RET(1, 1);
        }
#endif
        M32(pt) = 640u; M32(pt + 4u) = 360u;
    }
    RET(1, 1);
}

SHIM(SetCursorPos) {
    /* Do not warp or lock the host mouse cursor in windowed mode. */
    RET(1, 2);
}

SHIM(ScreenToClient) {
    uint32_t hwnd = ARG(0), pt = ARG(1);
#ifdef _WIN32
    HWND hh = (HWND)rt_user32_get_host_hwnd(hwnd);
    if (hh && pt) {
        POINT p = { (LONG)(int32_t)M32(pt), (LONG)(int32_t)M32(pt + 4u) };
        BOOL ok = ScreenToClient(hh, &p);
        M32(pt) = (uint32_t)(int32_t)p.x;
        M32(pt + 4u) = (uint32_t)(int32_t)p.y;
        RET(ok ? 1u : 0u, 2);
    }
#else
    (void)hwnd; (void)pt;
#endif
    RET(1, 2);
}

SHIM(ShowCursor) {
    /* Keep host Windows cursor visible; track virtual guest display count only. */
    static int g_cursor_disp = 0;
    if (ARG(0)) g_cursor_disp++;
    else g_cursor_disp--;
    RET((uint32_t)g_cursor_disp, 1);
}

SHIM(ClipCursor)     { RET(1, 1); }
SHIM(SetCapture)     { RET(0, 1); }

SHIM(GetAsyncKeyState) {
#ifdef _WIN32
    SHORT st = GetAsyncKeyState((int)(int32_t)ARG(0));
    RET((uint32_t)(uint16_t)st, 1);
#elif defined(FF13_USE_SDL2)
    int down = rt_platform_vk_down((int)(int32_t)ARG(0));
    RET(down ? 0x8000u : 0u, 1);
#else
    RET(0, 1);
#endif
}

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
    ensure_u32_lock();
    rt_register_shims(g_u32_shims);
}
