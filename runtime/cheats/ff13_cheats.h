/* Isolated Native Cheat Gate for ff13-recomp.
 *
 * All build-dependent game VAs and struct offsets live exclusively in ff13_cheats.c
 * (verified against CLEAN Steam US/EN ffxiiiimg.exe, SHA-256 0E48F3F3...06EB75).
 *
 * Design guarantees:
 *  - Single Master Cheat Gate (default OFF): when OFF, zero guest memory is mutated.
 *  - Thread-safe atomic latch on the main guest logic thread (T1 @ 0x00E8B910).
 *  - Fully reversible state restoration (real Gil, real CP, real TP, battle stats,
 *    Quick Paradigm Shift string, Better Camera offset) on individual toggle OFF or
 *    Master Gate OFF.
 *  - Dedicated [cheat] audit log (mirrored to rt_log and optional Logs/cheats.log)
 *    with hit counters so any bug/glitch report immediately distinguishes Cheat Gate
 *    ON vs OFF and every active mutation.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int master_enabled; /* Master Cheat Gate: 0=OFF (strict pass-through), 1=ON */
    int trace_log;      /* 0=summary/transitions only, 1=verbose per-event [cheat:trace] */
    int god_mode;       /* 0=Off, 1=Party takes 0 HP damage (0x0046E6B0) */
    int one_hit_kill;   /* 0=Off, 1=Enemies drop to HP floor on any damage (0x0046E6B0) */
    int damage_mult;    /* 1, 2, 5, 10 (enemy damage multiplier when OHK is off) */
    int max_stats;      /* 0=Off, 1=Transient battle 99,999 HP / 9,999 STR & MAG (0x004B8270) */
    int max_gil;        /* 0=Off, 1=Reversible 999,999,999 Gil (keeps real Gil) */
    int max_cp;         /* 0=Off, 1=Reversible 999,999 CP for all characters (keeps real CP) */
    int cp_mult;        /* 1, 2, 4, 8 (battle reward CP multiplier @ 0x00B40E90) */
    int item_drops;     /* 0=Default, 1=100% Common, 2=100% Rare (0x004F9E80 / 0x00B34E90) */
    int inf_tp;         /* 0=Off, 1=Reversible 5/5 TP (10,000 @ [G+0x2588], keeps real TP) */
    int game_speed_pct; /* 100..400 (100=1.00x, 125=1.25x, ..., 400=4.00x; FMV auto-bypass) */
    int quick_shift;    /* 0=Off, 1=Short first Paradigm Shift (0x010A519C form_change02) */
    int better_camera;  /* 0=Off, 1=Center field camera exploration offset (0x00636090) */
    int seven_accessories; /* 0=Off, 1=Accessory slots 5..7 on a second page of the Equipment screen (rt_accessories.c) */
} RtCheatOpts;

/* Initialize Cheat Gate from FF13_CHEAT_* environment variables (safe to call once at boot). */
void rt_cheat_init_from_env(void);

/* Configure dedicated cheat trace log file path (e.g. /sdcard/FF13-Recomp-Beta/Logs/cheats.log). */
void rt_cheat_set_log_path(const char *path);

/* Update Cheat Gate options safely from any thread (UI/JNI/CLI); latched on T1 logic boundary. */
void rt_cheat_set_opts(const RtCheatOpts *opts);

/* Snapshot current latched Cheat Gate options. */
void rt_cheat_get_opts(RtCheatOpts *out);

/* Fast check: 1 if Master Cheat Gate is currently active, 0 otherwise. */
int rt_cheat_is_gate_active(void);

/* 1 while the gate and the seven accessories are on (game thread). */
int rt_cheat_seven_accessories(void);

/* Page of the Equipment screen: 0 = slots 1..4, 1 = slots 5..7, -1 = the screen is not up or the cheat is off. */
int  rt_accessories_page(void);
void rt_accessories_switch_page(void);

/* Write a compact single-line summary ("OFF" or "ON(God,OHK,Spd=2.00x,...)") into out. */
void rt_cheat_format_summary(char *out, size_t out_sz);

/* Flush cumulative hit counters and active state into [cheat] log. */
void rt_cheat_dump_stats(const char *reason);

#ifdef __cplusplus
}
#endif
