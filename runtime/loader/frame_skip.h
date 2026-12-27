#pragma once
/* Frameskip (experimental, off by default): some frames of the game run without being drawn.
 *
 * The main loop (0x00E8A090) runs all DRAW_* phases first, then measures the time step, then UPDATE_* and INTERVAL_*.
 * It has a flag of its own that leaves out the DRAW_* phases; this does the same from outside, so no converted code
 * changes. Skipped frames are not presented either, the last picture stays on the screen.
 *
 * The game limits its time step: a frame that takes longer than the limit runs in slow motion. While frameskip is on,
 * the time lost that way is given back in the following steps. */
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { RT_FRAME_SKIP_OFF = 0, RT_FRAME_SKIP_1 = 1, RT_FRAME_SKIP_2 = 2, RT_FRAME_SKIP_AUTO = 3 };

void rt_frame_skip_set(int mode);

/* Called for every group of phases (0x00E8B910) with its return address. 1: leave this group out. */
int rt_frame_skip_phases(uint32_t ra, uint32_t step_va);

/* Called once at the end of a frame. 1: this frame was not drawn, so there is nothing to present. */
int rt_frame_skip_take(void);

/* Called after the wait at the end of a frame with the time stamp from which the game measures its next step. */
void rt_frame_skip_flip(uint64_t guest_us);

#ifdef __cplusplus
}
#endif
