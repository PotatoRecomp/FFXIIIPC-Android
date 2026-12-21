/* Android SDL_main entry point for ff13-recomp (invoked by FF13Activity / SDLActivity).
 *
 * Expected arguments from FF13Activity.getArguments():
 *   argv[1] = unified workspace & game root directory (default: /sdcard/FF13-Recomp)
 *   argv[2] = save directory (default: <game_root>/saves)
 *
 * Unified workspace layout under <game_root> (Opsi A, Title Case):
 *   <game_root>/White_Data/       CLEAN game assets (also accepts lowercase white_data/)
 *   <game_root>/Saves/            Save data (SquareEnix/FinalFantasyXIII/save/<slot>.dat)
 *   <game_root>/Cache/Dxvk/       DXVK Vulkan pipeline state cache
 *   <game_root>/Cache/Lsfg_Spv/   LSFG compiled SPIR-V cache
 *   <game_root>/Config/           dxvk.conf / dxvk_override.conf
 *   <game_root>/Logs/ff13.log     Unified newest-first session + crash + trace log
 *   <game_root>/Mods/             Reserved mods directory
 *   <game_root>/Texture/          Reserved texture override directory
 *
 * Runtime configuration is passed via environment variables set in FF13Activity.onCreate()
 * before SDL loads native libraries / starts SDL_main.
 */
#include "rt.h"
#include "ff13_cheats.h"

#ifdef __ANDROID__
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

extern int  ff13_gpu_driver_begin(void);
extern void ff13_gpu_driver_start_watchdog(void);
extern void ff13_lsfg_init_from_env(const char *cache_dir);

static int env_int(const char *name, int def_val, int min_val, int max_val) {
    const char *v = getenv(name);
    if (!v || !v[0]) return def_val;
    int x = atoi(v);
    if (x < min_val) x = min_val;
    if (x > max_val) x = max_val;
    return x;
}

static float env_float(const char *name, float def_val, float min_val, float max_val) {
    const char *v = getenv(name);
    if (!v || !v[0]) return def_val;
    float x = (float)atof(v);
    if (x < min_val) x = min_val;
    if (x > max_val) x = max_val;
    return x;
}

static const char *env_str(const char *name, const char *def_val) {
    const char *v = getenv(name);
    return (v && v[0]) ? v : def_val;
}

int SDL_main(int argc, char *argv[]) {
    const char *game_dir = (argc >= 2 && argv[1] && argv[1][0]) ? argv[1] : "/sdcard/FF13-Recomp";
    char save_dir[1024];
    if (argc >= 3 && argv[2] && argv[2][0]) {
        snprintf(save_dir, sizeof(save_dir), "%s", argv[2]);
    } else {
        snprintf(save_dir, sizeof(save_dir), "%s/Saves", game_dir);
    }

    char cache_dir[1024], dxvk_cache_dir[1024], lsfg_cache[1024];
    char config_dir[1024], log_dir[1024], mods_dir[1024], texture_dir[1024];
    snprintf(cache_dir,      sizeof(cache_dir),      "%s", env_str("FF13_CACHE_DIR", ""));
    if (!cache_dir[0]) snprintf(cache_dir, sizeof(cache_dir), "%s/Cache", game_dir);
    snprintf(dxvk_cache_dir, sizeof(dxvk_cache_dir), "%s/Dxvk", cache_dir);
    snprintf(lsfg_cache,     sizeof(lsfg_cache),     "%s/Lsfg_Spv", cache_dir);

    snprintf(config_dir,     sizeof(config_dir),     "%s", env_str("FF13_CONFIG_DIR", ""));
    if (!config_dir[0]) snprintf(config_dir, sizeof(config_dir), "%s/Config", game_dir);

    snprintf(log_dir,        sizeof(log_dir),        "%s", env_str("FF13_LOG_DIR", ""));
    if (!log_dir[0]) snprintf(log_dir, sizeof(log_dir), "%s/Logs", game_dir);

    snprintf(mods_dir,       sizeof(mods_dir),       "%s", env_str("FF13_MODS_DIR", ""));
    if (!mods_dir[0]) snprintf(mods_dir, sizeof(mods_dir), "%s/Mods", game_dir);

    snprintf(texture_dir,    sizeof(texture_dir),    "%s", env_str("FF13_TEXTURE_DIR", ""));
    if (!texture_dir[0]) snprintf(texture_dir, sizeof(texture_dir), "%s/Texture", game_dir);

    mkdir(game_dir, 0755);
    mkdir(save_dir, 0755);
    {
        char sq_dir[1024], ff_dir[1024], slot_dir[1024];
        snprintf(sq_dir,   sizeof(sq_dir),   "%s/SquareEnix", save_dir);
        snprintf(ff_dir,   sizeof(ff_dir),   "%s/SquareEnix/FinalFantasyXIII", save_dir);
        snprintf(slot_dir, sizeof(slot_dir), "%s/SquareEnix/FinalFantasyXIII/save", save_dir);
        mkdir(sq_dir, 0755);
        mkdir(ff_dir, 0755);
        mkdir(slot_dir, 0755);
    }
    mkdir(cache_dir, 0755);
    mkdir(dxvk_cache_dir, 0755);
    mkdir(lsfg_cache, 0755);
    mkdir(config_dir, 0755);
    mkdir(log_dir, 0755);
    mkdir(mods_dir, 0755);
    mkdir(texture_dir, 0755);

    /* Configure unified newest-first master log (<game_root>/logs/ff13.log). */
    char session_log_path[1024];
    char master_log_path[1024];
    snprintf(session_log_path, sizeof(session_log_path), "%s/.ff13_session.log", log_dir);
    snprintf(master_log_path,  sizeof(master_log_path),  "%s/ff13.log", log_dir);
    rt_log_set_master_path(master_log_path, "GAME_NATIVE");

    /* Activate custom Vulkan driver (libadrenotools / Turnip) BEFORE DXVK or SDL Vulkan init. */
    ff13_gpu_driver_begin();

    /* Configure Vulkan LSFG from env vars (lazy-allocated on first swapchain present if enabled). */
    setenv("FF13_LSFG_CACHE_DIR", lsfg_cache, 1);
    ff13_lsfg_init_from_env(lsfg_cache);

    /* Apply runtime audio, FPS cap, graphics opts & thermal control settings immediately. */
    rt_d3d9_set_fps_cap(env_int("FF13_FPS_CAP", 0, 0, 240));
    rt_xaudio2_set_master_volume(env_float("FF13_AUDIO_VOLUME", 1.0f, 0.0f, 2.0f));
    rt_xaudio2_set_perf_mode(env_int("FF13_AUDIO_PERF", 0, 0, 2));
    rt_k32_set_thermal_level(0, env_int("FF13_THERMAL_CTRL", 1, 0, 1), 0, 0);
    rt_gfx_init_from_env();
    {
        char cheats_log_path[1024];
        snprintf(cheats_log_path, sizeof(cheats_log_path), "%s/cheats.log", log_dir);
        rt_cheat_set_log_path(cheats_log_path);
    }
    rt_cheat_init_from_env();

    /* Persist DXVK Vulkan pipeline state cache under <game_root>/Cache/Dxvk and logs under <game_root>/Logs. */
    setenv("DXVK_STATE_CACHE_PATH", dxvk_cache_dir, 1);
    setenv("DXVK_LOG_PATH", log_dir, 1);

    /* Write DXVK config from current UI settings (unless user placed Config/dxvk_override.conf). */
    char dxvk_override[1024];
    snprintf(dxvk_override, sizeof(dxvk_override), "%s/dxvk_override.conf", config_dir);
    char dxvk_cfg[1024];
    snprintf(dxvk_cfg, sizeof(dxvk_cfg), "%s/dxvk.conf", config_dir);
    struct stat st_ov;
    if (stat(dxvk_override, &st_ov) == 0) {
        setenv("DXVK_CONFIG_FILE", dxvk_override, 1);
        FILE *ovf = fopen(dxvk_override, "rb");
        if (ovf) {
            char ovbuf[2048];
            size_t n = fread(ovbuf, 1, sizeof(ovbuf) - 1u, ovf);
            ovbuf[n] = '\0';
            fclose(ovf);
            if (strstr(ovbuf, "shaderModel") != NULL) {
                rt_log("[config] WARNING: %s overrides d3d9.shaderModel (forcing shaderModel=2 breaks FF13 SM3.0 character vertex skinning; delete dxvk_override.conf to restore clean rendering)",
                       dxvk_override);
            } else {
                rt_log("[config] Using user DXVK override file: %s", dxvk_override);
            }
        }
    } else {
        int max_lat   = env_int("FF13_DXVK_MAX_LATENCY", 3, 1, 4);
        int vsync     = env_int("FF13_DXVK_VSYNC", 0, 0, 1);
        int comp_thr  = env_int("FF13_DXVK_COMPILER_THREADS", 4, 1, 8);
        int lenient   = env_int("FF13_DXVK_LENIENT_CLEAR", 1, 0, 1);
        int float_emu = env_int("FF13_DXVK_FLOAT_EMU", 0, 0, 1);
        FILE *cf = fopen(dxvk_cfg, "wb");
        if (cf) {
            fprintf(cf,
                    "d3d9.maxFrameLatency = %d\n"
                    "d3d9.presentInterval = %d\n"
                    "d3d9.lenientClear = %s\n"
                    "d3d9.strictPow = False\n"
                    "d3d9.floatEmulation = %s\n"
                    "dxvk.numCompilerThreads = %d\n",
                    max_lat,
                    vsync,
                    lenient ? "True" : "False",
                    float_emu ? "True" : "False",
                    comp_thr);
            fclose(cf);
        }
        setenv("DXVK_CONFIG_FILE", dxvk_cfg, 1);
    }

    int width  = env_int("FF13_WIDTH",  1280, 320, 3840);
    int height = env_int("FF13_HEIGHT",  720, 240, 2160);
    int msaa   = env_int("FF13_MSAA",      0,   0,   16);
    int shadow = env_int("FF13_SHADOW_RES", 512, 256, 2048);
    if (msaa != 0 && msaa != 2 && msaa != 4 && msaa != 8 && msaa != 16) msaa = 0;
    char arg_w[64], arg_h[64], arg_msaa[64], arg_shadow[64];
    snprintf(arg_w, sizeof(arg_w), "-Width=%d", width);
    snprintf(arg_h, sizeof(arg_h), "-Height=%d", height);
    snprintf(arg_msaa, sizeof(arg_msaa), "-MSAA=%d", msaa);
    snprintf(arg_shadow, sizeof(arg_shadow), "-Shadow=%d", shadow);

    char exe_path[1024];
    snprintf(exe_path, sizeof(exe_path), "%s/White_Data/prog/win/bin/ffxiiiimg.exe", game_dir);
    struct stat st_exe;
    if (stat(exe_path, &st_exe) != 0) {
        char exe_lower[1024];
        snprintf(exe_lower, sizeof(exe_lower), "%s/white_data/prog/win/bin/ffxiiiimg.exe", game_dir);
        if (stat(exe_lower, &st_exe) == 0) {
            snprintf(exe_path, sizeof(exe_path), "%s", exe_lower);
        }
    }

    /* Clear crash-guard marker after 20s of healthy runtime if custom GPU driver is active. */
    ff13_gpu_driver_start_watchdog();

    char *rt_argv[] = {
        (char *)"ff13_android",
        (char *)"--exe",      exe_path,
        (char *)"--game-dir", (char *)game_dir,
        (char *)"--save-dir", save_dir,
        (char *)"--log",      session_log_path,
        (char *)"-FullScreenMode=Disable",
        arg_w,
        arg_h,
        arg_msaa,
        arg_shadow,
        NULL
    };
    int rt_argc = 14;
    int rc = rt_main(rt_argc, rt_argv);
    rt_log_sync_to_master(1);
    return rc;
}
#endif /* __ANDROID__ */
