/* Host runtime entry point for ff13-recomp (M2 Windows x64 validation host).
 *
 * Parses host diagnostic flags (--exe, --game-dir, --save-dir, --log, --calltrace,
 * --firsthit, --trace-imports, --stop-at-d3d9 / --no-stop-at-d3d9) and forwards all
 * remaining flags (such as -FullScreenMode=Disable -Width=1280 -Height=720) to guest
 * GetCommandLineA.
 */
#include "rt.h"
#include "ff13_cheats.h"
#include "rt_mods_gate.h"
#include "funcs_ff13.h"
#include "../graphics/widescreen.h"
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

uint32_t g_guest_peb_va = 0;
uint32_t g_guest_cmdline_a = 0;
uint32_t g_guest_env_a = 0;
uint32_t g_guest_env_w = 0;

static void dirname_of(const char *path, char *out, size_t outsz) {
    snprintf(out, outsz, "%s", path);
    char *slash = strrchr(out, '\\');
    char *fslash = strrchr(out, '/');
    if (fslash && (!slash || fslash > slash)) slash = fslash;
    if (slash) *slash = '\0';
}

/* The number behind a flag of the game such as "-Width=", or 0. */
static int guest_flag(const char *flag) {
    const char *at = strstr(g_rt_cfg.guest_cmdline, flag);
    return at ? atoi(at + strlen(flag)) : 0;
}

static void derive_game_root(const char *bin_dir, char *out, size_t outsz) {
    /* Expected layout: <root>\white_data\prog\win\bin */
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", bin_dir);
    for (int i = 0; i < 4; ++i) {
        char *s = strrchr(tmp, '\\');
        char *f = strrchr(tmp, '/');
        if (f && (!s || f > s)) s = f;
        if (!s) break;
        *s = '\0';
    }
    snprintf(out, outsz, "%s", tmp);
}

static void init_mods(void) {
    char mods_dir[1024], white_data[1024];
    const char *dir = getenv("FF13_MODS_DIR");
    if (dir && dir[0]) snprintf(mods_dir, sizeof(mods_dir), "%s", dir);
    else snprintf(mods_dir, sizeof(mods_dir), "%s/Mods", g_rt_cfg.game_dir);
    snprintf(white_data, sizeof(white_data), "%s", g_rt_cfg.bin_dir); /* <white_data>/prog/win/bin */
    for (int up = 0; up < 3; ++up) {
        char *slash = strrchr(white_data, '/'), *back = strrchr(white_data, '\\');
        if (back && (!slash || back > slash)) slash = back;
        if (slash) *slash = '\0';
    }
    rt_mods_init(mods_dir, white_data);
}

static void init_guest_peb_and_env(void) {
    /* Minimal PEB + ProcessParameters block for MSVC 9.0 CRT queries. */
    g_guest_peb_va = gmisc_alloc(0x400u, 16u);
    M8(g_guest_peb_va + 0x02u) = 0u; /* BeingDebugged = 0 */
    M32(g_guest_peb_va + 0x08u) = FF13_IMAGE_BASE; /* ImageBaseAddress */
    M32(g_guest_peb_va + 0x18u) = 0x10000001u;     /* ProcessHeap handle */
    M32(g_guest_peb_va + 0xA4u) = 6u;              /* OSMajorVersion (Win7/Vista) */
    M32(g_guest_peb_va + 0xA8u) = 1u;              /* OSMinorVersion */
    M16(g_guest_peb_va + 0xACu) = 7601u;           /* OSBuildNumber */
    M32(g_guest_peb_va + 0xB0u) = 2u;              /* OSPlatformId (VER_PLATFORM_WIN32_NT) */

    g_guest_cmdline_a = gmisc_strdup(g_rt_cfg.guest_cmdline);

    /* Minimal double-NUL terminated ANSI and UTF-16 environment blocks. */
    const char *env_entries[] = {
        "SystemRoot=C:\\Windows",
        "WINDIR=C:\\Windows",
        "TEMP=C:\\Temp",
        "TMP=C:\\Temp",
        "USERPROFILE=C:\\Users\\ff13",
        "USERNAME=ff13",
        "PATH=C:\\Windows\\System32",
        NULL
    };
    uint32_t total_a = 1u;
    for (int i = 0; env_entries[i]; ++i) total_a += (uint32_t)strlen(env_entries[i]) + 1u;
    g_guest_env_a = gmisc_alloc(total_a + 4u, 4u);
    uint32_t pos = g_guest_env_a;
    for (int i = 0; env_entries[i]; ++i) {
        uint32_t n = (uint32_t)strlen(env_entries[i]) + 1u;
        memcpy(MEM + pos, env_entries[i], n);
        pos += n;
    }
    M8(pos) = 0;

    g_guest_env_w = gmisc_alloc((total_a + 4u) * 2u, 4u);
    uint16_t *dst_w = (uint16_t *)(MEM + g_guest_env_w);
    uint32_t wpos = 0;
    for (int i = 0; env_entries[i]; ++i) {
        for (const char *p = env_entries[i]; *p; ++p) {
            dst_w[wpos++] = (uint16_t)(unsigned char)*p;
        }
        dst_w[wpos++] = 0;
    }
    dst_w[wpos++] = 0;
}

int rt_main(int argc, char **argv) {
    memset(&g_rt_cfg, 0, sizeof(g_rt_cfg));
    g_rt_cfg.log_level = 1;
    g_rt_cfg.stop_at_d3d9 = 0; /* M3 default: run full native D3D9 bridge (pass --stop-at-d3d9 for M2 gate) */
    g_rt_cfg.max_presents = 0;

    const char *env_exe = getenv("FF13_EXE");
    if (env_exe && env_exe[0]) {
        snprintf(g_rt_cfg.exe_path, sizeof(g_rt_cfg.exe_path), "%s", env_exe);
    } else {
        snprintf(g_rt_cfg.exe_path, sizeof(g_rt_cfg.exe_path),
                 "D:\\[[ Game Instal ]]\\Final Fantasy XIII\\white_data\\prog\\win\\bin\\ffxiiiimg.exe");
    }
    snprintf(g_rt_cfg.save_dir, sizeof(g_rt_cfg.save_dir),
             "D:\\Data\\Vscode\\ff13-recomp\\generated\\data\\saves");

    char guest_args[1536];
    guest_args[0] = '\0';

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--exe") == 0 && i + 1 < argc) {
            snprintf(g_rt_cfg.exe_path, sizeof(g_rt_cfg.exe_path), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) {
            snprintf(g_rt_cfg.game_dir, sizeof(g_rt_cfg.game_dir), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--save-dir") == 0 && i + 1 < argc) {
            snprintf(g_rt_cfg.save_dir, sizeof(g_rt_cfg.save_dir), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--log") == 0 && i + 1 < argc) {
            snprintf(g_rt_cfg.log_path, sizeof(g_rt_cfg.log_path), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--calltrace") == 0 && i + 1 < argc) {
            snprintf(g_rt_cfg.calltrace_path, sizeof(g_rt_cfg.calltrace_path), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--firsthit") == 0 && i + 2 < argc) {
            g_rt_cfg.firsthit_lo = (uint32_t)strtoul(argv[++i], NULL, 0);
            g_rt_cfg.firsthit_hi = (uint32_t)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--trace-imports") == 0) {
            g_rt_cfg.trace_imports = 1;
        } else if (strcmp(argv[i], "--trace-d3d") == 0) {
            g_rt_cfg.trace_d3d = 1;
        } else if (strcmp(argv[i], "--max-presents") == 0 && i + 1 < argc) {
            g_rt_cfg.max_presents = atoi(argv[++i]);
        } else if (strncmp(argv[i], "--max-presents=", 15) == 0) {
            g_rt_cfg.max_presents = atoi(argv[i] + 15);
        } else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            g_rt_cfg.timeout_sec = atoi(argv[++i]);
        } else if (strncmp(argv[i], "--timeout=", 10) == 0) {
            g_rt_cfg.timeout_sec = atoi(argv[i] + 10);
        } else if (strcmp(argv[i], "--dump-frame") == 0 && i + 1 < argc) {
            const char *p = argv[++i];
            while (*p && g_rt_cfg.dump_frame_count < 16) {
                int fn = atoi(p);
                if (fn > 0) {
                    g_rt_cfg.dump_frames[g_rt_cfg.dump_frame_count++] = fn;
                    if (g_rt_cfg.dump_frame == 0) g_rt_cfg.dump_frame = fn;
                }
                const char *comma = strchr(p, ',');
                if (!comma) break;
                p = comma + 1;
            }
        } else if (strncmp(argv[i], "--dump-frame=", 13) == 0) {
            const char *p = argv[i] + 13;
            while (*p && g_rt_cfg.dump_frame_count < 16) {
                int fn = atoi(p);
                if (fn > 0) {
                    g_rt_cfg.dump_frames[g_rt_cfg.dump_frame_count++] = fn;
                    if (g_rt_cfg.dump_frame == 0) g_rt_cfg.dump_frame = fn;
                }
                const char *comma = strchr(p, ',');
                if (!comma) break;
                p = comma + 1;
            }
        } else if (strcmp(argv[i], "--script-keys") == 0 && i + 1 < argc) {
            snprintf(g_rt_cfg.script_keys, sizeof(g_rt_cfg.script_keys), "%s", argv[++i]);
        } else if (strncmp(argv[i], "--script-keys=", 14) == 0) {
            snprintf(g_rt_cfg.script_keys, sizeof(g_rt_cfg.script_keys), "%s", argv[i] + 14);
        } else if (strcmp(argv[i], "--verbose") == 0) {
            g_rt_cfg.log_level = 2;
        } else if (strcmp(argv[i], "--quiet") == 0) {
            g_rt_cfg.log_level = 0;
        } else if (strcmp(argv[i], "--stop-at-d3d9") == 0) {
            g_rt_cfg.stop_at_d3d9 = 2;
        } else if (strncmp(argv[i], "--stop-at-d3d9=", 15) == 0) {
            g_rt_cfg.stop_at_d3d9 = atoi(argv[i] + 15);
        } else if (strcmp(argv[i], "--no-stop-at-d3d9") == 0) {
            g_rt_cfg.stop_at_d3d9 = 0;
        } else {
            /* Forward guest flags (e.g. -FullScreenMode=Disable -Width=1280 -Height=720). */
            size_t cur = strlen(guest_args);
            snprintf(guest_args + cur, sizeof(guest_args) - cur, "%s%s", cur ? " " : "", argv[i]);
        }
    }

    dirname_of(g_rt_cfg.exe_path, g_rt_cfg.bin_dir, sizeof(g_rt_cfg.bin_dir));
    if (!g_rt_cfg.game_dir[0]) {
        derive_game_root(g_rt_cfg.bin_dir, g_rt_cfg.game_dir, sizeof(g_rt_cfg.game_dir));
    }

    snprintf(g_rt_cfg.guest_cmdline, sizeof(g_rt_cfg.guest_cmdline),
             "\"%s\"%s%s", g_rt_cfg.exe_path, guest_args[0] ? " " : "", guest_args);

    rt_diag_init();
    rt_diag_install_crash_handler();
#ifdef __ANDROID__
    rt_freeze_watch_start();
#endif
#ifdef _WIN32
    /* Ensure save directory exists and set working directory to bin_dir (matches Steam launch). */
    _mkdir(g_rt_cfg.save_dir);
    _chdir(g_rt_cfg.bin_dir);
#else
    mkdir(g_rt_cfg.save_dir, 0755);
    if (g_rt_cfg.bin_dir[0]) (void)chdir(g_rt_cfg.bin_dir);
#endif
#ifdef FF13_USE_SDL2
    rt_platform_init();
#endif

    LOG("[main] ff13-recomp host runtime (M3)");
    LOG("[main] exe_path      = %s", g_rt_cfg.exe_path);
    LOG("[main] bin_dir       = %s", g_rt_cfg.bin_dir);
    LOG("[main] game_dir      = %s", g_rt_cfg.game_dir);
    LOG("[main] save_dir      = %s", g_rt_cfg.save_dir);
    LOG("[main] guest_cmdline = %s", g_rt_cfg.guest_cmdline);
    LOG("[main] stop_at_d3d9  = %d, max_presents = %d", g_rt_cfg.stop_at_d3d9, g_rt_cfg.max_presents);
    rt_gfx_init_from_env();
    rt_cheat_init_from_env();
    const char *wide = getenv("FF13_WIDE");
    rt_wide_init(wide && atoi(wide), guest_flag("-Width="), guest_flag("-Height="));

    init_mods();
    rt_mem_init();

    /* Register all HLE shims before PE import binding. */
    rt_register_kernel32();
    rt_register_user32();
    rt_register_gdi32();
    rt_register_winmm();
    rt_register_misc_win32();
    rt_register_ole();
    rt_register_bink2();
    rt_register_sgw();
    rt_register_d3d9();
    rt_register_d3dx9();
    rt_register_dinput8();

    rt_load_ff13_pe(g_rt_cfg.exe_path);
    rt_mods_program_loaded();
    init_guest_peb_and_env();
    rt_affinity_init();
    rt_affinity_pin_big_cores();

    GuestThread *main_gt = rt_thread_alloc(1u);
    rt_set_current_thread(main_gt);

    /* Load statically recompiled bink2w32.dll if present next to ffxiiiimg.exe (M5.4). */
    rt_load_bink2_pe(g_rt_cfg.bin_dir, &main_gt->cpu);

#ifdef _WIN32
    if (g_rt_cfg.timeout_sec > 0) {
        /* Launch a lightweight diagnostic watchdog thread if --timeout is requested. */
        extern void rt_start_watchdog_win(GuestThread *gt, int sec);
        rt_start_watchdog_win(main_gt, g_rt_cfg.timeout_sec);
    }
#else
    if (g_rt_cfg.timeout_sec > 0) {
        extern void rt_start_watchdog_posix(GuestThread *gt, int sec);
        rt_start_watchdog_posix(main_gt, g_rt_cfg.timeout_sec);
    }
#endif

    /* Push sentinel return address for WinMainCRTStartup. */
    main_gt->cpu.r[4] -= 4u;
    M32(main_gt->cpu.r[4]) = 0xDEAD0001u;

    LOG("[main] entering lifted EntryVA 0x%08X (f_1013B3C)...", g_entry_va);
    rt_diag_flush();

    f_1013B3C(&main_gt->cpu);

    LOG("[main] f_1013B3C returned cleanly with EAX=0x%08X", main_gt->cpu.r[0]);
    rt_diag_flush();
    return 0;
}
