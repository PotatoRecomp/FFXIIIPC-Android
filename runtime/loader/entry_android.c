/* Android SDL_main entry point for ff13-recomp (invoked by FF13Activity / SDLActivity).
 *
 * Expected arguments from FF13Activity.getArguments():
 *   argv[1] = game root directory containing white_data/ (default: /sdcard/ff13)
 *   argv[2] = isolated save/log directory (default: <game_root>/ff13_recomp_saves)
 */
#include "rt.h"

#ifdef __ANDROID__
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

int SDL_main(int argc, char *argv[]) {
    const char *game_dir = (argc >= 2 && argv[1] && argv[1][0]) ? argv[1] : "/sdcard/ff13";
    char save_dir[1024];
    if (argc >= 3 && argv[2] && argv[2][0]) {
        snprintf(save_dir, sizeof(save_dir), "%s", argv[2]);
    } else {
        snprintf(save_dir, sizeof(save_dir), "%s/ff13_recomp_saves", game_dir);
    }
    mkdir(save_dir, 0755);

    /* Persist DXVK Vulkan pipeline state cache under app-writable storage. */
    char dxvk_cache_dir[1024];
    snprintf(dxvk_cache_dir, sizeof(dxvk_cache_dir), "%s/dxvk_cache", save_dir);
    mkdir(dxvk_cache_dir, 0755);
    setenv("DXVK_STATE_CACHE_PATH", dxvk_cache_dir, 0);

    /* Write tuned mobile Vulkan DXVK config (unless user placed custom dxvk.conf). */
    char dxvk_cfg[1024];
    snprintf(dxvk_cfg, sizeof(dxvk_cfg), "%s/dxvk.conf", save_dir);
    struct stat st_cfg;
    if (stat(dxvk_cfg, &st_cfg) != 0) {
        FILE *cf = fopen(dxvk_cfg, "wb");
        if (cf) {
            fputs("d3d9.maxFrameLatency = 2\n"
                  "d3d9.presentInterval = 0\n"
                  "d3d9.lenientClear = True\n"
                  "d3d9.strictPow = False\n"
                  "d3d9.floatEmulation = False\n"
                  "dxvk.numCompilerThreads = 4\n", cf);
            fclose(cf);
        }
    }
    setenv("DXVK_CONFIG_FILE", dxvk_cfg, 0);

    char exe_path[1024];
    snprintf(exe_path, sizeof(exe_path), "%s/white_data/prog/win/bin/ffxiiiimg.exe", game_dir);

    char log_path[1024];
    snprintf(log_path, sizeof(log_path), "%s/ff13_android.log", save_dir);

    char *rt_argv[] = {
        (char *)"ff13_android",
        (char *)"--exe",      exe_path,
        (char *)"--game-dir", (char *)game_dir,
        (char *)"--save-dir", save_dir,
        (char *)"--log",      log_path,
        (char *)"-FullScreenMode=Disable",
        (char *)"-Width=1280",
        (char *)"-Height=720",
        NULL
    };
    int rt_argc = 12;
    return rt_main(rt_argc, rt_argv);
}
#endif /* __ANDROID__ */
