/* Widescreen Hor+: a picture wider than 16:9 that shows more to the left and right instead of being stretched.
 *
 * Generated code reads these values at the instructions listed in config/ff13/overrides.json, site_patches. With the
 * mode off every function returns what the game had, bit for bit.
 * Where to patch was learned from XRC (refs/XRC, Unlicense), which took it from the 13UW mod. */
#pragma once

#include "x86.h"

typedef struct {
    int      on;
    uint32_t width, height;  /* of the picture */
    float    aspect;         /* width / height */
    float    aspect16;       /* aspect, or 16/9 with the mode off */
    float    stretch;        /* how much wider than 16:9: 1 with the mode off */
    float    canvas;         /* width of the picture in units of the UI, which is 720 high */
} RtWide;
extern RtWide g_rt_wide;

/* Called once, before the first instruction of the game. Ignored unless the size is wider than 16:9. */
void rt_wide_init(int want, int width, int height);

#define FF13_VA_GRAPHICS_MANAGER 0x0283E36Cu /* -> GraphicsManager: +0x20 width, +0x24 height */

static inline uint32_t rt_bits(float v) { uint32_t u; memcpy(&u, &v, sizeof u); return u; }
static inline uint32_t rt_wide_or(uint32_t game, uint32_t wide) { return g_rt_wide.on ? wide : game; }
static inline double rt_wide_or_d(double game, double wide) { return g_rt_wide.on ? wide : game; }
static inline uint32_t rt_wide_aspect_bits(uint32_t game) { return g_rt_wide.on ? rt_bits(g_rt_wide.aspect) : game; }

/* The UI works in 1280 x 720 units. It reads them from the GraphicsManager, which starts with the picture's size. */
static inline uint32_t rt_wide_ui_half(uint32_t game, uint32_t half) {
    if (!g_rt_wide.on) return game;
    const uint32_t manager = M32(FF13_VA_GRAPHICS_MANAGER);
    M32(manager + 0x20u) = 1280u;
    M32(manager + 0x24u) = 720u;
    return half;
}

/* A size derived from the GraphicsManager's 1280 x 720, for the real picture. */
static inline uint32_t rt_wide_target_w(uint32_t v) {
    const uint32_t have = g_rt_wide.on ? M32(M32(FF13_VA_GRAPHICS_MANAGER) + 0x20u) : 0u;
    return have ? (uint32_t)((uint64_t)v * g_rt_wide.width / have) : v;
}
static inline uint32_t rt_wide_target_h(uint32_t v) {
    const uint32_t have = g_rt_wide.on ? M32(M32(FF13_VA_GRAPHICS_MANAGER) + 0x24u) : 0u;
    return have ? (uint32_t)((uint64_t)v * g_rt_wide.height / have) : v;
}

static inline uint32_t rt_wide_clip_y(uint32_t v) { return g_rt_wide.on ? v * g_rt_wide.height / 720u : v; }

static inline uint32_t rt_wide_project_x(float x, float screen_width) {
    if (!g_rt_wide.on || screen_width <= 0.0f) return rt_bits(x);
    return rt_bits(x / screen_width * g_rt_wide.canvas + (1280.0f - g_rt_wide.canvas) * 0.5f);
}

static inline uint32_t rt_wide_minimap_x(float x) {
    return rt_bits(g_rt_wide.on ? 640.0f + (x - 640.0f) / g_rt_wide.stretch : x);
}
