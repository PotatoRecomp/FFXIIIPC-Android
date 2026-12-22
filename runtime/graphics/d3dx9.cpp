// HLE / Host bridge for all 13 d3dx9_43.dll imports of ffxiiiimg.exe.
//
// Exact stdcall argument counts verified directly against SysWOW64\d3dx9_43.dll:
//   D3DXLoadSurfaceFromMemory           (10, ret 0x28)
//   D3DXSaveSurfaceToFileInMemory       ( 5, ret 0x14)
//   D3DXGetVertexShaderProfile          ( 1, ret 0x04)
//   D3DXGetPixelShaderProfile           ( 1, ret 0x04)
//   D3DXGetShaderConstantTable          ( 2, ret 0x08)
//   D3DXCreateTextureFromFileInMemoryEx (15, ret 0x3C)
//   D3DXCreateTexture                   ( 8, ret 0x20)
//   D3DXCreateVolumeTexture             ( 9, ret 0x24)
//   D3DXCreateCubeTexture               ( 7, ret 0x1C)
//   D3DXLoadSurfaceFromSurface          ( 8, ret 0x20)
//   D3DXLoadVolumeFromMemory            (11, ret 0x2C)
//   D3DXCompileShaderFromFileA          ( 9, ret 0x24)
//   D3DXCompileShader                   (10, ret 0x28)
#include "d3d9_bridge.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#ifndef _WIN32
#include <zlib.h>
#endif

// ----------------------------------------------------------------- Minimal host ID3DXBuffer / ID3DXConstantTable COM defs
struct HostID3DXBuffer : public IUnknown {
    virtual LPVOID STDMETHODCALLTYPE GetBufferPointer() = 0;
    virtual DWORD  STDMETHODCALLTYPE GetBufferSize() = 0;
};

struct D3DXIMAGE_INFO_32 {
    uint32_t Width;
    uint32_t Height;
    uint32_t Depth;
    uint32_t MipLevels;
    uint32_t Format;
    uint32_t ResourceType;
    uint32_t ImageFileFormat;
};

// ----------------------------------------------------------------- Guest ID3DXBuffer wrapper
// Guest memory layout: [0]=vtable, [4]=refcount, [8]=guest_data_va, [12]=data_size
static uint32_t g_id3dxbuf_vtbl = 0;

static void shim_d3dxbuf_qi(CPU *c) {
    uint32_t ppv = ARG(2);
    if (ppv) M32(ppv) = ARG(0);
    if (ARG(0)) M32(ARG(0) + 4u) += 1u;
    RET(0u, 3);
}
static void shim_d3dxbuf_addref(CPU *c) {
    uint32_t self = ARG(0);
    uint32_t rc = self ? ++M32(self + 4u) : 0u;
    RET(rc, 1);
}
static void shim_d3dxbuf_release(CPU *c) {
    uint32_t self = ARG(0);
    if (!self) { RET(0u, 1); }
    uint32_t rc = M32(self + 4u);
    if (rc > 0u) rc--;
    M32(self + 4u) = rc;
    if (rc == 0u) {
        uint32_t data = M32(self + 8u);
        if (data) gfree(data);
        gfree(self);
    }
    RET(rc, 1);
}
static void shim_d3dxbuf_getptr(CPU *c) {
    uint32_t self = ARG(0);
    RET(self ? M32(self + 8u) : 0u, 1);
}
static void shim_d3dxbuf_getsize(CPU *c) {
    uint32_t self = ARG(0);
    RET(self ? M32(self + 12u) : 0u, 1);
}

static uint32_t wrap_host_d3dxbuffer(HostID3DXBuffer *hbuf) {
    if (!hbuf) return 0u;
    if (!g_id3dxbuf_vtbl) {
        g_id3dxbuf_vtbl = gmisc_alloc(5u * 4u, 16u);
        M32(g_id3dxbuf_vtbl + 0x00u) = rt_thunk(shim_d3dxbuf_qi,      "ID3DXBuffer::QueryInterface");
        M32(g_id3dxbuf_vtbl + 0x04u) = rt_thunk(shim_d3dxbuf_addref,  "ID3DXBuffer::AddRef");
        M32(g_id3dxbuf_vtbl + 0x08u) = rt_thunk(shim_d3dxbuf_release, "ID3DXBuffer::Release");
        M32(g_id3dxbuf_vtbl + 0x0Cu) = rt_thunk(shim_d3dxbuf_getptr,  "ID3DXBuffer::GetBufferPointer");
        M32(g_id3dxbuf_vtbl + 0x10u) = rt_thunk(shim_d3dxbuf_getsize, "ID3DXBuffer::GetBufferSize");
    }
    DWORD sz = hbuf->GetBufferSize();
    void *ptr = hbuf->GetBufferPointer();
    uint32_t gdata = gmalloc(sz ? (uint32_t)sz : 16u);
    if (gdata && ptr && sz) memcpy(MEM + gdata, ptr, sz);
    hbuf->Release();

    uint32_t obj = gmalloc(16u);
    if (!obj) {
        if (gdata) gfree(gdata);
        return 0u;
    }
    M32(obj + 0u)  = g_id3dxbuf_vtbl;
    M32(obj + 4u)  = 1u;
    M32(obj + 8u)  = gdata;
    M32(obj + 12u) = (uint32_t)sz;
    return obj;
}

// ----------------------------------------------------------------- Dynamic host d3dx9_43.dll loader (Windows M3)
#ifdef _WIN32
typedef HRESULT (WINAPI *PFN_D3DXCreateTexture)(
    IDirect3DDevice9 *, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DTexture9 **);
typedef HRESULT (WINAPI *PFN_D3DXCreateVolumeTexture)(
    IDirect3DDevice9 *, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DVolumeTexture9 **);
typedef HRESULT (WINAPI *PFN_D3DXCreateCubeTexture)(
    IDirect3DDevice9 *, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DCubeTexture9 **);
typedef HRESULT (WINAPI *PFN_D3DXCreateTextureFromFileInMemoryEx)(
    IDirect3DDevice9 *, LPCVOID, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
    DWORD, DWORD, D3DCOLOR, D3DXIMAGE_INFO_32 *, PALETTEENTRY *, IDirect3DTexture9 **);
typedef HRESULT (WINAPI *PFN_D3DXLoadSurfaceFromMemory)(
    IDirect3DSurface9 *, const PALETTEENTRY *, const RECT *, LPCVOID, D3DFORMAT, UINT,
    const PALETTEENTRY *, const RECT *, DWORD, D3DCOLOR);
typedef HRESULT (WINAPI *PFN_D3DXLoadSurfaceFromSurface)(
    IDirect3DSurface9 *, const PALETTEENTRY *, const RECT *, IDirect3DSurface9 *,
    const PALETTEENTRY *, const RECT *, DWORD, D3DCOLOR);
typedef HRESULT (WINAPI *PFN_D3DXLoadVolumeFromMemory)(
    IDirect3DVolume9 *, const PALETTEENTRY *, const D3DBOX *, LPCVOID, D3DFORMAT,
    UINT, UINT, const PALETTEENTRY *, const D3DBOX *, DWORD, D3DCOLOR);
typedef HRESULT (WINAPI *PFN_D3DXSaveSurfaceToFileInMemory)(
    HostID3DXBuffer **, DWORD, IDirect3DSurface9 *, const PALETTEENTRY *, const RECT *);

static struct HostD3DX9 {
    bool tried = false;
    HMODULE mod = nullptr;
    PFN_D3DXCreateTexture CreateTexture = nullptr;
    PFN_D3DXCreateVolumeTexture CreateVolumeTexture = nullptr;
    PFN_D3DXCreateCubeTexture CreateCubeTexture = nullptr;
    PFN_D3DXCreateTextureFromFileInMemoryEx CreateTextureFromFileInMemoryEx = nullptr;
    PFN_D3DXLoadSurfaceFromMemory LoadSurfaceFromMemory = nullptr;
    PFN_D3DXLoadSurfaceFromSurface LoadSurfaceFromSurface = nullptr;
    PFN_D3DXLoadVolumeFromMemory LoadVolumeFromMemory = nullptr;
    PFN_D3DXSaveSurfaceToFileInMemory SaveSurfaceToFileInMemory = nullptr;
} g_d3dx;

static std::mutex g_d3dx_init_lock;

static void ensure_host_d3dx9(void) {
    if (g_d3dx.tried) return;
    std::lock_guard<std::mutex> lock(g_d3dx_init_lock);
    if (g_d3dx.tried) return;
    g_d3dx.tried = true;
    g_d3dx.mod = LoadLibraryA("d3dx9_43.dll");
    if (!g_d3dx.mod) {
        rt_log("[d3dx9] warning: host d3dx9_43.dll not found (err=%lu)", (unsigned long)GetLastError());
        return;
    }
    g_d3dx.CreateTexture = (PFN_D3DXCreateTexture)GetProcAddress(g_d3dx.mod, "D3DXCreateTexture");
    g_d3dx.CreateVolumeTexture = (PFN_D3DXCreateVolumeTexture)GetProcAddress(g_d3dx.mod, "D3DXCreateVolumeTexture");
    g_d3dx.CreateCubeTexture = (PFN_D3DXCreateCubeTexture)GetProcAddress(g_d3dx.mod, "D3DXCreateCubeTexture");
    g_d3dx.CreateTextureFromFileInMemoryEx = (PFN_D3DXCreateTextureFromFileInMemoryEx)GetProcAddress(
        g_d3dx.mod, "D3DXCreateTextureFromFileInMemoryEx");
    g_d3dx.LoadSurfaceFromMemory = (PFN_D3DXLoadSurfaceFromMemory)GetProcAddress(
        g_d3dx.mod, "D3DXLoadSurfaceFromMemory");
    g_d3dx.LoadSurfaceFromSurface = (PFN_D3DXLoadSurfaceFromSurface)GetProcAddress(
        g_d3dx.mod, "D3DXLoadSurfaceFromSurface");
    g_d3dx.LoadVolumeFromMemory = (PFN_D3DXLoadVolumeFromMemory)GetProcAddress(
        g_d3dx.mod, "D3DXLoadVolumeFromMemory");
    g_d3dx.SaveSurfaceToFileInMemory = (PFN_D3DXSaveSurfaceToFileInMemory)GetProcAddress(
        g_d3dx.mod, "D3DXSaveSurfaceToFileInMemory");
    LOG("[d3dx9] loaded host d3dx9_43.dll (%p)", (void *)g_d3dx.mod);
}
#endif

// ----------------------------------------------------------------- Portable SM3.0 CTAB parser (ID3DXConstantTable)
// Parses the Direct3D 9 CTAB comment chunk directly from guest shader bytecode so it works
// identically on Windows x64 and Android ARM64 without host d3dx9_43.dll dependency.
struct CtabEntry {
    char     name[64];
    uint16_t reg_set;     // D3DXREGISTER_SET: 0=BOOL, 1=INT4, 2=FLOAT4, 3=SAMPLER
    uint16_t reg_index;
    uint16_t reg_count;
    uint16_t cls;         // D3DXPARAMETER_CLASS
    uint16_t type;        // D3DXPARAMETER_TYPE
    uint16_t rows;
    uint16_t cols;
    uint16_t elements;
    uint16_t struct_members;
    uint32_t bytes;
    uint32_t default_val_va;
    uint32_t name_va;
};

struct GuestConstantTable {
    uint32_t refcount;
    uint32_t version;
    uint32_t creator_va;
    uint32_t flags;
    uint32_t buf_va;
    uint32_t buf_size;
    uint32_t count;
    CtabEntry *entries;
};

static uint32_t g_ctab_vtbl = 0;
static uint32_t g_ctab_default_creator_va = 0;
static uint32_t g_ctab_empty_str_va = 0;
static std::mutex g_ctab_lock;
static std::unordered_map<uint32_t, GuestConstantTable *> g_ctabs;

static void ensure_ctab_static_strings(void) {
    if (!g_ctab_default_creator_va) g_ctab_default_creator_va = gmisc_strdup("ff13-recomp");
    if (!g_ctab_empty_str_va)       g_ctab_empty_str_va       = gmisc_strdup("");
}

uint32_t rt_d3dx9_get_ctab_live_count(void) {
    std::lock_guard<std::mutex> lock(g_ctab_lock);
    return (uint32_t)g_ctabs.size();
}

static GuestConstantTable *get_ctab(uint32_t g) {
    std::lock_guard<std::mutex> lock(g_ctab_lock);
    auto it = g_ctabs.find(g);
    return (it != g_ctabs.end()) ? it->second : nullptr;
}

static const CtabEntry *find_ctab_entry(GuestConstantTable *ct, uint32_t handle) {
    if (!ct || !handle) return nullptr;
    if (handle >= 1u && handle <= ct->count) {
        return &ct->entries[handle - 1u];
    }
    const char *name = GSTR(handle);
    if (!name) return nullptr;
    // Strip leading '$' if caller passes "$name"
    if (name[0] == '$') name++;
    for (uint32_t i = 0; i < ct->count; ++i) {
        if (strcmp(ct->entries[i].name, name) == 0) return &ct->entries[i];
    }
    return nullptr;
}

static void shim_ctab_qi(CPU *c) {
    uint32_t ppv = ARG(2);
    if (ppv) M32(ppv) = ARG(0);
    if (auto *ct = get_ctab(ARG(0))) ct->refcount++;
    RET(0u, 3);
}
static void shim_ctab_addref(CPU *c) {
    auto *ct = get_ctab(ARG(0));
    RET(ct ? ++ct->refcount : 0u, 1);
}
static void shim_ctab_release(CPU *c) {
    uint32_t g = ARG(0);
    std::lock_guard<std::mutex> lock(g_ctab_lock);
    auto it = g_ctabs.find(g);
    if (it == g_ctabs.end()) { RET(0u, 1); }
    GuestConstantTable *ct = it->second;
    if (ct->refcount > 0u) ct->refcount--;
    uint32_t left = ct->refcount;
    if (left == 0u) {
        if (ct->buf_va) gfree(ct->buf_va);
        delete[] ct->entries;
        delete ct;
        g_ctabs.erase(it);
        gfree(g);
    }
    RET(left, 1);
}
static void shim_ctab_get_buf_ptr(CPU *c) {
    auto *ct = get_ctab(ARG(0));
    RET(ct ? ct->buf_va : 0u, 1);
}
static void shim_ctab_get_buf_sz(CPU *c) {
    auto *ct = get_ctab(ARG(0));
    RET(ct ? ct->buf_size : 0u, 1);
}
static void shim_ctab_get_desc(CPU *c) {
    auto *ct = get_ctab(ARG(0));
    uint32_t pdesc = ARG(1);
    if (!ct || !pdesc) { RET((uint32_t)D3DERR_INVALIDCALL, 2); }
    // D3DXCONSTANTTABLE_DESC (x86-32): Creator(4), Version(4), Constants(4) = 12 bytes
    M32(pdesc + 0u) = ct->creator_va;
    M32(pdesc + 4u) = ct->version;
    M32(pdesc + 8u) = ct->count;
    RET(0u, 2);
}
static void shim_ctab_get_const_desc(CPU *c) {
    auto *ct = get_ctab(ARG(0));
    uint32_t h = ARG(1), pdesc = ARG(2), pcnt = ARG(3);
    const CtabEntry *e = find_ctab_entry(ct, h);
    if (!e || !pdesc) { RET((uint32_t)D3DERR_INVALIDCALL, 4); }
    // D3DXCONSTANT_DESC (x86-32, 48 bytes):
    // 0:Name(4), 4:RegisterSet(4), 8:RegisterIndex(4), 12:RegisterCount(4),
    // 16:Class(4), 20:Type(4), 24:Rows(4), 28:Columns(4),
    // 32:Elements(4), 36:StructMembers(4), 40:Bytes(4), 44:DefaultValue(4)
    M32(pdesc + 0u)  = e->name_va;
    M32(pdesc + 4u)  = e->reg_set;
    M32(pdesc + 8u)  = e->reg_index;
    M32(pdesc + 12u) = e->reg_count;
    M32(pdesc + 16u) = e->cls;
    M32(pdesc + 20u) = e->type;
    M32(pdesc + 24u) = e->rows;
    M32(pdesc + 28u) = e->cols;
    M32(pdesc + 32u) = e->elements;
    M32(pdesc + 36u) = e->struct_members;
    M32(pdesc + 40u) = e->bytes;
    M32(pdesc + 44u) = e->default_val_va;
    if (pcnt) M32(pcnt) = 1u;
    RET(0u, 4);
}
static void shim_ctab_get_sampler_index(CPU *c) {
    auto *ct = get_ctab(ARG(0));
    const CtabEntry *e = find_ctab_entry(ct, ARG(1));
    RET(e ? (uint32_t)e->reg_index : 0xFFFFFFFFu, 2);
}
static void shim_ctab_get_const(CPU *c) {
    auto *ct = get_ctab(ARG(0));
    uint32_t idx = ARG(2);
    if (!ct || idx >= ct->count) { RET(0u, 3); }
    RET(idx + 1u, 3);
}
static void shim_ctab_get_const_by_name(CPU *c) {
    auto *ct = get_ctab(ARG(0));
    uint32_t name_va = ARG(2);
    const char *name = GSTR(name_va);
    if (!ct || !name) { RET(0u, 3); }
    if (name[0] == '$') name++;
    for (uint32_t i = 0; i < ct->count; ++i) {
        if (strcmp(ct->entries[i].name, name) == 0) { RET(i + 1u, 3); }
    }
    RET(0u, 3);
}
static void shim_ctab_get_const_elem(CPU *c) {
    // (this, hConstant, Index) -> return same handle for simple array access
    RET(ARG(1), 3);
}
static void shim_ctab_set_defaults(CPU *c) {
    RET(0u, 2);
}
static void shim_ctab_unimpl_stub(CPU *c) {
    rt_log("[d3dx9] ID3DXConstantTable unimplemented method called from 0x%08X", M32(c->r[4]));
    RET(0u, 4);
}

static uint32_t get_ctab_vtbl(void) {
    if (!g_ctab_vtbl) {
        // ID3DXConstantTable has 29 methods (slots 0..28).
        g_ctab_vtbl = gmisc_alloc(29u * 4u, 16u);
        for (uint32_t i = 0; i < 29u; ++i) {
            M32(g_ctab_vtbl + i * 4u) = rt_thunk(shim_ctab_unimpl_stub, "ID3DXConstantTable::stub");
        }
        M32(g_ctab_vtbl + 0u  * 4u) = rt_thunk(shim_ctab_qi,                "ID3DXConstantTable::QueryInterface");
        M32(g_ctab_vtbl + 1u  * 4u) = rt_thunk(shim_ctab_addref,            "ID3DXConstantTable::AddRef");
        M32(g_ctab_vtbl + 2u  * 4u) = rt_thunk(shim_ctab_release,           "ID3DXConstantTable::Release");
        M32(g_ctab_vtbl + 3u  * 4u) = rt_thunk(shim_ctab_get_buf_ptr,       "ID3DXConstantTable::GetBufferPointer");
        M32(g_ctab_vtbl + 4u  * 4u) = rt_thunk(shim_ctab_get_buf_sz,        "ID3DXConstantTable::GetBufferSize");
        M32(g_ctab_vtbl + 5u  * 4u) = rt_thunk(shim_ctab_get_desc,          "ID3DXConstantTable::GetDesc");
        M32(g_ctab_vtbl + 6u  * 4u) = rt_thunk(shim_ctab_get_const_desc,    "ID3DXConstantTable::GetConstantDesc");
        M32(g_ctab_vtbl + 7u  * 4u) = rt_thunk(shim_ctab_get_sampler_index, "ID3DXConstantTable::GetSamplerIndex");
        M32(g_ctab_vtbl + 8u  * 4u) = rt_thunk(shim_ctab_get_const,         "ID3DXConstantTable::GetConstant");
        M32(g_ctab_vtbl + 9u  * 4u) = rt_thunk(shim_ctab_get_const_by_name, "ID3DXConstantTable::GetConstantByName");
        M32(g_ctab_vtbl + 10u * 4u) = rt_thunk(shim_ctab_get_const_elem,    "ID3DXConstantTable::GetConstantElement");
        M32(g_ctab_vtbl + 11u * 4u) = rt_thunk(shim_ctab_set_defaults,      "ID3DXConstantTable::SetDefaults");
    }
    return g_ctab_vtbl;
}

static uint32_t parse_shader_ctab(uint32_t func_va) {
    if (!rt_mem_is_valid_ptr(func_va, 16u)) return 0u;
    const uint32_t *tok = (const uint32_t *)(MEM + func_va);
    // Scan comment tokens after shader version token (tok[0])
    uint32_t version = tok[0];
    const uint8_t *ctab_base = nullptr;
    uint32_t ctab_size = 0;
    for (uint32_t i = 1u; i < 65536u; ) {
        uint32_t t = tok[i];
        if (t == 0x0000FFFFu) break; // D3DSIO_END
        uint32_t op = t & 0xFFFFu;
        if (op == 0xFFFEu) { // D3DSIO_COMMENT
            uint32_t len_dwords = (t >> 16) & 0x7FFFu;
            if (len_dwords >= 8u && tok[i + 1u] == 0x42415443u /* 'CTAB' */) {
                ctab_base = (const uint8_t *)&tok[i + 2u];
                ctab_size = (len_dwords - 1u) * 4u;
                break;
            }
            i += 1u + len_dwords;
        } else {
            // Stop searching once real instructions begin if we didn't find CTAB
            uint32_t inst_len = (t >> 24) & 0xFu;
            i += 1u + (inst_len ? inst_len : 0u);
            if (i > 256u) break;
        }
    }

    {
        std::lock_guard<std::mutex> lock(g_ctab_lock);
        ensure_ctab_static_strings();
    }

    auto *ct = new GuestConstantTable{};
    ct->refcount = 1u;
    ct->version = version;
    ct->creator_va = g_ctab_default_creator_va;

    if (ctab_base && ctab_size >= 28u) {
        /* Allocate +1 NUL sentinel byte inside ct->buf_va so creator/name pointers can reference
         * the constant table's own guest buffer directly (freed on Release) without leaking into
         * the fixed 14 MiB GUEST_MISC bump arena across long multi-zone sessions. */
        ct->buf_va = gmalloc(ctab_size + 1u);
        if (ct->buf_va) {
            memcpy(MEM + ct->buf_va, ctab_base, ctab_size);
            MEM[ct->buf_va + ctab_size] = 0u;
            ct->buf_size = ctab_size;
        }
        // D3DXSHADER_CONSTANTTABLE header (28 bytes):
        // 0:Size, 4:Creator(off), 8:Version, 12:Constants, 16:ConstantInfo(off), 20:Flags, 24:Target(off)
        uint32_t creator_off = *(const uint32_t *)(ctab_base + 4u);
        ct->version          = *(const uint32_t *)(ctab_base + 8u);
        uint32_t nconst      = *(const uint32_t *)(ctab_base + 12u);
        uint32_t info_off    = *(const uint32_t *)(ctab_base + 16u);
        ct->flags            = *(const uint32_t *)(ctab_base + 20u);
        if (ct->buf_va && creator_off < ctab_size) {
            ct->creator_va = ct->buf_va + creator_off;
        }
        if (nconst > 0u && nconst < 4096u && info_off + nconst * 20u <= ctab_size) {
            ct->count = nconst;
            ct->entries = new CtabEntry[nconst]{};
            for (uint32_t i = 0; i < nconst; ++i) {
                const uint8_t *ci = ctab_base + info_off + i * 20u;
                uint32_t name_off = *(const uint32_t *)(ci + 0u);
                uint16_t reg_set  = *(const uint16_t *)(ci + 4u);
                uint16_t reg_idx  = *(const uint16_t *)(ci + 6u);
                uint16_t reg_cnt  = *(const uint16_t *)(ci + 8u);
                uint32_t type_off = *(const uint32_t *)(ci + 12u);
                uint32_t def_off  = *(const uint32_t *)(ci + 16u);

                CtabEntry &e = ct->entries[i];
                if (ct->buf_va && name_off < ctab_size) {
                    snprintf(e.name, sizeof(e.name), "%s", (const char *)(MEM + ct->buf_va + name_off));
                    e.name_va = ct->buf_va + name_off;
                } else {
                    e.name_va = g_ctab_empty_str_va;
                }
                e.reg_set = reg_set;
                e.reg_index = reg_idx;
                e.reg_count = reg_cnt;
                if (type_off + 16u <= ctab_size) {
                    const uint8_t *ti = ctab_base + type_off;
                    e.cls            = *(const uint16_t *)(ti + 0u);
                    e.type           = *(const uint16_t *)(ti + 2u);
                    e.rows           = *(const uint16_t *)(ti + 4u);
                    e.cols           = *(const uint16_t *)(ti + 6u);
                    e.elements       = *(const uint16_t *)(ti + 8u);
                    e.struct_members = *(const uint16_t *)(ti + 10u);
                    e.bytes          = (uint32_t)e.rows * (uint32_t)e.cols * 4u * (e.elements ? e.elements : 1u);
                }
                if (def_off && def_off < ctab_size) {
                    e.default_val_va = func_va + (uint32_t)((ctab_base + def_off) - (const uint8_t *)tok);
                }
            }
        }
    }

    uint32_t g = gmalloc(16u);
    if (!g) {
        if (ct->buf_va) gfree(ct->buf_va);
        delete[] ct->entries;
        delete ct;
        return 0u;
    }
    M32(g + 0u) = get_ctab_vtbl();
    M32(g + 4u) = 0u;
    M32(g + 8u) = 0u;
    M32(g + 12u) = 0u;
    std::lock_guard<std::mutex> lock(g_ctab_lock);
    g_ctabs[g] = ct;
    return g;
}

// ----------------------------------------------------------------- 13 d3dx9_43.dll shims
static uint32_t g_vs_prof_va = 0;
static uint32_t g_ps_prof_va = 0;

static void shim_D3DXGetVertexShaderProfile(CPU *c) {
    if (!g_vs_prof_va) g_vs_prof_va = gmisc_strdup("vs_3_0");
    LOG("[d3dx9] D3DXGetVertexShaderProfile -> \"vs_3_0\"");
    RET(g_vs_prof_va, 1);
}

static void shim_D3DXGetPixelShaderProfile(CPU *c) {
    if (!g_ps_prof_va) g_ps_prof_va = gmisc_strdup("ps_3_0");
    LOG("[d3dx9] D3DXGetPixelShaderProfile -> \"ps_3_0\"");
    RET(g_ps_prof_va, 1);
}

static void shim_D3DXGetShaderConstantTable(CPU *c) {
    uint32_t func_va = ARG(0);
    uint32_t pp_ctab = ARG(1);
    uint32_t obj = parse_shader_ctab(func_va);
    if (pp_ctab) M32(pp_ctab) = obj;
    static std::atomic<uint32_t> n{0};
    uint32_t cnt = n.fetch_add(1u, std::memory_order_relaxed) + 1u;
    if (cnt <= 16u || (cnt % 50u) == 0u) {
        auto *ct = get_ctab(obj);
        LOG("[d3dx9] D3DXGetShaderConstantTable #%u(func=0x%08X) -> 0x%08X (%u constants)",
            cnt, func_va, obj, ct ? ct->count : 0u);
    }
    RET(obj ? 0u : (uint32_t)E_OUTOFMEMORY, 2);
}

static void shim_D3DXCreateTexture(CPU *c) {
    uint32_t gdev = ARG(0);
    uint32_t w = ARG(1), h = ARG(2), mips = ARG(3), usage = ARG(4);
    uint32_t fmt = ARG(5), pool = ARG(6), out_va = ARG(7);
    if (!gdev || !out_va || !rt_mem_is_valid_ptr(gdev, 4u)) { RET((uint32_t)D3DERR_INVALIDCALL, 8); }
    if (w == 0u || w == 0xFFFFFFFFu) w = 1u;
    if (h == 0u || h == 0xFFFFFFFFu) h = 1u;
    if (mips == 0xFFFFFFFFu) mips = 0u;
    if (fmt == 0u || fmt == 0xFFFFFFFFu) fmt = (uint32_t)D3DFMT_A8R8G8B8;

    // Dispatch through the guest IDirect3DDevice9 vtable (slot 23 = CreateTexture) so
    // Crystal Tools's internal 0xB00BEED0 COM proxy wraps the returned texture identically
    // to native d3dx9_43.dll.
    uint32_t vtbl = M32(gdev);
    uint32_t fn = M32(vtbl + 23u * 4u);
    uint32_t args[9] = { gdev, w, h, mips, usage, fmt, pool, out_va, 0u };
    uint32_t hr = rt_invoke(c, fn, 9, args);

    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1u) < 20u || FAILED((HRESULT)hr)) {
        LOG("[d3dx9] D3DXCreateTexture(%ux%u mips=%u fmt=%u pool=%u) -> hr=0x%08X tex=0x%08X",
            w, h, mips, fmt, pool, hr, M32(out_va));
    }
    RET(hr, 8);
}

static void shim_D3DXCreateVolumeTexture(CPU *c) {
    uint32_t gdev = ARG(0);
    uint32_t w = ARG(1), h = ARG(2), d = ARG(3), mips = ARG(4), usage = ARG(5);
    uint32_t fmt = ARG(6), pool = ARG(7), out_va = ARG(8);
    if (!gdev || !out_va || !rt_mem_is_valid_ptr(gdev, 4u)) { RET((uint32_t)D3DERR_INVALIDCALL, 9); }
    if (w == 0u || w == 0xFFFFFFFFu) w = 1u;
    if (h == 0u || h == 0xFFFFFFFFu) h = 1u;
    if (d == 0u || d == 0xFFFFFFFFu) d = 1u;
    if (mips == 0xFFFFFFFFu) mips = 0u;
    if (fmt == 0u || fmt == 0xFFFFFFFFu) fmt = (uint32_t)D3DFMT_A8R8G8B8;

    uint32_t vtbl = M32(gdev);
    uint32_t fn = M32(vtbl + 24u * 4u);
    uint32_t args[10] = { gdev, w, h, d, mips, usage, fmt, pool, out_va, 0u };
    uint32_t hr = rt_invoke(c, fn, 10, args);
    LOG("[d3dx9] D3DXCreateVolumeTexture(%ux%ux%u fmt=%u) -> hr=0x%08X", w, h, d, fmt, hr);
    RET(hr, 9);
}

static void shim_D3DXCreateCubeTexture(CPU *c) {
    uint32_t gdev = ARG(0);
    uint32_t sz = ARG(1), mips = ARG(2), usage = ARG(3);
    uint32_t fmt = ARG(4), pool = ARG(5), out_va = ARG(6);
    if (!gdev || !out_va || !rt_mem_is_valid_ptr(gdev, 4u)) { RET((uint32_t)D3DERR_INVALIDCALL, 7); }
    if (sz == 0u || sz == 0xFFFFFFFFu) sz = 1u;
    if (mips == 0xFFFFFFFFu) mips = 0u;
    if (fmt == 0u || fmt == 0xFFFFFFFFu) fmt = (uint32_t)D3DFMT_A8R8G8B8;

    uint32_t vtbl = M32(gdev);
    uint32_t fn = M32(vtbl + 25u * 4u);
    uint32_t args[8] = { gdev, sz, mips, usage, fmt, pool, out_va, 0u };
    uint32_t hr = rt_invoke(c, fn, 8, args);
    LOG("[d3dx9] D3DXCreateCubeTexture(size=%u fmt=%u) -> hr=0x%08X", sz, fmt, hr);
    RET(hr, 7);
}

static void shim_D3DXCreateTextureFromFileInMemoryEx(CPU *c) {
    uint32_t gdev = ARG(0);
    auto *dev = (IDirect3DDevice9 *)com_host(gdev);
    const void *src = GHOST_PTR(ARG(1));
    uint32_t src_sz = ARG(2);
    uint32_t w = ARG(3), h = ARG(4), mips = ARG(5), usage = ARG(6);
    D3DFORMAT fmt = (D3DFORMAT)ARG(7);
    D3DPOOL pool = (D3DPOOL)ARG(8);
    DWORD filter = ARG(9), mip_filter = ARG(10);
    D3DCOLOR colorkey = ARG(11);
    auto *src_info = (D3DXIMAGE_INFO_32 *)GHOST_PTR(ARG(12));
    auto *pal = (PALETTEENTRY *)GHOST_PTR(ARG(13));
    uint32_t out_va = ARG(14);
    if (!dev || !src || !out_va) { RET((uint32_t)D3DERR_INVALIDCALL, 15); }
    IDirect3DTexture9 *tmp_tex = nullptr;
    HRESULT hr = E_NOTIMPL;
#ifdef _WIN32
    ensure_host_d3dx9();
    if (g_d3dx.CreateTextureFromFileInMemoryEx) {
        // Decode into a temporary SYSTEMMEM texture on host first, then create the actual
        // guest texture through guest pDevice->CreateTexture so Crystal Tools's 0xB00BEED0
        // COM wrapper tracks it properly.
        hr = g_d3dx.CreateTextureFromFileInMemoryEx(
            dev, src, src_sz, w, h, mips, 0u, fmt, D3DPOOL_SYSTEMMEM,
            filter, mip_filter, colorkey, src_info, pal, &tmp_tex);
    }
#else
    // Portable PNG decoder (via Android/POSIX system zlib) for FF13 GUI textures.
    // Note: FF13 often passes SrcDataSize=0xFFFFFFFF and relies on IEND chunk termination.
    (void)filter; (void)mip_filter; (void)colorkey; (void)pal;
    const uint8_t *p = (const uint8_t *)src;
    if (src_sz >= 33u && p[0] == 0x89 && p[1] == 'P' && p[2] == 'N' && p[3] == 'G' &&
        p[4] == 0x0D && p[5] == 0x0A && p[6] == 0x1A && p[7] == 0x0A) {
        auto rd_be32 = [](const uint8_t *q) -> uint32_t {
            return ((uint32_t)q[0] << 24) | ((uint32_t)q[1] << 16) | ((uint32_t)q[2] << 8) | q[3];
        };
        uint32_t pw = 0, ph = 0, bit_depth = 0, color_type = 0;
        std::vector<uint8_t> idat, plte, trns;
        size_t off = 8;
        size_t lim = (src_sz == 0xFFFFFFFFu) ? (64u * 1024u * 1024u) : (size_t)src_sz;
        while (off + 12 <= lim) {
            uint32_t clen = rd_be32(p + off);
            uint32_t ctype = rd_be32(p + off + 4);
            if (off + 12 + (size_t)clen > lim) break;
            const uint8_t *cdata = p + off + 8;
            if (ctype == 0x49484452u && clen >= 13u) { /* IHDR */
                pw = rd_be32(cdata + 0);
                ph = rd_be32(cdata + 4);
                bit_depth = cdata[8];
                color_type = cdata[9];
            } else if (ctype == 0x504C5445u) { /* PLTE */
                plte.assign(cdata, cdata + clen);
            } else if (ctype == 0x74524E53u) { /* tRNS */
                trns.assign(cdata, cdata + clen);
            } else if (ctype == 0x49444154u) { /* IDAT */
                idat.insert(idat.end(), cdata, cdata + clen);
            } else if (ctype == 0x49454E44u) { /* IEND */
                break;
            }
            off += 12u + (size_t)clen;
        }
        uint32_t bpp = 0;
        if (bit_depth == 8u) {
            if (color_type == 6u) bpp = 4u;      /* RGBA */
            else if (color_type == 2u) bpp = 3u; /* RGB */
            else if (color_type == 4u) bpp = 2u; /* Gray+A */
            else if (color_type == 0u || color_type == 3u) bpp = 1u; /* Gray / Palette */
        }
        if (pw > 0u && ph > 0u && pw <= 8192u && ph <= 8192u && bpp > 0u && !idat.empty()) {
            size_t stride = (size_t)pw * bpp;
            size_t raw_sz = (stride + 1u) * (size_t)ph;
            std::vector<uint8_t> raw(raw_sz);
            uLongf dst_len = (uLongf)raw_sz;
            if (uncompress(raw.data(), &dst_len, idat.data(), (uLong)idat.size()) == Z_OK) {
                std::vector<uint8_t> prev(stride, 0), cur(stride, 0);
                std::vector<uint8_t> bgra((size_t)pw * (size_t)ph * 4u);
                auto paeth = [](int a, int b, int c) -> int {
                    int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
                    return (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                };
                for (uint32_t y = 0; y < ph; ++y) {
                    const uint8_t *row = raw.data() + (size_t)y * (stride + 1u);
                    uint8_t filt = row[0];
                    const uint8_t *src_r = row + 1;
                    for (size_t x = 0; x < stride; ++x) {
                        int a = (x >= bpp) ? cur[x - bpp] : 0;
                        int b = prev[x];
                        int c = (x >= bpp) ? prev[x - bpp] : 0;
                        int v = src_r[x];
                        if (filt == 1) v += a;
                        else if (filt == 2) v += b;
                        else if (filt == 3) v += (a + b) / 2;
                        else if (filt == 4) v += paeth(a, b, c);
                        cur[x] = (uint8_t)(v & 0xFF);
                    }
                    uint8_t *dst_p = bgra.data() + (size_t)y * (size_t)pw * 4u;
                    for (uint32_t x = 0; x < pw; ++x) {
                        uint8_t r = 0, g = 0, bl = 0, a = 255;
                        if (color_type == 6u) { r = cur[x*4]; g = cur[x*4+1]; bl = cur[x*4+2]; a = cur[x*4+3]; }
                        else if (color_type == 2u) { r = cur[x*3]; g = cur[x*3+1]; bl = cur[x*3+2]; }
                        else if (color_type == 4u) { r = g = bl = cur[x*2]; a = cur[x*2+1]; }
                        else if (color_type == 0u) { r = g = bl = cur[x]; }
                        else if (color_type == 3u) {
                            uint32_t idx = cur[x];
                            if (idx * 3u + 2u < plte.size()) { r = plte[idx*3]; g = plte[idx*3+1]; bl = plte[idx*3+2]; }
                            if (idx < trns.size()) a = trns[idx];
                        }
                        dst_p[x*4+0] = bl; dst_p[x*4+1] = g; dst_p[x*4+2] = r; dst_p[x*4+3] = a;
                    }
                    prev.swap(cur);
                }
                D3DFORMAT use_fmt = (fmt == D3DFMT_UNKNOWN || (uint32_t)fmt == 0xFFFFFFFEu) ? D3DFMT_A8R8G8B8 : fmt;
                if (use_fmt != D3DFMT_A8R8G8B8 && use_fmt != D3DFMT_X8R8G8B8) use_fmt = D3DFMT_A8R8G8B8;
                uint32_t use_w = (w == 0u || w == 0xFFFFFFFFu || w == 0xFFFFFFFEu) ? pw : w;
                uint32_t use_h = (h == 0u || h == 0xFFFFFFFFu || h == 0xFFFFFFFEu) ? ph : h;
                if (src_info) {
                    src_info->Width = pw; src_info->Height = ph; src_info->Depth = 1u;
                    src_info->MipLevels = 1u; src_info->Format = (uint32_t)use_fmt;
                    src_info->ResourceType = (uint32_t)D3DRTYPE_TEXTURE; src_info->ImageFileFormat = 3u; /* PNG */
                }
                hr = dev->CreateTexture(use_w, use_h, 1u, 0u, use_fmt, D3DPOOL_SYSTEMMEM, &tmp_tex, nullptr);
                if (SUCCEEDED(hr) && tmp_tex) {
                    D3DLOCKED_RECT lr{};
                    if (SUCCEEDED(tmp_tex->LockRect(0, &lr, nullptr, 0)) && lr.pBits) {
                        for (uint32_t y = 0; y < use_h; ++y) {
                            uint32_t sy = (y * ph) / use_h;
                            uint8_t *dr = (uint8_t *)lr.pBits + (size_t)y * (size_t)lr.Pitch;
                            const uint8_t *sr = bgra.data() + (size_t)sy * (size_t)pw * 4u;
                            if (use_w == pw) {
                                memcpy(dr, sr, (size_t)pw * 4u);
                            } else {
                                for (uint32_t x = 0; x < use_w; ++x) {
                                    uint32_t sx = (x * pw) / use_w;
                                    memcpy(dr + x * 4u, sr + sx * 4u, 4u);
                                }
                            }
                        }
                        tmp_tex->UnlockRect(0);
                    }
                }
            }
        }
    }
#endif
    if (SUCCEEDED(hr) && tmp_tex) {
        D3DSURFACE_DESC desc{};
        tmp_tex->GetLevelDesc(0, &desc);
        DWORD nlevels = tmp_tex->GetLevelCount();

        uint32_t vtbl = M32(gdev);
        uint32_t fn = M32(vtbl + 23u * 4u); // IDirect3DDevice9::CreateTexture
        uint32_t args[9] = {
            gdev, desc.Width, desc.Height, nlevels, usage,
            (uint32_t)desc.Format, (uint32_t)pool, out_va, 0u
        };
        uint32_t ghr = rt_invoke(c, fn, 9, args);
        if (SUCCEEDED((HRESULT)ghr) && M32(out_va)) {
            auto *dst_tex = (IDirect3DTexture9 *)com_host(M32(out_va));
            if (dst_tex) {
                if (pool == D3DPOOL_DEFAULT) {
                    dev->UpdateTexture(tmp_tex, dst_tex);
                } else {
                    for (DWORD lv = 0; lv < nlevels; ++lv) {
                        IDirect3DSurface9 *s_src = nullptr, *s_dst = nullptr;
                        if (SUCCEEDED(tmp_tex->GetSurfaceLevel(lv, &s_src)) &&
                            SUCCEEDED(dst_tex->GetSurfaceLevel(lv, &s_dst))) {
#ifdef _WIN32
                            if (g_d3dx.LoadSurfaceFromSurface) {
                                g_d3dx.LoadSurfaceFromSurface(s_dst, nullptr, nullptr, s_src, nullptr, nullptr, 1u, 0u);
                            }
#else
                            D3DSURFACE_DESC sd{};
                            s_src->GetDesc(&sd);
                            D3DLOCKED_RECT lrs{}, lrd{};
                            if (SUCCEEDED(s_src->LockRect(&lrs, nullptr, D3DLOCK_READONLY)) &&
                                SUCCEEDED(s_dst->LockRect(&lrd, nullptr, 0))) {
                                uint32_t rb = (lrs.Pitch < lrd.Pitch) ? (uint32_t)lrs.Pitch : (uint32_t)lrd.Pitch;
                                for (uint32_t y = 0; y < sd.Height; ++y) {
                                    memcpy((uint8_t *)lrd.pBits + (size_t)y * (size_t)lrd.Pitch,
                                           (const uint8_t *)lrs.pBits + (size_t)y * (size_t)lrs.Pitch, rb);
                                }
                                s_dst->UnlockRect();
                                s_src->UnlockRect();
                            }
#endif
                        }
                        if (s_src) s_src->Release();
                        if (s_dst) s_dst->Release();
                    }
                }
            }
        } else {
            // Fallback: wrap tmp_tex directly if guest CreateTexture declined.
            M32(out_va) = d3d9_wrap(tmp_tex, IFACE_IDirect3DTexture9);
            tmp_tex = nullptr;
            hr = (HRESULT)ghr;
        }
        if (tmp_tex) tmp_tex->Release();
    } else {
        M32(out_va) = 0u;
    }
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1u) < 20u || FAILED(hr)) {
        uint32_t magic = src_sz >= 4u ? *(const uint32_t *)src : 0u;
        LOG("[d3dx9] D3DXCreateTextureFromFileInMemoryEx(bytes=%u magic=0x%08X pool=%u) -> hr=0x%08X tex=0x%08X",
            src_sz, magic, (unsigned)pool, (uint32_t)hr, M32(out_va));
    }
    RET((uint32_t)hr, 15);
}

static void shim_D3DXLoadSurfaceFromMemory(CPU *c) {
    auto *dst = (IDirect3DSurface9 *)com_host(ARG(0));
    const auto *dst_pal = (const PALETTEENTRY *)GHOST_PTR(ARG(1));
    const auto *dst_rc  = (const RECT *)GHOST_PTR(ARG(2));
    const void *src     = GHOST_PTR(ARG(3));
    D3DFORMAT src_fmt   = (D3DFORMAT)ARG(4);
    uint32_t src_pitch  = ARG(5);
    const auto *src_pal = (const PALETTEENTRY *)GHOST_PTR(ARG(6));
    const auto *src_rc  = (const RECT *)GHOST_PTR(ARG(7));
    DWORD filter        = ARG(8);
    D3DCOLOR colorkey   = ARG(9);
    if (!dst || !src) { RET((uint32_t)D3DERR_INVALIDCALL, 10); }
    HRESULT hr = E_NOTIMPL;
#ifdef _WIN32
    ensure_host_d3dx9();
    if (g_d3dx.LoadSurfaceFromMemory) {
        hr = g_d3dx.LoadSurfaceFromMemory(dst, dst_pal, dst_rc, src, src_fmt, src_pitch,
                                          src_pal, src_rc, filter, colorkey);
    }
#else
    (void)dst_pal; (void)src_pal; (void)filter; (void)colorkey;
    D3DSURFACE_DESC dd{};
    dst->GetDesc(&dd);
    uint32_t sw = src_rc ? (uint32_t)(src_rc->right - src_rc->left) : dd.Width;
    uint32_t sh = src_rc ? (uint32_t)(src_rc->bottom - src_rc->top) : dd.Height;
    uint32_t bpp = (dd.Format == D3DFMT_A8 || dd.Format == D3DFMT_L8) ? 1u
                 : (dd.Format == D3DFMT_R5G6B5 || dd.Format == D3DFMT_A4R4G4B4 || dd.Format == D3DFMT_A1R5G5B5) ? 2u : 4u;
    auto is_bc_fmt = [](D3DFORMAT f) -> bool {
        switch ((uint32_t)f) {
        case D3DFMT_DXT1: case D3DFMT_DXT2: case D3DFMT_DXT3:
        case D3DFMT_DXT4: case D3DFMT_DXT5:
        case MAKEFOURCC('A', 'T', 'I', '1'): case MAKEFOURCC('A', 'T', 'I', '2'):
            return true;
        default: return false;
        }
    };
    bool src_bc = is_bc_fmt(src_fmt);
    bool dst_bc = is_bc_fmt(dd.Format);
    bool dst_etc2 = d3d9_is_etc2_format(dd.Format);
    D3DLOCKED_RECT lr{};
    const auto lock_t0 = std::chrono::steady_clock::now();
    hr = dst->LockRect(&lr, dst_rc, 0);
    if (dd.Pool == D3DPOOL_MANAGED) {
        d3d9_note_managed_surface_lock(dst, 0u, (uint32_t)std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - lock_t0).count());
    }
    if (SUCCEEDED(hr) && lr.pBits) {
        if (src_bc && dst_etc2) {
            d3d9_bc_transcode_to_etc2(src_fmt, dd.Format, (const uint8_t *)src, (uint8_t *)lr.pBits,
                                      sw, sh, lr.Pitch, src_pitch);
        } else if (src_bc && !dst_bc) {
            d3d9_bc_decode_to_argb8888(src_fmt, (const uint8_t *)src, (uint8_t *)lr.pBits,
                                       sw, sh, lr.Pitch, src_pitch);
        } else if (src_fmt == D3DFMT_A2B10G10R10 && (dd.Format == D3DFMT_A8R8G8B8 || dd.Format == D3DFMT_X8R8G8B8)) {
            for (uint32_t y = 0; y < sh; ++y) {
                const uint32_t *sr = (const uint32_t *)((const uint8_t *)src + (size_t)y * (size_t)src_pitch);
                uint32_t *dr = (uint32_t *)((uint8_t *)lr.pBits + (size_t)y * (size_t)lr.Pitch);
                for (uint32_t x = 0; x < sw; ++x) {
                    uint32_t v = sr[x];
                    uint32_t r = (v & 0x3FFu) >> 2;
                    uint32_t g = ((v >> 10) & 0x3FFu) >> 2;
                    uint32_t b = ((v >> 20) & 0x3FFu) >> 2;
                    uint32_t a = ((v >> 30) & 0x3u) * 85u;
                    dr[x] = (a << 24) | (r << 16) | (g << 8) | b;
                }
            }
        } else {
            bool dst_blk = dst_bc || dst_etc2;
            uint32_t rows = dst_blk ? ((sh + 3u) / 4u) : sh;
            uint32_t blk_sz = (dd.Format == D3DFMT_DXT1 ||
                               dd.Format == (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1') ||
                               dd.Format == FF13_FMT_ETC2_RGB8A1 ||
                               dd.Format == FF13_FMT_EAC_R11) ? 8u : 16u;
            uint32_t row_bytes = dst_blk ? (((sw + 3u) / 4u) * blk_sz) : (sw * bpp);
            if (row_bytes > (uint32_t)lr.Pitch) row_bytes = (uint32_t)lr.Pitch;
            if (row_bytes > src_pitch) row_bytes = src_pitch;
            for (uint32_t y = 0; y < rows; ++y) {
                memcpy((uint8_t *)lr.pBits + (size_t)y * (size_t)lr.Pitch,
                       (const uint8_t *)src + (size_t)y * (size_t)src_pitch, row_bytes);
            }
        }
        dst->UnlockRect();
    }
#endif
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1u) < 20u) {
        LOG("[d3dx9] D3DXLoadSurfaceFromMemory(src_fmt=%u pitch=%u) -> hr=0x%08X",
            (unsigned)src_fmt, src_pitch, (uint32_t)hr);
    }
    RET((uint32_t)hr, 10);
}

static void shim_D3DXLoadSurfaceFromSurface(CPU *c) {
    auto *dst = (IDirect3DSurface9 *)com_host(ARG(0));
    const auto *dst_pal = (const PALETTEENTRY *)GHOST_PTR(ARG(1));
    const auto *dst_rc  = (const RECT *)GHOST_PTR(ARG(2));
    auto *src = (IDirect3DSurface9 *)com_host(ARG(3));
    const auto *src_pal = (const PALETTEENTRY *)GHOST_PTR(ARG(4));
    const auto *src_rc  = (const RECT *)GHOST_PTR(ARG(5));
    DWORD filter        = ARG(6);
    D3DCOLOR colorkey   = ARG(7);
    if (!dst || !src) {
        rt_log("[d3dx9] D3DXLoadSurfaceFromSurface INVALID: dst=0x%08X(%p) src=0x%08X(%p)",
               ARG(0), (void *)dst, ARG(3), (void *)src);
        RET((uint32_t)D3DERR_INVALIDCALL, 8);
    }
    HRESULT hr = E_NOTIMPL;
#ifdef _WIN32
    ensure_host_d3dx9();
    if (g_d3dx.LoadSurfaceFromSurface) {
        hr = g_d3dx.LoadSurfaceFromSurface(dst, dst_pal, dst_rc, src, src_pal, src_rc, filter, colorkey);
    }
#else
    (void)dst_pal; (void)src_pal; (void)filter; (void)colorkey;
    D3DSURFACE_DESC sd{}, dd{};
    src->GetDesc(&sd);
    dst->GetDesc(&dd);
    uint32_t sw = src_rc ? (uint32_t)(src_rc->right - src_rc->left) : sd.Width;
    uint32_t sh = src_rc ? (uint32_t)(src_rc->bottom - src_rc->top) : sd.Height;
    uint32_t dw = dst_rc ? (uint32_t)(dst_rc->right - dst_rc->left) : dd.Width;
    uint32_t dh = dst_rc ? (uint32_t)(dst_rc->bottom - dst_rc->top) : dd.Height;
    int is_bc = (sd.Format == D3DFMT_DXT1 || sd.Format == D3DFMT_DXT2 || sd.Format == D3DFMT_DXT3 ||
                 sd.Format == D3DFMT_DXT4 || sd.Format == D3DFMT_DXT5 ||
                 sd.Format == (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1') ||
                 sd.Format == (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '2') ||
                 d3d9_is_etc2_format(sd.Format));
    D3DLOCKED_RECT lrs{}, lrd{};
    hr = src->LockRect(&lrs, src_rc, D3DLOCK_READONLY);
    if (SUCCEEDED(hr)) {
        hr = dst->LockRect(&lrd, dst_rc, 0);
        if (SUCCEEDED(hr) && lrs.pBits && lrd.pBits) {
            uint32_t bpp = (dd.Format == D3DFMT_A8 || dd.Format == D3DFMT_L8) ? 1u
                         : (dd.Format == D3DFMT_R5G6B5 || dd.Format == D3DFMT_A4R4G4B4 || dd.Format == D3DFMT_A1R5G5B5) ? 2u : 4u;
            if ((is_bc && sd.Format == dd.Format) || (sw == dw && sh == dh && sd.Format == dd.Format)) {
                uint32_t rows = is_bc ? ((sh + 3u) / 4u) : (sh < dh ? sh : dh);
                uint32_t blk_sz = (sd.Format == D3DFMT_DXT1 ||
                                   sd.Format == (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1') ||
                                   sd.Format == FF13_FMT_ETC2_RGB8A1 ||
                                   sd.Format == FF13_FMT_EAC_R11) ? 8u : 16u;
                uint32_t rb = is_bc ? (((sw + 3u) / 4u) * blk_sz) : (sw * bpp);
                if (rb > (uint32_t)lrs.Pitch) rb = (uint32_t)lrs.Pitch;
                if (rb > (uint32_t)lrd.Pitch) rb = (uint32_t)lrd.Pitch;
                for (uint32_t y = 0; y < rows; ++y) {
                    memcpy((uint8_t *)lrd.pBits + (size_t)y * (size_t)lrd.Pitch,
                           (const uint8_t *)lrs.pBits + (size_t)y * (size_t)lrs.Pitch, rb);
                }
            } else {
                for (uint32_t y = 0; y < dh; ++y) {
                    uint32_t sy = (y * sh) / (dh ? dh : 1u);
                    uint8_t *dr = (uint8_t *)lrd.pBits + (size_t)y * (size_t)lrd.Pitch;
                    const uint8_t *sr = (const uint8_t *)lrs.pBits + (size_t)sy * (size_t)lrs.Pitch;
                    for (uint32_t x = 0; x < dw; ++x) {
                        uint32_t sx = (x * sw) / (dw ? dw : 1u);
                        memcpy(dr + (size_t)x * bpp, sr + (size_t)sx * bpp, bpp);
                    }
                }
            }
            dst->UnlockRect();
        }
        src->UnlockRect();
    }
#endif
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1u) < 20u || FAILED(hr)) {
        LOG("[d3dx9] D3DXLoadSurfaceFromSurface -> hr=0x%08X", (uint32_t)hr);
    }
    RET((uint32_t)hr, 8);
}

static void shim_D3DXLoadVolumeFromMemory(CPU *c) {
    auto *dst = (IDirect3DVolume9 *)com_host(ARG(0));
    const auto *dst_pal = (const PALETTEENTRY *)GHOST_PTR(ARG(1));
    const auto *dst_box = (const D3DBOX *)GHOST_PTR(ARG(2));
    const void *src     = GHOST_PTR(ARG(3));
    D3DFORMAT src_fmt   = (D3DFORMAT)ARG(4);
    uint32_t row_pitch  = ARG(5);
    uint32_t slice_pitch= ARG(6);
    const auto *src_pal = (const PALETTEENTRY *)GHOST_PTR(ARG(7));
    const auto *src_box = (const D3DBOX *)GHOST_PTR(ARG(8));
    DWORD filter        = ARG(9);
    D3DCOLOR colorkey   = ARG(10);
    if (!dst || !src) { RET((uint32_t)D3DERR_INVALIDCALL, 11); }
    HRESULT hr = E_NOTIMPL;
#ifdef _WIN32
    ensure_host_d3dx9();
    if (g_d3dx.LoadVolumeFromMemory) {
        hr = g_d3dx.LoadVolumeFromMemory(dst, dst_pal, dst_box, src, src_fmt,
                                         row_pitch, slice_pitch, src_pal, src_box, filter, colorkey);
    }
#endif
    LOG("[d3dx9] D3DXLoadVolumeFromMemory(fmt=%u) -> hr=0x%08X", (unsigned)src_fmt, (uint32_t)hr);
    RET((uint32_t)hr, 11);
}

static void shim_D3DXSaveSurfaceToFileInMemory(CPU *c) {
    uint32_t out_va = ARG(0);
    DWORD fmt = ARG(1);
    auto *src = (IDirect3DSurface9 *)com_host(ARG(2));
    const auto *pal = (const PALETTEENTRY *)GHOST_PTR(ARG(3));
    const auto *rc  = (const RECT *)GHOST_PTR(ARG(4));
    if (!out_va || !src) { RET((uint32_t)D3DERR_INVALIDCALL, 5); }
    HostID3DXBuffer *hbuf = nullptr;
    HRESULT hr = E_NOTIMPL;
#ifdef _WIN32
    ensure_host_d3dx9();
    if (g_d3dx.SaveSurfaceToFileInMemory) {
        hr = g_d3dx.SaveSurfaceToFileInMemory(&hbuf, fmt, src, pal, rc);
    }
#endif
    M32(out_va) = SUCCEEDED(hr) ? wrap_host_d3dxbuffer(hbuf) : 0u;
    LOG("[d3dx9] D3DXSaveSurfaceToFileInMemory(fmt=%u) -> hr=0x%08X", (unsigned)fmt, (uint32_t)hr);
    RET((uint32_t)hr, 5);
}

static void shim_D3DXCompileShader(CPU *c) {
    rt_log("[d3dx9] D3DXCompileShader called from 0x%08X (not implemented yet -> E_NOTIMPL)", M32(c->r[4]));
    RET((uint32_t)E_NOTIMPL, 10);
}

static void shim_D3DXCompileShaderFromFileA(CPU *c) {
    rt_log("[d3dx9] D3DXCompileShaderFromFileA(\"%s\") called from 0x%08X (not implemented yet -> E_NOTIMPL)",
           GSTR(ARG(0)) ? GSTR(ARG(0)) : "?", M32(c->r[4]));
    RET((uint32_t)E_NOTIMPL, 9);
}

static const ShimDef g_d3dx9_shims[] = {
    { "d3dx9_43.dll", "D3DXLoadSurfaceFromMemory",           shim_D3DXLoadSurfaceFromMemory },
    { "d3dx9_43.dll", "D3DXSaveSurfaceToFileInMemory",       shim_D3DXSaveSurfaceToFileInMemory },
    { "d3dx9_43.dll", "D3DXGetVertexShaderProfile",          shim_D3DXGetVertexShaderProfile },
    { "d3dx9_43.dll", "D3DXGetPixelShaderProfile",           shim_D3DXGetPixelShaderProfile },
    { "d3dx9_43.dll", "D3DXGetShaderConstantTable",          shim_D3DXGetShaderConstantTable },
    { "d3dx9_43.dll", "D3DXCreateTextureFromFileInMemoryEx", shim_D3DXCreateTextureFromFileInMemoryEx },
    { "d3dx9_43.dll", "D3DXCreateTexture",                   shim_D3DXCreateTexture },
    { "d3dx9_43.dll", "D3DXCreateVolumeTexture",             shim_D3DXCreateVolumeTexture },
    { "d3dx9_43.dll", "D3DXCreateCubeTexture",               shim_D3DXCreateCubeTexture },
    { "d3dx9_43.dll", "D3DXLoadSurfaceFromSurface",          shim_D3DXLoadSurfaceFromSurface },
    { "d3dx9_43.dll", "D3DXLoadVolumeFromMemory",            shim_D3DXLoadVolumeFromMemory },
    { "d3dx9_43.dll", "D3DXCompileShaderFromFileA",          shim_D3DXCompileShaderFromFileA },
    { "d3dx9_43.dll", "D3DXCompileShader",                   shim_D3DXCompileShader },
    { nullptr, nullptr, nullptr }
};

extern "C" void rt_register_d3dx9(void) {
    rt_register_shims(g_d3dx9_shims);
}
