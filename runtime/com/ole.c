/* COM HLE implementation for ole32.dll (6 imports) and OLEAUT32.dll (5 resolved ordinals).
 *
 * Includes a portable IDxDiagProvider + IDxDiagContainer implementation (verified against
 * ffxiiiimg.exe @ 0x00EB90C0 and 0x00EB03E0) so FF13's boot system check passes identically
 * on Windows x64 and Android ARM64.
 */
#include "rt.h"
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

static void format_guid(uint32_t va, char out[64]) {
    if (!rt_mem_is_valid_ptr(va, 16u)) {
        snprintf(out, 64, "<invalid@0x%08X>", va);
        return;
    }
    uint32_t d1 = M32(va + 0u);
    uint16_t d2 = M16(va + 4u);
    uint16_t d3 = M16(va + 6u);
    snprintf(out, 64, "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
             d1, d2, d3,
             M8(va + 8u), M8(va + 9u),
             M8(va + 10u), M8(va + 11u), M8(va + 12u), M8(va + 13u), M8(va + 14u), M8(va + 15u));
}

static uint32_t alloc_bstr_ascii(const char *s) {
    if (!s) s = "";
    uint32_t len = (uint32_t)strlen(s);
    uint32_t bytes = len * 2u;
    uint32_t block = gmalloc(4u + bytes + 2u);
    if (!block) return 0u;
    M32(block) = bytes;
    uint16_t *dst = (uint16_t *)(MEM + block + 4u);
    for (uint32_t i = 0; i <= len; ++i) {
        dst[i] = (uint16_t)(unsigned char)s[i];
    }
    return block + 4u;
}

static void w16_to_ascii_local(const uint16_t *w, char *out, size_t cap) {
    size_t i = 0;
    if (w) {
        while (w[i] && i + 1 < cap) {
            out[i] = (w[i] < 128u) ? (char)w[i] : '?';
            i++;
        }
    }
    if (cap) out[i] = '\0';
}

/* =========================================================================
 * Minimal Portable IDxDiagProvider / IDxDiagContainer (CLSID_DxDiagProvider)
 * CLSID = {A65B8071-3BFE-4213-9A5B-491DA4461CA7}
 * IID   = {9C6B4CB0-23F8-49CC-A3ED-45A55000A6D2}
 * ========================================================================= */
static uint32_t g_dxdiag_prov_va = 0;
static uint32_t g_dxdiag_cont_va = 0;

SHIM(dxdiag_qi)      { uint32_t ppv = ARG(2); if (ppv) M32(ppv) = ARG(0); RET(0u, 3); }
SHIM(dxdiag_addref)  { RET(1u, 1); }
SHIM(dxdiag_release) { RET(0u, 1); }

SHIM(dxdiag_prov_init) {
    LOG("[dxdiag] IDxDiagProvider::Initialize -> S_OK");
    RET(0u /* S_OK */, 2);
}

static uint32_t get_dxdiag_container(void);

SHIM(dxdiag_prov_get_root) {
    uint32_t pp = ARG(1);
    if (pp) M32(pp) = get_dxdiag_container();
    RET(0u /* S_OK */, 2);
}

SHIM(dxdiag_cont_num_children) {
    uint32_t pcnt = ARG(1);
    if (pcnt) M32(pcnt) = 1u;
    RET(0u, 2);
}

SHIM(dxdiag_cont_enum_child) {
    uint32_t idx = ARG(1), buf = ARG(2), cch = ARG(3);
    if (idx > 0u || !buf || cch < 2u) RET(0x80070057u, 4);
    uint16_t *w = GWSTR(buf);
    w[0] = (uint16_t)'0';
    w[1] = 0;
    RET(0u, 4);
}

SHIM(dxdiag_cont_get_child) {
    uint32_t name_va = ARG(1), pp = ARG(2);
    char name[128];
    w16_to_ascii_local(GWSTR(name_va), name, sizeof(name));
    TRACE("[dxdiag] GetChildContainer(\"%s\")", name);
    if (pp) M32(pp) = get_dxdiag_container();
    RET(0u, 3);
}

SHIM(dxdiag_cont_num_props) {
    uint32_t pcnt = ARG(1);
    if (pcnt) M32(pcnt) = 0u;
    RET(0u, 2);
}

SHIM(dxdiag_cont_enum_prop) {
    RET(0x80070057u, 4);
}

static const char *dxdiag_lookup_prop(const char *prop) {
    if (strcasecmp(prop, "szPhysicalMemoryEnglish") == 0) return "4096MB RAM";
    if (strcasecmp(prop, "szDisplayMemoryEnglish") == 0)  return "1024.0 MB";
    if (strcasecmp(prop, "dwDirectXVersionMajor") == 0)   return "9";
    if (strcasecmp(prop, "dwDirectXVersionMinor") == 0)   return "0";
    if (strcasecmp(prop, "szDirectXVersionLetter") == 0)  return "c";
    if (strcasecmp(prop, "szOSExEnglish") == 0)           return "Windows 7 64-bit";
    if (strcasecmp(prop, "szProcessorEnglish") == 0)      return "Intel Core i5 (4 CPUs), ~3.0GHz";
    if (strcasecmp(prop, "szDescription") == 0)           return "FF13 Recomp GPU";
    if (strcasecmp(prop, "szChipType") == 0)              return "FF13 Recomp GPU";
    if (strcasecmp(prop, "szDriverVersion") == 0)         return "9.0.0.0";
    if (strcasecmp(prop, "szDeviceIdentifier") == 0)      return "{00000000-0000-0000-0000-000000000000}";
    return "0";
}

SHIM(dxdiag_cont_get_prop) {
    uint32_t name_va = ARG(1), pvar = ARG(2);
    char name[128];
    w16_to_ascii_local(GWSTR(name_va), name, sizeof(name));
    const char *val = dxdiag_lookup_prop(name);
    TRACE("[dxdiag] GetProp(\"%s\") -> \"%s\"", name, val);
    if (pvar) {
        memset(MEM + pvar, 0, 16);
        M16(pvar + 0u) = 8u; /* VT_BSTR */
        M32(pvar + 8u) = alloc_bstr_ascii(val);
    }
    RET(0u /* S_OK */, 3);
}

static uint32_t get_dxdiag_container(void) {
    if (!g_dxdiag_cont_va) {
        uint32_t vt = gmisc_alloc(9u * 4u, 16u);
        M32(vt + 0x00u) = rt_thunk(shim_dxdiag_qi,                "IDxDiagContainer::QueryInterface");
        M32(vt + 0x04u) = rt_thunk(shim_dxdiag_addref,            "IDxDiagContainer::AddRef");
        M32(vt + 0x08u) = rt_thunk(shim_dxdiag_release,           "IDxDiagContainer::Release");
        M32(vt + 0x0Cu) = rt_thunk(shim_dxdiag_cont_num_children, "IDxDiagContainer::GetNumberOfChildContainers");
        M32(vt + 0x10u) = rt_thunk(shim_dxdiag_cont_enum_child,   "IDxDiagContainer::EnumChildContainerNames");
        M32(vt + 0x14u) = rt_thunk(shim_dxdiag_cont_get_child,    "IDxDiagContainer::GetChildContainer");
        M32(vt + 0x18u) = rt_thunk(shim_dxdiag_cont_num_props,    "IDxDiagContainer::GetNumberOfProps");
        M32(vt + 0x1Cu) = rt_thunk(shim_dxdiag_cont_enum_prop,    "IDxDiagContainer::EnumPropNames");
        M32(vt + 0x20u) = rt_thunk(shim_dxdiag_cont_get_prop,     "IDxDiagContainer::GetProp");
        g_dxdiag_cont_va = gmisc_alloc(16u, 16u);
        M32(g_dxdiag_cont_va) = vt;
    }
    return g_dxdiag_cont_va;
}

static uint32_t get_dxdiag_provider(void) {
    if (!g_dxdiag_prov_va) {
        uint32_t vt = gmisc_alloc(5u * 4u, 16u);
        M32(vt + 0x00u) = rt_thunk(shim_dxdiag_qi,           "IDxDiagProvider::QueryInterface");
        M32(vt + 0x04u) = rt_thunk(shim_dxdiag_addref,       "IDxDiagProvider::AddRef");
        M32(vt + 0x08u) = rt_thunk(shim_dxdiag_release,      "IDxDiagProvider::Release");
        M32(vt + 0x0Cu) = rt_thunk(shim_dxdiag_prov_init,    "IDxDiagProvider::Initialize");
        M32(vt + 0x10u) = rt_thunk(shim_dxdiag_prov_get_root,"IDxDiagProvider::GetRootContainer");
        g_dxdiag_prov_va = gmisc_alloc(16u, 16u);
        M32(g_dxdiag_prov_va) = vt;
    }
    return g_dxdiag_prov_va;
}

/* ---- ole32.dll ---- */
SHIM(CoInitialize) {
    LOG("[ole32] CoInitialize -> S_OK");
    RET(0u /* S_OK */, 1);
}

SHIM(CoInitializeEx) {
    LOG("[ole32] CoInitializeEx(coinit=0x%X) -> S_OK", ARG(1));
    RET(0u /* S_OK */, 2);
}

SHIM(CoUninitialize) {
    RET(0u, 0);
}

SHIM(CoCreateInstance) {
    uint32_t rclsid = ARG(0), riid = ARG(3), ppv = ARG(4);
    char clsid_s[64], iid_s[64];
    format_guid(rclsid, clsid_s);
    format_guid(riid, iid_s);

    if (strcmp(clsid_s, "{A65B8071-3BFE-4213-9A5B-491DA4461CA7}") == 0) {
        uint32_t prov = get_dxdiag_provider();
        if (ppv) M32(ppv) = prov;
        LOG("[ole32] CoCreateInstance(CLSID_DxDiagProvider, IID=%s) -> 0x%08X (S_OK)", iid_s, prov);
        RET(0u /* S_OK */, 5);
    }

    {
        uint32_t xa_hr = 0;
        if (rt_xaudio2_cocreate(rclsid, riid, ppv, &xa_hr)) {
            RET(xa_hr, 5);
        }
    }

    rt_log("[ole32] CoCreateInstance(CLSID=%s, IID=%s) from 0x%08X -> E_NOINTERFACE (unhandled COM)",
           clsid_s, iid_s, M32(c->r[4]));
    if (ppv) M32(ppv) = 0u;
    RET(0x80004002u /* E_NOINTERFACE */, 5);
}

SHIM(CoGetClassObject) {
    uint32_t rclsid = ARG(0), riid = ARG(3), ppv = ARG(4);
    char clsid_s[64], iid_s[64];
    format_guid(rclsid, clsid_s);
    format_guid(riid, iid_s);
    {
        uint32_t xa_hr = 0;
        if (rt_xaudio2_get_class_object(rclsid, riid, ppv, &xa_hr)) {
            RET(xa_hr, 5);
        }
    }
    rt_log("[ole32] CoGetClassObject(CLSID=%s, IID=%s) from 0x%08X -> CLASS_E_CLASSNOTAVAILABLE",
           clsid_s, iid_s, M32(c->r[4]));
    if (ppv) M32(ppv) = 0u;
    RET(0x80040111u /* CLASS_E_CLASSNOTAVAILABLE */, 5);
}

SHIM(CoSetProxyBlanket) {
    RET(0u /* S_OK */, 8);
}

/* ---- OLEAUT32.dll (5 resolved ordinals: #2, #6, #8, #9, #12) ---- */
SHIM(SysAllocString) {
    const uint16_t *src = GWSTR(ARG(0));
    if (!src) RET(0, 1);
    uint32_t len = 0;
    while (src[len]) len++;
    uint32_t bytes = len * 2u;
    uint32_t block = gmalloc(4u + bytes + 2u);
    if (!block) RET(0, 1);
    M32(block) = bytes;
    memcpy(MEM + block + 4u, src, bytes + 2u);
    RET(block + 4u, 1);
}

SHIM(SysFreeString) {
    uint32_t bstr = ARG(0);
    if (bstr >= GUEST_HEAP_BASE + 12u) {
        gfree(bstr - 4u);
    }
    RET(0, 1);
}

SHIM(VariantInit) {
    uint32_t pv = ARG(0);
    if (pv) memset(MEM + pv, 0, 16);
    RET(0, 1);
}

SHIM(VariantClear) {
    uint32_t pv = ARG(0);
    if (pv) {
        uint16_t vt = M16(pv);
        if (vt == 8u /* VT_BSTR */) {
            uint32_t bstr = M32(pv + 8u);
            if (bstr >= GUEST_HEAP_BASE + 12u) gfree(bstr - 4u);
        }
        memset(MEM + pv, 0, 16);
    }
    RET(0u /* S_OK */, 1);
}

SHIM(VariantChangeType) {
    uint32_t dst = ARG(0), src = ARG(1), target_vt = ARG(3) & 0xFFFFu;
    if (!dst || !src) RET(0x80070057u, 4);
    uint16_t src_vt = M16(src);
    if (target_vt == 8u /* VT_BSTR */) {
        char buf[64];
        if (src_vt == 8u) {
            uint32_t old = M32(src + 8u);
            w16_to_ascii_local(GWSTR(old), buf, sizeof(buf));
        } else if (src_vt == 21u /* VT_UI8 */) {
            snprintf(buf, sizeof(buf), "%llu", (unsigned long long)M64(src + 8u));
        } else if (src_vt == 20u /* VT_I8 */) {
            snprintf(buf, sizeof(buf), "%lld", (long long)(int64_t)M64(src + 8u));
        } else if (src_vt == 19u || src_vt == 23u /* VT_UI4 / VT_UINT */) {
            snprintf(buf, sizeof(buf), "%u", M32(src + 8u));
        } else if (src_vt == 3u || src_vt == 22u /* VT_I4 / VT_INT */) {
            snprintf(buf, sizeof(buf), "%d", (int32_t)M32(src + 8u));
        } else if (src_vt == 11u /* VT_BOOL */) {
            snprintf(buf, sizeof(buf), "%s", M16(src + 8u) ? "true" : "false");
        } else {
            snprintf(buf, sizeof(buf), "0");
        }
        uint32_t bstr = alloc_bstr_ascii(buf);
        memset(MEM + dst, 0, 16);
        M16(dst + 0u) = 8u;
        M32(dst + 8u) = bstr;
        RET(0u /* S_OK */, 4);
    }
    LOG("[oleaut32] VariantChangeType(src_vt=%u -> dst_vt=%u) unsupported", src_vt, target_vt);
    RET(0x80020005u /* DISP_E_TYPEMISMATCH */, 4);
}

static const ShimDef g_ole_shims[] = {
    { "ole32.dll",    "CoInitialize", shim_CoInitialize },
    { "ole32.dll",    "CoInitializeEx", shim_CoInitializeEx },
    { "ole32.dll",    "CoUninitialize", shim_CoUninitialize },
    { "ole32.dll",    "CoCreateInstance", shim_CoCreateInstance },
    { "ole32.dll",    "CoGetClassObject", shim_CoGetClassObject },
    { "ole32.dll",    "CoSetProxyBlanket", shim_CoSetProxyBlanket },
    { "OLEAUT32.dll", "SysAllocString", shim_SysAllocString },
    { "OLEAUT32.dll", "SysFreeString", shim_SysFreeString },
    { "OLEAUT32.dll", "VariantInit", shim_VariantInit },
    { "OLEAUT32.dll", "VariantClear", shim_VariantClear },
    { "OLEAUT32.dll", "VariantChangeType", shim_VariantChangeType },
    { NULL, NULL, NULL }
};

void rt_register_ole(void) {
    rt_register_shims(g_ole_shims);
}
