/* Changes to the game's x86 code, as trainers and Cheat Engine tables make them.
 *
 * The game runs as compiled C. A changed function runs through the interpreter (rt_mods_x86.h) instead: its compiled
 * version starts with a jump there while a change is on. Where the compiler copied the function into its callers, the
 * callers run through the interpreter as well. Without a change nothing is touched and nothing costs time.
 *
 * All functions but rt_mods_code_call() belong to the game's main thread, or to the time before the game starts. */
#pragma once

#include "x86.h"
#include <stddef.h>

typedef struct { uint32_t va; const uint8_t *orig, *bytes; uint32_t size; } RtModsCode;  /* replaced bytes */
typedef struct { uint32_t va; const uint8_t *bytes; uint32_t size; } RtModsCave;         /* new code or data */

#define RT_MODS_CAVE_BASE 0xE8000000u  /* nothing else of the guest lives here, see rt.h */
#define RT_MODS_CAVE_END  0xE9000000u

/* Finds out which function calls which. Takes a moment, so call it before the game starts when the plan holds code.
 * Otherwise the first rt_mods_code_enable() does it. Returns 0 when that is not possible. */
int  rt_mods_code_prepare(void);

/* Switches a set of changes on, all or nothing. Returns 1, or 0 with the reason in `why`. A set may consist of caves
 * alone. `code` may also change a constant in .rdata: the compiled code has those built in, so the functions that use
 * the constant run through the interpreter. */
int  rt_mods_code_enable(uint32_t id, const RtModsCode *code, int codes, const RtModsCave *cave, int caves, char *why, size_t why_size);
/* Brings the original code back. The memory of the caves stays, because a thread may still be inside. */
void rt_mods_code_disable(uint32_t id);

/* For rt_call(), when nothing compiled starts at `va`: runs a cave the game reaches through a pointer. Any thread. */
int  rt_mods_code_call(CPU *c, uint32_t va);
