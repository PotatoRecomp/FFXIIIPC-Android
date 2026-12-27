/* Isolated Native Cheat Gate implementation for ff13-recomp.
 *
 * Build provenance:
 *   Target binary : CLEAN Steam US/EN ffxiiiimg.exe
 *   SHA-256       : 0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75
 *   Verification  : All 13 wrapped function VAs confirmed in generated/analysis/functions.json
 *                   and generated/lifted/ff13_*.c; .rdata "form_change01" confirmed at 0x010A519C
 *                   (file offset 0x00CA399C).
 *
 * Every hook enters through the single Master Cheat Gate (g_cheat_active.master_enabled).
 * When the Master Gate is OFF, zero guest memory writes occur and every wrapped function
 * immediately delegates to orig(c).
 */
#include "ff13_cheats.h"
#include "rt.h"
#include "frame_skip.h"
#include "rt_mods_gate.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __ANDROID__
#include <android/log.h>
#endif

/* ============================================================================
 * 1. Verified Build-Dependent VAs & Struct Offsets (CLEAN Steam ffxiiiimg.exe)
 * ============================================================================ */

/* Party / Global Game Data singleton pointer VA */
#define FF13_VA_GLOBAL_PARTY_PTR   0x0282B230u /* [0x0282B230] -> PartyData* G */
#define FF13_OFF_G_GIL             0x2578u     /* uint32_t Gil (cap 999,999,999) */
#define FF13_OFF_G_PLAYTIME        0x2580u     /* uint32_t PlayTime (1/300000 s ticks) */
#define FF13_OFF_G_TP              0x2588u     /* uint32_t TP (0..10000, 2000 per segment) */
#define FF13_OFF_G_CHAR_BASE       0x8BE0u     /* Character record array start */
#define FF13_CHAR_STRIDE           0x0F30u     /* Bytes per character record */
#define FF13_CHAR_COUNT            32u         /* Max character records */
#define FF13_OFF_CHAR_FLAGS        0x0C6Cu     /* bit 0 = character present */
#define FF13_OFF_CHAR_CP           0x0C80u     /* uint32_t current CP (cap 999,999) */

#define FF13_CAP_GIL               999999999u
#define FF13_CAP_CP                999999u
#define FF13_CAP_TP                10000u      /* 5/5 TP bars (verified in f_B6A170: 0x2710) */
#define FF13_CAP_BATTLE_CP         99999999LL
#define FF13_CAP_BATTLE_HP         99999u
#define FF13_CAP_BATTLE_STAT_X100  999900u     /* STR/MAG stored x100 -> 9,999 displayed */

/* UpdatePhases (0x00E8B910) callsites in main loop f_E8A090 (verified in ff13_53.c) */
#define FF13_VA_CALLSITE_LOGIC     0x00E8A657u /* UPDATE_BEGIN..UPDATE_END */
#define FF13_VA_CALLSITE_INTERVAL  0x00E8A6B4u /* INTERVAL phases sharing same step */

/* BattleChara & BattleParamSet (0x0046E6B0 / 0x004B8270, verified in ff13_02.c / ff13_03.c) */
#define FF13_VA_BATTLE_RECOMPUTE   0x004B8270u /* thiscall(uint32_t param_idx) */
#define FF13_OFF_CHARA_SIDE_FLAGS  0x0270u     /* bits 12..15 signed = side; bits 4..7 = slot */
#define FF13_OFF_CHARA_HP          0x0290u     /* int32_t current HP */
#define FF13_OFF_CHARA_HP_FLOOR    0x029Cu     /* int32_t minimum HP floor (scripted bosses) */
#define FF13_OFF_CHARA_MAX_HP      0x06C8u     /* int32_t effective max HP */
#define FF13_OFF_PARAM_EFF_TABLE   0x0400u     /* effective params[idx] */
#define FF13_OFF_PARAM_OWNER_CHARA 0x0688u     /* BattleChara* owner */

/* Battle Rewards & Drop Entry (0x00B40E90 / 0x00B34E90, verified in ff13_36.c) */
#define FF13_OFF_REWARD_CP         0x0024u     /* int32_t summed battle CP */
#define FF13_OFF_DROP_CHANCE       0x0010u     /* uint16_t chance in 1/100% (10000 = 100%) */

/* Quick Paradigm Shift (.rdata string, verified in ffxiiiimg.exe @ file off 0x00CA399C) */
#define FF13_VA_PARADIGM_STR       0x010A519Cu /* "form_change01" -> "form_change02" */

/* Better Field Camera (0x00636090 / 0x00629910, verified in ff13_11.c / ff13_10.c) */
#define FF13_VA_FIELD_CAM_PTR      0x027FF554u /* [0x027FF554] -> FieldCamera* */
#define FF13_VA_FIELD_CAM_SETUP    0x00629910u /* thiscall() camera setup from active record */
#define FF13_OFF_CAM_RECORD        0x00BCu     /* FieldCamera -> active fieldcamera.wdb record* */
#define FF13_OFF_CAM_GUARD_PTR     0x0158u     /* FieldCamera live controller pointer */
#define FF13_OFF_CAM_ANGLE_WORD3   0x000Cu     /* float horizontal angle offset (radians) */

/* ============================================================================
 * 2. Gate State, Counters & Dedicated Audit Logger
 * ============================================================================ */

static RtCheatOpts g_cheat_pending;
static RtCheatOpts g_cheat_active;
static uint32_t    g_cheat_pending_seq = 0;
static uint32_t    g_cheat_latched_seq = 0;
static int         g_cheat_gate_fast   = 0; /* atomic mirror of g_cheat_active.master_enabled */
static int         g_cheat_inited      = 0;

static rt_mutex_t  g_cheat_log_lock;
static int         g_cheat_log_lock_ready = 0;
static char        g_cheat_log_path[1024] = {0};
static FILE       *g_cheat_log_fp = NULL;

typedef struct {
    uint64_t hp_god_hits;
    uint64_t hp_ohk_hits;
    uint64_t hp_dmg_hits;
    uint64_t max_stats_hits;
    uint64_t gil_ops;
    uint64_t cp_ops;
    uint64_t tp_ops;
    uint64_t cp_mult_hits;
    uint64_t drop_hits;
    uint64_t speed_frames;
    uint64_t qshift_toggles;
    uint64_t cam_toggles;
} RtCheatStats;

static RtCheatStats g_cheat_stats;

/* Reversible state backups (owned strictly by guest logic thread T1) */
static uint32_t g_real_gil      = 0;
static int      g_real_gil_have = 0;

static uint32_t g_real_tp       = 0;
static int      g_real_tp_have  = 0;

static uint32_t g_real_cp[FF13_CHAR_COUNT];
static uint8_t  g_real_cp_have[FF13_CHAR_COUNT];
static uint32_t g_real_cp_base  = 0;

#define CHEAT_MAX_TRACKED_PC 24
typedef struct {
    uint32_t ps;
    uint32_t ch;
    uint32_t vt;
} CheatTrackedPc;
static CheatTrackedPc g_tracked_pc[CHEAT_MAX_TRACKED_PC];
static int            g_tracked_pc_count = 0;
static int            g_stats_rescaling  = 0;

#define CHEAT_MAX_CAM_RECS 32
typedef struct {
    uint32_t rec;
    float    own;
} CheatCamRec;
static CheatCamRec g_cam_recs[CHEAT_MAX_CAM_RECS];
static int         g_cam_rec_count = 0;
static int         g_cam_refresh   = 0;

static int         g_qshift_applied = 0; /* 0 = retail '1', 1 = quick '2' */

/* Thread-local drop-roll guard (only override 0x00B34E90 while 0x004F9E80 runs) */
static _Thread_local int t_in_drop_roll = 0;

/* ============================================================================
 * 3. Helpers: Pointer Validation, Sanitization & Audit Logging
 * ============================================================================ */

static inline int cheat_valid_ptr(uint32_t va, uint32_t size) {
    if (va < 0x10000u || va >= 0xFF000000u) return 0;
    if ((va & 3u) != 0u) return 0;
    if (va > 0xFFFFFFFFu - size) return 0;
    return rt_mem_is_valid_ptr(va, size);
}

static inline int cheat_valid_ptr_unaligned(uint32_t va, uint32_t size) {
    if (va < 0x10000u || va >= 0xFF000000u) return 0;
    if (va > 0xFFFFFFFFu - size) return 0;
    return rt_mem_is_valid_ptr(va, size);
}

static void cheat_ensure_log_lock(void) {
    if (!g_cheat_log_lock_ready) {
        rt_mutex_init(&g_cheat_log_lock);
        g_cheat_log_lock_ready = 1;
    }
}

static time_t g_cheat_last_flush_sec = 0;

static void cheat_log_v(int is_trace, const char *fmt, va_list ap) {
    char msg[512];
    vsnprintf(msg, sizeof(msg), fmt, ap);

    uint64_t frame = rt_d3d9_get_present_count();
    if (is_trace) {
        rt_log("[cheat] [f=%llu] trace: %s", (unsigned long long)frame, msg);
    } else {
        rt_log("[cheat] [f=%llu] %s", (unsigned long long)frame, msg);
    }

    cheat_ensure_log_lock();
    rt_mutex_lock(&g_cheat_log_lock);
    if (!g_cheat_log_fp && g_cheat_log_path[0]) {
        g_cheat_log_fp = fopen(g_cheat_log_path, "a");
    }
    if (g_cheat_log_fp) {
        time_t now = time(NULL);
        struct tm tmbuf;
#ifdef _WIN32
        localtime_s(&tmbuf, &now);
#else
        localtime_r(&now, &tmbuf);
#endif
        fprintf(g_cheat_log_fp, "%02d:%02d:%02d [f=%llu] %s%s\n",
                tmbuf.tm_hour, tmbuf.tm_min, tmbuf.tm_sec,
                (unsigned long long)frame, is_trace ? "trace: " : "", msg);
        /* Control/gate/stats events flush immediately; high-frequency trace lines batch
         * at most 1 flush/sec so verbose tracing never stalls T1 on SD-card I/O. */
        if (!is_trace || now != g_cheat_last_flush_sec) {
            fflush(g_cheat_log_fp);
            g_cheat_last_flush_sec = now;
        }
    }
    rt_mutex_unlock(&g_cheat_log_lock);
}

static void cheat_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    cheat_log_v(0, fmt, ap);
    va_end(ap);
}

static void cheat_trace(const char *fmt, ...) {
    if (!g_cheat_active.trace_log) return;
    va_list ap;
    va_start(ap, fmt);
    cheat_log_v(1, fmt, ap);
    va_end(ap);
}

static RtCheatOpts cheat_default_opts(void) {
    RtCheatOpts o;
    memset(&o, 0, sizeof(o));
    o.damage_mult    = 1;
    o.cp_mult        = 1;
    o.game_speed_pct = 100;
    return o;
}

static RtCheatOpts cheat_sanitize_opts(const RtCheatOpts *in) {
    RtCheatOpts o = in ? *in : cheat_default_opts();
    o.master_enabled = o.master_enabled ? 1 : 0;
    o.trace_log      = o.trace_log ? 1 : 0;
    o.god_mode       = o.god_mode ? 1 : 0;
    o.one_hit_kill   = o.one_hit_kill ? 1 : 0;
    if (o.damage_mult != 1 && o.damage_mult != 2 && o.damage_mult != 5 && o.damage_mult != 10) {
        o.damage_mult = (o.damage_mult >= 10) ? 10 : (o.damage_mult >= 5) ? 5 : (o.damage_mult >= 2) ? 2 : 1;
    }
    o.max_stats      = o.max_stats ? 1 : 0;
    o.max_gil        = o.max_gil ? 1 : 0;
    o.max_cp         = o.max_cp ? 1 : 0;
    if (o.cp_mult != 1 && o.cp_mult != 2 && o.cp_mult != 4 && o.cp_mult != 8) {
        o.cp_mult = (o.cp_mult >= 8) ? 8 : (o.cp_mult >= 4) ? 4 : (o.cp_mult >= 2) ? 2 : 1;
    }
    if (o.item_drops < 0 || o.item_drops > 2) o.item_drops = 0;
    o.inf_tp         = o.inf_tp ? 1 : 0;
    if (o.game_speed_pct < 100) o.game_speed_pct = 100;
    if (o.game_speed_pct > 400) o.game_speed_pct = 400;
    /* Snap to 25% steps (1.00x .. 4.00x) */
    o.game_speed_pct = ((o.game_speed_pct + 12) / 25) * 25;
    o.quick_shift    = o.quick_shift ? 1 : 0;
    o.better_camera  = o.better_camera ? 1 : 0;
    o.seven_accessories = o.seven_accessories ? 1 : 0;
    return o;
}

static void cheat_format_opts(const RtCheatOpts *o, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    if (!o->master_enabled) {
        snprintf(out, out_sz, "OFF");
        return;
    }
    char items[256];
    items[0] = '\0';
    size_t pos = 0;
#define APPEND_TAG(fmt, ...) do { \
    int n_ = snprintf(items + pos, sizeof(items) - pos, "%s" fmt, pos ? "," : "", ##__VA_ARGS__); \
    if (n_ > 0 && pos + (size_t)n_ < sizeof(items)) pos += (size_t)n_; \
} while (0)
    if (o->god_mode)              APPEND_TAG("God");
    if (o->one_hit_kill)          APPEND_TAG("OHK");
    else if (o->damage_mult > 1)  APPEND_TAG("Dmg=%dx", o->damage_mult);
    if (o->max_stats)             APPEND_TAG("MaxStats");
    if (o->max_gil)               APPEND_TAG("MaxGil");
    if (o->max_cp)                APPEND_TAG("MaxCP");
    if (o->cp_mult > 1)           APPEND_TAG("CPx%d", o->cp_mult);
    if (o->item_drops == 1)       APPEND_TAG("Drop=Common100");
    else if (o->item_drops == 2)  APPEND_TAG("Drop=Rare100");
    if (o->inf_tp)                APPEND_TAG("InfTP");
    if (o->game_speed_pct > 100)  APPEND_TAG("Spd=%d.%02dx", o->game_speed_pct / 100, o->game_speed_pct % 100);
    if (o->quick_shift)           APPEND_TAG("QuickShift");
    if (o->better_camera)         APPEND_TAG("BetterCam");
    if (o->seven_accessories)     APPEND_TAG("Acc7");
    if (o->trace_log)             APPEND_TAG("Trace");
#undef APPEND_TAG
    if (pos == 0) {
        snprintf(out, out_sz, "ON(none)");
    } else {
        snprintf(out, out_sz, "ON(%s)", items);
    }
}

/* Safe guest helper: invoke guest function while preserving caller-saved GPRs and XMM0..7. */
static void cheat_invoke_guest_thiscall(CPU *c, uint32_t fn, uint32_t this_ptr, int nargs, const uint32_t *args) {
    uint32_t saved_eax = c->r[0];
    uint32_t saved_ecx = c->r[1];
    uint32_t saved_edx = c->r[2];
    Xmm saved_xmm[8];
    memcpy(saved_xmm, c->xmm, sizeof(saved_xmm));

    c->r[1] = this_ptr;
    (void)rt_invoke(c, fn, nargs, args);

    memcpy(c->xmm, saved_xmm, sizeof(saved_xmm));
    c->r[0] = saved_eax;
    c->r[1] = saved_ecx;
    c->r[2] = saved_edx;
}

/* ============================================================================
 * 4. Side & Party Helpers
 * ============================================================================ */

static inline int cheat_chara_side(uint32_t ch) {
    return (int32_t)(M32(ch + FF13_OFF_CHARA_SIDE_FLAGS) << 16) >> 28;
}

static inline int cheat_chara_slot(uint32_t ch) {
    return (int32_t)(M32(ch + FF13_OFF_CHARA_SIDE_FLAGS) << 24) >> 28;
}

static inline int cheat_is_party(uint32_t ch) {
    int s = cheat_chara_side(ch);
    return s == 0 || s == 3;
}

static inline int cheat_is_enemy(uint32_t ch) {
    int s = cheat_chara_side(ch);
    return s >= 0 && s < 32 && (((1u << (uint32_t)s) & 0xA2u) != 0u);
}

static inline uint32_t cheat_get_global_party(void) {
    if (!cheat_valid_ptr(FF13_VA_GLOBAL_PARTY_PTR, 4u)) return 0;
    uint32_t g = M32(FF13_VA_GLOBAL_PARTY_PTR);
    if (!cheat_valid_ptr(g, FF13_OFF_G_CHAR_BASE + FF13_CHAR_COUNT * FF13_CHAR_STRIDE)) return 0;
    return g;
}

static inline uint32_t cheat_char_rec(uint32_t g, uint32_t n) {
    if (!g || n >= FF13_CHAR_COUNT) return 0;
    uint32_t r = g + FF13_OFF_G_CHAR_BASE + n * FF13_CHAR_STRIDE;
    return (M32(r + FF13_OFF_CHAR_FLAGS) & 1u) ? r : 0;
}

static inline int cheat_char_rec_index(uint32_t g, uint32_t r) {
    if (!g || r < g + FF13_OFF_G_CHAR_BASE) return -1;
    uint32_t off = r - (g + FF13_OFF_G_CHAR_BASE);
    if ((off % FF13_CHAR_STRIDE) != 0u) return -1;
    uint32_t idx = off / FF13_CHAR_STRIDE;
    return idx < FF13_CHAR_COUNT ? (int)idx : -1;
}

/* ============================================================================
 * 5. Stateful Reversible Helpers (Run strictly on T1)
 * ============================================================================ */

/* ---- Max Battle Stats (0x004B8270) ---- */
static void cheat_pc_track(uint32_t ps, uint32_t ch) {
    uint32_t vt = M32(ch);
    for (int i = 0; i < g_tracked_pc_count; ++i) {
        if (g_tracked_pc[i].ps == ps) {
            g_tracked_pc[i].ch = ch;
            g_tracked_pc[i].vt = vt;
            return;
        }
    }
    if (g_tracked_pc_count == CHEAT_MAX_TRACKED_PC) {
        memmove(&g_tracked_pc[0], &g_tracked_pc[1],
                sizeof(g_tracked_pc[0]) * (CHEAT_MAX_TRACKED_PC - 1));
        g_tracked_pc_count--;
    }
    g_tracked_pc[g_tracked_pc_count].ps = ps;
    g_tracked_pc[g_tracked_pc_count].ch = ch;
    g_tracked_pc[g_tracked_pc_count].vt = vt;
    g_tracked_pc_count++;
}

static int cheat_pc_is_live(int i) {
    uint32_t ps = g_tracked_pc[i].ps;
    uint32_t ch = g_tracked_pc[i].ch;
    if (!cheat_valid_ptr(ps, FF13_OFF_PARAM_OWNER_CHARA + 4u)) return 0;
    if (!cheat_valid_ptr(ch, FF13_OFF_CHARA_MAX_HP + 4u)) return 0;
    return M32(ps + FF13_OFF_PARAM_OWNER_CHARA) == ch &&
           M32(ch) == g_tracked_pc[i].vt &&
           cheat_is_party(ch);
}

static void cheat_recompute_party_stats(CPU *c) {
    static const uint32_t k_idx[3] = {1u, 5u, 6u};
    int recomputed = 0;
    g_stats_rescaling = 1;
    for (int i = 0; i < g_tracked_pc_count; ++i) {
        if (!cheat_pc_is_live(i)) continue;
        for (int j = 0; j < 3; ++j) {
            cheat_invoke_guest_thiscall(c, FF13_VA_BATTLE_RECOMPUTE, g_tracked_pc[i].ps, 1, &k_idx[j]);
        }
        recomputed++;
    }
    g_stats_rescaling = 0;
    if (recomputed > 0) {
        cheat_trace("max_stats recomputed %d live party member(s) (active=%d)",
                    recomputed, g_cheat_active.master_enabled && g_cheat_active.max_stats);
    }
}

/* ---- Reversible Max Gil ([G + 0x2578]) ---- */
static void cheat_gil_apply_toggle(int on) {
    uint32_t g = cheat_get_global_party();
    if (on) {
        g_real_gil_have = 0;
        if (g) {
            g_real_gil = M32(g + FF13_OFF_G_GIL);
            g_real_gil_have = 1;
            M32(g + FF13_OFF_G_GIL) = FF13_CAP_GIL;
            g_cheat_stats.gil_ops++;
            cheat_trace("max_gil ON (saved real=%u -> %u)", g_real_gil, FF13_CAP_GIL);
        }
    } else {
        if (g && g_real_gil_have) {
            M32(g + FF13_OFF_G_GIL) = g_real_gil;
            g_cheat_stats.gil_ops++;
            cheat_trace("max_gil OFF (restored real=%u)", g_real_gil);
        }
        g_real_gil_have = 0;
    }
}

static void cheat_gil_hold(void) {
    uint32_t g = cheat_get_global_party();
    if (!g) return;
    uint32_t cur = M32(g + FF13_OFF_G_GIL);
    if (!g_real_gil_have) {
        g_real_gil = cur;
        g_real_gil_have = 1;
    } else if (cur != FF13_CAP_GIL) {
        /* External update (e.g. save load): treat as new real Gil. */
        g_real_gil = cur;
    }
    if (cur != FF13_CAP_GIL) {
        M32(g + FF13_OFF_G_GIL) = FF13_CAP_GIL;
        g_cheat_stats.gil_ops++;
    }
}

/* ---- Reversible Max CP ([G + 0x8BE0 + n*0xF30 + 0xC80]) ---- */
static void cheat_cp_hold(void) {
    uint32_t g = cheat_get_global_party();
    if (!g) return;
    if (g != g_real_cp_base) {
        memset(g_real_cp_have, 0, sizeof(g_real_cp_have));
        g_real_cp_base = g;
    }
    for (uint32_t n = 0; n < FF13_CHAR_COUNT; ++n) {
        uint32_t r = cheat_char_rec(g, n);
        if (!r) {
            g_real_cp_have[n] = 0;
            continue;
        }
        uint32_t cur = M32(r + FF13_OFF_CHAR_CP);
        if (!g_real_cp_have[n] || cur != FF13_CAP_CP) {
            g_real_cp[n] = cur;
            g_real_cp_have[n] = 1;
        }
        if (cur != FF13_CAP_CP) {
            M32(r + FF13_OFF_CHAR_CP) = FF13_CAP_CP;
            g_cheat_stats.cp_ops++;
        }
    }
}

static void cheat_cp_relock(void) {
    uint32_t g = cheat_get_global_party();
    if (!g) return;
    if (g != g_real_cp_base) {
        cheat_cp_hold();
        return;
    }
    for (uint32_t n = 0; n < FF13_CHAR_COUNT; ++n) {
        uint32_t r = cheat_char_rec(g, n);
        if (r && g_real_cp_have[n]) {
            M32(r + FF13_OFF_CHAR_CP) = FF13_CAP_CP;
        }
    }
}

static void cheat_cp_apply_toggle(int on) {
    uint32_t g = cheat_get_global_party();
    if (on) {
        memset(g_real_cp_have, 0, sizeof(g_real_cp_have));
        g_real_cp_base = g;
        cheat_cp_hold();
        cheat_trace("max_cp ON (locked live records to %u)", FF13_CAP_CP);
    } else {
        int restored = 0;
        if (g && g == g_real_cp_base) {
            for (uint32_t n = 0; n < FF13_CHAR_COUNT; ++n) {
                uint32_t r = cheat_char_rec(g, n);
                if (r && g_real_cp_have[n]) {
                    M32(r + FF13_OFF_CHAR_CP) = g_real_cp[n];
                    restored++;
                }
            }
        }
        memset(g_real_cp_have, 0, sizeof(g_real_cp_have));
        if (restored > 0) {
            g_cheat_stats.cp_ops++;
            cheat_trace("max_cp OFF (restored %d character records)", restored);
        }
    }
}

/* ---- Reversible Infinite TP ([G + 0x2588]) ---- */
static void cheat_tp_apply_toggle(int on) {
    uint32_t g = cheat_get_global_party();
    if (on) {
        g_real_tp_have = 0;
        if (g) {
            g_real_tp = M32(g + FF13_OFF_G_TP);
            g_real_tp_have = 1;
            M32(g + FF13_OFF_G_TP) = FF13_CAP_TP;
            g_cheat_stats.tp_ops++;
            cheat_trace("inf_tp ON (saved real=%u -> %u)", g_real_tp, FF13_CAP_TP);
        }
    } else {
        if (g && g_real_tp_have) {
            M32(g + FF13_OFF_G_TP) = g_real_tp;
            g_cheat_stats.tp_ops++;
            cheat_trace("inf_tp OFF (restored real=%u)", g_real_tp);
        }
        g_real_tp_have = 0;
    }
}

static void cheat_tp_hold(void) {
    uint32_t g = cheat_get_global_party();
    if (!g) return;
    uint32_t cur = M32(g + FF13_OFF_G_TP);
    if (!g_real_tp_have) {
        g_real_tp = cur;
        g_real_tp_have = 1;
    } else if (cur != FF13_CAP_TP) {
        /* If TP was spent in battle (cur < FF13_CAP_TP), keep real TP intact and refill;
         * if a save was loaded, rt_wrap_B6E600 cleared g_real_tp_have already. */
    }
    if (cur != FF13_CAP_TP) {
        M32(g + FF13_OFF_G_TP) = FF13_CAP_TP;
        g_cheat_stats.tp_ops++;
    }
}

/* ---- Reversible Quick Paradigm Shift (0x010A519C "form_change01" <-> "form_change02") ---- */
static void cheat_qshift_apply(int want_on) {
    if (want_on == g_qshift_applied) return;
    if (!cheat_valid_ptr_unaligned(FF13_VA_PARADIGM_STR, 16u)) return;
    if (memcmp(MEM + FF13_VA_PARADIGM_STR, "form_change0", 12) != 0) {
        cheat_log("warn: Quick Paradigm Shift skipped (unexpected bytes at 0x%08X)", FF13_VA_PARADIGM_STR);
        return;
    }
    uint8_t want_ch = want_on ? (uint8_t)'2' : (uint8_t)'1';
    if (M8(FF13_VA_PARADIGM_STR + 12u) != want_ch) {
        M8(FF13_VA_PARADIGM_STR + 12u) = want_ch;
        g_cheat_stats.qshift_toggles++;
        cheat_trace("quick_shift -> form_change0%c", (char)want_ch);
    }
    g_qshift_applied = want_on;
}

/* ---- Reversible Better Camera (0x00636090 / 0x00629910) ---- */
static void cheat_cam_set_rec(int i, int on) {
    uint32_t rec = g_cam_recs[i].rec;
    if (!cheat_valid_ptr(rec, FF13_OFF_CAM_ANGLE_WORD3 + 4u)) {
        g_cam_recs[i] = g_cam_recs[--g_cam_rec_count];
        return;
    }
    float cur = 0.0f;
    float want = on ? 0.0f : g_cam_recs[i].own;
    memcpy(&cur, MEM + rec + FF13_OFF_CAM_ANGLE_WORD3, 4);
    if (cur == want) return;
    if (cur != 0.0f && cur != g_cam_recs[i].own) {
        /* Record memory was reused/replaced: stop tracking it safely. */
        g_cam_recs[i] = g_cam_recs[--g_cam_rec_count];
        return;
    }
    memcpy(MEM + rec + FF13_OFF_CAM_ANGLE_WORD3, &want, 4);
}

static void cheat_cam_apply_all(int on) {
    for (int i = g_cam_rec_count - 1; i >= 0; --i) {
        cheat_cam_set_rec(i, on);
    }
    g_cam_refresh = 1;
    g_cheat_stats.cam_toggles++;
}

static void cheat_cam_do_refresh(CPU *c, int on) {
    if (!g_cam_refresh || !c) return;
    g_cam_refresh = 0;
    if (!cheat_valid_ptr(FF13_VA_FIELD_CAM_PTR, 4u)) return;
    uint32_t cam = M32(FF13_VA_FIELD_CAM_PTR);
    if (!cheat_valid_ptr(cam, FF13_OFF_CAM_GUARD_PTR + 4u)) return;
    uint32_t guard = M32(cam + FF13_OFF_CAM_GUARD_PTR);
    uint32_t rec   = M32(cam + FF13_OFF_CAM_RECORD);
    if (!cheat_valid_ptr(guard, 4u) || !cheat_valid_ptr(rec, FF13_OFF_CAM_ANGLE_WORD3 + 4u)) return;
    int found = 0;
    for (int i = 0; i < g_cam_rec_count; ++i) {
        if (g_cam_recs[i].rec == rec) { found = 1; break; }
    }
    if (!found) return;
    cheat_invoke_guest_thiscall(c, FF13_VA_FIELD_CAM_SETUP, cam, 0, NULL);
    cheat_trace("better_camera refreshed cam=0x%08X rec=0x%08X (%s)",
                cam, rec, on ? "centered" : "default");
}

/* ============================================================================
 * 6. Atomic Frame-Boundary Gate Latch (Called on T1 @ 0x00E8A657)
 * ============================================================================ */

static void cheat_latch_on_logic_thread(CPU *c) {
    uint32_t seq = __atomic_load_n(&g_cheat_pending_seq, __ATOMIC_ACQUIRE);
    if (seq == g_cheat_latched_seq) return;

    RtCheatOpts prev = g_cheat_active;
    RtCheatOpts next = g_cheat_pending;
    g_cheat_latched_seq = seq;

    int prev_gate      = prev.master_enabled;
    int next_gate      = next.master_enabled;
    int prev_max_stats = prev_gate && prev.max_stats;
    int next_max_stats = next_gate && next.max_stats;
    int prev_max_gil   = prev_gate && prev.max_gil;
    int next_max_gil   = next_gate && next.max_gil;
    int prev_max_cp    = prev_gate && prev.max_cp;
    int next_max_cp    = next_gate && next.max_cp;
    int prev_inf_tp    = prev_gate && prev.inf_tp;
    int next_inf_tp    = next_gate && next.inf_tp;
    int prev_qshift    = prev_gate && prev.quick_shift;
    int next_qshift    = next_gate && next.quick_shift;
    int prev_bcam      = prev_gate && prev.better_camera;
    int next_bcam      = next_gate && next.better_camera;

    g_cheat_active = next;
    __atomic_store_n(&g_cheat_gate_fast, next_gate, __ATOMIC_RELEASE);

    char sum[256];
    cheat_format_opts(&g_cheat_active, sum, sizeof(sum));
    cheat_log("latch: gate=%s", sum);

    if (prev_max_gil != next_max_gil) cheat_gil_apply_toggle(next_max_gil);
    if (prev_max_cp  != next_max_cp)  cheat_cp_apply_toggle(next_max_cp);
    if (prev_inf_tp  != next_inf_tp)  cheat_tp_apply_toggle(next_inf_tp);
    if (prev_qshift  != next_qshift)  cheat_qshift_apply(next_qshift);
    if (prev_bcam    != next_bcam)    cheat_cam_apply_all(next_bcam);
    if (prev_max_stats != next_max_stats && c) cheat_recompute_party_stats(c);

    if (prev_gate && !next_gate) {
        rt_cheat_dump_stats("gate_disabled");
    }
}

/* ============================================================================
 * 7. Public Control API
 * ============================================================================ */

static int cheat_env_int(const char *name, int defval) {
    const char *v = getenv(name);
    if (!v || !v[0]) return defval;
    return atoi(v);
}

void rt_cheat_set_log_path(const char *path) {
    cheat_ensure_log_lock();
    rt_mutex_lock(&g_cheat_log_lock);
    if (g_cheat_log_fp) {
        fclose(g_cheat_log_fp);
        g_cheat_log_fp = NULL;
    }
    if (path && path[0]) {
        snprintf(g_cheat_log_path, sizeof(g_cheat_log_path), "%s", path);
    } else {
        g_cheat_log_path[0] = '\0';
    }
    rt_mutex_unlock(&g_cheat_log_lock);

    if (path && path[0] && g_cheat_inited) {
        char sum[256];
        cheat_format_opts(&g_cheat_pending, sum, sizeof(sum));
        cheat_log("session: gate=%s (build=Steam-US-0E48F3F3)", sum);
    }
}

void rt_cheat_init_from_env(void) {
    if (g_cheat_inited) return;
    g_cheat_inited = 1;
    cheat_ensure_log_lock();

    const char *lp = getenv("FF13_CHEAT_LOG_PATH");
    if (lp && lp[0]) rt_cheat_set_log_path(lp);

    RtCheatOpts o = cheat_default_opts();
    o.master_enabled = cheat_env_int("FF13_CHEAT_MASTER", 0);
    o.trace_log      = cheat_env_int("FF13_CHEAT_TRACE", 0);
    o.god_mode       = cheat_env_int("FF13_CHEAT_GOD", 0);
    o.one_hit_kill   = cheat_env_int("FF13_CHEAT_OHK", 0);
    o.damage_mult    = cheat_env_int("FF13_CHEAT_DMG_MULT", 1);
    o.max_stats      = cheat_env_int("FF13_CHEAT_MAX_STATS", 0);
    o.max_gil        = cheat_env_int("FF13_CHEAT_MAX_GIL", 0);
    o.max_cp         = cheat_env_int("FF13_CHEAT_MAX_CP", 0);
    o.cp_mult        = cheat_env_int("FF13_CHEAT_CP_MULT", 1);
    o.item_drops     = cheat_env_int("FF13_CHEAT_DROPS", 0);
    o.inf_tp         = cheat_env_int("FF13_CHEAT_INF_TP", 0);
    o.game_speed_pct = cheat_env_int("FF13_CHEAT_SPEED", 100);
    o.quick_shift    = cheat_env_int("FF13_CHEAT_QUICK_SHIFT", 0);
    o.better_camera  = cheat_env_int("FF13_CHEAT_BETTER_CAM", 0);
    o.seven_accessories = cheat_env_int("FF13_CHEAT_ACCESSORIES", 0);

    RtCheatOpts clean = cheat_sanitize_opts(&o);
    g_cheat_pending = clean;
    g_cheat_active  = cheat_default_opts(); /* stays OFF until first T1 latch */
    __atomic_store_n(&g_cheat_gate_fast, 0, __ATOMIC_RELEASE);

    /* Bump pending seq when Master Gate starts ON so first T1 logic frame latches & logs it. */
    if (clean.master_enabled) {
        __atomic_add_fetch(&g_cheat_pending_seq, 1u, __ATOMIC_RELEASE);
    }

    char sum[256];
    cheat_format_opts(&clean, sum, sizeof(sum));
    cheat_log("init: gate=%s (build=Steam-US-0E48F3F3)", sum);
}

void rt_cheat_set_opts(const RtCheatOpts *opts) {
    if (!g_cheat_inited) rt_cheat_init_from_env();
    RtCheatOpts clean = cheat_sanitize_opts(opts);
    if (memcmp(&clean, &g_cheat_pending, sizeof(clean)) == 0) return;

    g_cheat_pending = clean;
    __atomic_add_fetch(&g_cheat_pending_seq, 1u, __ATOMIC_RELEASE);

    char sum[256];
    cheat_format_opts(&clean, sum, sizeof(sum));
    cheat_log("queued: gate=%s", sum);
}

void rt_cheat_get_opts(RtCheatOpts *out) {
    if (!out) return;
    *out = g_cheat_active;
}

int rt_cheat_is_gate_active(void) {
    return __atomic_load_n(&g_cheat_gate_fast, __ATOMIC_RELAXED);
}

int rt_cheat_seven_accessories(void) {
    return g_cheat_active.master_enabled && g_cheat_active.seven_accessories;
}

void rt_cheat_format_summary(char *out, size_t out_sz) {
    cheat_format_opts(&g_cheat_active, out, out_sz);
}

void rt_cheat_dump_stats(const char *reason) {
    char sum[256];
    cheat_format_opts(&g_cheat_active, sum, sizeof(sum));
    cheat_log("stats(%s): gate=%s hits[god=%llu ohk=%llu dmg=%llu stats=%llu gil=%llu cp=%llu tp=%llu cpx=%llu drop=%llu spd=%llu qshift=%llu cam=%llu]",
              reason ? reason : "manual", sum,
              (unsigned long long)g_cheat_stats.hp_god_hits,
              (unsigned long long)g_cheat_stats.hp_ohk_hits,
              (unsigned long long)g_cheat_stats.hp_dmg_hits,
              (unsigned long long)g_cheat_stats.max_stats_hits,
              (unsigned long long)g_cheat_stats.gil_ops,
              (unsigned long long)g_cheat_stats.cp_ops,
              (unsigned long long)g_cheat_stats.tp_ops,
              (unsigned long long)g_cheat_stats.cp_mult_hits,
              (unsigned long long)g_cheat_stats.drop_hits,
              (unsigned long long)g_cheat_stats.speed_frames,
              (unsigned long long)g_cheat_stats.qshift_toggles,
              (unsigned long long)g_cheat_stats.cam_toggles);
}

/* ============================================================================
 * 8. Wrapped Guest Functions (13 Verified wrap_overrides)
 * ============================================================================ */

/* 0x00E8B910 (cdecl(first, last, &step)):
 * Runs engine update phases. Main logic thread (T1) calls this at 0x00E8A657
 * (UPDATE_BEGIN..UPDATE_END) and 0x00E8A6B4 (INTERVAL phases). */
void rt_wrap_E8B910(CPU *c, void (*orig)(CPU *)) {
    static int32_t s_real_step   = 0;
    static int32_t s_scaled_step = 0;
    static int64_t s_speed_carry = 0;

    uint32_t ra  = M32(c->r[4]);
    uint32_t stp = M32(c->r[4] + 12u);

    if (rt_frame_skip_phases(ra, stp)) { /* cdecl: the caller takes its arguments back */
        c->r[4] += 4u;
        return;
    }

    if (ra == FF13_VA_CALLSITE_LOGIC) {
        cheat_latch_on_logic_thread(c);
        if (__atomic_load_n(&g_rt_mods_frame_work, __ATOMIC_RELAXED)) rt_mods_logic_frame();

        if (g_cam_refresh) {
            cheat_cam_do_refresh(c, g_cheat_active.master_enabled && g_cheat_active.better_camera);
        }

        if (!g_cheat_active.master_enabled) {
            s_real_step = s_scaled_step = 0;
            s_speed_carry = 0;
            orig(c);
            return;
        }

        if (g_cheat_active.max_gil) cheat_gil_hold();
        if (g_cheat_active.max_cp)  cheat_cp_hold();
        if (g_cheat_active.inf_tp)  cheat_tp_hold();

        if (cheat_valid_ptr(stp, 4u)) {
            int pct = g_cheat_active.game_speed_pct;
            if (rt_bink2_is_playing()) pct = 100; /* Auto-bypass speed hack during Bink2 FMV */
            s_real_step = (int32_t)M32(stp);
            if (pct > 100 && s_real_step > 0) {
                int64_t t = (int64_t)s_real_step * (int64_t)pct + s_speed_carry;
                s_scaled_step = (int32_t)(t / 100);
                s_speed_carry = t - (int64_t)s_scaled_step * 100;
                M32(stp) = (uint32_t)s_scaled_step;
                g_cheat_stats.speed_frames++;
                if (g_cheat_active.trace_log && (g_cheat_stats.speed_frames % 600u) == 1u) {
                    cheat_trace("game_speed %d.%02dx step=%d->%d",
                                pct / 100, pct % 100, s_real_step, s_scaled_step);
                }
            } else {
                s_scaled_step = s_real_step;
                s_speed_carry = 0;
            }
        }
    }

    if (!g_cheat_active.master_enabled ||
        s_scaled_step == s_real_step ||
        (ra != FF13_VA_CALLSITE_LOGIC && ra != FF13_VA_CALLSITE_INTERVAL) ||
        !cheat_valid_ptr(stp, 4u) ||
        (int32_t)M32(stp) != s_scaled_step) {
        orig(c);
        return;
    }

    /* Preserve real Play Time ([G + 0x2580]) when Game Speed scales step. */
    uint32_t g = cheat_get_global_party();
    if (!g) {
        orig(c);
        return;
    }
    uint32_t pt_before = M32(g + FF13_OFF_G_PLAYTIME);
    orig(c);
    if (cheat_get_global_party() == g &&
        (uint32_t)(M32(g + FF13_OFF_G_PLAYTIME) - pt_before) == (uint32_t)s_scaled_step) {
        M32(g + FF13_OFF_G_PLAYTIME) = pt_before + (uint32_t)s_real_step;
    }
}

/* 0x0046E6B0 (thiscall(int32_t delta), ret 4):
 * BattleChara::AddHP — applies HP change clamped to [floor(+0x29C), maxHP(+0x6C8)]. */
void rt_wrap_46E6B0(CPU *c, void (*orig)(CPU *)) {
    if (!__atomic_load_n(&g_cheat_gate_fast, __ATOMIC_RELAXED)) {
        orig(c);
        return;
    }
    if (!g_cheat_active.god_mode && !g_cheat_active.one_hit_kill && g_cheat_active.damage_mult <= 1) {
        orig(c);
        return;
    }
    uint32_t ch = c->r[1];
    int32_t delta = (int32_t)M32(c->r[4] + 4u);
    if (delta < 0 && cheat_valid_ptr(ch, FF13_OFF_CHARA_MAX_HP + 4u)) {
        if (cheat_is_party(ch)) {
            if (g_cheat_active.god_mode) {
                M32(c->r[4] + 4u) = 0u;
                g_cheat_stats.hp_god_hits++;
                cheat_trace("god_mode blocked dmg=%d on party ch=0x%08X slot=%d (hp=%d/%d)",
                            delta, ch, cheat_chara_slot(ch),
                            (int32_t)M32(ch + FF13_OFF_CHARA_HP),
                            (int32_t)M32(ch + FF13_OFF_CHARA_MAX_HP));
            }
        } else if (cheat_is_enemy(ch)) {
            if (g_cheat_active.one_hit_kill) {
                M32(c->r[4] + 4u) = 0xC0000001u; /* -0x3FFFFFFF (preserves scripted boss floor +0x29C) */
                g_cheat_stats.hp_ohk_hits++;
                cheat_trace("ohk enemy ch=0x%08X side=%d orig_dmg=%d (hp=%d floor=%d)",
                            ch, cheat_chara_side(ch), delta,
                            (int32_t)M32(ch + FF13_OFF_CHARA_HP),
                            (int32_t)M32(ch + FF13_OFF_CHARA_HP_FLOOR));
            } else if (g_cheat_active.damage_mult > 1) {
                int64_t scaled = (int64_t)delta * (int64_t)g_cheat_active.damage_mult;
                if (scaled < -0x3FFFFFFFLL) scaled = -0x3FFFFFFFLL;
                M32(c->r[4] + 4u) = (uint32_t)(int32_t)scaled;
                g_cheat_stats.hp_dmg_hits++;
                cheat_trace("dmg_mult x%d enemy ch=0x%08X dmg=%d->%d",
                            g_cheat_active.damage_mult, ch, delta, (int32_t)scaled);
            }
        }
    }
    orig(c);
}

/* 0x004B8270 (thiscall(uint32_t idx), ret 4):
 * BattleParamSet::Recompute — recomputes effective parameter idx into [ps + 0x400 + idx*4].
 * Passively tracks party parameter sets (zero guest memory writes when gate is OFF) so
 * toggling Max Stats ON mid-battle immediately upgrades active party members. */
void rt_wrap_4B8270(CPU *c, void (*orig)(CPU *)) {
    uint32_t ps  = c->r[1];
    uint32_t idx = M32(c->r[4] + 4u);
    if (idx != 1u && idx != 5u && idx != 6u) {
        orig(c);
        return;
    }
    if (!cheat_valid_ptr(ps, FF13_OFF_PARAM_OWNER_CHARA + 4u)) {
        orig(c);
        return;
    }
    uint32_t ch = M32(ps + FF13_OFF_PARAM_OWNER_CHARA);
    if (!cheat_valid_ptr(ch, FF13_OFF_CHARA_MAX_HP + 4u)) {
        orig(c);
        return;
    }

    uint32_t was = M32(ps + FF13_OFF_PARAM_EFF_TABLE + idx * 4u);
    orig(c);

    if (!cheat_is_party(ch)) return;
    cheat_pc_track(ps, ch);

    int gate_on = __atomic_load_n(&g_cheat_gate_fast, __ATOMIC_RELAXED);
    if (!gate_on && !g_stats_rescaling) return;

    uint32_t now = M32(ps + FF13_OFF_PARAM_EFF_TABLE + idx * 4u);
    uint32_t cap = (idx == 1u) ? FF13_CAP_BATTLE_HP : FF13_CAP_BATTLE_STAT_X100;
    int boosted = 0;

    if (gate_on && g_cheat_active.max_stats && now < cap) {
        M32(ps + FF13_OFF_PARAM_EFF_TABLE + idx * 4u) = cap;
        now = cap;
        boosted = 1;
        g_cheat_stats.max_stats_hits++;
    }

    /* Scale current HP proportionally when Max HP changes (either boosting ON or reverting OFF). */
    if (idx == 1u && (boosted || g_stats_rescaling) && (int32_t)was > 0 && now != was) {
        uint32_t hp = M32(ch + FF13_OFF_CHARA_HP);
        if ((int32_t)hp > 0) {
            uint64_t scaled = ((uint64_t)hp * (uint64_t)now + (uint64_t)was - 1u) / (uint64_t)was;
            if (scaled < 1u) scaled = 1u;
            if (scaled > (uint64_t)now) scaled = (uint64_t)now;
            M32(ch + FF13_OFF_CHARA_HP) = (uint32_t)scaled;
        }
    }

    if (boosted && now != was) {
        cheat_trace("max_stats ch=0x%08X idx=%u eff=%u (was=%u)", ch, idx, now, was);
    }
}

/* 0x00B6C620 (cdecl(int32_t delta)): Gil += delta, clamped [0, 999999999]. */
void rt_wrap_B6C620(CPU *c, void (*orig)(CPU *)) {
    if (!__atomic_load_n(&g_cheat_gate_fast, __ATOMIC_RELAXED) || !g_cheat_active.max_gil) {
        orig(c);
        return;
    }
    uint32_t g = cheat_get_global_party();
    if (!g_real_gil_have && g) {
        g_real_gil = M32(g + FF13_OFF_G_GIL);
        g_real_gil_have = 1;
    }
    int32_t delta = (int32_t)M32(c->r[4] + 4u);
    int64_t v = (int64_t)g_real_gil + (delta > 0 ? (int64_t)delta : 0LL);
    if (v < 0) v = 0;
    if (v > (int64_t)FF13_CAP_GIL) v = (int64_t)FF13_CAP_GIL;
    g_real_gil = (uint32_t)v;
    g_real_gil_have = 1;
    g_cheat_stats.gil_ops++;
    if (delta != 0) {
        cheat_trace("gil_add delta=%+d -> real=%u (locked %u)", delta, g_real_gil, FF13_CAP_GIL);
    }

    orig(c);
    g = cheat_get_global_party();
    if (g) M32(g + FF13_OFF_G_GIL) = FF13_CAP_GIL;
    c->r[0] = FF13_CAP_GIL;
}

/* 0x00B6C5C0 (cdecl(int32_t value)): Gil = value, clamped [0, 999999999]. */
void rt_wrap_B6C5C0(CPU *c, void (*orig)(CPU *)) {
    if (!__atomic_load_n(&g_cheat_gate_fast, __ATOMIC_RELAXED) || !g_cheat_active.max_gil) {
        orig(c);
        return;
    }
    int32_t val = (int32_t)M32(c->r[4] + 4u);
    g_real_gil = (val < 0) ? 0u : ((uint32_t)val > FF13_CAP_GIL ? FF13_CAP_GIL : (uint32_t)val);
    g_real_gil_have = 1;
    g_cheat_stats.gil_ops++;
    cheat_trace("gil_set val=%d -> real=%u (locked %u)", val, g_real_gil, FF13_CAP_GIL);

    orig(c);
    uint32_t g = cheat_get_global_party();
    if (g) M32(g + FF13_OFF_G_GIL) = FF13_CAP_GIL;
}

/* 0x00B6FFD0 (thiscall(int32_t delta), ret 4): Character record CP += delta. */
void rt_wrap_B6FFD0(CPU *c, void (*orig)(CPU *)) {
    if (!__atomic_load_n(&g_cheat_gate_fast, __ATOMIC_RELAXED) || !g_cheat_active.max_cp) {
        orig(c);
        return;
    }
    uint32_t r = c->r[1];
    uint32_t g = cheat_get_global_party();
    int idx = cheat_char_rec_index(g, r);
    if (idx < 0) {
        orig(c);
        return;
    }
    if (g != g_real_cp_base || !g_real_cp_have[idx]) cheat_cp_hold();
    int32_t delta = (int32_t)M32(c->r[4] + 4u);
    int64_t v = (int64_t)g_real_cp[idx] + (int64_t)delta;
    if (v < 0) v = 0;
    if (v > (int64_t)FF13_CAP_CP) v = (int64_t)FF13_CAP_CP;
    g_real_cp[idx] = (uint32_t)v;
    g_real_cp_have[idx] = 1;
    g_cheat_stats.cp_ops++;
    if (delta != 0) {
        cheat_trace("cp_add char=%d delta=%+d -> real=%u (locked %u)", idx, delta, g_real_cp[idx], FF13_CAP_CP);
    }

    orig(c);
    M32(r + FF13_OFF_CHAR_CP) = FF13_CAP_CP;
}

/* 0x00B694E0 (cdecl(int32_t char_id, int32_t cost)): Crystarium CP spend. */
void rt_wrap_B694E0(CPU *c, void (*orig)(CPU *)) {
    if (!__atomic_load_n(&g_cheat_gate_fast, __ATOMIC_RELAXED) || !g_cheat_active.max_cp) {
        orig(c);
        return;
    }
    int32_t char_id = (int32_t)M32(c->r[4] + 4u);
    int32_t cost    = (int32_t)M32(c->r[4] + 8u);
    g_cheat_stats.cp_ops++;
    cheat_trace("cp_spend char=%d cost=%d -> free", char_id, cost);

    orig(c);
    cheat_cp_relock();
}

/* 0x00B6A170 (cdecl(uint16_t delta)): Party TP += delta (clamped 0x2710 = 10000). */
void rt_wrap_B6A170(CPU *c, void (*orig)(CPU *)) {
    if (!__atomic_load_n(&g_cheat_gate_fast, __ATOMIC_RELAXED) || !g_cheat_active.inf_tp) {
        orig(c);
        return;
    }
    uint16_t delta = M16(c->r[4] + 4u);
    uint32_t g = cheat_get_global_party();
    if (!g_real_tp_have && g) {
        g_real_tp = M32(g + FF13_OFF_G_TP);
        g_real_tp_have = 1;
    }
    uint32_t v = g_real_tp + (uint32_t)delta;
    if (v > FF13_CAP_TP) v = FF13_CAP_TP;
    g_real_tp = v;
    g_cheat_stats.tp_ops++;
    if (delta != 0u) {
        cheat_trace("tp_add delta=+%u -> real=%u (locked %u)", (unsigned)delta, g_real_tp, FF13_CAP_TP);
    }

    orig(c);
    if (g) M32(g + FF13_OFF_G_TP) = FF13_CAP_TP;
}

/* 0x00B6E600 (thiscall, virtual): PartyData loaded from save.
 * Clears cached real Gil/CP/TP so loaded save values become the new ground truth. */
void rt_wrap_B6E600(CPU *c, void (*orig)(CPU *)) {
    uint32_t self = c->r[1];
    orig(c);
    uint32_t g = cheat_get_global_party();
    if (g && self == g) {
        g_real_gil_have = 0;
        g_real_tp_have  = 0;
        memset(g_real_cp_have, 0, sizeof(g_real_cp_have));
        if (__atomic_load_n(&g_cheat_gate_fast, __ATOMIC_RELAXED)) {
            cheat_log("save_load: reset cached real Gil/CP/TP for loaded party 0x%08X", self);
        }
    }
}

/* 0x00B40E90 (cdecl(void *out)): Sums battle rewards; returns non-zero when rewards exist. */
void rt_wrap_B40E90(CPU *c, void (*orig)(CPU *)) {
    if (!__atomic_load_n(&g_cheat_gate_fast, __ATOMIC_RELAXED) || g_cheat_active.cp_mult <= 1) {
        orig(c);
        return;
    }
    uint32_t out = M32(c->r[4] + 4u);
    orig(c);
    if (c->r[0] != 0u && cheat_valid_ptr(out, FF13_OFF_REWARD_CP + 4u)) {
        int32_t base_cp = (int32_t)M32(out + FF13_OFF_REWARD_CP);
        int64_t mult_cp = (int64_t)base_cp * (int64_t)g_cheat_active.cp_mult;
        if (mult_cp < 0) mult_cp = 0;
        if (mult_cp > FF13_CAP_BATTLE_CP) mult_cp = FF13_CAP_BATTLE_CP;
        M32(out + FF13_OFF_REWARD_CP) = (uint32_t)mult_cp;
        g_cheat_stats.cp_mult_hits++;
        cheat_trace("cp_mult %d x %d -> %lld", base_cp, g_cheat_active.cp_mult, (long long)mult_cp);
    }
}

/* 0x004F9E80 (thiscall(results), ret 4): Rolls defeated enemy item drops at end of battle. */
void rt_wrap_4F9E80(CPU *c, void (*orig)(CPU *)) {
    if (!__atomic_load_n(&g_cheat_gate_fast, __ATOMIC_RELAXED) || g_cheat_active.item_drops == 0) {
        orig(c);
        return;
    }
    t_in_drop_roll = g_cheat_active.item_drops;
    orig(c);
    t_in_drop_roll = 0;
}

/* 0x00B34E90 (thiscall(void *out, uint32_t slot), ret 8):
 * Reads enemy drop entry (slot 0 = common, slot 1 = rare, chance in 1/100% at out+0x10). */
void rt_wrap_B34E90(CPU *c, void (*orig)(CPU *)) {
    int mode = t_in_drop_roll;
    if (mode == 0) {
        orig(c);
        return;
    }
    uint32_t out  = M32(c->r[4] + 4u);
    uint32_t slot = M32(c->r[4] + 8u);
    orig(c);
    if (slot <= 1u && cheat_valid_ptr_unaligned(out, FF13_OFF_DROP_CHANCE + 2u)) {
        uint16_t old_ch = M16(out + FF13_OFF_DROP_CHANCE);
        uint16_t new_ch = (mode == 1 && slot == 1u) ? 0u : 10000u;
        M16(out + FF13_OFF_DROP_CHANCE) = new_ch;
        g_cheat_stats.drop_hits++;
        cheat_trace("drop_override mode=%d slot=%u chance %u->%u", mode, slot, (unsigned)old_ch, (unsigned)new_ch);
    }
}

/* 0x00636090 (thiscall(name), ret 4): Field camera selects fieldcamera.wdb record -> [this+0xBC].
 * Passively records original angle offsets (zero guest memory writes when gate is OFF) so
 * toggling Better Camera ON/OFF live immediately applies or restores the active area's offset. */
void rt_wrap_636090(CPU *c, void (*orig)(CPU *)) {
    uint32_t cam = c->r[1];
    orig(c);
    if (!cheat_valid_ptr(cam, FF13_OFF_CAM_RECORD + 4u)) return;
    uint32_t rec = M32(cam + FF13_OFF_CAM_RECORD);
    if (!cheat_valid_ptr(rec, FF13_OFF_CAM_ANGLE_WORD3 + 4u)) return;

    int idx = -1;
    for (int i = 0; i < g_cam_rec_count; ++i) {
        if (g_cam_recs[i].rec == rec) { idx = i; break; }
    }
    if (idx < 0) {
        float own = 0.0f;
        memcpy(&own, MEM + rec + FF13_OFF_CAM_ANGLE_WORD3, 4);
        if (!(own > -1.0f && own < 1.0f)) return; /* plausibility guard: angle in radians */
        if (g_cam_rec_count == CHEAT_MAX_CAM_RECS) g_cam_rec_count--;
        idx = g_cam_rec_count++;
        g_cam_recs[idx].rec = rec;
        g_cam_recs[idx].own = own;
    }

    if (__atomic_load_n(&g_cheat_gate_fast, __ATOMIC_RELAXED) && g_cheat_active.better_camera) {
        cheat_cam_set_rec(idx, 1);
        g_cam_refresh = 1;
        cheat_trace("better_camera captured rec=0x%08X own=%.4f -> 0.0", rec, g_cam_recs[idx].own);
    }
}
