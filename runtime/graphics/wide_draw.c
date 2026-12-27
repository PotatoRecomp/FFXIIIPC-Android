#include "wide_draw.h"

#include <math.h>
#include <stddef.h>

#include "widescreen.h"

/* The UI is 1280 x 720 units large, with y down and its middle in the middle of the picture. */
#define UI_WIDTH      1280.0f
#define UI_MIDDLE     640.0f
#define ONE_COLUMN    (1.0f / 128.0f + 0.0001f) /* so narrow a strip of a texture looks the same at any width */
#define SAME          0.0001f

/* A backdrop goes from edge to edge of 16:9: the red warning at low HP, the dark layer behind messages. The rows of the
 * main menu are as wide, but lower, and belong to a menu that stays 16:9. */
#define BACKDROP_MIN_HEIGHT 64.0f

/* The dark band behind "Paradigm Shift" and behind dialog lines starts 72 to 152 units left of 16:9. Nothing else in the
 * UI uses this column of the 128 x 128 texture (measured in battles, dialogs and menus of chapters 1, 4 and 5). */
#define BAND_U0         (93.0f / 128.0f)
#define BAND_U1         (94.0f / 128.0f)
#define BAND_MAX_LEFT   (-64.0f)
#define BAND_MIN_HEIGHT 20.0f

typedef struct { float x, y, u, v; uint32_t rest[4]; } UiVertex;
_Static_assert(sizeof(UiVertex) == FF13_UI_VERTEX_SIZE, "size of a UI vertex");

/* The minimap and elements that are turned or scaled have matrices of their own, and their vertices other units. */
static int is_ui_matrix(const float m[16]) {
    return m[0] > 0.0f && m[1] == 0.0f && m[4] == 0.0f && m[5] < 0.0f && m[15] > 0.0f &&
           fabsf(m[0] * UI_MIDDLE + m[12]) < 0.004f * m[15];
}

static float lowest(const UiVertex *q, size_t field) {
    float r = INFINITY;
    for (int i = 0; i < 6; ++i) r = fminf(r, *(const float *)((const char *)&q[i] + field));
    return r;
}

static float highest(const UiVertex *q, size_t field) {
    float r = -INFINITY;
    for (int i = 0; i < 6; ++i) r = fmaxf(r, *(const float *)((const char *)&q[i] + field));
    return r;
}

static int near_to(float a, float b, float distance) { return fabsf(a - b) < distance; }

static int widen(UiVertex *q, float canvas_left, float canvas_right) {
    const float x0 = lowest(q, offsetof(UiVertex, x)), x1 = highest(q, offsetof(UiVertex, x));
    if (!(x0 < 0.5f && x1 > x0)) return 0;
    const float y0 = lowest(q, offsetof(UiVertex, y)), y1 = highest(q, offsetof(UiVertex, y));
    const float u0 = lowest(q, offsetof(UiVertex, u)), u1 = highest(q, offsetof(UiVertex, u));
    if (!(u1 - u0 <= ONE_COLUMN)) return 0;

    const int backdrop = near_to(x0, 0.0f, 0.5f) && near_to(x1, UI_WIDTH, 0.5f) && y1 - y0 >= BACKDROP_MIN_HEIGHT;
    const int band = near_to(u0, BAND_U0, SAME) && near_to(u1, BAND_U1, SAME) && x0 <= BAND_MAX_LEFT &&
                     x0 > canvas_left && y1 - y0 >= BAND_MIN_HEIGHT;
    if (!backdrop && !band) return 0;

    for (int i = 0; i < 6; ++i) {
        if (!(near_to(q[i].x, x0, 0.01f) || near_to(q[i].x, x1, 0.01f))) return 0; /* not upright */
        if (!(near_to(q[i].y, y0, 0.01f) || near_to(q[i].y, y1, 0.01f))) return 0;
    }
    for (int i = 0; i < 6; ++i) {
        if (near_to(q[i].x, x0, 0.01f)) q[i].x = canvas_left;
        else if (backdrop) q[i].x = canvas_right;
    }
    return 1;
}

uint32_t rt_wide_ui_batch(const float matrix[16], void *vertices, uint32_t count) {
    if (!g_rt_wide.on || !is_ui_matrix(matrix)) return 0;
    /* Two units more than the picture: the UI is drawn half a pixel off. */
    const float left = UI_MIDDLE - g_rt_wide.canvas * 0.5f - 2.0f, right = UI_WIDTH - left;
    UiVertex *v = (UiVertex *)vertices;
    uint32_t changed = 0;
    for (uint32_t i = 0; i + 6u <= count; i += 6u) changed += (uint32_t)widen(v + i, left, right);
    return changed;
}

uint32_t rt_wide_movie_side(const float *vertices, uint32_t picture_width) {
    if (!g_rt_wide.on || picture_width == 0u) return 0;
    /* 0x01008E00 with its site_patches: left and right edge at 1 / stretch, half a pixel off, top and bottom at 1. */
    const float edge = 1.0f / g_rt_wide.stretch, off = 2.0f / (float)picture_width;
    static const int k_right[4] = { 0, 1, 1, 0 };
    for (int i = 0; i < 4; ++i) {
        const float *v = vertices + i * 5;
        if (!near_to(v[0], k_right[i] ? edge : -edge, off) || !near_to(fabsf(v[1]), 1.0f, 0.02f)) return 0;
    }
    return (uint32_t)ceilf((float)picture_width * 0.5f * (1.0f - edge));
}
