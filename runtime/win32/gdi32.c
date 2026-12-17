/* GDI32.dll HLE stubs covering all 10 static imports of ffxiiiimg.exe. */
#include "rt.h"

SHIM(MoveToEx)              { RET(1, 4); }
SHIM(LineTo)                { RET(1, 3); }
SHIM(DeleteObject)          { RET(1, 1); }
SHIM(CreatePen)             { RET(0x00400001u, 3); }
SHIM(TextOutA)              { RET(1, 5); }
SHIM(SelectObject)          { RET(0x00400002u, 2); }
SHIM(CreateFontIndirectA)   { RET(0x00400003u, 1); }
SHIM(GetStockObject)        { RET(0x00400004u, 1); }
SHIM(Ellipse)               { RET(1, 5); }
SHIM(GetTextExtentPoint32A) {
    uint32_t len = ARG(2), sz = ARG(3);
    if (sz) { M32(sz) = len * 8u; M32(sz + 4u) = 16u; }
    RET(1, 4);
}

#define GDI(name) { "GDI32.dll", #name, shim_##name }

static const ShimDef g_gdi32_shims[] = {
    GDI(MoveToEx),
    GDI(LineTo),
    GDI(DeleteObject),
    GDI(CreatePen),
    GDI(TextOutA),
    GDI(SelectObject),
    GDI(CreateFontIndirectA),
    GDI(GetStockObject),
    GDI(Ellipse),
    GDI(GetTextExtentPoint32A),
    { NULL, NULL, NULL }
};

void rt_register_gdi32(void) {
    rt_register_shims(g_gdi32_shims);
}
