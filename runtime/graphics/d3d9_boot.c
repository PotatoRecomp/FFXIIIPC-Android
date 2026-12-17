/* M2 boot-phase graphics shims for d3d9.dll (3 imports) and d3dx9_43.dll (13 imports).
 *
 * FF13 calls Direct3DCreate9 twice during startup:
 *   1. Inside the DxDiag/D3DCAPS9 hardware probe (checks VS/PS shader version >= 2.0).
 *   2. Inside the main engine renderer initialization (after opening white_*.win32.bin
 *      and creating the main game window).
 *
 * In M2, --stop-at-d3d9 (default 2) answers the first caps probe with a minimal
 * IDirect3D9/IDirect3DDevice9 stub (D3DCAPS9 sizeof=304, VS@0xC4=vs_3_0, PS@0xCC=ps_3_0,
 * verified against Windows SDK <d3d9.h>) and cleanly terminates with exit code 0 at the
 * real engine Direct3DCreate9 call. Full D3D9 COM vtable bridging belongs to Milestone M3.
 */
#include "rt.h"
#include <string.h>

static uint32_t g_d3d9_create_count = 0;
static uint32_t g_probe_d3d9_va = 0;
static uint32_t g_probe_dev9_va = 0;

static void fill_probe_d3dcaps9(uint32_t caps_va) {
    if (!caps_va) return;
    memset(MEM + caps_va, 0, 304u);
    M32(caps_va + 0x00u) = 1u;          /* DeviceType = D3DDEVTYPE_HAL */
    M32(caps_va + 0x04u) = 0u;          /* AdapterOrdinal */
    M32(caps_va + 0xC4u) = 0xFFFE0300u; /* VertexShaderVersion = vs_3_0 (verified offset 0xC4) */
    M32(caps_va + 0xC8u) = 256u;        /* MaxVertexShaderConst */
    M32(caps_va + 0xCCu) = 0xFFFF0300u; /* PixelShaderVersion  = ps_3_0 (verified offset 0xCC) */
}

SHIM(probe_qi)      { uint32_t ppv = ARG(2); if (ppv) M32(ppv) = ARG(0); RET(0u, 3); }
SHIM(probe_addref)  { RET(1u, 1); }
SHIM(probe_release) { RET(0u, 1); }

SHIM(probe_dev_get_caps) {
    fill_probe_d3dcaps9(ARG(1));
    LOG("[d3d9_probe] IDirect3DDevice9::GetDeviceCaps -> vs_3_0 / ps_3_0");
    RET(0u /* D3D_OK */, 2);
}

static uint32_t get_probe_dev9(void) {
    if (!g_probe_dev9_va) {
        /* IDirect3DDevice9: slot 0..2 IUnknown, slot 7 (+0x1C) GetDeviceCaps */
        uint32_t vt = gmisc_alloc(120u * 4u, 16u);
        for (uint32_t i = 0; i < 120u; ++i) M32(vt + i * 4u) = rt_thunk(shim_probe_release, "IDirect3DDevice9::stub");
        M32(vt + 0x00u) = rt_thunk(shim_probe_qi,           "IDirect3DDevice9::QueryInterface");
        M32(vt + 0x04u) = rt_thunk(shim_probe_addref,       "IDirect3DDevice9::AddRef");
        M32(vt + 0x08u) = rt_thunk(shim_probe_release,      "IDirect3DDevice9::Release");
        M32(vt + 0x1Cu) = rt_thunk(shim_probe_dev_get_caps, "IDirect3DDevice9::GetDeviceCaps");
        g_probe_dev9_va = gmisc_alloc(16u, 16u);
        M32(g_probe_dev9_va) = vt;
    }
    return g_probe_dev9_va;
}

SHIM(probe_d3d_get_caps) {
    fill_probe_d3dcaps9(ARG(3));
    LOG("[d3d9_probe] IDirect3D9::GetDeviceCaps -> vs_3_0 / ps_3_0");
    RET(0u /* D3D_OK */, 4);
}

SHIM(probe_d3d_create_device) {
    uint32_t ppdev = ARG(6);
    if (ppdev) M32(ppdev) = get_probe_dev9();
    LOG("[d3d9_probe] IDirect3D9::CreateDevice(flags=0x%X) -> probe dev 0x%08X", ARG(4), get_probe_dev9());
    RET(0u /* D3D_OK */, 7);
}

static uint32_t get_probe_d3d9(void) {
    if (!g_probe_d3d9_va) {
        /* IDirect3D9: 17 slots (0..16), slot 14 (+0x38) GetDeviceCaps, slot 16 (+0x40) CreateDevice */
        uint32_t vt = gmisc_alloc(17u * 4u, 16u);
        for (uint32_t i = 0; i < 17u; ++i) M32(vt + i * 4u) = rt_thunk(shim_probe_release, "IDirect3D9::stub");
        M32(vt + 0x00u) = rt_thunk(shim_probe_qi,              "IDirect3D9::QueryInterface");
        M32(vt + 0x04u) = rt_thunk(shim_probe_addref,          "IDirect3D9::AddRef");
        M32(vt + 0x08u) = rt_thunk(shim_probe_release,         "IDirect3D9::Release");
        M32(vt + 0x38u) = rt_thunk(shim_probe_d3d_get_caps,    "IDirect3D9::GetDeviceCaps");
        M32(vt + 0x40u) = rt_thunk(shim_probe_d3d_create_device, "IDirect3D9::CreateDevice");
        g_probe_d3d9_va = gmisc_alloc(16u, 16u);
        M32(g_probe_d3d9_va) = vt;
    }
    return g_probe_d3d9_va;
}

SHIM(Direct3DCreate9) {
    uint32_t sdk_ver = ARG(0);
    uint32_t caller = M32(c->r[4]);
    g_d3d9_create_count++;

    rt_log("================================================================");
    rt_log("[d3d9] Direct3DCreate9 #%u (SDKVersion=0x%08X) called from 0x%08X",
           g_d3d9_create_count, sdk_ver, caller);
    rt_log("================================================================");
    rt_diag_flush();

    if (g_rt_cfg.stop_at_d3d9 > 0 && g_d3d9_create_count >= (uint32_t)g_rt_cfg.stop_at_d3d9) {
        rt_log("[M2 EXIT GATE PASSED] Reached Direct3DCreate9 #%u cleanly; exiting with code 0.",
               g_d3d9_create_count);
        rt_diag_flush();
        exit(0);
    }

    RET(get_probe_d3d9(), 1);
}

SHIM(D3DPERF_BeginEvent) { RET(0, 2); }
SHIM(D3DPERF_EndEvent)   { RET(0, 0); }

/* Loud M2 stubs for d3dx9_43.dll (13 imports) to record exact runtime usage for M3.2. */
#define D3DX_STUB(name, nargs, retval)                                            \
    SHIM(name) {                                                                  \
        rt_log("[d3dx9_43] %s called from 0x%08X (M2 stub -> 0x%08X)",            \
               #name, M32(c->r[4]), (uint32_t)(retval));                          \
        RET((uint32_t)(retval), (nargs));                                         \
    }

D3DX_STUB(D3DXLoadSurfaceFromMemory,          10, 0x80004001u)
D3DX_STUB(D3DXSaveSurfaceToFileInMemory,       5, 0x80004001u)
D3DX_STUB(D3DXGetShaderConstantTable,          2, 0x80004001u)
D3DX_STUB(D3DXCreateTextureFromFileInMemoryEx,14, 0x80004001u)
D3DX_STUB(D3DXCreateTexture,                   8, 0x80004001u)
D3DX_STUB(D3DXCreateVolumeTexture,             9, 0x80004001u)
D3DX_STUB(D3DXCreateCubeTexture,               7, 0x80004001u)
D3DX_STUB(D3DXLoadSurfaceFromSurface,          8, 0x80004001u)
D3DX_STUB(D3DXLoadVolumeFromMemory,           10, 0x80004001u)
D3DX_STUB(D3DXCompileShaderFromFileA,          9, 0x80004001u)
D3DX_STUB(D3DXCompileShader,                  10, 0x80004001u)

static uint32_t g_vs_profile_va = 0;
static uint32_t g_ps_profile_va = 0;

SHIM(D3DXGetVertexShaderProfile) {
    if (!g_vs_profile_va) g_vs_profile_va = gmisc_strdup("vs_3_0");
    rt_log("[d3dx9_43] D3DXGetVertexShaderProfile -> \"vs_3_0\"");
    RET(g_vs_profile_va, 1);
}

SHIM(D3DXGetPixelShaderProfile) {
    if (!g_ps_profile_va) g_ps_profile_va = gmisc_strdup("ps_3_0");
    rt_log("[d3dx9_43] D3DXGetPixelShaderProfile -> \"ps_3_0\"");
    RET(g_ps_profile_va, 1);
}

static const ShimDef g_d3d9_boot_shims[] = {
    { "d3d9.dll",     "Direct3DCreate9", shim_Direct3DCreate9 },
    { "d3d9.dll",     "D3DPERF_BeginEvent", shim_D3DPERF_BeginEvent },
    { "d3d9.dll",     "D3DPERF_EndEvent", shim_D3DPERF_EndEvent },
    { "d3dx9_43.dll", "D3DXLoadSurfaceFromMemory", shim_D3DXLoadSurfaceFromMemory },
    { "d3dx9_43.dll", "D3DXSaveSurfaceToFileInMemory", shim_D3DXSaveSurfaceToFileInMemory },
    { "d3dx9_43.dll", "D3DXGetVertexShaderProfile", shim_D3DXGetVertexShaderProfile },
    { "d3dx9_43.dll", "D3DXGetPixelShaderProfile", shim_D3DXGetPixelShaderProfile },
    { "d3dx9_43.dll", "D3DXGetShaderConstantTable", shim_D3DXGetShaderConstantTable },
    { "d3dx9_43.dll", "D3DXCreateTextureFromFileInMemoryEx", shim_D3DXCreateTextureFromFileInMemoryEx },
    { "d3dx9_43.dll", "D3DXCreateTexture", shim_D3DXCreateTexture },
    { "d3dx9_43.dll", "D3DXCreateVolumeTexture", shim_D3DXCreateVolumeTexture },
    { "d3dx9_43.dll", "D3DXCreateCubeTexture", shim_D3DXCreateCubeTexture },
    { "d3dx9_43.dll", "D3DXLoadSurfaceFromSurface", shim_D3DXLoadSurfaceFromSurface },
    { "d3dx9_43.dll", "D3DXLoadVolumeFromMemory", shim_D3DXLoadVolumeFromMemory },
    { "d3dx9_43.dll", "D3DXCompileShaderFromFileA", shim_D3DXCompileShaderFromFileA },
    { "d3dx9_43.dll", "D3DXCompileShader", shim_D3DXCompileShader },
    { NULL, NULL, NULL }
};

void rt_register_d3d9_boot(void) {
    rt_register_shims(g_d3d9_boot_shims);
}
