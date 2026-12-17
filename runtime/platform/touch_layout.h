/* Shared normalized touch gamepad layout between platform_sdl.c (input hit-test)
 * and touch_overlay.cpp (D3D9 visual overlay drawn before Present).
 *
 * Positions are anchored to screen corners/edges in normalized [0..1] coordinates
 * using physical window aspect (win_w / win_h) so buttons stay circular on any
 * phone display aspect ratio and match touch hitboxes pixel-for-pixel.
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
    TOUCH_BTN_COUNT = 8
};

static const float k_touch_stick_ax = 0.0f;
static const float k_touch_stick_ay = 1.0f;
static const float k_touch_stick_dx = 0.25f;
static const float k_touch_stick_dy = -0.27f;
static const float k_touch_stick_r  = 0.165f;

static const TouchButtonDef k_touch_buttons[TOUCH_BTN_COUNT] = {
    /* label,   dik,   ax,    ay,    dx,      dy,     r,      0xRRGGBB */
    { "A",      0x1Cu, 1.0f,  1.0f, -0.24f, -0.15f, 0.075f, 0x38C858u }, /* Enter: Confirm */
    { "B",      0x0Eu, 1.0f,  1.0f, -0.10f, -0.28f, 0.075f, 0xE84848u }, /* Backspace: Cancel */
    { "X",      0x2Du, 1.0f,  1.0f, -0.38f, -0.28f, 0.075f, 0x4890F0u }, /* X: Map / Gestalt */
    { "Y",      0x12u, 1.0f,  1.0f, -0.24f, -0.41f, 0.075f, 0xF0C838u }, /* E: Menu / Execute */
    { "LB",     0x0Fu, 0.0f,  0.0f,  0.14f,  0.12f, 0.058f, 0xB8C4D8u }, /* Tab: Paradigm Shift */
    { "RB",     0x2Eu, 1.0f,  0.0f, -0.14f,  0.12f, 0.058f, 0xB8C4D8u }, /* C: Libra / Intel */
    { "SKIP",   0x02u, 0.5f,  0.0f, -0.14f,  0.09f, 0.050f, 0xD0DCEEu }, /* 1: Skip / Navi */
    { "PAUSE",  0x0Bu, 0.5f,  0.0f,  0.14f,  0.09f, 0.050f, 0xF0F4FFu }, /* 0: Pause */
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
