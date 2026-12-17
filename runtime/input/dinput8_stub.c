/* M2 boot-phase stub for DINPUT8.dll (1 import: DirectInput8Create). */
#include "rt.h"

SHIM(DirectInput8Create) {
    uint32_t ppv = ARG(3);
    rt_log("[dinput8] DirectInput8Create(ver=0x%04X) called from 0x%08X -> E_NOINTERFACE (M2 stub)",
           ARG(1), M32(c->r[4]));
    if (ppv) M32(ppv) = 0u;
    RET(0x80004002u /* E_NOINTERFACE */, 5);
}

static const ShimDef g_dinput8_shims[] = {
    { "DINPUT8.dll", "DirectInput8Create", shim_DirectInput8Create },
    { NULL, NULL, NULL }
};

void rt_register_dinput8_stub(void) {
    rt_register_shims(g_dinput8_shims);
}
