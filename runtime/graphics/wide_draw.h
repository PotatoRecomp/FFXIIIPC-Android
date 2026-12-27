/* Widescreen Hor+: draws of the game that end at the edges of 16:9 and have to reach the edges of a wider picture.
 * Apart from widescreen.h, because that file is part of every generated chunk. */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FF13_UI_VERTEX_SIZE 32u

/* Vertices of one batch of the 2D batcher (triangle lists, two triangles per element), before they are drawn. matrix is
 * c0..c3 of the vertex shader. Returns how many elements were made wider. */
uint32_t rt_wide_ui_batch(const float matrix[16], void *vertices, uint32_t count);

/* How many pixels the picture of a movie leaves free on the left, and as many on the right. vertices: the quad of a
 * DrawPrimitiveUP (triangle fan, x y z u v). 0 for every other quad. */
uint32_t rt_wide_movie_side(const float *vertices, uint32_t picture_width);

#ifdef __cplusplus
}
#endif
