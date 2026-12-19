/* Portable built-in D3D9 SM2/SM3 shader scanner for Final Fantasy XIII (White_Data).
 *
 * Reads the user's own legal FF13 PC files (ffxiiiimg.exe, sys/white_imgu.win32.bin,
 * zone/white_z*u_img.win32.bin), streams 0x800-sector-aligned 0x78 0xDA zlib resource
 * packs, strictly validates every D3D9 shader bytecode token stream, and deduplicates
 * by comment-stripped instruction hash so the pre-compiler never wastes GPU work.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FF13_SHADER_STAGE_VS = 0,
    FF13_SHADER_STAGE_PS = 1
} FF13ShaderStage;

typedef enum {
    FF13_SCAN_EXE         = 1u << 0, /* prog/win/bin/ffxiiiimg.exe (core UI/post-FX/system shaders) */
    FF13_SCAN_SYS         = 1u << 1, /* sys/white_imgu.win32.bin                                    */
    FF13_SCAN_ZONES       = 1u << 2, /* zone/white_z*u_img*.win32.bin (all installed zones)         */
    FF13_SCAN_CH1_ONLY    = 1u << 3, /* zone/white_z016*_img.win32.bin only (quick Ch.1 pre-warm)   */
    FF13_SCAN_MULTITHREAD = 1u << 4, /* parallelize archive inflation across up to 4 worker threads */
    FF13_SCAN_QUICK       = FF13_SCAN_EXE | FF13_SCAN_SYS | FF13_SCAN_CH1_ONLY,
    FF13_SCAN_ALL         = FF13_SCAN_EXE | FF13_SCAN_SYS | FF13_SCAN_ZONES
} FF13ScanFlags;

typedef struct {
    uint32_t files_scanned;
    uint32_t files_total;
    uint32_t packs_inflated;
    uint32_t shaders_seen;
    uint32_t unique_vs;
    uint32_t unique_ps;
    uint64_t unique_bytes;
} FF13ShaderScanStats;

/* Called once per unique comment-stripped shader discovered. Return non-zero to stop early. */
typedef int (*FF13ShaderFoundFn)(
    FF13ShaderStage stage,
    uint32_t        version_token,
    const uint32_t *bytecode,
    size_t          byte_size,
    uint64_t        code_hash,
    const char     *source_name,
    void           *user);

/* Optional progress callback fired after each file / periodically during large files. */
typedef void (*FF13ShaderProgressFn)(
    const FF13ShaderScanStats *stats,
    const char                *current_file,
    void                      *user);

/* Validate a single D3D9 SM2/SM3 shader starting at buf[0..max_bytes).
 * On success returns total byte length (including D3DSIO_END) and sets *out_stage and *out_hash
 * (64-bit FNV-1a over instruction tokens with D3DSIO_COMMENT blocks stripped). Returns 0 if invalid. */
size_t ff13_validate_d3d9_shader(
    const uint8_t   *buf,
    size_t           max_bytes,
    FF13ShaderStage *out_stage,
    uint32_t        *out_version,
    uint64_t        *out_code_hash);

/* Scan a White_Data root directory (supports both Title-Case White_Data/ and lowercase white_data/).
 * If cancel_flag is non-NULL and becomes non-zero, scanning stops cleanly and returns 1.
 * Returns 0 on completion, 1 if cancelled, <0 on invalid directory. */
int ff13_scan_white_data_shaders(
    const char          *white_data_dir,
    uint32_t             flags,
    FF13ShaderFoundFn    on_shader,
    FF13ShaderProgressFn on_progress,
    void                *user,
    volatile int        *cancel_flag,
    FF13ShaderScanStats *out_stats);

#ifdef __cplusplus
}
#endif
