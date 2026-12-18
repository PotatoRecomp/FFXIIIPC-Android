/* Offline HLE implementation of sgw.dll (Square Enix Steam wrapper).
 *
 * Verified directly from sgw.dll (RVA 0x1870, ctor 0x1170, vtable 0xC3E8) and
 * ffxiiiimg.exe (0x00405470, 0x00405199, 0x00C1BF16):
 *   - white_steam_init() takes 0 args and returns a 0x118-byte C++ object pointer.
 *   - [this + 0x00] = vtable (12 primary methods, exact thiscall stack pops verified).
 *   - [this + 0x04] = 1 (initialized flag).
 *   - [this + 0x0C] = null-terminated language string ("english").
 */
#include "rt.h"
#include <string.h>

#ifdef _WIN32
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

static uint32_t g_sgw_obj_va = 0;

SHIM(sgw_slot0_get_lang)      { RET(c->r[1] + 0x0Cu, 0); }
SHIM(sgw_slot1_ret4)          { LOG("[sgw] vtable[1] (1 arg)"); RET(0, 1); }
/* Verified from sgw.dll RVA 0x11D0: IsCloudEnabledForAccount() && IsCloudEnabledForApp() && quota > 0.
 * Returning 0 disables Steam Cloud so FF13 uses local disk saves under SHGetFolderPathA(). */
SHIM(sgw_slot2_is_cloud)      { LOG("[sgw] vtable[2] IsCloudEnabled() -> 0 (local saves)"); RET(0, 0); }
SHIM(sgw_slot3_ret0)          { LOG("[sgw] vtable[3] (0 args)"); RET(0, 0); }
SHIM(sgw_slot4_get_status)    { RET(M32(c->r[1] + 0x114u), 0); }
SHIM(sgw_slot5_ret8)          { LOG("[sgw] vtable[5] (2 args)"); RET(0, 2); }
SHIM(sgw_slot6_ret4)          { LOG("[sgw] vtable[6] (1 arg)"); RET(0, 1); }
SHIM(sgw_slot7_ret12)         { LOG("[sgw] vtable[7] (3 args)"); RET(0, 3); }
SHIM(sgw_slot8_ret12)         { LOG("[sgw] vtable[8] (3 args)"); RET(0, 3); }
SHIM(sgw_slot9_ret4)          { LOG("[sgw] vtable[9] (1 arg)"); RET(0, 1); }
SHIM(sgw_slot10_run_cb)       { RET(0, 0); }
SHIM(sgw_slot11_shutdown)     { LOG("[sgw] vtable[11] Shutdown()"); RET(0, 0); }

static uint32_t sgw_ensure_offline_obj(void) {
    if (!g_sgw_obj_va) {
        uint32_t vt = gmisc_alloc(12u * 4u, 16u);
        M32(vt + 0x00u) = rt_thunk(shim_sgw_slot0_get_lang,   "sgw::GetLanguage");
        M32(vt + 0x04u) = rt_thunk(shim_sgw_slot1_ret4,       "sgw::slot1");
        M32(vt + 0x08u) = rt_thunk(shim_sgw_slot2_is_cloud,   "sgw::IsCloudEnabled");
        M32(vt + 0x0Cu) = rt_thunk(shim_sgw_slot3_ret0,       "sgw::slot3");
        M32(vt + 0x10u) = rt_thunk(shim_sgw_slot4_get_status, "sgw::slot4");
        M32(vt + 0x14u) = rt_thunk(shim_sgw_slot5_ret8,       "sgw::slot5");
        M32(vt + 0x18u) = rt_thunk(shim_sgw_slot6_ret4,       "sgw::slot6");
        M32(vt + 0x1Cu) = rt_thunk(shim_sgw_slot7_ret12,      "sgw::slot7");
        M32(vt + 0x20u) = rt_thunk(shim_sgw_slot8_ret12,      "sgw::slot8");
        M32(vt + 0x24u) = rt_thunk(shim_sgw_slot9_ret4,       "sgw::slot9");
        M32(vt + 0x28u) = rt_thunk(shim_sgw_slot10_run_cb,    "sgw::RunCallbacks");
        M32(vt + 0x2Cu) = rt_thunk(shim_sgw_slot11_shutdown,  "sgw::Shutdown");

        g_sgw_obj_va = gmisc_alloc(0x118u, 16u);
        M32(g_sgw_obj_va + 0x00u) = vt;
        M8(g_sgw_obj_va + 0x04u)  = 1u; /* initialized = true */
        strcpy((char *)(MEM + g_sgw_obj_va + 0x0Cu), "english");
    }
    return g_sgw_obj_va;
}

SHIM(white_steam_init) {
    uint32_t obj = sgw_ensure_offline_obj();
    LOG("[sgw] white_steam_init() called from 0x%08X -> offline stub obj 0x%08X (lang=\"english\")",
        M32(c->r[4]), obj);
    RET(obj, 0);
}

/* 0x00C1BC10: __thiscall SgwWrapper *SgwWrapper::SgwWrapper(this=ecx, ret 0)
 * Verified against ffxiiiimg.exe (SHA-256 0E48F3F3...): loads sgw.dll, opens
 * it on disk via fopen/CreateFileA to verify its MD5 against 4 obfuscated
 * constants, then calls white_steam_init() and stores [0x028339C8] = obj and
 * [0x028339CC] = hmod. CLEAN installs omit sgw.dll because it is fully HLE'd
 * offline; populate [0x028339C8] directly so f_405470 never calls ExitProcess(0). */
void f_C1BC10(CPU *c) {
    uint32_t this_ptr = c->r[1];
    uint32_t obj = sgw_ensure_offline_obj();
    M32(0x028339CCu) = 0u; /* Checked before FreeLibrary in dtor f_C1BF70 */
    M32(0x028339C8u) = obj;
    LOG("[sgw] SgwWrapper_Init (0x00C1BC10, caller 0x%08X) -> offline stub obj 0x%08X (lang=\"english\")",
        M32(c->r[4]), obj);
    c->r[0] = this_ptr;
    c->r[4] += 4u;
}

static const ShimDef g_sgw_shims[] = {
    { "sgw.dll", "white_steam_init", shim_white_steam_init },
    { NULL, NULL, NULL }
};

void rt_register_sgw(void) {
    rt_register_shims(g_sgw_shims);
}

uint32_t rt_dynamic_get_proc(const char *dll_name, const char *proc_name) {
    if (!dll_name || !proc_name) return 0u;
    const char *base = strrchr(dll_name, '\\');
    const char *fbase = strrchr(dll_name, '/');
    if (fbase && (!base || fbase > base)) base = fbase;
    base = base ? (base + 1) : dll_name;

    if (strcasecmp(base, "sgw.dll") == 0 && strcmp(proc_name, "white_steam_init") == 0) {
        return rt_import("sgw.dll", "white_steam_init");
    }
    return 0u;
}
