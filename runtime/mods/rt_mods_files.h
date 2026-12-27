/* File mods: loads single files from Mods/<mod name>/<path> although the game keeps its data in large archives.
 *
 * Nothing in white_data is changed. A replaced file of an archive gets a position after the real end of that archive,
 * and the game sees a patched copy of the archive's file list that points there. Reads behind the real end are answered
 * from the mod's file. A mod file that is a whole file of white_data (a movie, for example) is opened instead of it.
 *
 * Call order in the file shims: redirect the path, open it, then ask for the overlay with the ORIGINAL path. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RtModsOverlay RtModsOverlay;

/* Called once before the game starts, only when the gate is on and at least one file mod is on. `mods` holds folder
 * names, lowest priority first. Patched lists are written to <cache_dir>/Mods/. */
void rt_mods_files_init(const char *mods_dir, const char *white_data_dir, const char *cache_dir,
                        const char *const *mods, int count);

/* host_path is what the game is about to open for reading. Returns 1 and fills `out` when another file has to be
 * opened, else 0 with `out` untouched. */
int rt_mods_files_redirect(const char *host_path, char *out, size_t out_size);

/* The overlay of an archive with replaced files, NULL for every other file. It lives until the process ends. */
const RtModsOverlay *rt_mods_files_overlay(const char *host_path);

/* Reads at an absolute position of an overlaid archive; any thread, any size, any alignment. Returns the bytes read
 * (0 at the end or when the mod's file cannot be read any more), or -1 when `pos` is in the original part. */
int64_t rt_mods_files_read(const RtModsOverlay *o, uint64_t pos, void *buf, uint32_t size);

#ifdef __cplusplus
}
#endif
