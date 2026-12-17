/* Miscellaneous Win32 HLE shims:
 * - ADVAPI32.dll (1): GetUserNameA
 * - VERSION.dll  (3): GetFileVersionInfoSizeA, GetFileVersionInfoA, VerQueryValueA
 * - SHELL32.dll  (2): SHGetFolderPathA (isolated save dir), DragAcceptFiles
 * - IMM32.dll    (1): ImmAssociateContext
 * - WS2_32.dll  (11): offline stubs for all 11 resolved ordinals
 */
#include "rt.h"
#include <string.h>

/* ---- ADVAPI32.dll ---- */
SHIM(GetUserNameA) {
    uint32_t buf = ARG(0), plen = ARG(1);
    const char *uname = "ff13player";
    uint32_t need = (uint32_t)strlen(uname) + 1u;
    if (!plen) RET(0, 2);
    uint32_t cap = M32(plen);
    M32(plen) = need;
    if (!buf || cap < need) RET(0, 2);
    memcpy(MEM + buf, uname, need);
    RET(1, 2);
}

/* ---- VERSION.dll ---- */
SHIM(GetFileVersionInfoSizeA) {
    uint32_t handle_ptr = ARG(1);
    if (handle_ptr) M32(handle_ptr) = 0u;
    RET(0, 2);
}

SHIM(GetFileVersionInfoA) { RET(0, 4); }
SHIM(VerQueryValueA)      { RET(0, 4); }

/* ---- SHELL32.dll ---- */
SHIM(SHGetFolderPathA) {
    uint32_t csidl = ARG(1);
    uint32_t out_va = ARG(4);
    LOG("[shell32] SHGetFolderPathA(csidl=0x%04X) -> \"%s\"", csidl, g_rt_cfg.save_dir);
    if (!out_va) RET(0x80070057u /* E_INVALIDARG */, 5);
    snprintf((char *)(MEM + out_va), 260, "%s", g_rt_cfg.save_dir);
    RET(0u /* S_OK */, 5);
}

SHIM(DragAcceptFiles) { RET(0, 2); }

/* ---- IMM32.dll ---- */
SHIM(ImmAssociateContext) { RET(0, 2); }

/* ---- WS2_32.dll (11 resolved ordinals — clean offline stubs) ---- */
SHIM(WSAStartup) {
    uint32_t wsa = ARG(1);
    if (wsa) {
        memset(MEM + wsa, 0, 400);
        M16(wsa + 0u) = 0x0202u;
        M16(wsa + 2u) = 0x0202u;
    }
    LOG("[ws2_32] WSAStartup -> 0 (offline stub)");
    RET(0, 2);
}

SHIM(socket)      { RET(0xFFFFFFFFu /* INVALID_SOCKET */, 3); }
SHIM(bind)        { RET(0xFFFFFFFFu /* SOCKET_ERROR */, 3); }
SHIM(connect)     { RET(0xFFFFFFFFu, 3); }
SHIM(send)        { RET(0xFFFFFFFFu, 4); }
SHIM(recv)        { RET(0xFFFFFFFFu, 4); }
SHIM(closesocket) { RET(0, 1); }
SHIM(setsockopt)  { RET(0xFFFFFFFFu, 5); }

SHIM(htons) {
    uint16_t v = (uint16_t)ARG(0);
    RET((uint32_t)(((v & 0xFFu) << 8) | ((v >> 8) & 0xFFu)), 1);
}

SHIM(htonl) {
    uint32_t v = ARG(0);
    uint32_t r = ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
                 ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
    RET(r, 1);
}

SHIM(inet_addr) {
    RET(0xFFFFFFFFu /* INADDR_NONE */, 1);
}

static const ShimDef g_misc_win32_shims[] = {
    { "ADVAPI32.dll", "GetUserNameA", shim_GetUserNameA },
    { "VERSION.dll",  "GetFileVersionInfoSizeA", shim_GetFileVersionInfoSizeA },
    { "VERSION.dll",  "GetFileVersionInfoA", shim_GetFileVersionInfoA },
    { "VERSION.dll",  "VerQueryValueA", shim_VerQueryValueA },
    { "SHELL32.dll",  "SHGetFolderPathA", shim_SHGetFolderPathA },
    { "SHELL32.dll",  "DragAcceptFiles", shim_DragAcceptFiles },
    { "IMM32.dll",    "ImmAssociateContext", shim_ImmAssociateContext },
    { "WS2_32.dll",   "WSAStartup", shim_WSAStartup },
    { "WS2_32.dll",   "socket", shim_socket },
    { "WS2_32.dll",   "bind", shim_bind },
    { "WS2_32.dll",   "connect", shim_connect },
    { "WS2_32.dll",   "send", shim_send },
    { "WS2_32.dll",   "recv", shim_recv },
    { "WS2_32.dll",   "closesocket", shim_closesocket },
    { "WS2_32.dll",   "setsockopt", shim_setsockopt },
    { "WS2_32.dll",   "htons", shim_htons },
    { "WS2_32.dll",   "htonl", shim_htonl },
    { "WS2_32.dll",   "inet_addr", shim_inet_addr },
    { NULL, NULL, NULL }
};

void rt_register_misc_win32(void) {
    rt_register_shims(g_misc_win32_shims);
}
