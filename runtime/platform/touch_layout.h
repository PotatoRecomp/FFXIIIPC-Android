/* Shared normalized touch gamepad layout and button bit definitions
 * between TouchOverlayView.java (Android native HUD + Layout Editor)
 * and platform_sdl.c (input mapping to FF13 DirectInput DIK scancodes).
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *label;
    uint8_t     dik;
    float       ax;     /* anchor X in [0..1] */
    float       ay;     /* anchor Y in [0..1] */
    float       dx;     /* offset X in units of screen height (divided by aspect) */
    float       dy;     /* offset Y in units of screen height */
    float       r;      /* radius in units of screen height */
    uint32_t    color;  /* 0x00RRGGBB */
} TouchButtonDef;

enum {
    TOUCH_BIT_A          = 0,  /* Enter (Confirm / Auto-Battle) */
    TOUCH_BIT_B          = 1,  /* Backspace (Cancel) */
    TOUCH_BIT_X          = 2,  /* X (Area Map / Gestalt) */
    TOUCH_BIT_Y          = 3,  /* E (Menu / Execute) */
    TOUCH_BIT_LB         = 4,  /* Tab (Paradigm Shift / Shrouds) */
    TOUCH_BIT_RB         = 5,  /* C (Enemy Intel / Libra) */
    TOUCH_BIT_SELECT     = 6,  /* 1 (Navi-Map / Skip Cutscene) */
    TOUCH_BIT_START      = 7,  /* 0 (Pause Menu) */
    TOUCH_BIT_DPAD_UP    = 8,  /* Up Arrow */
    TOUCH_BIT_DPAD_DOWN  = 9,  /* Down Arrow */
    TOUCH_BIT_DPAD_LEFT  = 10, /* Left Arrow */
    TOUCH_BIT_DPAD_RIGHT = 11, /* Right Arrow */
    TOUCH_BIT_LT         = 12, /* Q (Target Prev / Camera Zoom) */
    TOUCH_BIT_RT         = 13, /* R (Target Next / Camera Reset) */
    TOUCH_BIT_L3         = 14, /* LShift (Walk / Run toggle) */
    TOUCH_BIT_R3         = 15, /* Space (Center Camera) */
    TOUCH_BTN_COUNT      = 16
};

static const float k_touch_stick_ax = 0.0f;
static const float k_touch_stick_ay = 1.0f;
static const float k_touch_stick_dx = 0.25f;
static const float k_touch_stick_dy = -0.27f;
static const float k_touch_stick_r  = 0.165f;

static const TouchButtonDef k_touch_buttons[TOUCH_BTN_COUNT] = {
    /* label,   dik,   ax,    ay,    dx,      dy,     r,      0xRRGGBB */
    { "A",      0x1Cu, 1.0f,  1.0f, -0.24f, -0.15f, 0.072f, 0x38C858u }, /* 0: Enter */
    { "B",      0x0Eu, 1.0f,  1.0f, -0.10f, -0.28f, 0.072f, 0xE84848u }, /* 1: Backspace */
    { "X",      0x2Du, 1.0f,  1.0f, -0.38f, -0.28f, 0.072f, 0x4890F0u }, /* 2: X */
    { "Y",      0x12u, 1.0f,  1.0f, -0.24f, -0.41f, 0.072f, 0xF0C838u }, /* 3: E */
    { "LB",     0x0Fu, 0.0f,  0.0f,  0.14f,  0.22f, 0.056f, 0x9EB0CCu }, /* 4: Tab */
    { "RB",     0x2Eu, 1.0f,  0.0f, -0.14f,  0.22f, 0.056f, 0x9EB0CCu }, /* 5: C */
    { "SKIP",   0x02u, 0.5f,  0.0f, -0.14f,  0.09f, 0.048f, 0xBAC8DCu }, /* 6: 1 */
    { "PAUSE",  0x0Bu, 0.5f,  0.0f,  0.14f,  0.09f, 0.048f, 0xDCE6F4u }, /* 7: 0 */
    { "UP",     0xC8u, 0.0f,  1.0f,  0.54f, -0.34f, 0.052f, 0xC8D4E6u }, /* 8: Up */
    { "DN",     0xD0u, 0.0f,  1.0f,  0.54f, -0.14f, 0.052f, 0xC8D4E6u }, /* 9: Down */
    { "LT_",    0xCBu, 0.0f,  1.0f,  0.44f, -0.24f, 0.052f, 0xC8D4E6u }, /* 10: Left */
    { "RT_",    0xCDu, 0.0f,  1.0f,  0.64f, -0.24f, 0.052f, 0xC8D4E6u }, /* 11: Right */
    { "LT",     0x10u, 0.0f,  0.0f,  0.28f,  0.22f, 0.054f, 0x8AA0C0u }, /* 12: Q */
    { "RT",     0x13u, 1.0f,  0.0f, -0.28f,  0.22f, 0.054f, 0x8AA0C0u }, /* 13: R */
    { "L3",     0x2Au, 0.0f,  1.0f,  0.10f, -0.52f, 0.044f, 0x9AA8BCu }, /* 14: LShift */
    { "R3",     0x39u, 1.0f,  1.0f, -0.10f, -0.52f, 0.044f, 0x9AA8BCu }, /* 15: Space */
};

static inline void touch_button_center(int idx, float aspect, float *cx, float *cy) {
    const TouchButtonDef *b = &k_touch_buttons[idx];
    *cx = b->ax + b->dx / aspect;
    *cy = b->ay + b->dy;
}

static inline void touch_stick_center(float aspect, float *cx, float *cy) {
    *cx = k_touch_stick_ax + k_touch_stick_dx / aspect;
    *cy = k_touch_stick_ay + k_touch_stick_dy;
}

/* Query current touch overlay state from platform_sdl.c. */
void rt_platform_get_touch_state(float *stick_x, float *stick_y, uint32_t *btn_mask,
                                 float *aspect_out, int *visible_out);

#ifdef __cplusplus
}
#endif
