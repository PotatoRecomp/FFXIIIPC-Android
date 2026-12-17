/* SDL2 / Android platform layer for ff13-recomp (Vulkan window for DXVK-Native,
 * event pump, GameController + Keyboard + Multi-Touch input mapping to FF13 DIK keys).
 */
#include "rt.h"

#ifdef FF13_USE_SDL2
#include <SDL2/SDL.h>
#include <math.h>
#include <string.h>

static SDL_Window *g_sdl_win = NULL;
static uint32_t g_win_w = 1280u;
static uint32_t g_win_h = 720u;
static volatile int g_sdl_quit = 0;

static SDL_GameController *g_pad = NULL;
static uint8_t g_dik_kbd[256];
static uint8_t g_dik_pad[256];
static uint8_t g_dik_touch[256];
static int32_t g_mouse_dx = 0;
static int32_t g_mouse_dy = 0;
static uint8_t g_mouse_btn[3] = {0, 0, 0};

#define MAX_TOUCHES 8
typedef struct {
    int active;
    SDL_FingerID id;
    float x, y;
} TouchPt;
static TouchPt g_touches[MAX_TOUCHES];

/* Map SDL scancode to DirectInput DIK scancode. */
static uint8_t sdl_scancode_to_dik(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_ESCAPE: return 0x01;
    case SDL_SCANCODE_1: return 0x02; case SDL_SCANCODE_2: return 0x03;
    case SDL_SCANCODE_3: return 0x04; case SDL_SCANCODE_4: return 0x05;
    case SDL_SCANCODE_5: return 0x06; case SDL_SCANCODE_6: return 0x07;
    case SDL_SCANCODE_7: return 0x08; case SDL_SCANCODE_8: return 0x09;
    case SDL_SCANCODE_9: return 0x0A; case SDL_SCANCODE_0: return 0x0B;
    case SDL_SCANCODE_MINUS: return 0x0C; case SDL_SCANCODE_EQUALS: return 0x0D;
    case SDL_SCANCODE_BACKSPACE: return 0x0E; case SDL_SCANCODE_TAB: return 0x0F;
    case SDL_SCANCODE_Q: return 0x10; case SDL_SCANCODE_W: return 0x11;
    case SDL_SCANCODE_E: return 0x12; case SDL_SCANCODE_R: return 0x13;
    case SDL_SCANCODE_T: return 0x14; case SDL_SCANCODE_Y: return 0x15;
    case SDL_SCANCODE_U: return 0x16; case SDL_SCANCODE_I: return 0x17;
    case SDL_SCANCODE_O: return 0x18; case SDL_SCANCODE_P: return 0x19;
    case SDL_SCANCODE_RETURN: return 0x1C; case SDL_SCANCODE_LCTRL: return 0x1D;
    case SDL_SCANCODE_A: return 0x1E; case SDL_SCANCODE_S: return 0x1F;
    case SDL_SCANCODE_D: return 0x20; case SDL_SCANCODE_F: return 0x21;
    case SDL_SCANCODE_G: return 0x22; case SDL_SCANCODE_H: return 0x23;
    case SDL_SCANCODE_J: return 0x24; case SDL_SCANCODE_K: return 0x25;
    case SDL_SCANCODE_L: return 0x26; case SDL_SCANCODE_LSHIFT: return 0x2A;
    case SDL_SCANCODE_Z: return 0x2C; case SDL_SCANCODE_X: return 0x2D;
    case SDL_SCANCODE_C: return 0x2E; case SDL_SCANCODE_V: return 0x2F;
    case SDL_SCANCODE_B: return 0x30; case SDL_SCANCODE_N: return 0x31;
    case SDL_SCANCODE_M: return 0x32; case SDL_SCANCODE_RSHIFT: return 0x36;
    case SDL_SCANCODE_LALT: return 0x38; case SDL_SCANCODE_SPACE: return 0x39;
    case SDL_SCANCODE_UP: return 0xC8; case SDL_SCANCODE_LEFT: return 0xCB;
    case SDL_SCANCODE_RIGHT: return 0xCD; case SDL_SCANCODE_DOWN: return 0xD0;
    default: return 0;
    }
}

static void open_first_gamepad(void) {
    if (g_pad) return;
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n; ++i) {
        if (SDL_IsGameController(i)) {
            g_pad = SDL_GameControllerOpen(i);
            if (g_pad) {
                LOG("[platform] GameController opened: %s", SDL_GameControllerName(g_pad));
                break;
            }
        }
    }
}

static void update_gamepad_state(void) {
    memset(g_dik_pad, 0, sizeof(g_dik_pad));
    if (!g_pad) return;
    /* FF13 PC default keyboard mapping (verified via Keyboard Settings in M3):
     *   WASD / Arrows -> movement & menu navigation
     *   Enter (0x1C)  -> Confirm (A)
     *   Back  (0x0E)  -> Cancel (B)
     *   E     (0x12)  -> Open menu / Activate commands (Y)
     *   X     (0x2D)  -> Area map / Gestalt Mode (X)
     *   Tab   (0x0F)  -> Paradigm Shift / Shrouds (LB)
     *   C     (0x2E)  -> Enemy Intel (RB)
     *   0     (0x0B)  -> Pause menu (Start)
     *   1     (0x02)  -> Navi-map / Skip cutscene in pause (Back)
     */
    const int deadzone = 8000;
    int lx = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTX);
    int ly = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTY);
    int rx = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_RIGHTX);
    int ry = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_RIGHTY);

    if (ly < -deadzone || SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_UP)) {
        g_dik_pad[0x11] = 0x80u; /* W */
        g_dik_pad[0xC8] = 0x80u; /* Up */
    }
    if (ly > deadzone || SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN)) {
        g_dik_pad[0x1F] = 0x80u; /* S */
        g_dik_pad[0xD0] = 0x80u; /* Down */
    }
    if (lx < -deadzone || SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT)) {
        g_dik_pad[0x1E] = 0x80u; /* A */
        g_dik_pad[0xCB] = 0x80u; /* Left */
    }
    if (lx > deadzone || SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) {
        g_dik_pad[0x20] = 0x80u; /* D */
        g_dik_pad[0xCD] = 0x80u; /* Right */
    }

    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_A))             g_dik_pad[0x1C] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_B))             g_dik_pad[0x0E] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_Y))             g_dik_pad[0x12] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_X))             g_dik_pad[0x2D] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_LEFTSHOULDER))  g_dik_pad[0x0F] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) g_dik_pad[0x2E] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_START))         g_dik_pad[0x0B] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_BACK))          g_dik_pad[0x02] = 0x80u;

    /* Right stick -> camera rotation (mouse delta). */
    if (rx < -deadzone || rx > deadzone) g_mouse_dx += rx / 4096;
    if (ry < -deadzone || ry > deadzone) g_mouse_dy += ry / 4096;
}

static void update_touch_state(void) {
    memset(g_dik_touch, 0, sizeof(g_dik_touch));
    for (int i = 0; i < MAX_TOUCHES; ++i) {
        if (!g_touches[i].active) continue;
        float x = g_touches[i].x, y = g_touches[i].y;
        /* Left-bottom quadrant: virtual D-pad / stick (center 0.16, 0.72). */
        if (x < 0.35f && y > 0.40f) {
            float dx = x - 0.16f;
            float dy = y - 0.72f;
            if (dy < -0.04f) { g_dik_touch[0x11] = 0x80u; g_dik_touch[0xC8] = 0x80u; }
            if (dy >  0.04f) { g_dik_touch[0x1F] = 0x80u; g_dik_touch[0xD0] = 0x80u; }
            if (dx < -0.04f) { g_dik_touch[0x1E] = 0x80u; g_dik_touch[0xCB] = 0x80u; }
            if (dx >  0.04f) { g_dik_touch[0x20] = 0x80u; g_dik_touch[0xCD] = 0x80u; }
        }
        /* Right-bottom quadrant: Confirm (A), Cancel (B), Menu (Y), Map (X). */
        else if (x > 0.65f && y > 0.45f) {
            if (x > 0.80f && y > 0.72f)      g_dik_touch[0x1C] = 0x80u; /* A: Enter */
            else if (x > 0.80f && y <= 0.72f) g_dik_touch[0x0E] = 0x80u; /* B: Backspace */
            else if (y > 0.72f)              g_dik_touch[0x2D] = 0x80u; /* X: Map */
            else                             g_dik_touch[0x12] = 0x80u; /* Y: Menu */
        }
        /* Top bar: LB (Tab), Pause (0), Skip/Navi (1), RB (C). */
        else if (y < 0.18f) {
            if (x < 0.25f)       g_dik_touch[0x0F] = 0x80u; /* LB: Paradigm Shift */
            else if (x < 0.50f)  g_dik_touch[0x02] = 0x80u; /* Back: Skip/Navi (1) */
            else if (x < 0.75f)  g_dik_touch[0x0B] = 0x80u; /* Start: Pause (0) */
            else                 g_dik_touch[0x2E] = 0x80u; /* RB: Intel (C) */
        }
    }
}

void rt_platform_init(void) {
    if (g_sdl_win) return;
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        rt_fatal("[platform] SDL_Init failed: %s", SDL_GetError());
    }
    Uint32 flags = SDL_WINDOW_VULKAN | SDL_WINDOW_SHOWN;
    int w = 1280, h = 720;
#ifdef __ANDROID__
    flags |= SDL_WINDOW_FULLSCREEN;
    SDL_DisplayMode dm;
    if (SDL_GetDesktopDisplayMode(0, &dm) == 0 && dm.w > 0 && dm.h > 0) {
        w = dm.w;
        h = dm.h;
    }
#endif
    g_sdl_win = SDL_CreateWindow("FINAL FANTASY XIII (ff13-recomp)",
                                 SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                 w, h, flags);
    if (!g_sdl_win) {
        rt_fatal("[platform] SDL_CreateWindow failed: %s", SDL_GetError());
    }
    int cw = w, ch = h;
    SDL_GetWindowSize(g_sdl_win, &cw, &ch);
    g_win_w = (uint32_t)(cw > 0 ? cw : 1280);
    g_win_h = (uint32_t)(ch > 0 ? ch : 720);
    open_first_gamepad();
    LOG("[platform] SDL2 Vulkan window ready (%ux%u, ptr=%p)", g_win_w, g_win_h, (void *)g_sdl_win);
}

void *rt_platform_window(void) {
    return (void *)g_sdl_win;
}

void rt_platform_get_size(uint32_t *w, uint32_t *h) {
    if (w) *w = g_win_w;
    if (h) *h = g_win_h;
}

void rt_platform_pump(void) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        switch (ev.type) {
        case SDL_QUIT:
        case SDL_APP_TERMINATING:
            g_sdl_quit = 1;
            break;
        case SDL_WINDOWEVENT:
            if (ev.window.event == SDL_WINDOWEVENT_RESIZED ||
                ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                if (ev.window.data1 > 0 && ev.window.data2 > 0) {
                    g_win_w = (uint32_t)ev.window.data1;
                    g_win_h = (uint32_t)ev.window.data2;
                }
            }
            break;
        case SDL_KEYDOWN: {
            uint8_t dik = sdl_scancode_to_dik(ev.key.keysym.scancode);
            if (dik) g_dik_kbd[dik] = 0x80u;
            break;
        }
        case SDL_KEYUP: {
            uint8_t dik = sdl_scancode_to_dik(ev.key.keysym.scancode);
            if (dik) g_dik_kbd[dik] = 0u;
            break;
        }
        case SDL_CONTROLLERDEVICEADDED:
            open_first_gamepad();
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            if (g_pad && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pad)) == ev.cdevice.which) {
                SDL_GameControllerClose(g_pad);
                g_pad = NULL;
                open_first_gamepad();
            }
            break;
        case SDL_FINGERDOWN:
        case SDL_FINGERMOTION: {
            int slot = -1;
            for (int i = 0; i < MAX_TOUCHES; ++i) {
                if (g_touches[i].active && g_touches[i].id == ev.tfinger.fingerId) { slot = i; break; }
                if (!g_touches[i].active && slot < 0) slot = i;
            }
            if (slot >= 0) {
                g_touches[slot].active = 1;
                g_touches[slot].id = ev.tfinger.fingerId;
                g_touches[slot].x = ev.tfinger.x;
                g_touches[slot].y = ev.tfinger.y;
            }
            break;
        }
        case SDL_FINGERUP:
            for (int i = 0; i < MAX_TOUCHES; ++i) {
                if (g_touches[i].active && g_touches[i].id == ev.tfinger.fingerId) {
                    g_touches[i].active = 0;
                    break;
                }
            }
            break;
        case SDL_MOUSEMOTION:
            g_mouse_dx += ev.motion.xrel;
            g_mouse_dy += ev.motion.yrel;
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP: {
            uint8_t v = (ev.type == SDL_MOUSEBUTTONDOWN) ? 0x80u : 0u;
            if (ev.button.button == SDL_BUTTON_LEFT)   g_mouse_btn[0] = v;
            if (ev.button.button == SDL_BUTTON_RIGHT)  g_mouse_btn[1] = v;
            if (ev.button.button == SDL_BUTTON_MIDDLE) g_mouse_btn[2] = v;
            break;
        }
        default:
            break;
        }
    }
    update_gamepad_state();
    update_touch_state();
}

void rt_platform_sample_dik(uint8_t out[256]) {
    for (int i = 0; i < 256; ++i) {
        out[i] |= (uint8_t)(g_dik_kbd[i] | g_dik_pad[i] | g_dik_touch[i]);
    }
}

void rt_platform_sample_mouse(int32_t *dx, int32_t *dy, uint8_t buttons[3]) {
    if (dx) *dx = g_mouse_dx;
    if (dy) *dy = g_mouse_dy;
    g_mouse_dx = 0;
    g_mouse_dy = 0;
    if (buttons) {
        buttons[0] = g_mouse_btn[0];
        buttons[1] = g_mouse_btn[1];
        buttons[2] = g_mouse_btn[2];
    }
}

int rt_platform_vk_down(int vk) {
    uint8_t combined[256];
    memset(combined, 0, sizeof(combined));
    rt_platform_sample_dik(combined);
    switch (vk) {
    case 0x0D: return combined[0x1C] != 0; /* VK_RETURN */
    case 0x08: return combined[0x0E] != 0; /* VK_BACK */
    case 0x09: return combined[0x0F] != 0; /* VK_TAB */
    case 0x1B: return combined[0x01] != 0; /* VK_ESCAPE */
    case 0x20: return combined[0x39] != 0; /* VK_SPACE */
    case 0x25: return combined[0xCB] != 0; /* VK_LEFT */
    case 0x26: return combined[0xC8] != 0; /* VK_UP */
    case 0x27: return combined[0xCD] != 0; /* VK_RIGHT */
    case 0x28: return combined[0xD0] != 0; /* VK_DOWN */
    case '0':  return combined[0x0B] != 0;
    case '1':  return combined[0x02] != 0;
    case 'W':  return combined[0x11] != 0;
    case 'A':  return combined[0x1E] != 0;
    case 'S':  return combined[0x1F] != 0;
    case 'D':  return combined[0x20] != 0;
    case 'E':  return combined[0x12] != 0;
    case 'X':  return combined[0x2D] != 0;
    case 'C':  return combined[0x2E] != 0;
    default:   return 0;
    }
}

int rt_platform_quit_requested(void) {
    return g_sdl_quit;
}
#endif /* FF13_USE_SDL2 */
