// Shared C++ declarations for the guest 32-bit <-> host 64-bit Direct3D 9 bridge.
#pragma once

#include <d3d9.h>
#include <cstdint>
#include <cstring>
#include <type_traits>

extern "C" {
#include "rt.h"
}
#include "d3d9_ifaces.h"

// Guest COM registry: { vtable_va, host_id, iface_id, reserved }.
void     com_register_iface(int iface, const char *name, const ShimFn *fns, int n);
void    *com_host(uint32_t guest);
uint32_t com_wrap(void *host, int iface);
void     com_register_subobject(void *parent, void *child);
void     com_QueryInterface(CPU *c);
void     com_AddRef(CPU *c);
void     com_Release(CPU *c);

uint32_t d3d9_wrap(void *host, int iface);
int      d3d9_iface_from_iid(const GUID &iid);
void d3d9_note_managed_surface_lock(void *obj, uint32_t sub, uint32_t lock_us);
uint32_t rt_d3dx9_get_ctab_live_count(void);

#define FF13_FMT_ETC2_RGB8A1 ((D3DFORMAT)MAKEFOURCC('E', 'T', 'C', '1'))
#define FF13_FMT_ETC2_RGBA8  ((D3DFORMAT)MAKEFOURCC('E', 'T', 'C', '2'))
#define FF13_FMT_EAC_R11     ((D3DFORMAT)MAKEFOURCC('E', 'A', 'C', '1'))
#define FF13_FMT_EAC_RG11    ((D3DFORMAT)MAKEFOURCC('E', 'A', 'C', '2'))
#define FF13_FMT_R11G11B10F  ((D3DFORMAT)MAKEFOURCC('R', '1', '1', 'F'))

void     d3d9_register_vtables(void);
void     d3d9_note_dev_method(uint32_t slot, const char *name);
bool     d3d9_is_etc2_format(D3DFORMAT fmt);
void     d3d9_bc_transcode_to_etc2(D3DFORMAT src_bc_fmt, D3DFORMAT dst_etc_fmt,
                                   const uint8_t *src, uint8_t *dst,
                                   uint32_t w, uint32_t h, INT dst_pitch, uint32_t src_pitch = 0);
void     d3d9_bc_decode_to_argb8888(D3DFORMAT fmt, const uint8_t *src, uint8_t *dst,
                                    uint32_t w, uint32_t h, INT dst_pitch, uint32_t src_pitch);
void     d3d9_trace_call(CPU *c, const char *name, int nargs);
extern "C" void d3d9_dump_usage_summary(void);

extern const char *const g_d3d9_dev_method_names[];
extern const uint32_t    g_d3d9_dev_method_count;

/* Guest arguments arrive as integers or host pointers. A reference parameter (REFGUID in
 * Set/Get/FreePrivateData) must be dereferenced: casting the pointer itself to const GUID& handed D3D9
 * 16 bytes of stack, so Crystal Tools never found its texture proxy again (0x00EC2DC0) and leaked one
 * GetContainer() reference per surface, which kept every texture alive for the whole session. */
template <class P, class A>
static inline P bridge_arg(A a) {
    if constexpr (std::is_reference_v<P>)
        return *reinterpret_cast<std::remove_reference_t<P> *>(a);
    else
        return (P)(a);
}

template <class T, class R, class... P, class... A>
static inline R bridge_call(T *self, R (STDMETHODCALLTYPE T::*m)(P...), A... a) {
    return (self->*m)(bridge_arg<P>(a)...);
}

// How every generated method starts (d3d9_bridge_gen.cpp): find the host object, optionally log the call. Device methods
// are also counted by vtable slot, for d3d9_dump_usage_summary().
#define SHIM_SELF(Iface) auto *const self = static_cast<Iface *>(com_host(ARG(0)))
#define SHIM_CHECK(Iface, Method, nargs)                                                        \
    if (!self) RET(D3DERR_INVALIDCALL, (nargs) + 1);                                            \
    if (g_rt_cfg.trace_d3d) d3d9_trace_call(c, #Iface "::" #Method, nargs)
#define OBJECT_SHIM(Iface, Method, nargs) SHIM_SELF(Iface); SHIM_CHECK(Iface, Method, nargs)
#define DEVICE_SHIM(slot, Method, nargs)                                                        \
    SHIM_SELF(IDirect3DDevice9);                                                                \
    d3d9_note_dev_method(slot, #Method);                                                        \
    SHIM_CHECK(IDirect3DDevice9, Method, nargs)
