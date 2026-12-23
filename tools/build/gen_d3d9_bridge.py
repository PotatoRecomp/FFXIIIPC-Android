"""Generates runtime/graphics/d3d9_bridge_gen.cpp and runtime/graphics/d3d9_ifaces.h.

The game calls Direct3D 9 through 32-bit vtables. For every method in them this writes a function that takes the
arguments from the guest stack, calls the same method of the host object (Windows d3d9.dll or DXVK-Native) and puts the
result in eax. The lists below follow the vtable order of d3d9.h. IUnknown's three methods come first in every table and
are not listed.

One method per line:
  Name(kinds)        generated, returns a value
  Name(kinds) void   generated, returns nothing
  Name *             written by hand in runtime/graphics/d3d9_bridge.cpp: a struct differs in 64 bits, or the bridge
                     drops state the device already has

Kinds of arguments:
  dword, int, float  passed as they are
  ptr                guest address -> host address
  null               the pSharedHandle parameters: always nullptr, the game does not share resources
  in T               guest object -> IDirect3DT9 *
  out T              guest IDirect3DT9 **, receives a guest wrapper of the object the host returned
  part T             like out, for an object that lives and dies with this one
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import paths  # noqa: E402

RESOURCE = """
    GetDevice(out Device)
    SetPrivateData(ptr, ptr, dword, dword)
    GetPrivateData(ptr, ptr, ptr)
    FreePrivateData(ptr)
    SetPriority(dword)
    GetPriority()
    PreLoad() void
    GetType()
"""  # IDirect3DResource9
BASE_TEXTURE = """
    SetLOD(dword)
    GetLOD()
    GetLevelCount()
    SetAutoGenFilterType(dword)
    GetAutoGenFilterType()
    GenerateMipSubLevels() void
"""  # IDirect3DBaseTexture9
INTERFACES = {
    "IDirect3D9": """
        RegisterSoftwareDevice(ptr)
        GetAdapterCount()
        GetAdapterIdentifier *
        GetAdapterModeCount(dword, dword)
        EnumAdapterModes(dword, dword, dword, ptr)
        GetAdapterDisplayMode(dword, ptr)
        CheckDeviceType(dword, dword, dword, dword, dword)
        CheckDeviceFormat *
        CheckDeviceMultiSampleType(dword, dword, dword, dword, dword, ptr)
        CheckDepthStencilMatch(dword, dword, dword, dword, dword)
        CheckDeviceFormatConversion(dword, dword, dword, dword)
        GetDeviceCaps(dword, dword, ptr)
        GetAdapterMonitor *
        CreateDevice *
    """,
    "IDirect3DDevice9": """
        TestCooperativeLevel()
        GetAvailableTextureMem()
        EvictManagedResources()
        GetDirect3D(out D3D)
        GetDeviceCaps(ptr)
        GetDisplayMode(dword, ptr)
        GetCreationParameters *
        SetCursorProperties(dword, dword, in Surface)
        SetCursorPosition(int, int, dword) void
        ShowCursor(dword)
        CreateAdditionalSwapChain *
        GetSwapChain(dword, out SwapChain)
        GetNumberOfSwapChains()
        Reset *
        Present *
        GetBackBuffer(dword, dword, dword, out Surface)
        GetRasterStatus(dword, ptr)
        SetDialogBoxMode(dword)
        SetGammaRamp(dword, dword, ptr) void
        GetGammaRamp(dword, ptr) void
        CreateTexture *
        CreateVolumeTexture(dword, dword, dword, dword, dword, dword, dword, out VolumeTexture, null)
        CreateCubeTexture *
        CreateVertexBuffer *
        CreateIndexBuffer *
        CreateRenderTarget *
        CreateDepthStencilSurface *
        UpdateSurface *
        UpdateTexture *
        GetRenderTargetData(in Surface, in Surface)
        GetFrontBufferData(dword, in Surface)
        StretchRect *
        ColorFill(in Surface, ptr, dword)
        CreateOffscreenPlainSurface(dword, dword, dword, dword, out Surface, null)
        SetRenderTarget *
        GetRenderTarget(dword, out Surface)
        SetDepthStencilSurface *
        GetDepthStencilSurface(out Surface)
        BeginScene()
        EndScene()
        Clear *
        SetTransform(dword, ptr)
        GetTransform(dword, ptr)
        MultiplyTransform(dword, ptr)
        SetViewport *
        GetViewport(ptr)
        SetMaterial(ptr)
        GetMaterial(ptr)
        SetLight(dword, ptr)
        GetLight(dword, ptr)
        LightEnable(dword, dword)
        GetLightEnable(dword, ptr)
        SetClipPlane(dword, ptr)
        GetClipPlane(dword, ptr)
        SetRenderState *
        GetRenderState(dword, ptr)
        CreateStateBlock(dword, out StateBlock)
        BeginStateBlock()
        EndStateBlock(out StateBlock)
        SetClipStatus(ptr)
        GetClipStatus(ptr)
        GetTexture(dword, out BaseTexture)
        SetTexture *
        GetTextureStageState(dword, dword, ptr)
        SetTextureStageState(dword, dword, dword)
        GetSamplerState(dword, dword, ptr)
        SetSamplerState *
        ValidateDevice(ptr)
        SetPaletteEntries(dword, ptr)
        GetPaletteEntries(dword, ptr)
        SetCurrentTexturePalette(dword)
        GetCurrentTexturePalette(ptr)
        SetScissorRect *
        GetScissorRect(ptr)
        SetSoftwareVertexProcessing(dword)
        GetSoftwareVertexProcessing()
        SetNPatchMode(float)
        GetNPatchMode *
        DrawPrimitive(dword, dword, dword)
        DrawIndexedPrimitive(dword, int, dword, dword, dword, dword)
        DrawPrimitiveUP *
        DrawIndexedPrimitiveUP(dword, dword, dword, dword, ptr, dword, ptr, dword)
        ProcessVertices(dword, dword, dword, in VertexBuffer, in VertexDeclaration, dword)
        CreateVertexDeclaration(ptr, out VertexDeclaration)
        SetVertexDeclaration *
        GetVertexDeclaration(out VertexDeclaration)
        SetFVF *
        GetFVF(ptr)
        CreateVertexShader(ptr, out VertexShader)
        SetVertexShader *
        GetVertexShader(out VertexShader)
        SetVertexShaderConstantF *
        GetVertexShaderConstantF(dword, ptr, dword)
        SetVertexShaderConstantI(dword, ptr, dword)
        GetVertexShaderConstantI(dword, ptr, dword)
        SetVertexShaderConstantB *
        GetVertexShaderConstantB(dword, ptr, dword)
        SetStreamSource *
        GetStreamSource(dword, out VertexBuffer, ptr, ptr)
        SetStreamSourceFreq *
        GetStreamSourceFreq(dword, ptr)
        SetIndices *
        GetIndices(out IndexBuffer)
        CreatePixelShader(ptr, out PixelShader)
        SetPixelShader *
        GetPixelShader(out PixelShader)
        SetPixelShaderConstantF *
        GetPixelShaderConstantF(dword, ptr, dword)
        SetPixelShaderConstantI(dword, ptr, dword)
        GetPixelShaderConstantI(dword, ptr, dword)
        SetPixelShaderConstantB(dword, ptr, dword)
        GetPixelShaderConstantB(dword, ptr, dword)
        DrawRectPatch(dword, ptr, ptr)
        DrawTriPatch(dword, ptr, ptr)
        DeletePatch(dword)
        CreateQuery *
    """,
    "IDirect3DSwapChain9": """
        Present *
        GetFrontBufferData(in Surface)
        GetBackBuffer(dword, dword, out Surface)
        GetRasterStatus(ptr)
        GetDisplayMode(ptr)
        GetDevice(out Device)
        GetPresentParameters *
    """,
    "IDirect3DTexture9": RESOURCE + BASE_TEXTURE + """
        GetLevelDesc(dword, ptr)
        GetSurfaceLevel *
        LockRect *
        UnlockRect *
        AddDirtyRect(ptr)
    """,
    "IDirect3DCubeTexture9": RESOURCE + BASE_TEXTURE + """
        GetLevelDesc(dword, ptr)
        GetCubeMapSurface *
        LockRect *
        UnlockRect *
        AddDirtyRect(dword, ptr)
    """,
    "IDirect3DVolumeTexture9": RESOURCE + BASE_TEXTURE + """
        GetLevelDesc(dword, ptr)
        GetVolumeLevel(dword, part Volume)
        LockBox *
        UnlockBox *
        AddDirtyBox(ptr)
    """,
    "IDirect3DVolume9": """
        GetDevice(out Device)
        SetPrivateData(ptr, ptr, dword, dword)
        GetPrivateData(ptr, ptr, ptr)
        FreePrivateData(ptr)
        GetContainer *
        GetDesc(ptr)
        LockBox *
        UnlockBox *
    """,
    "IDirect3DSurface9": RESOURCE + """
        GetContainer *
        GetDesc(ptr)
        LockRect *
        UnlockRect *
        GetDC *
        ReleaseDC *
    """,
    "IDirect3DVertexBuffer9": RESOURCE + """
        Lock *
        Unlock *
        GetDesc(ptr)
    """,
    "IDirect3DIndexBuffer9": RESOURCE + """
        Lock *
        Unlock *
        GetDesc(ptr)
    """,
    "IDirect3DVertexDeclaration9": """
        GetDevice(out Device)
        GetDeclaration(ptr, ptr)
    """,
    "IDirect3DVertexShader9": """
        GetDevice(out Device)
        GetFunction(ptr, ptr)
    """,
    "IDirect3DPixelShader9": """
        GetDevice(out Device)
        GetFunction(ptr, ptr)
    """,
    "IDirect3DStateBlock9": """
        GetDevice(out Device)
        Capture()
        Apply()
    """,
    "IDirect3DQuery9": """
        GetDevice(out Device)
        GetType()
        GetDataSize()
        Issue(dword)
        GetData(ptr, dword, dword)
    """,
}
UNKNOWN = ("QueryInterface", "AddRef", "Release")
NOTICE = "// Generated by tools/build/gen_d3d9_bridge.py - do not edit manually.\n"
_METHOD = re.compile(r"(\w+)(?: (\*)|\((.*)\)( void)?)$")


def interface_name(short: str) -> str:
    return "IDirect3D9" if short == "D3D" else f"IDirect3D{short}9"


class Method:
    def __init__(self, line: str):
        m = _METHOD.match(line)
        if not m:
            raise ValueError(f"cannot read method: {line!r}")
        self.name, by_hand, kinds, void = m.groups()
        self.by_hand, self.void = bool(by_hand), bool(void)
        self.kinds = kinds.split(", ") if kinds else []


def read_methods(text: str) -> list[Method]:
    return [Method(line.strip()) for line in text.splitlines() if line.strip()]


def argument(kind: str, n: int) -> str:
    """The C++ expression for guest argument `n` (argument 0 is the object itself)."""
    what, _, short = kind.partition(" ")
    guest = f"ARG({n})"
    return {
        "dword": guest,
        "int": f"(INT){guest}",
        "float": f"ARGF({n})",
        "ptr": f"GHOST_PTR({guest})",
        "null": "nullptr",
        "in": f"({interface_name(short)} *)com_host({guest})",
        "out": f"&object{n}",
        "part": f"&object{n}",
    }[what]


def shim(iface: str, slot: int, method: Method) -> list[str]:
    outs, parts = [], []
    for n, kind in enumerate(method.kinds, 1):
        what, _, short = kind.partition(" ")
        if what in ("out", "part"):
            outs.append((n, interface_name(short)))
        if what == "part":
            parts.append(n)
    enter = f"DEVICE_SHIM({slot}, " if iface == "IDirect3DDevice9" else f"OBJECT_SHIM({iface}, "
    call = ", ".join([f"self, &{iface}::{method.name}", *(argument(kind, n) for n, kind in enumerate(method.kinds, 1))])
    lines = [f"static void B_{iface}_{method.name}(CPU *c) {{", f"    {enter}{method.name}, {len(method.kinds)});"]
    lines += [f"    {t} *object{n} = nullptr;" for n, t in outs]
    lines.append(f"    {'' if method.void else 'const auto result = '}bridge_call({call});")
    lines += [f"    if (SUCCEEDED(result) && object{n}) com_register_subobject(self, object{n});" for n in parts]
    lines += [f"    if (ARG({n})) M32(ARG({n})) = SUCCEEDED(result) ? d3d9_wrap(object{n}, IFACE_{t}) : 0u;" for n, t in outs]
    return lines + [f"    RET({'0u' if method.void else '(uint32_t)result'}, {len(method.kinds) + 1});", "}"]


def source(tables: dict[str, list[Method]]) -> str:
    out = [NOTICE + '#include "d3d9_bridge.h"', ""]
    for iface, methods in tables.items():
        out.append(f"// ---- {iface}")
        out += [f"static void B_{iface}_{name}(CPU *c) {{ com_{name}(c); }}" for name in UNKNOWN]
        for slot, method in enumerate(methods, len(UNKNOWN)):
            out += [f"void B_{iface}_{method.name}(CPU *c);"] if method.by_hand else shim(iface, slot, method)
        entries = [*UNKNOWN, *(m.name for m in methods)]
        out += [f"static const ShimFn vt_{iface}[] = {{", *(f"    B_{iface}_{name}," for name in entries), "};", ""]
    device = [*UNKNOWN, *(m.name for m in tables["IDirect3DDevice9"])]
    out += ["const char *const g_d3d9_dev_method_names[] = {", *(f'    "{name}",' for name in device), "};",
            f"const uint32_t g_d3d9_dev_method_count = {len(device)}u;", "", "void d3d9_register_vtables(void) {"]
    out += [f'    com_register_iface(IFACE_{iface}, "{iface}", vt_{iface}, {len(UNKNOWN) + len(methods)});'
            for iface, methods in tables.items()]
    return "\n".join(out) + "\n}\n"


def header(tables: dict[str, list[Method]]) -> str:
    # The base texture has no table of its own: d3d9_wrap() replaces it with the real texture type.
    names = [f"IFACE_{iface}" for iface in (*tables, "IDirect3DBaseTexture9")] + ["IFACE_COUNT_D3D9"]
    return NOTICE + "#pragma once\n\nenum D3D9IfaceId {\n" + "".join(f"    {name},\n" for name in names) + "};\n"


def main() -> int:
    out_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else paths.RUNTIME_DIR / "graphics"
    out_dir.mkdir(parents=True, exist_ok=True)
    tables = {iface: read_methods(text) for iface, text in INTERFACES.items()}
    (out_dir / "d3d9_bridge_gen.cpp").write_text(source(tables), encoding="utf-8", newline="\n")
    (out_dir / "d3d9_ifaces.h").write_text(header(tables), encoding="utf-8", newline="\n")
    total = sum(len(UNKNOWN) + len(methods) for methods in tables.values())
    print(f"[gen_d3d9_bridge] wrote {total} methods across {len(tables)} interfaces to {out_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
