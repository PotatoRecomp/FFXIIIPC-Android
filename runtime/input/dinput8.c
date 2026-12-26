/* DirectInput 8 HLE implementation (DINPUT8.dll: DirectInput8Create).
 *
 * Provides IDirectInput8A (11 COM methods) and IDirectInputDevice8A (32 COM methods)
 * backed by Win32 keyboard/mouse state on Windows x64 (and SDL2/Android gamepad in M4).
 */
#include "rt.h"
#include "ff13_cheats.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t k_guid_sys_mouse[16] = {
    0x60, 0x2B, 0x1D, 0x6F, 0xA0, 0xD5, 0xCF, 0x11,
    0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00
};
static const uint8_t k_guid_sys_keyboard[16] = {
    0x61, 0x2B, 0x1D, 0x6F, 0xA0, 0xD5, 0xCF, 0x11,
    0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00
};

enum { DI_DEV_KEYBOARD = 1, DI_DEV_MOUSE = 2 };

#define MAX_DI_DEVS 16

typedef struct {
    int used;
    int kind;
    uint32_t refcount;
    uint32_t seq;
    uint8_t prev_keys[256];
    int32_t last_mx;
    int32_t last_my;
    int mouse_init;
} DIDevState;

static DIDevState g_di_devs[MAX_DI_DEVS];
static uint32_t g_di8_vtbl = 0;
static uint32_t g_didev_vtbl = 0;
static uint32_t g_di8_obj = 0;

static int guid_eq(uint32_t guest_va, const uint8_t ref[16]) {
    if (!rt_mem_is_valid_ptr(guest_va, 16u)) return 0;
    return memcmp(MEM + guest_va, ref, 16u) == 0;
}

static DIDevState *get_dev(uint32_t guest_obj) {
    if (!rt_mem_is_valid_ptr(guest_obj, 16u)) return NULL;
    uint32_t idx = M32(guest_obj + 4u);
    if (idx >= MAX_DI_DEVS || !g_di_devs[idx].used) return NULL;
    return &g_di_devs[idx];
}

/* Optional scripted key injection (--script-keys="frame:dik:dur,...") for automated bring-up tests. */
typedef struct {
    uint64_t start_frame;
    uint32_t dur_frames;
    uint8_t  dik;
    int      logged;
} ScriptKey;

static ScriptKey g_script_keys[32];
static int       g_script_key_count = -1;

static void apply_script_keys(uint8_t out[256]) {
    if (!g_rt_cfg.script_keys[0]) return;
    if (g_script_key_count < 0) {
        g_script_key_count = 0;
        const char *p = g_rt_cfg.script_keys;
        while (*p && g_script_key_count < 32) {
            char *e1 = NULL, *e2 = NULL, *e3 = NULL;
            unsigned long fr = strtoul(p, &e1, 0);
            if (!e1 || *e1 != ':') break;
            unsigned long dk = strtoul(e1 + 1, &e2, 0);
            if (!e2 || *e2 != ':') break;
            unsigned long du = strtoul(e2 + 1, &e3, 0);
            g_script_keys[g_script_key_count].start_frame = (uint64_t)fr;
            g_script_keys[g_script_key_count].dik         = (uint8_t)(dk & 0xFFu);
            g_script_keys[g_script_key_count].dur_frames  = (uint32_t)(du ? du : 4u);
            g_script_keys[g_script_key_count].logged      = 0;
            g_script_key_count++;
            if (!e3 || *e3 != ',') break;
            p = e3 + 1;
        }
    }
    uint64_t cur = rt_d3d9_get_present_count();
    for (int i = 0; i < g_script_key_count; ++i) {
        ScriptKey *sk = &g_script_keys[i];
        if (cur >= sk->start_frame && cur < sk->start_frame + sk->dur_frames) {
            out[sk->dik] = 0x80u;
            if (!sk->logged) {
                sk->logged = 1;
                LOG("[dinput8] script-key press dik=0x%02X at frame #%llu (dur=%u)",
                    sk->dik, (unsigned long long)cur, sk->dur_frames);
            }
        }
    }
}

/* Fill 256-byte DirectInput keyboard state (DIK scancodes -> 0x80 if pressed). */
static void sample_dik_keyboard(uint8_t out[256]) {
    memset(out, 0, 256);
    apply_script_keys(out);
#ifdef _WIN32
    static const struct { uint8_t vk; uint8_t dik; } k_map[] = {
        { VK_ESCAPE, 0x01 }, { '1', 0x02 }, { '2', 0x03 }, { '3', 0x04 }, { '4', 0x05 },
        { '5', 0x06 }, { '6', 0x07 }, { '7', 0x08 }, { '8', 0x09 }, { '9', 0x0A }, { '0', 0x0B },
        { VK_OEM_MINUS, 0x0C }, { VK_OEM_PLUS, 0x0D }, { VK_BACK, 0x0E }, { VK_TAB, 0x0F },
        { 'Q', 0x10 }, { 'W', 0x11 }, { 'E', 0x12 }, { 'R', 0x13 }, { 'T', 0x14 },
        { 'Y', 0x15 }, { 'U', 0x16 }, { 'I', 0x17 }, { 'O', 0x18 }, { 'P', 0x19 },
        { VK_OEM_4, 0x1A }, { VK_OEM_6, 0x1B }, { VK_RETURN, 0x1C }, { VK_LCONTROL, 0x1D },
        { 'A', 0x1E }, { 'S', 0x1F }, { 'D', 0x20 }, { 'F', 0x21 }, { 'G', 0x22 },
        { 'H', 0x23 }, { 'J', 0x24 }, { 'K', 0x25 }, { 'L', 0x26 },
        { VK_OEM_1, 0x27 }, { VK_OEM_7, 0x28 }, { VK_OEM_3, 0x29 }, { VK_LSHIFT, 0x2A },
        { VK_OEM_5, 0x2B },
        { 'Z', 0x2C }, { 'X', 0x2D }, { 'C', 0x2E }, { 'V', 0x2F }, { 'B', 0x30 },
        { 'N', 0x31 }, { 'M', 0x32 }, { VK_OEM_COMMA, 0x33 }, { VK_OEM_PERIOD, 0x34 },
        { VK_OEM_2, 0x35 }, { VK_RSHIFT, 0x36 }, { VK_LMENU, 0x38 }, { VK_SPACE, 0x39 },
        { VK_F1, 0x3B }, { VK_F2, 0x3C }, { VK_F3, 0x3D }, { VK_F4, 0x3E }, { VK_F5, 0x3F },
        { VK_F6, 0x40 }, { VK_F7, 0x41 }, { VK_F8, 0x42 }, { VK_F9, 0x43 }, { VK_F10, 0x44 },
        { VK_F11, 0x57 }, { VK_F12, 0x58 },
        { VK_RCONTROL, 0x9D }, { VK_RMENU, 0xB8 },
        { VK_HOME, 0xC7 }, { VK_UP, 0xC8 }, { VK_PRIOR, 0xC9 },
        { VK_LEFT, 0xCB }, { VK_RIGHT, 0xCD },
        { VK_END, 0xCF }, { VK_DOWN, 0xD0 }, { VK_NEXT, 0xD1 },
        { VK_INSERT, 0xD2 }, { VK_DELETE, 0xD3 },
    };
    HWND fg = GetForegroundWindow();
    HWND main_h = (HWND)rt_user32_get_host_hwnd(0u);
    if (main_h && fg != main_h) return;
    for (size_t i = 0; i < sizeof(k_map) / sizeof(k_map[0]); ++i) {
        if (GetAsyncKeyState((int)k_map[i].vk) & 0x8000) {
            out[k_map[i].dik] = 0x80u;
        }
    }
#elif defined(FF13_USE_SDL2)
    rt_platform_sample_dik(out);
#endif
    /* M7.2 Title Screen frame-0 black-background guard:
     * Suppress trailing confirm/skip keys for 8 frames (~130ms) right after a real Bink2
     * FMV closes so the key press that exited LMV cannot abort frame 0 of the Title reveal
     * fade-in before its background alpha steps off 0.0.
     */
    {
        uint64_t close_fr = rt_bink2_last_close_frame();
        if (close_fr > 0ull) {
            uint64_t cur_fr = rt_d3d9_get_present_count();
            if (cur_fr >= close_fr && (cur_fr - close_fr) <= 8ull) {
                out[0x1C] = 0u; /* DIK_RETURN */
                out[0x39] = 0u; /* DIK_SPACE */
                out[0x02] = 0u; /* DIK_1 (Skip) */
                out[0x0B] = 0u; /* DIK_0 (Pause) */
            }
        }
    }
}

/* The same, and the left stick click (left Shift) also turns the page of the seven accessories in the Equipment screen. */
static void sample_keys(uint8_t out[256]) {
    static uint8_t s_stick_click = 0;
    sample_dik_keyboard(out);
    if (out[0x2A] && !s_stick_click && rt_accessories_page() >= 0) rt_accessories_switch_page();
    s_stick_click = out[0x2A];
}

/* ---- IDirectInputDevice8A (32 COM slots) ---- */
SHIM(didev_qi) {
    uint32_t ppv = ARG(2);
    if (ppv) M32(ppv) = ARG(0);
    DIDevState *d = get_dev(ARG(0));
    if (d) d->refcount++;
    RET(0u, 3);
}
SHIM(didev_addref) {
    DIDevState *d = get_dev(ARG(0));
    RET(d ? ++d->refcount : 0u, 1);
}
SHIM(didev_release) {
    uint32_t obj = ARG(0);
    DIDevState *d = get_dev(obj);
    if (!d) RET(0u, 1);
    if (d->refcount > 0u) d->refcount--;
    uint32_t left = d->refcount;
    if (left == 0u) {
        d->used = 0;
        gfree(obj);
    }
    RET(left, 1);
}
SHIM(didev_get_caps) {
    DIDevState *d = get_dev(ARG(0));
    uint32_t p = ARG(1);
    if (!d || !p) RET(0x80070057u, 2);
    uint32_t sz = M32(p);
    if (sz >= 44u) {
        memset(MEM + p + 4u, 0, sz - 4u);
        M32(p + 4u)  = 0x00000005u; /* DIDC_ATTACHED | DIDC_EMULATED */
        M32(p + 8u)  = (d->kind == DI_DEV_KEYBOARD) ? 0x00000413u : 0x00000112u;
        M32(p + 12u) = (d->kind == DI_DEV_KEYBOARD) ? 0u : 3u;   /* dwAxes */
        M32(p + 16u) = (d->kind == DI_DEV_KEYBOARD) ? 128u : 3u; /* dwButtons */
    }
    RET(0u, 2);
}
SHIM(didev_enum_objects)      { RET(0u, 4); }
SHIM(didev_get_property)      { RET(0x80004001u /* E_NOTIMPL */, 3); }
SHIM(didev_set_property)      { RET(0u, 3); }
SHIM(didev_acquire)           { RET(0u, 1); }
SHIM(didev_unacquire)         { RET(0u, 1); }

SHIM(didev_get_device_state) {
    DIDevState *d = get_dev(ARG(0));
    uint32_t cb = ARG(1), dst = ARG(2);
    if (!d || !dst || cb == 0u) RET(0x80070057u, 3);
    memset(MEM + dst, 0, cb);
    if (d->kind == DI_DEV_KEYBOARD) {
        uint8_t ks[256];
        sample_keys(ks);
        uint32_t n = cb < 256u ? cb : 256u;
        memcpy(MEM + dst, ks, n);
    } else if (d->kind == DI_DEV_MOUSE) {
#ifdef _WIN32
        HWND fg = GetForegroundWindow();
        HWND main_h = (HWND)rt_user32_get_host_hwnd(0u);
        if (main_h && fg != main_h) {
            d->mouse_init = 0;
            RET(0u, 3);
        }
        POINT pt;
        int32_t dx = 0, dy = 0;
        if (GetCursorPos(&pt)) {
            if (d->mouse_init) {
                dx = (int32_t)pt.x - d->last_mx;
                dy = (int32_t)pt.y - d->last_my;
            }
            d->last_mx = (int32_t)pt.x;
            d->last_my = (int32_t)pt.y;
            d->mouse_init = 1;
        }
        if (cb >= 12u) {
            M32(dst + 0u) = (uint32_t)dx;
            M32(dst + 4u) = (uint32_t)dy;
            M32(dst + 8u) = 0u;
        }
        if (cb >= 15u) {
            M8(dst + 12u) = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) ? 0x80u : 0u;
            M8(dst + 13u) = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) ? 0x80u : 0u;
            M8(dst + 14u) = (GetAsyncKeyState(VK_MBUTTON) & 0x8000) ? 0x80u : 0u;
        }
#elif defined(FF13_USE_SDL2)
        int32_t dx = 0, dy = 0;
        uint8_t btns[3] = {0, 0, 0};
        rt_platform_sample_mouse(&dx, &dy, btns);
        if (cb >= 12u) {
            M32(dst + 0u) = (uint32_t)dx;
            M32(dst + 4u) = (uint32_t)dy;
            M32(dst + 8u) = 0u;
        }
        if (cb >= 15u) {
            M8(dst + 12u) = btns[0];
            M8(dst + 13u) = btns[1];
            M8(dst + 14u) = btns[2];
        }
#endif
    }
    RET(0u, 3);
}

SHIM(didev_get_device_data) {
    DIDevState *d = get_dev(ARG(0));
    uint32_t elem_sz = ARG(1), buf = ARG(2), pcnt = ARG(3), flags = ARG(4);
    uint32_t cap = pcnt ? M32(pcnt) : 0u;
    uint32_t count = 0u;
    if (d && d->kind == DI_DEV_KEYBOARD && elem_sz >= 16u) {
        uint8_t cur[256];
        sample_keys(cur);
        for (uint32_t k = 0; k < 256u && count < cap; ++k) {
            if (cur[k] == d->prev_keys[k]) continue;
            if (buf) {
                uint32_t e = buf + count * elem_sz;
                memset(MEM + e, 0, elem_sz);
                M32(e + 0u)  = k;
                M32(e + 4u)  = cur[k];
                M32(e + 8u)  =
#ifdef _WIN32
                    (uint32_t)GetTickCount();
#else
                    0u;
#endif
                M32(e + 12u) = ++d->seq;
            }
            if (!(flags & 1u /* DIGDD_PEEK */)) d->prev_keys[k] = cur[k];
            count++;
        }
    }
    if (pcnt) M32(pcnt) = count;
    RET(0u, 5);
}

SHIM(didev_set_data_format)   { RET(0u, 2); }
SHIM(didev_set_event)         { RET(0u, 2); }
SHIM(didev_set_coop)          { RET(0u, 3); }
SHIM(didev_get_obj_info)      { RET(0x80004001u, 4); }
SHIM(didev_get_dev_info)      { RET(0x80004001u, 2); }
SHIM(didev_run_cpl)           { RET(0u, 3); }
SHIM(didev_initialize)        { RET(0u, 4); }
SHIM(didev_create_effect)     { RET(0x80004001u, 5); }
SHIM(didev_enum_effects)      { RET(0u, 4); }
SHIM(didev_get_effect_info)   { RET(0x80004001u, 3); }
SHIM(didev_get_ff_state)      { RET(0x80004001u, 2); }
SHIM(didev_send_ff_cmd)       { RET(0x80004001u, 2); }
SHIM(didev_enum_created_fx)   { RET(0u, 4); }
SHIM(didev_escape)            { RET(0x80004001u, 2); }
SHIM(didev_poll)              { RET(1u /* DI_NOEFFECT */, 1); }
SHIM(didev_send_dev_data)     { RET(0x80004001u, 5); }
SHIM(didev_enum_fx_file)      { RET(0x80004001u, 5); }
SHIM(didev_write_fx_file)     { RET(0x80004001u, 5); }
SHIM(didev_build_action_map)  { RET(0x80004001u, 4); }
SHIM(didev_set_action_map)    { RET(0x80004001u, 4); }
SHIM(didev_get_image_info)    { RET(0x80004001u, 2); }

static const ShimFn k_didev_fns[] = {
    shim_didev_qi, shim_didev_addref, shim_didev_release,
    shim_didev_get_caps, shim_didev_enum_objects, shim_didev_get_property, shim_didev_set_property,
    shim_didev_acquire, shim_didev_unacquire, shim_didev_get_device_state, shim_didev_get_device_data,
    shim_didev_set_data_format, shim_didev_set_event, shim_didev_set_coop, shim_didev_get_obj_info,
    shim_didev_get_dev_info, shim_didev_run_cpl, shim_didev_initialize, shim_didev_create_effect,
    shim_didev_enum_effects, shim_didev_get_effect_info, shim_didev_get_ff_state, shim_didev_send_ff_cmd,
    shim_didev_enum_created_fx, shim_didev_escape, shim_didev_poll, shim_didev_send_dev_data,
    shim_didev_enum_fx_file, shim_didev_write_fx_file, shim_didev_build_action_map,
    shim_didev_set_action_map, shim_didev_get_image_info
};

/* ---- IDirectInput8A (11 COM slots) ---- */
SHIM(di8_qi)      { uint32_t ppv = ARG(2); if (ppv) M32(ppv) = ARG(0); RET(0u, 3); }
SHIM(di8_addref)  { RET(1u, 1); }
SHIM(di8_release) { RET(0u, 1); }

SHIM(di8_create_device) {
    uint32_t rguid = ARG(1), ppdev = ARG(2);
    int kind = 0;
    if (guid_eq(rguid, k_guid_sys_keyboard)) kind = DI_DEV_KEYBOARD;
    else if (guid_eq(rguid, k_guid_sys_mouse)) kind = DI_DEV_MOUSE;

    if (!kind) {
        if (ppdev) M32(ppdev) = 0u;
        LOG("[dinput8] CreateDevice(unknown GUID) -> DIERR_DEVICENOTREG");
        RET(0x80040154u /* DIERR_DEVICENOTREG */, 4);
    }

    for (uint32_t i = 0; i < MAX_DI_DEVS; ++i) {
        if (!g_di_devs[i].used) {
            memset(&g_di_devs[i], 0, sizeof(g_di_devs[i]));
            g_di_devs[i].used = 1;
            g_di_devs[i].kind = kind;
            g_di_devs[i].refcount = 1u;
            uint32_t obj = gmalloc(16u);
            M32(obj + 0u) = g_didev_vtbl;
            M32(obj + 4u) = i;
            M32(obj + 8u) = (uint32_t)kind;
            M32(obj + 12u) = 0u;
            if (ppdev) M32(ppdev) = obj;
            LOG("[dinput8] IDirectInput8A::CreateDevice(%s) -> 0x%08X",
                kind == DI_DEV_KEYBOARD ? "SysKeyboard" : "SysMouse", obj);
            RET(0u, 4);
        }
    }
    if (ppdev) M32(ppdev) = 0u;
    RET(0x8007000Eu /* E_OUTOFMEMORY */, 4);
}

typedef struct {  /* DIDEVICEINSTANCEA */
    uint32_t size;
    uint8_t  instance_guid[16], product_guid[16];
    uint32_t type;
    char     instance_name[260], product_name[260];
    uint8_t  force_feedback_guid[16];
    uint16_t usage_page, usage;
} DeviceInstance;
_Static_assert(sizeof(DeviceInstance) == 0x244, "DIDEVICEINSTANCEA has 580 bytes");

/* Reports one device to the game. Returns whether it wants more (DIENUM_CONTINUE). */
static int enum_one_device(CPU *c, uint32_t cb, uint32_t ref, const uint8_t guid[16],
                           uint32_t dev_type, const char *name) {
    DeviceInstance device = { .size = sizeof(device), .type = dev_type };
    memcpy(device.instance_guid, guid, sizeof(device.instance_guid));
    memcpy(device.product_guid, guid, sizeof(device.product_guid));
    snprintf(device.instance_name, sizeof(device.instance_name), "%s", name);
    snprintf(device.product_name, sizeof(device.product_name), "%s", name);

    const uint32_t copy = gmalloc(sizeof(device));
    if (!copy) return 0;
    memcpy(MEM + copy, &device, sizeof(device));
    const uint32_t args[] = { copy, ref };
    const uint32_t more = rt_invoke(c, cb, 2, args);
    gfree(copy);
    return more != 0u;
}

SHIM(di8_enum_devices) {
    uint32_t cls = ARG(1), cb = ARG(2), ref = ARG(3), flags = ARG(4);
    static uint32_t s_enum_logs = 0;
    if (++s_enum_logs <= 3u) {
        LOG("[dinput8] IDirectInput8A::EnumDevices(type=0x%X cb=0x%08X flags=0x%X) (#%u, further silenced)",
            cls, cb, flags, s_enum_logs);
    }
    if (cb) {
        int go = 1;
        if (cls == 0u || cls == 3u || cls == 0x13u) {
            go = enum_one_device(c, cb, ref, k_guid_sys_keyboard, 0x00000413u, "Keyboard");
        }
        if (go && (cls == 0u || cls == 2u || cls == 0x12u)) {
            enum_one_device(c, cb, ref, k_guid_sys_mouse, 0x00000112u, "Mouse");
        }
    }
    RET(0u, 5);
}

SHIM(di8_get_device_status) {
    int ok = guid_eq(ARG(1), k_guid_sys_keyboard) || guid_eq(ARG(1), k_guid_sys_mouse);
    RET(ok ? 0u : 1u, 2);
}
SHIM(di8_run_cpl)          { RET(0u, 3); }
SHIM(di8_initialize)       { RET(0u, 3); }
SHIM(di8_find_device)      { RET(0x80004005u /* E_FAIL */, 4); }
SHIM(di8_enum_by_sem)      { RET(0u, 6); }
SHIM(di8_configure_devs)   { RET(0x80004001u, 5); }

static const ShimFn k_di8_fns[] = {
    shim_di8_qi, shim_di8_addref, shim_di8_release,
    shim_di8_create_device, shim_di8_enum_devices, shim_di8_get_device_status,
    shim_di8_run_cpl, shim_di8_initialize, shim_di8_find_device,
    shim_di8_enum_by_sem, shim_di8_configure_devs
};

static void init_di8_vtables(void) {
    if (g_di8_vtbl) return;
    g_di8_vtbl = gmisc_alloc((uint32_t)(sizeof(k_di8_fns) / sizeof(k_di8_fns[0])) * 4u, 16u);
    for (uint32_t i = 0; i < (uint32_t)(sizeof(k_di8_fns) / sizeof(k_di8_fns[0])); ++i) {
        M32(g_di8_vtbl + i * 4u) = rt_thunk(k_di8_fns[i], "IDirectInput8A");
    }
    g_didev_vtbl = gmisc_alloc((uint32_t)(sizeof(k_didev_fns) / sizeof(k_didev_fns[0])) * 4u, 16u);
    for (uint32_t i = 0; i < (uint32_t)(sizeof(k_didev_fns) / sizeof(k_didev_fns[0])); ++i) {
        M32(g_didev_vtbl + i * 4u) = rt_thunk(k_didev_fns[i], "IDirectInputDevice8A");
    }
    g_di8_obj = gmisc_alloc(16u, 16u);
    M32(g_di8_obj + 0u) = g_di8_vtbl;
}

SHIM(DirectInput8Create) {
    uint32_t ver = ARG(1), ppv = ARG(3);
    init_di8_vtables();
    if (ppv) M32(ppv) = g_di8_obj;
    LOG("[dinput8] DirectInput8Create(ver=0x%X) -> 0x%08X (S_OK)", ver, g_di8_obj);
    RET(0u /* DI_OK */, 5);
}

static const ShimDef g_dinput8_shims[] = {
    { "DINPUT8.dll", "DirectInput8Create", shim_DirectInput8Create },
    { NULL, NULL, NULL }
};

void rt_register_dinput8(void) {
    rt_register_shims(g_dinput8_shims);
}
