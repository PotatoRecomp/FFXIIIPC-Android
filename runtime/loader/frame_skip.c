#include "frame_skip.h"
#include "rt.h"

/* Return addresses of the calls to 0x00E8B910 in the main loop (0x00E8A090). */
#define RA_DRAW_FIRST 0x00E8A25Cu /* DRAW_BEGIN .. */
#define RA_DRAW_3D    0x00E8A2C5u /* once for each view */
#define RA_DRAW_2D    0x00E8A319u
#define RA_DRAW_END   0x00E8A396u
#define RA_UPDATE     0x00E8A657u

#define TICKS_PER_S   300000      /* unit of the time step */
#define MAX_IN_A_ROW  3           /* pictures that Auto leaves out one after the other */
#define LONG_BREAK    (TICKS_PER_S / 2) /* loading or a pause, not a slow frame */
#define LOG_FRAMES    240

static volatile int s_mode = RT_FRAME_SKIP_OFF;

/* All of this belongs to the main thread of the game. */
static int      s_skipping;   /* the current frame is not drawn */
static int      s_in_a_row;   /* frames left out since the last picture */
static uint64_t s_flip_us;
static int32_t  s_raw;        /* real length of the last frame, in ticks */
static int32_t  s_max;        /* longest step the game allows */
static int32_t  s_owed;       /* time lost to that limit and not given back yet */
static int64_t  s_sum_raw, s_sum_step;
static int      s_frames, s_drawn;

void rt_frame_skip_set(int mode) {
    if (mode < RT_FRAME_SKIP_OFF || mode > RT_FRAME_SKIP_AUTO) mode = RT_FRAME_SKIP_OFF;
    __atomic_store_n(&s_mode, mode, __ATOMIC_RELAXED);
    LOG("[skip] mode = %d", mode);
}

static int leave_out(int mode) {
    /* The locked frame pacer presents by itself, and a movie is only drawn. */
    if (mode == RT_FRAME_SKIP_OFF || !rt_get_frame_pacer_unlock() || rt_bink2_is_playing()) return 0;
    if (mode != RT_FRAME_SKIP_AUTO) return s_in_a_row < mode;
    if (s_max <= 0 || s_raw > LONG_BREAK || s_in_a_row >= MAX_IN_A_ROW) return 0;
    return s_raw > s_max || s_owed > s_max - s_raw;
}

static void give_back(int mode, uint32_t step_va) {
    int32_t step = (int32_t)M32(step_va);
    s_max = (int32_t)M32(step_va + 4u);
    if (s_raw <= 0 || s_raw > LONG_BREAK || s_max <= 0) {
        s_owed = 0;
        return;
    }
    /* A pause, slow motion or a fixed step of the game: its time does not follow the clock, so nothing is owed. */
    int32_t base = s_raw < s_max ? s_raw : s_max, off = step - base;
    if (off < 0) off = -off;
    if (off > base / 32 + 2) return;

    if (s_raw > s_max) s_owed += s_raw - s_max;
    if (s_owed > 2 * s_max) s_owed = 2 * s_max;
    if (mode != RT_FRAME_SKIP_OFF && s_owed > 0) {
        int32_t extra = s_max - step;
        if (extra > s_owed) extra = s_owed;
        if (extra > 0) {
            step += extra;
            s_owed -= extra;
            M32(step_va) = (uint32_t)step;
        }
    } else {
        s_owed = 0;
    }
    s_sum_raw += s_raw;
    s_sum_step += step;
}

int rt_frame_skip_phases(uint32_t ra, uint32_t step_va) {
    const int mode = __atomic_load_n(&s_mode, __ATOMIC_RELAXED);
    switch (ra) {
    case RA_DRAW_FIRST:
        s_skipping = leave_out(mode);
        s_in_a_row = s_skipping ? s_in_a_row + 1 : 0;
        s_frames++;
        s_drawn += !s_skipping;
        return s_skipping;
    case RA_DRAW_3D:
    case RA_DRAW_2D:
    case RA_DRAW_END:
        return s_skipping;
    case RA_UPDATE:
        if (rt_mem_is_valid_ptr(step_va, 8u)) give_back(mode, step_va);
        return 0;
    default:
        return 0;
    }
}

int rt_frame_skip_take(void) {
    const int skipped = s_skipping;
    s_skipping = 0;
    return skipped;
}

void rt_frame_skip_flip(uint64_t guest_us) {
    const uint64_t us = guest_us - s_flip_us;
    s_raw = s_flip_us != 0u && us < 10000000u ? (int32_t)(us * 3u / 10u) : 0;
    s_flip_us = guest_us;
    if (s_frames < LOG_FRAMES) return;
    /* Without frameskip only when the game really ran in slow motion. */
    if (s_sum_raw > 0 && (s_mode != RT_FRAME_SKIP_OFF || s_sum_step < s_sum_raw - s_sum_raw / 50)) {
        const double sec = (double)s_sum_raw / TICKS_PER_S;
        LOG("[perf-skip] mode=%d shown=%.1f logic=%.1f fps game_speed=%.1f%% (slow motion below %.1f fps)", s_mode,
            s_drawn / sec, s_frames / sec, 100.0 * (double)s_sum_step / (double)s_sum_raw,
            s_max > 0 ? (double)TICKS_PER_S / s_max : 0.0);
    }
    s_sum_raw = s_sum_step = 0;
    s_frames = s_drawn = 0;
}
