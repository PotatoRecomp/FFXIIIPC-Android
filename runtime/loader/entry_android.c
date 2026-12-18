/* Android SDL_main entry point for ff13-recomp (invoked by FF13Activity / SDLActivity).
 *
 * Expected arguments from FF13Activity.getArguments():
 *   argv[1] = game root directory containing white_data/ (default: /sdcard/ff13)
 *   argv[2] = isolated save/log directory (default: <game_root>/ff13_recomp_saves)
 *
 * Runtime configuration is passed via environment variables set in FF13Activity.onCreate()
 * before SDL loads native libraries / starts SDL_main:
 *   FF13_WIDTH, FF13_HEIGHT, FF13_FPS_CAP, FF13_AUDIO_VOLUME,
 *   FF13_DXVK_MAX_LATENCY, FF13_DXVK_VSYNC, FF13_DXVK_COMPILER_THREADS,
 *   FF13_DXVK_LENIENT_CLEAR, FF13_DXVK_FLOAT_EMU,
 *   FF13_GPU_DRIVER, FF13_GPU_HOOK_DIR, FF13_GPU_DRIVER_MARKER,
 *   FF13_LSFG_MULT, FF13_LSFG_FLOW, FF13_LSFG_PERF, FF13_LSFG_DLL, FF13_LSFG_CACHE_DIR.
 */
#include "rt.h"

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

int SDL_main(int argc, char *argv[]) {
    const char *game_dir = (argc >= 2 && argv[1] && argv[1][0]) ? argv[1] : "/sdcard/ff13";
    char save_dir[1024];
    if (argc >= 3 && argv[2] && argv[2][0]) {
        snprintf(save_dir, sizeof(save_dir), "%s", argv[2]);
    } else {
        snprintf(save_dir, sizeof(save_dir), "%s/ff13_recomp_saves", game_dir);
    }
    mkdir(save_dir, 0755);

    /* Activate custom Vulkan driver (libadrenotools / Turnip) BEFORE DXVK or SDL Vulkan init. */
    ff13_gpu_driver_begin();

    /* Configure Vulkan LSFG from env vars (lazy-allocated on first swapchain present if enabled). */
    char lsfg_cache[1024];
    snprintf(lsfg_cache, sizeof(lsfg_cache), "%s/lsfg_spv", save_dir);
    mkdir(lsfg_cache, 0755);
    setenv("FF13_LSFG_CACHE_DIR", lsfg_cache, 0);
    ff13_lsfg_init_from_env(lsfg_cache);

    /* Apply runtime audio, FPS cap, graphics opts & thermal control settings immediately. */
    rt_d3d9_set_fps_cap(env_int("FF13_FPS_CAP", 0, 0, 240));
    rt_xaudio2_set_master_volume(env_float("FF13_AUDIO_VOLUME", 1.0f, 0.0f, 2.0f));
    rt_xaudio2_set_perf_mode(env_int("FF13_AUDIO_PERF", 0, 0, 2));
    rt_k32_set_thermal_level(0, env_int("FF13_THERMAL_CTRL", 1, 0, 1));
    rt_gfx_init_from_env();

    /* Persist DXVK Vulkan pipeline state cache under app-writable storage. */
    char dxvk_cache_dir[1024];
    snprintf(dxvk_cache_dir, sizeof(dxvk_cache_dir), "%s/dxvk_cache", save_dir);
    mkdir(dxvk_cache_dir, 0755);
    setenv("DXVK_STATE_CACHE_PATH", dxvk_cache_dir, 1);

    /* Write DXVK config from current UI settings (unless user placed dxvk_override.conf). */
    char dxvk_override[1024];
    snprintf(dxvk_override, sizeof(dxvk_override), "%s/dxvk_override.conf", save_dir);
    char dxvk_cfg[1024];
    snprintf(dxvk_cfg, sizeof(dxvk_cfg), "%s/dxvk.conf", save_dir);
    struct stat st_ov;
    if (stat(dxvk_override, &st_ov) == 0) {
        setenv("DXVK_CONFIG_FILE", dxvk_override, 1);
    } else {
        int max_lat   = env_int("FF13_DXVK_MAX_LATENCY", 2, 1, 4);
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
    snprintf(exe_path, sizeof(exe_path), "%s/white_data/prog/win/bin/ffxiiiimg.exe", game_dir);

    char log_path[1024];
    snprintf(log_path, sizeof(log_path), "%s/ff13_android.log", save_dir);

    /* Clear crash-guard marker after 20s of healthy runtime if custom GPU driver is active. */
    ff13_gpu_driver_start_watchdog();

    char *rt_argv[] = {
        (char *)"ff13_android",
        (char *)"--exe",      exe_path,
        (char *)"--game-dir", (char *)game_dir,
        (char *)"--save-dir", save_dir,
        (char *)"--log",      log_path,
        (char *)"-FullScreenMode=Disable",
        arg_w,
        arg_h,
        arg_msaa,
        arg_shadow,
        NULL
    };
    int rt_argc = 14;
    return rt_main(rt_argc, rt_argv);
}
#endif /* __ANDROID__ */
