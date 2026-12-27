/* The one entrance for mods. ModsGate.java decides what is on and writes a plan. This file reads the plan, hands file mods
 * to rt_mods_files.c and trainer features to rt_mods_code.c, and writes plain values itself. With the gate off nothing here
 * opens a file or touches guest memory.
 *
 * The plan, <game>/Cache/Mods/gate.plan: UTF-8, one entry per line, fields separated by one tab, numbers in hex without 0x
 * except the ids. A damaged line switches off its feature only.
 *   ff13mods  1                                           first line
 *   file      <folder in Mods>                            a file mod, lowest priority first
 *   feature   <id> <0|1> <trainer file> <name>            1: switched on in the menu
 *   needs     <id> <other id>                             the other feature goes on first and off last
 *   data      <id> <once|hold> <address> <offsets> <bytes>
 *             offsets "-": at the address itself. Else a pointer path in the order of use, separated by commas:
 *             p = u32[address]; p = u32[p + offset] for all but the last; written at p + last offset
 *             once: the old bytes come back when the feature goes off. hold: written in every logic frame
 *   code      <id> <address> <original bytes> <new bytes> x86 code of the game
 *   cave      <id> <address> <bytes>                      new x86 code or data in 0xE8000000..0xE8FFFFFF */
#pragma once

#include "rt_mods_files.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Before the game starts: reads FF13_MODS_GATE and FF13_MODS_PLAN. */
void rt_mods_init(const char *mods_dir, const char *white_data_dir);

/* After the game's program is in memory: with trainers in the plan this looks through its functions now, so that the first
 * switch does not stop the picture. */
void rt_mods_program_loaded(void);

/* Any thread: read a plan again. Trainer features follow at the next logic frame, file mods at the next start. */
void rt_mods_request_reload(int gate_on, const char *plan_path);

/* Any thread: the features that are switched on in the menu and do not work, one line each: trainer file, name and reason,
 * separated by tabs. */
void rt_mods_get_problems(char *out, size_t out_size);

/* Main guest thread, between two logic frames. */
extern int g_rt_mods_frame_work; /* 0: rt_mods_logic_frame() has nothing to do */
void rt_mods_logic_frame(void);

/* A file the game opens for reading. `path` is changed in place when a mod replaces the file. Returns the overlay to keep
 * with the handle, or NULL. */
extern int g_rt_mods_files;      /* 0: no file mod is on */
const RtModsOverlay *rt_mods_open(char *path, size_t path_size);

#ifdef __cplusplus
}
#endif
