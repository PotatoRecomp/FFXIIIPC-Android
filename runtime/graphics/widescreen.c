#include "widescreen.h"

#include "rt.h"

#define ASPECT_16_9 1.77777779f /* the bits of the game's constant at 0x010CB154 */

RtWide g_rt_wide = { .aspect = ASPECT_16_9, .aspect16 = ASPECT_16_9, .stretch = 1.0f, .canvas = 1280.0f };

void rt_wide_init(int want, int width, int height) {
    if (!want) return;
    const float aspect = height > 0 ? (float)width / (float)height : 0.0f;
    if (aspect < ASPECT_16_9 * 1.01f || aspect > 4.0f) {
        LOG("[wide] Hor+ asked for, but %dx%d is not wider than 16:9: off", width, height);
        return;
    }
    g_rt_wide = (RtWide){
        .on = 1, .width = (uint32_t)width, .height = (uint32_t)height, .aspect = aspect, .aspect16 = aspect,
        .stretch = aspect / ASPECT_16_9, .canvas = 720.0f * aspect,
    };
    LOG("[wide] Hor+ %dx%d, aspect %.4f, %.3f times as wide as 16:9", width, height, aspect, g_rt_wide.stretch);
}
