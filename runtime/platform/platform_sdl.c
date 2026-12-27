/* SDL2 / Android platform layer for ff13-recomp (Vulkan window for DXVK-Native,
 * event pump, GameController + Keyboard + Multi-Touch input mapping to FF13 DIK keys).
 */
#include "rt.h"
#include "ff13_cheats.h"
#include "rt_mods_gate.h"

#ifdef FF13_USE_SDL2
#include "touch_layout.h"
#include <SDL2/SDL.h>
#include <math.h>
#include <string.h>
#ifdef __ANDROID__
#include <jni.h>
#endif

static SDL_Window *g_sdl_win = NULL;
static uint32_t g_win_w = 1280u;
static uint32_t g_win_h = 720u;
static volatile int g_sdl_quit = 0;

static SDL_GameController *g_pad = NULL;
static uint8_t g_dik_kbd[256];
static uint8_t g_dik_pad[256];
static uint8_t g_dik_touch[256];
static int32_t g_mouse_dx = 0;
static int32_t g_mouse_dy = 0;
static uint8_t g_mouse_btn[3] = {0, 0, 0};

#define MAX_TOUCHES 8
enum {
    TOUCH_ROLE_NONE = 0,
    TOUCH_ROLE_STICK = 1,
    TOUCH_ROLE_BUTTON = 2,
    TOUCH_ROLE_CAMERA = 3
};
typedef struct {
    int active;
    int role;
    int btn_idx;
    SDL_FingerID id;
    float x, y;
    float prev_x, prev_y;
} TouchPt;
static TouchPt  g_touches[MAX_TOUCHES];
static float    g_touch_stick_x = 0.0f;
static float    g_touch_stick_y = 0.0f;
static uint32_t g_touch_btn_mask = 0u;
static volatile float    g_jni_stick_x = 0.0f;
static volatile float    g_jni_stick_y = 0.0f;
static volatile float    g_jni_rstick_x = 0.0f;
static volatile float    g_jni_rstick_y = 0.0f;
static volatile uint32_t g_jni_btn_mask = 0u;
static volatile int32_t  g_jni_cam_dx = 0;
static volatile int32_t  g_jni_cam_dy = 0;
static volatile float    g_jni_cam_sens = 1.0f;
static uint8_t           g_custom_dik_map[TOUCH_BTN_COUNT];
static int               g_custom_dik_init = 0;

static void ensure_dik_map_init(void) {
    if (!g_custom_dik_init) {
        for (int i = 0; i < TOUCH_BTN_COUNT; ++i) {
            g_custom_dik_map[i] = k_touch_buttons[i].dik;
        }
        g_custom_dik_init = 1;
    }
}

#ifdef __ANDROID__
extern const char *ff13_gpu_driver_get_name(void);
extern void  ff13_lsfg_set_config(int multiplier, int flow_scale, int perf_mode, const char *dll_path);
extern void  ff13_lsfg_set_max_height(int max_height);
extern void  ff13_lsfg_set_target_fps(int fps);
extern void  ff13_lsfg_set_bypass_fmv(int enabled);
extern int   ff13_lsfg_validate_dll(const char *dll_path, char *err_buf, size_t err_sz);
extern void  ff13_lsfg_get_status(char *buf, size_t buf_sz);
extern float ff13_lsfg_get_output_fps(void);
extern void  ff13_fsr_set_config(int mode, int sharpness_pct);

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetTouchInput(
        JNIEnv *env, jclass cls, jfloat sx, jfloat sy, jfloat rsx, jfloat rsy,
        jint btn_mask, jint cam_dx, jint cam_dy) {
    (void)env; (void)cls;
    g_jni_stick_x = (float)sx;
    g_jni_stick_y = (float)sy;
    g_jni_rstick_x = (float)rsx;
    g_jni_rstick_y = (float)rsy;
    __atomic_store_n(&g_jni_btn_mask, (uint32_t)btn_mask, __ATOMIC_RELEASE);
    if (cam_dx) __atomic_fetch_add(&g_jni_cam_dx, (int32_t)cam_dx, __ATOMIC_RELAXED);
    if (cam_dy) __atomic_fetch_add(&g_jni_cam_dy, (int32_t)cam_dy, __ATOMIC_RELAXED);
}

/* One tap on SKIP during a missing (dummy) FMV. The game needs PAUSE, then SKIP, and ignores SKIP until its PAUSED
 * menu has finished opening. That time depends on the frame rate, so SKIP is repeated until the movie closes. */
enum { FMV_SKIP_IDLE, FMV_SKIP_PAUSE_DOWN, FMV_SKIP_PAUSE_UP, FMV_SKIP_DOWN, FMV_SKIP_UP };
#define FMV_SKIP_HOLD_MS     70u   /* and at least FMV_SKIP_HOLD_FRAMES presents, so no frame rate misses a press */
#define FMV_SKIP_HOLD_FRAMES 3u
#define FMV_SKIP_RETRY_MS    4000u /* still playing: the game may have missed PAUSE, press it again */
#define FMV_SKIP_GIVE_UP_MS  11000u
static volatile int g_fmv_skip_request = 0; /* 1: open the menu first, 2: the player already opened it */

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSkipDummyFmv(JNIEnv *env, jclass cls, jboolean menu_open) {
    (void)env; (void)cls;
    __atomic_store_n(&g_fmv_skip_request, menu_open ? 2 : 1, __ATOMIC_RELEASE);
}

/* Buttons the skip sequence holds in this frame. Called once per input poll of the game. */
static uint32_t fmv_skip_buttons(void) {
    static int      phase = FMV_SKIP_IDLE;
    static uint32_t begin_ms, menu_ms, phase_ms;
    static uint64_t phase_frame;
    uint32_t now   = SDL_GetTicks();
    uint64_t frame = rt_d3d9_get_present_count();
    int      next  = phase;
    int      req   = __atomic_exchange_n(&g_fmv_skip_request, 0, __ATOMIC_ACQ_REL);
    if (req && phase == FMV_SKIP_IDLE) {
        begin_ms = menu_ms = now;
        next = (req == 2) ? FMV_SKIP_DOWN : FMV_SKIP_PAUSE_DOWN;
    } else if (phase == FMV_SKIP_IDLE) {
        return 0u;
    } else if (!rt_bink2_is_dummy_active() || now - begin_ms > FMV_SKIP_GIVE_UP_MS) {
        LOG("[platform] FMV skip: %s after %u ms", rt_bink2_is_dummy_active() ? "gave up" : "closed", now - begin_ms);
        next = FMV_SKIP_IDLE;
    } else if (now - phase_ms >= FMV_SKIP_HOLD_MS && frame - phase_frame >= FMV_SKIP_HOLD_FRAMES) {
        if (phase == FMV_SKIP_UP && now - menu_ms > FMV_SKIP_RETRY_MS) {
            menu_ms = now;
            next = FMV_SKIP_PAUSE_DOWN;
        } else {
            next = (phase == FMV_SKIP_UP) ? FMV_SKIP_DOWN : phase + 1;
        }
    }
    if (next != phase) {
        phase = next;
        phase_ms = now;
        phase_frame = frame;
    }
    return phase == FMV_SKIP_PAUSE_DOWN ? 1u << TOUCH_BIT_START : phase == FMV_SKIP_DOWN ? 1u << TOUCH_BIT_SELECT : 0u;
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetKeyMap(JNIEnv *env, jclass cls, jintArray arr) {
    (void)cls;
    ensure_dik_map_init();
    if (!arr) return;
    jsize n = (*env)->GetArrayLength(env, arr);
    if (n > TOUCH_BTN_COUNT) n = TOUCH_BTN_COUNT;
    jint tmp[TOUCH_BTN_COUNT];
    (*env)->GetIntArrayRegion(env, arr, 0, n, tmp);
    for (int i = 0; i < (int)n; ++i) {
        if (tmp[i] > 0 && tmp[i] < 256) g_custom_dik_map[i] = (uint8_t)tmp[i];
    }
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetCameraSens(JNIEnv *env, jclass cls, jfloat sens) {
    (void)env; (void)cls;
    if (sens < 0.1f) sens = 0.1f;
    if (sens > 6.0f) sens = 6.0f;
    g_jni_cam_sens = (float)sens;
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetAudioVolume(JNIEnv *env, jclass cls, jfloat vol) {
    (void)env; (void)cls;
    rt_xaudio2_set_master_volume((float)vol);
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetFpsCap(JNIEnv *env, jclass cls, jint fps_cap) {
    (void)env; (void)cls;
    rt_d3d9_set_fps_cap((int)fps_cap);
}

JNIEXPORT jfloat JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeGetFps(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return (jfloat)rt_d3d9_get_fps();
}

JNIEXPORT jfloat JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeGetFrameTimeMs(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return (jfloat)rt_d3d9_get_frametime_ms();
}

JNIEXPORT jint JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeGetTelemetry(
        JNIEnv *env, jclass cls, jfloatArray stats_arr, jfloatArray ft_hist_arr) {
    (void)cls;
    float stats[7] = { 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, -1.0f, 0.0f };
    float hist[64];
    int max_hist = 0;
    if (ft_hist_arr) {
        jsize hlen = (*env)->GetArrayLength(env, ft_hist_arr);
        max_hist = (hlen > 64) ? 64 : (int)hlen;
    }
    int count = rt_d3d9_get_telemetry(stats, 6, max_hist > 0 ? hist : NULL, max_hist);
    stats[6] = ff13_lsfg_get_output_fps();
    if (stats_arr) {
        jsize slen = (*env)->GetArrayLength(env, stats_arr);
        int to_copy = (slen < 7) ? (int)slen : 7;
        if (to_copy > 0) {
            (*env)->SetFloatArrayRegion(env, stats_arr, 0, to_copy, (const jfloat *)stats);
        }
    }
    if (ft_hist_arr && count > 0) {
        (*env)->SetFloatArrayRegion(env, ft_hist_arr, 0, count, (const jfloat *)hist);
    }
    return (jint)count;
}

JNIEXPORT jint JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeHasPhysicalGamepad(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return g_pad != NULL ? 1 : 0;
}

JNIEXPORT jstring JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeGetGpuDriverName(JNIEnv *env, jclass cls) {
    (void)cls;
    const char *name = ff13_gpu_driver_get_name();
    return (*env)->NewStringUTF(env, name ? name : "System Vulkan");
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetLsfgConfig(
        JNIEnv *env, jclass cls, jint mult, jint flow_scale, jboolean perf_mode, jstring dll_path) {
    (void)cls;
    const char *path = dll_path ? (*env)->GetStringUTFChars(env, dll_path, NULL) : NULL;
    ff13_lsfg_set_config((int)mult, (int)flow_scale, perf_mode ? 1 : 0, path ? path : "");
    if (path) (*env)->ReleaseStringUTFChars(env, dll_path, path);
}

JNIEXPORT jstring JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeValidateLsfgDll(JNIEnv *env, jclass cls, jstring dll_path) {
    (void)cls;
    const char *path = dll_path ? (*env)->GetStringUTFChars(env, dll_path, NULL) : NULL;
    char err[256];
    err[0] = '\0';
    int ok = ff13_lsfg_validate_dll(path ? path : "", err, sizeof(err));
    if (path) (*env)->ReleaseStringUTFChars(env, dll_path, path);
    return (*env)->NewStringUTF(env, ok ? "OK" : (err[0] ? err : "Invalid Lossless.dll"));
}

JNIEXPORT jstring JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeGetLsfgStatus(JNIEnv *env, jclass cls) {
    (void)cls;
    char buf[256];
    ff13_lsfg_get_status(buf, sizeof(buf));
    return (*env)->NewStringUTF(env, buf);
}

JNIEXPORT jfloat JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeGetLsfgOutputFps(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return (jfloat)ff13_lsfg_get_output_fps();
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetLsfgBypassFmv(JNIEnv *env, jclass cls, jboolean enabled) {
    (void)env; (void)cls;
    ff13_lsfg_set_bypass_fmv(enabled ? 1 : 0);
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetLsfgTargetFps(JNIEnv *env, jclass cls, jint fps) {
    (void)env; (void)cls;
    ff13_lsfg_set_target_fps((int)fps);
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetLsfgMaxHeight(JNIEnv *env, jclass cls, jint max_height) {
    (void)env; (void)cls;
    ff13_lsfg_set_max_height((int)max_height);
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetFsrConfig(JNIEnv *env, jclass cls, jint mode, jint sharpness_pct) {
    (void)env; (void)cls;
    ff13_fsr_set_config((int)mode, (int)sharpness_pct);
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetThermalLevel(
        JNIEnv *env, jclass cls, jint level, jboolean control_enabled, jint temp_tenths, jint os_status) {
    (void)env; (void)cls;
    rt_k32_set_thermal_level((int)level, control_enabled ? 1 : 0, (int)temp_tenths, (int)os_status);
}

static volatile int g_app_paused = 0;

int rt_platform_app_paused(void) {
    return __atomic_load_n(&g_app_paused, __ATOMIC_ACQUIRE);
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetAppPaused(JNIEnv *env, jclass cls, jboolean paused) {
    (void)env; (void)cls;
    __atomic_store_n(&g_app_paused, paused ? 1 : 0, __ATOMIC_RELEASE);
    rt_xaudio2_set_paused(paused ? 1 : 0);
    if (paused) {
        rt_d3d9_flush_pipeline_cache(0);
        rt_pgo_flush();
        rt_log_sync_to_master(0);
    }
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetGamePaused(JNIEnv *env, jclass cls, jboolean paused) {
    (void)env; (void)cls;
    int p = paused ? 1 : 0;
    rt_d3d9_set_game_paused(p);
    rt_xaudio2_set_paused(p);
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeFlushLog(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    rt_d3d9_flush_pipeline_cache(1);
    rt_pgo_flush();
    rt_log_sync_to_master(1);
}

JNIEXPORT jint JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeIsBinkPlaying(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return (jint)rt_bink2_is_playing();
}

JNIEXPORT jint JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeIsBinkDummy(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return (jint)rt_bink2_is_dummy_active();
}

JNIEXPORT jint JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeGetShaderCompilePending(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return (jint)rt_d3d9_get_shader_compile_pending();
}

JNIEXPORT jboolean JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeIsGpuLost(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return rt_d3d9_gpu_lost() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetGfxOpts(
        JNIEnv *env, jclass cls,
        jint shadows, jboolean bloom, jboolean dof, jboolean blur,
        jboolean vol_light, jboolean postfx, jint lighting_mode,
        jboolean particles, jboolean fog, jint tex_filter, jint mip_lod_bias,
        jint draw_distance) {
    (void)env; (void)cls;
    rt_gfx_set_opts(
        (int)shadows, bloom ? 1 : 0, dof ? 1 : 0, blur ? 1 : 0,
        vol_light ? 1 : 0, postfx ? 1 : 0, (int)lighting_mode,
        particles ? 1 : 0, fog ? 1 : 0, (int)tex_filter, (int)mip_lod_bias,
        (int)draw_distance);
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetAudioPerfMode(JNIEnv *env, jclass cls, jint mode) {
    (void)env; (void)cls;
    rt_xaudio2_set_perf_mode((int)mode);
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetFramePacerUnlock(JNIEnv *env, jclass cls, jboolean unlock) {
    (void)env; (void)cls;
    rt_set_frame_pacer_unlock(unlock ? 1 : 0);
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSetCheatOpts(
        JNIEnv *env, jclass cls,
        jboolean master_enabled, jboolean trace_log,
        jboolean god_mode, jboolean one_hit_kill, jint damage_mult,
        jboolean max_stats, jboolean max_gil, jboolean max_cp,
        jint cp_mult, jint item_drops, jboolean inf_tp,
        jint game_speed_pct, jboolean quick_shift, jboolean better_camera, jboolean seven_accessories) {
    (void)env; (void)cls;
    RtCheatOpts o;
    o.master_enabled = master_enabled ? 1 : 0;
    o.trace_log      = trace_log ? 1 : 0;
    o.god_mode       = god_mode ? 1 : 0;
    o.one_hit_kill   = one_hit_kill ? 1 : 0;
    o.damage_mult    = (int)damage_mult;
    o.max_stats      = max_stats ? 1 : 0;
    o.max_gil        = max_gil ? 1 : 0;
    o.max_cp         = max_cp ? 1 : 0;
    o.cp_mult        = (int)cp_mult;
    o.item_drops     = (int)item_drops;
    o.inf_tp         = inf_tp ? 1 : 0;
    o.game_speed_pct = (int)game_speed_pct;
    o.quick_shift    = quick_shift ? 1 : 0;
    o.better_camera  = better_camera ? 1 : 0;
    o.seven_accessories = seven_accessories ? 1 : 0;
    rt_cheat_set_opts(&o);
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeReloadMods(JNIEnv *env, jclass cls, jboolean gate_on, jstring plan) {
    (void)cls;
    const char *path = plan ? (*env)->GetStringUTFChars(env, plan, NULL) : NULL;
    rt_mods_request_reload(gate_on ? 1 : 0, path);
    if (path) (*env)->ReleaseStringUTFChars(env, plan, path);
}

/* As bytes: names of trainers can hold characters outside the modified UTF-8 of NewStringUTF. */
JNIEXPORT jbyteArray JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeGetModsProblems(JNIEnv *env, jclass cls) {
    (void)cls;
    static char text[32768]; /* UI thread only */
    rt_mods_get_problems(text, sizeof(text));
    const jsize size = (jsize)strlen(text);
    jbyteArray out = (*env)->NewByteArray(env, size);
    if (out) (*env)->SetByteArrayRegion(env, out, 0, size, (const jbyte *)text);
    return out;
}

JNIEXPORT jint JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeAccessoryPage(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return rt_accessories_page();
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeSwitchAccessoryPage(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    rt_accessories_switch_page();
}

JNIEXPORT void JNICALL
Java_com_shiinobu_ff13_FF13Activity_nativeDumpCheatStats(JNIEnv *env, jclass cls, jstring reason) {
    (void)cls;
    const char *r = (env && reason) ? (*env)->GetStringUTFChars(env, reason, NULL) : NULL;
    rt_cheat_dump_stats(r ? r : "jni");
    if (r) (*env)->ReleaseStringUTFChars(env, reason, r);
}
#endif

/* Map SDL scancode to DirectInput DIK scancode. */
static uint8_t sdl_scancode_to_dik(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_ESCAPE: return 0x01;
    case SDL_SCANCODE_1: return 0x02; case SDL_SCANCODE_2: return 0x03;
    case SDL_SCANCODE_3: return 0x04; case SDL_SCANCODE_4: return 0x05;
    case SDL_SCANCODE_5: return 0x06; case SDL_SCANCODE_6: return 0x07;
    case SDL_SCANCODE_7: return 0x08; case SDL_SCANCODE_8: return 0x09;
    case SDL_SCANCODE_9: return 0x0A; case SDL_SCANCODE_0: return 0x0B;
    case SDL_SCANCODE_MINUS: return 0x0C; case SDL_SCANCODE_EQUALS: return 0x0D;
    case SDL_SCANCODE_BACKSPACE: return 0x0E; case SDL_SCANCODE_TAB: return 0x0F;
    case SDL_SCANCODE_Q: return 0x10; case SDL_SCANCODE_W: return 0x11;
    case SDL_SCANCODE_E: return 0x12; case SDL_SCANCODE_R: return 0x13;
    case SDL_SCANCODE_T: return 0x14; case SDL_SCANCODE_Y: return 0x15;
    case SDL_SCANCODE_U: return 0x16; case SDL_SCANCODE_I: return 0x17;
    case SDL_SCANCODE_O: return 0x18; case SDL_SCANCODE_P: return 0x19;
    case SDL_SCANCODE_RETURN: return 0x1C; case SDL_SCANCODE_LCTRL: return 0x1D;
    case SDL_SCANCODE_A: return 0x1E; case SDL_SCANCODE_S: return 0x1F;
    case SDL_SCANCODE_D: return 0x20; case SDL_SCANCODE_F: return 0x21;
    case SDL_SCANCODE_G: return 0x22; case SDL_SCANCODE_H: return 0x23;
    case SDL_SCANCODE_J: return 0x24; case SDL_SCANCODE_K: return 0x25;
    case SDL_SCANCODE_L: return 0x26; case SDL_SCANCODE_LSHIFT: return 0x2A;
    case SDL_SCANCODE_Z: return 0x2C; case SDL_SCANCODE_X: return 0x2D;
    case SDL_SCANCODE_C: return 0x2E; case SDL_SCANCODE_V: return 0x2F;
    case SDL_SCANCODE_B: return 0x30; case SDL_SCANCODE_N: return 0x31;
    case SDL_SCANCODE_M: return 0x32; case SDL_SCANCODE_RSHIFT: return 0x36;
    case SDL_SCANCODE_LALT: return 0x38; case SDL_SCANCODE_SPACE: return 0x39;
    case SDL_SCANCODE_UP: return 0xC8; case SDL_SCANCODE_LEFT: return 0xCB;
    case SDL_SCANCODE_RIGHT: return 0xCD; case SDL_SCANCODE_DOWN: return 0xD0;
    default: return 0;
    }
}

static int is_ignored_android_device(const char *name) {
    if (!name || !name[0]) return 0;
    /* Ignore built-in phone pseudo-joysticks (Xiaomi uinput-fpc fingerprint, sensors, gpio). */
    const char *bad[] = {
        "uinput-fpc", "uinput-goodix", "fingerprint", "fpc",
        "sensor", "accelerometer", "gyro", "headset", "gpio", "pwrkey", "virtual"
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        const char *needle = bad[i];
        size_t nlen = strlen(needle);
        for (const char *p = name; *p; ++p) {
            size_t k = 0;
            while (k < nlen && p[k]) {
                char a = p[k]; if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
                if (a != needle[k]) break;
                ++k;
            }
            if (k == nlen) return 1;
        }
    }
    return 0;
}

static void open_first_gamepad(void) {
    if (g_pad) return;
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n; ++i) {
        if (SDL_IsGameController(i)) {
            const char *jname = SDL_GameControllerNameForIndex(i);
            if (is_ignored_android_device(jname)) {
                LOG("[platform] Ignoring non-gamepad device: %s", jname ? jname : "?");
                continue;
            }
            SDL_GameController *cand = SDL_GameControllerOpen(i);
            if (cand) {
                if (is_ignored_android_device(SDL_GameControllerName(cand)) ||
                    (!SDL_GameControllerHasButton(cand, SDL_CONTROLLER_BUTTON_A) &&
                     !SDL_GameControllerHasButton(cand, SDL_CONTROLLER_BUTTON_B))) {
                    LOG("[platform] Closing pseudo-gamepad device: %s", SDL_GameControllerName(cand));
                    SDL_GameControllerClose(cand);
                    continue;
                }
                g_pad = cand;
                LOG("[platform] GameController opened: %s", SDL_GameControllerName(g_pad));
                break;
            }
        }
    }
}

static void update_gamepad_state(void) {
    memset(g_dik_pad, 0, sizeof(g_dik_pad));
    if (!g_pad) return;
    /* FF13 PC default keyboard mapping (verified via Keyboard Settings in M3):
     *   WASD / Arrows -> movement & menu navigation
     *   Enter (0x1C)  -> Confirm (A)
     *   Back  (0x0E)  -> Cancel (B)
     *   E     (0x12)  -> Open menu / Activate commands (Y)
     *   X     (0x2D)  -> Area map / Gestalt Mode (X)
     *   Tab   (0x0F)  -> Paradigm Shift / Shrouds (LB)
     *   C     (0x2E)  -> Enemy Intel (RB)
     *   0     (0x0B)  -> Pause menu (Start)
     *   1     (0x02)  -> Navi-map / Skip cutscene in pause (Back)
     */
    const int deadzone = 8000;
    int lx = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTX);
    int ly = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTY);
    int rx = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_RIGHTX);
    int ry = SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_RIGHTY);

    if (ly < -deadzone || SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_UP)) {
        g_dik_pad[0x11] = 0x80u; /* W */
        g_dik_pad[0xC8] = 0x80u; /* Up */
    }
    if (ly > deadzone || SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN)) {
        g_dik_pad[0x1F] = 0x80u; /* S */
        g_dik_pad[0xD0] = 0x80u; /* Down */
    }
    if (lx < -deadzone || SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT)) {
        g_dik_pad[0x1E] = 0x80u; /* A */
        g_dik_pad[0xCB] = 0x80u; /* Left */
    }
    if (lx > deadzone || SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) {
        g_dik_pad[0x20] = 0x80u; /* D */
        g_dik_pad[0xCD] = 0x80u; /* Right */
    }

    ensure_dik_map_init();
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_A))             g_dik_pad[g_custom_dik_map[TOUCH_BIT_A]] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_B))             g_dik_pad[g_custom_dik_map[TOUCH_BIT_B]] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_Y))             g_dik_pad[g_custom_dik_map[TOUCH_BIT_Y]] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_X))             g_dik_pad[g_custom_dik_map[TOUCH_BIT_X]] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_LEFTSHOULDER))  g_dik_pad[g_custom_dik_map[TOUCH_BIT_LB]] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) g_dik_pad[g_custom_dik_map[TOUCH_BIT_RB]] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_START))         g_dik_pad[g_custom_dik_map[TOUCH_BIT_START]] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_BACK))          g_dik_pad[g_custom_dik_map[TOUCH_BIT_SELECT]] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_LEFTSTICK))     g_dik_pad[g_custom_dik_map[TOUCH_BIT_L3]] = 0x80u;
    if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_RIGHTSTICK))    g_dik_pad[g_custom_dik_map[TOUCH_BIT_R3]] = 0x80u;
    if (SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 8000)  g_dik_pad[g_custom_dik_map[TOUCH_BIT_LT]] = 0x80u;
    if (SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 8000) g_dik_pad[g_custom_dik_map[TOUCH_BIT_RT]] = 0x80u;

    /* Right stick -> camera rotation (mouse delta). */
    float sens = g_jni_cam_sens;
    if (rx < -deadzone || rx > deadzone) g_mouse_dx += (int32_t)((float)rx / 4096.0f * sens);
    if (ry < -deadzone || ry > deadzone) g_mouse_dy += (int32_t)((float)ry / 4096.0f * sens);
}

static float current_screen_aspect(void) {
    return (g_win_h > 0u) ? ((float)g_win_w / (float)g_win_h) : (16.0f / 9.0f);
}

static int hit_test_touch_button(float x, float y, float aspect) {
    for (int i = 0; i < TOUCH_BTN_COUNT; ++i) {
        float bx = 0.0f, by = 0.0f;
        touch_button_center(i, aspect, &bx, &by);
        float dx = (x - bx) * aspect;
        float dy = y - by;
        float hr = k_touch_buttons[i].r * 1.35f;
        if (dx * dx + dy * dy <= hr * hr) return i;
    }
    return -1;
}

static int hit_test_touch_stick(float x, float y, float aspect) {
    float cx = 0.0f, cy = 0.0f;
    touch_stick_center(aspect, &cx, &cy);
    float dx = (x - cx) * aspect;
    float dy = y - cy;
    float hr = k_touch_stick_r * 1.55f;
    return (dx * dx + dy * dy <= hr * hr) ? 1 : 0;
}

static void update_touch_state(void) {
    memset(g_dik_touch, 0, sizeof(g_dik_touch));
    float aspect = current_screen_aspect();
    float sx = 0.0f, sy = 0.0f;
    uint32_t mask = 0u;

    for (int i = 0; i < MAX_TOUCHES; ++i) {
        if (!g_touches[i].active) continue;
        float x = g_touches[i].x, y = g_touches[i].y;
        if (g_touches[i].role == TOUCH_ROLE_STICK) {
            float cx = 0.0f, cy = 0.0f;
            touch_stick_center(aspect, &cx, &cy);
            float dx = (x - cx) * aspect / k_touch_stick_r;
            float dy = (y - cy) / k_touch_stick_r;
            float len = sqrtf(dx * dx + dy * dy);
            if (len > 1.0f) { dx /= len; dy /= len; }
            sx = dx;
            sy = dy;
            if (sy < -0.22f) { g_dik_touch[0x11] = 0x80u; g_dik_touch[0xC8] = 0x80u; }
            if (sy >  0.22f) { g_dik_touch[0x1F] = 0x80u; g_dik_touch[0xD0] = 0x80u; }
            if (sx < -0.22f) { g_dik_touch[0x1E] = 0x80u; g_dik_touch[0xCB] = 0x80u; }
            if (sx >  0.22f) { g_dik_touch[0x20] = 0x80u; g_dik_touch[0xCD] = 0x80u; }
        } else if (g_touches[i].role == TOUCH_ROLE_BUTTON) {
            int bi = hit_test_touch_button(x, y, aspect);
            if (bi >= 0) g_touches[i].btn_idx = bi;
            if (g_touches[i].btn_idx >= 0 && g_touches[i].btn_idx < TOUCH_BTN_COUNT) {
                mask |= (1u << g_touches[i].btn_idx);
                g_dik_touch[k_touch_buttons[g_touches[i].btn_idx].dik] = 0x80u;
            }
        }
    }
    g_touch_stick_x = sx;
    g_touch_stick_y = sy;
    g_touch_btn_mask = mask;
}

void rt_platform_get_touch_state(float *stick_x, float *stick_y, uint32_t *btn_mask,
                                 float *aspect_out, int *visible_out) {
    if (stick_x)    *stick_x = g_touch_stick_x;
    if (stick_y)    *stick_y = g_touch_stick_y;
    if (btn_mask)   *btn_mask = g_touch_btn_mask;
    if (aspect_out) *aspect_out = current_screen_aspect();
    if (visible_out) {
#ifdef __ANDROID__
        *visible_out = 1;
#else
        *visible_out = 0;
#endif
    }
}

void rt_platform_init(void) {
    if (g_sdl_win) return;
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        rt_fatal("[platform] SDL_Init failed: %s", SDL_GetError());
    }
    Uint32 flags = SDL_WINDOW_VULKAN | SDL_WINDOW_SHOWN;
    int w = 1280, h = 720;
#ifdef __ANDROID__
    /* Keep SDL_WINDOW_VULKAN on Android: omitting it makes SDL2 auto-inject
     * SDL_WINDOW_OPENGL and attach an EGLSurface to ANativeWindow, which causes
     * vkCreateAndroidSurfaceKHR / vkCreateSwapchainKHR to fail. DXVK still creates
     * VkSurfaceKHR directly through our unified Vulkan loader. */
    flags |= SDL_WINDOW_FULLSCREEN;
    SDL_DisplayMode dm;
    if (SDL_GetDesktopDisplayMode(0, &dm) == 0 && dm.w > 0 && dm.h > 0) {
        w = dm.w;
        h = dm.h;
    }
#endif
    g_sdl_win = SDL_CreateWindow("FINAL FANTASY XIII (ff13-recomp)",
                                 SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                 w, h, flags);
    if (!g_sdl_win) {
        rt_fatal("[platform] SDL_CreateWindow failed: %s", SDL_GetError());
    }
    int cw = w, ch = h;
    SDL_GetWindowSize(g_sdl_win, &cw, &ch);
    g_win_w = (uint32_t)(cw > 0 ? cw : 1280);
    g_win_h = (uint32_t)(ch > 0 ? ch : 720);
    open_first_gamepad();
    LOG("[platform] SDL2 Vulkan window ready (%ux%u, ptr=%p)", g_win_w, g_win_h, (void *)g_sdl_win);
}

void *rt_platform_window(void) {
    return (void *)g_sdl_win;
}

void rt_platform_get_size(uint32_t *w, uint32_t *h) {
    if (w) *w = g_win_w;
    if (h) *h = g_win_h;
}

void rt_platform_pump(void) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        switch (ev.type) {
        case SDL_QUIT:
        case SDL_APP_TERMINATING:
            g_sdl_quit = 1;
            break;
        case SDL_WINDOWEVENT:
            if (ev.window.event == SDL_WINDOWEVENT_RESIZED ||
                ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                if (ev.window.data1 > 0 && ev.window.data2 > 0) {
                    g_win_w = (uint32_t)ev.window.data1;
                    g_win_h = (uint32_t)ev.window.data2;
                }
            }
            break;
        case SDL_KEYDOWN: {
            uint8_t dik = sdl_scancode_to_dik(ev.key.keysym.scancode);
            if (dik) g_dik_kbd[dik] = 0x80u;
            break;
        }
        case SDL_KEYUP: {
            uint8_t dik = sdl_scancode_to_dik(ev.key.keysym.scancode);
            if (dik) g_dik_kbd[dik] = 0u;
            break;
        }
        case SDL_CONTROLLERDEVICEADDED:
            open_first_gamepad();
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            if (g_pad && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pad)) == ev.cdevice.which) {
                SDL_GameControllerClose(g_pad);
                g_pad = NULL;
                open_first_gamepad();
            }
            break;
        case SDL_FINGERDOWN: {
            int slot = -1;
            for (int i = 0; i < MAX_TOUCHES; ++i) {
                if (g_touches[i].active && g_touches[i].id == ev.tfinger.fingerId) { slot = i; break; }
                if (!g_touches[i].active && slot < 0) slot = i;
            }
            if (slot >= 0) {
                float aspect = current_screen_aspect();
                float fx = ev.tfinger.x, fy = ev.tfinger.y;
                int bi = hit_test_touch_button(fx, fy, aspect);
                g_touches[slot].active = 1;
                g_touches[slot].id = ev.tfinger.fingerId;
                g_touches[slot].x = fx;
                g_touches[slot].y = fy;
                g_touches[slot].prev_x = fx;
                g_touches[slot].prev_y = fy;
                if (bi >= 0) {
                    g_touches[slot].role = TOUCH_ROLE_BUTTON;
                    g_touches[slot].btn_idx = bi;
                } else if (hit_test_touch_stick(fx, fy, aspect)) {
                    g_touches[slot].role = TOUCH_ROLE_STICK;
                    g_touches[slot].btn_idx = -1;
                } else {
                    g_touches[slot].role = TOUCH_ROLE_CAMERA;
                    g_touches[slot].btn_idx = -1;
                }
            }
            break;
        }
        case SDL_FINGERMOTION: {
            for (int i = 0; i < MAX_TOUCHES; ++i) {
                if (g_touches[i].active && g_touches[i].id == ev.tfinger.fingerId) {
                    if (g_touches[i].role == TOUCH_ROLE_CAMERA) {
                        g_mouse_dx += (int32_t)((ev.tfinger.x - g_touches[i].prev_x) * 420.0f);
                        g_mouse_dy += (int32_t)((ev.tfinger.y - g_touches[i].prev_y) * 260.0f);
                    }
                    g_touches[i].prev_x = g_touches[i].x;
                    g_touches[i].prev_y = g_touches[i].y;
                    g_touches[i].x = ev.tfinger.x;
                    g_touches[i].y = ev.tfinger.y;
                    break;
                }
            }
            break;
        }
        case SDL_FINGERUP:
            for (int i = 0; i < MAX_TOUCHES; ++i) {
                if (g_touches[i].active && g_touches[i].id == ev.tfinger.fingerId) {
                    g_touches[i].active = 0;
                    break;
                }
            }
            break;
        case SDL_MOUSEMOTION:
            g_mouse_dx += ev.motion.xrel;
            g_mouse_dy += ev.motion.yrel;
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP: {
            uint8_t v = (ev.type == SDL_MOUSEBUTTONDOWN) ? 0x80u : 0u;
            if (ev.button.button == SDL_BUTTON_LEFT)   g_mouse_btn[0] = v;
            if (ev.button.button == SDL_BUTTON_RIGHT)  g_mouse_btn[1] = v;
            if (ev.button.button == SDL_BUTTON_MIDDLE) g_mouse_btn[2] = v;
            break;
        }
        default:
            break;
        }
    }
    update_gamepad_state();
    update_touch_state();
}

void rt_platform_sample_dik(uint8_t out[256]) {
    ensure_dik_map_init();
    for (int i = 0; i < 256; ++i) {
        out[i] |= (uint8_t)(g_dik_kbd[i] | g_dik_pad[i] | g_dik_touch[i]);
    }
    /* Fold native Android TouchOverlayView state directly (0-frame latency). */
    float jsx = g_jni_stick_x;
    float jsy = g_jni_stick_y;
    uint32_t jmask = __atomic_load_n(&g_jni_btn_mask, __ATOMIC_ACQUIRE);
#ifdef __ANDROID__
    jmask |= fmv_skip_buttons();
#endif
    if (jsy < -0.22f) { out[0x11] = 0x80u; out[0xC8] = 0x80u; }
    if (jsy >  0.22f) { out[0x1F] = 0x80u; out[0xD0] = 0x80u; }
    if (jsx < -0.22f) { out[0x1E] = 0x80u; out[0xCB] = 0x80u; }
    if (jsx >  0.22f) { out[0x20] = 0x80u; out[0xCD] = 0x80u; }
    for (int i = 0; i < TOUCH_BTN_COUNT; ++i) {
        if (jmask & (1u << i)) out[g_custom_dik_map[i]] = 0x80u;
    }
}

void rt_platform_sample_mouse(int32_t *dx, int32_t *dy, uint8_t buttons[3]) {
    int32_t jdx = __atomic_exchange_n(&g_jni_cam_dx, 0, __ATOMIC_ACQ_REL);
    int32_t jdy = __atomic_exchange_n(&g_jni_cam_dy, 0, __ATOMIC_ACQ_REL);
    /* Continuous right virtual analog stick contribution */
    float rsx = g_jni_rstick_x;
    float rsy = g_jni_rstick_y;
    float sens = g_jni_cam_sens;
    if (fabsf(rsx) > 0.12f) jdx += (int32_t)(rsx * 12.0f * sens);
    if (fabsf(rsy) > 0.12f) jdy += (int32_t)(rsy * 10.0f * sens);
    if (dx) *dx = g_mouse_dx + jdx;
    if (dy) *dy = g_mouse_dy + jdy;
    g_mouse_dx = 0;
    g_mouse_dy = 0;
    if (buttons) {
        buttons[0] = g_mouse_btn[0];
        buttons[1] = g_mouse_btn[1];
        buttons[2] = g_mouse_btn[2];
    }
}

int rt_platform_vk_down(int vk) {
    uint8_t combined[256];
    memset(combined, 0, sizeof(combined));
    rt_platform_sample_dik(combined);
    switch (vk) {
    case 0x0D: return combined[0x1C] != 0; /* VK_RETURN */
    case 0x08: return combined[0x0E] != 0; /* VK_BACK */
    case 0x09: return combined[0x0F] != 0; /* VK_TAB */
    case 0x1B: return combined[0x01] != 0; /* VK_ESCAPE */
    case 0x20: return combined[0x39] != 0; /* VK_SPACE */
    case 0x25: return combined[0xCB] != 0; /* VK_LEFT */
    case 0x26: return combined[0xC8] != 0; /* VK_UP */
    case 0x27: return combined[0xCD] != 0; /* VK_RIGHT */
    case 0x28: return combined[0xD0] != 0; /* VK_DOWN */
    case '0':  return combined[0x0B] != 0;
    case '1':  return combined[0x02] != 0;
    case 'W':  return combined[0x11] != 0;
    case 'A':  return combined[0x1E] != 0;
    case 'S':  return combined[0x1F] != 0;
    case 'D':  return combined[0x20] != 0;
    case 'E':  return combined[0x12] != 0;
    case 'X':  return combined[0x2D] != 0;
    case 'C':  return combined[0x2E] != 0;
    default:   return 0;
    }
}

int rt_platform_quit_requested(void) {
    return g_sdl_quit;
}
#endif /* FF13_USE_SDL2 */
