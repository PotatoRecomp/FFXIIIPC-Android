#!/usr/bin/env python3
"""M1.2 — PE32 metadata & IAT extractor for Final Fantasy XIII (ffxiiiimg.exe).

Stdlib-only (no pefile dependency). Validates target binary identity (SHA-256,
PE32 x86-32, fixed ImageBase) and writes config/ff13_config.json with verified
section layout, entry point, exact IAT VA -> DLL!Func mapping, and resolved
ordinal names for WS2_32.dll / OLEAUT32.dll from local Windows SysWOW64 DLLs.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import struct
import sys
from pathlib import Path

DEFAULT_EXE = r"D:\[[ Game Instal ]]\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe"
EXPECTED_SHA256 = "0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75"
SYSWOW64 = Path(r"C:\Windows\SysWOW64")


class PE32:
    def __init__(self, path: Path) -> None:
        self.path = path
        self.data = path.read_bytes()
        if self.data[:2] != b"MZ":
            raise ValueError(f"{path}: missing MZ signature")
        self.e_lfanew = struct.unpack_from("<I", self.data, 0x3C)[0]
        if self.data[self.e_lfanew : self.e_lfanew + 4] != b"PE\0\0":
            raise ValueError(f"{path}: missing PE signature")

        coff = self.e_lfanew + 4
        (
            self.machine,
            self.num_sections,
            self.timestamp,
            _sym_ptr,
            _num_syms,
            self.opt_header_size,
            self.characteristics,
        ) = struct.unpack_from("<HHIIIHH", self.data, coff)

        opt = coff + 20
        self.magic = struct.unpack_from("<H", self.data, opt)[0]
        if self.magic != 0x010B:
            raise ValueError(f"{path}: expected PE32 (0x010B), got 0x{self.magic:04X}")

        self.linker_major, self.linker_minor = struct.unpack_from("<BB", self.data, opt + 2)
        self.entry_rva = struct.unpack_from("<I", self.data, opt + 16)[0]
        self.image_base = struct.unpack_from("<I", self.data, opt + 28)[0]
        self.section_align, self.file_align = struct.unpack_from("<II", self.data, opt + 32)
        self.size_of_image = struct.unpack_from("<I", self.data, opt + 56)[0]
        self.size_of_headers = struct.unpack_from("<I", self.data, opt + 60)[0]
        self.subsystem, self.dll_characteristics = struct.unpack_from("<HH", self.data, opt + 68)
        self.num_rva_and_sizes = struct.unpack_from("<I", self.data, opt + 92)[0]

        self.data_dirs: list[tuple[int, int]] = []
        dd_off = opt + 96
        for i in range(min(self.num_rva_and_sizes, 16)):
            rva, sz = struct.unpack_from("<II", self.data, dd_off + i * 8)
            self.data_dirs.append((rva, sz))

        self.sections: list[dict] = []
        sec_off = opt + self.opt_header_size
        for i in range(self.num_sections):
            o = sec_off + i * 40
            raw_name = self.data[o : o + 8].split(b"\0", 1)[0].decode("ascii", errors="replace")
            vsize, va, rsize, roff = struct.unpack_from("<4I", self.data, o + 8)
            chars = struct.unpack_from("<I", self.data, o + 36)[0]
            self.sections.append(
                {
                    "name": raw_name,
                    "va_rva": va,
                    "va": self.image_base + va,
                    "virtual_size": vsize,
                    "raw_offset": roff,
                    "raw_size": rsize,
                    "characteristics": chars,
                    "executable": bool(chars & 0x20000000),
                    "readable": bool(chars & 0x40000000),
                    "writable": bool(chars & 0x80000000),
                }
            )

    def rva_to_off(self, rva: int) -> int | None:
        for s in self.sections:
            span = max(s["virtual_size"], s["raw_size"])
            if s["va_rva"] <= rva < s["va_rva"] + span:
                off = s["raw_offset"] + (rva - s["va_rva"])
                if off < len(self.data):
                    return off
        if rva < self.size_of_headers:
            return rva
        return None

    def read_cstr(self, off: int) -> str:
        end = self.data.index(b"\0", off)
        return self.data[off:end].decode("ascii", errors="replace")

    def parse_exports_by_ordinal(self) -> dict[int, str]:
        if len(self.data_dirs) < 1:
            return {}
        exp_rva, exp_sz = self.data_dirs[0]
        if not exp_rva or not exp_sz:
            return {}
        off = self.rva_to_off(exp_rva)
        if off is None:
            return {}
        (
            _chars,
            _ts,
            _maj,
            _min,
            _name_rva,
            ord_base,
            _num_funcs,
            num_names,
            _addr_funcs_rva,
            addr_names_rva,
            addr_ords_rva,
        ) = struct.unpack_from("<IIHHIIIIIII", self.data, off)
        names_off = self.rva_to_off(addr_names_rva)
        ords_off = self.rva_to_off(addr_ords_rva)
        if names_off is None or ords_off is None:
            return {}
        result: dict[int, str] = {}
        for i in range(num_names):
            name_rva = struct.unpack_from("<I", self.data, names_off + i * 4)[0]
            ord_idx = struct.unpack_from("<H", self.data, ords_off + i * 2)[0]
            no = self.rva_to_off(name_rva)
            if no is not None:
                result[ord_base + ord_idx] = self.read_cstr(no)
        return result

    def parse_imports(self) -> tuple[dict[str, list[dict]], dict[str, str]]:
        """Returns (by_dll, iat_va_hex -> DLL!Func)."""
        if len(self.data_dirs) < 2:
            return {}, {}
        imp_rva, imp_sz = self.data_dirs[1]
        if not imp_rva or not imp_sz:
            return {}, {}
        off = self.rva_to_off(imp_rva)
        if off is None:
            return {}, {}

        by_dll: dict[str, list[dict]] = {}
        iat_map: dict[str, str] = {}
        while True:
            ilt_rva, _ts, _fc, name_rva, iat_rva = struct.unpack_from("<5I", self.data, off)
            if not (ilt_rva or name_rva or iat_rva):
                break
            dll_name = self.read_cstr(self.rva_to_off(name_rva))
            thunk_rva = ilt_rva if ilt_rva else iat_rva
            t_off = self.rva_to_off(thunk_rva)
            entries: list[dict] = []
            idx = 0
            while True:
                val = struct.unpack_from("<I", self.data, t_off + idx * 4)[0]
                if val == 0:
                    break
                slot_rva = iat_rva + idx * 4
                slot_va = self.image_base + slot_rva
                if val & 0x80000000:
                    ordinal = val & 0xFFFF
                    sym = f"Ordinal#{ordinal}"
                    entries.append(
                        {
                            "name": None,
                            "ordinal": ordinal,
                            "iat_rva": f"0x{slot_rva:08X}",
                            "iat_va": f"0x{slot_va:08X}",
                        }
                    )
                else:
                    no = self.rva_to_off(val)
                    hint = struct.unpack_from("<H", self.data, no)[0]
                    sym = self.read_cstr(no + 2)
                    entries.append(
                        {
                            "name": sym,
                            "hint": hint,
                            "ordinal": None,
                            "iat_rva": f"0x{slot_rva:08X}",
                            "iat_va": f"0x{slot_va:08X}",
                        }
                    )
                iat_map[f"0x{slot_va:08X}"] = f"{dll_name}!{sym}"
                idx += 1
            by_dll[dll_name] = entries
            off += 20
        return by_dll, iat_map


def resolve_syswow64_ordinals(dll_name: str, ordinals: list[int]) -> dict[str, str | None]:
    sys_path = SYSWOW64 / dll_name
    if not sys_path.is_file():
        return {str(o): None for o in ordinals}
    pe = PE32(sys_path)
    exps = pe.parse_exports_by_ordinal()
    return {str(o): exps.get(o) for o in ordinals}


def main() -> int:
    ap = argparse.ArgumentParser(description="Analyze ffxiiiimg.exe and emit config/ff13_config.json")
    ap.add_argument("--exe", default=DEFAULT_EXE, help="Path to ffxiiiimg.exe")
    ap.add_argument(
        "--out",
        default=str(Path(__file__).resolve().parent.parent / "config" / "ff13_config.json"),
        help="Output JSON config path",
    )
    args = ap.parse_args()

    exe_path = Path(args.exe)
    if not exe_path.is_file():
        print(f"ERROR: target binary not found: {exe_path}", file=sys.stderr)
        return 1

    raw = exe_path.read_bytes()
    sha256 = hashlib.sha256(raw).hexdigest().upper()
    if sha256 != EXPECTED_SHA256:
        print(
            f"ERROR: SHA-256 mismatch!\n  expected: {EXPECTED_SHA256}\n  actual:   {sha256}",
            file=sys.stderr,
        )
        return 2

    pe = PE32(exe_path)
    by_dll, iat_map = pe.parse_imports()

    # Resolve ordinal-only imports using local 32-bit Windows system DLLs (provenance recorded).
    resolved_ordinals: dict[str, dict] = {}
    for dll_name, entries in by_dll.items():
        ords = [e["ordinal"] for e in entries if e["ordinal"] is not None]
        if ords:
            mapping = resolve_syswow64_ordinals(dll_name, ords)
            resolved_ordinals[dll_name] = {
                "source": str(SYSWOW64 / dll_name),
                "ordinals": mapping,
            }
            for e in entries:
                if e["ordinal"] is not None:
                    rname = mapping.get(str(e["ordinal"]))
                    e["resolved_name"] = rname
                    if rname:
                        iat_map[e["iat_va"]] = f"{dll_name}!{rname}"

    reloc_rva, reloc_sz = pe.data_dirs[5] if len(pe.data_dirs) > 5 else (0, 0)
    tls_rva, tls_sz = pe.data_dirs[9] if len(pe.data_dirs) > 9 else (0, 0)
    delay_rva, delay_sz = pe.data_dirs[13] if len(pe.data_dirs) > 13 else (0, 0)

    config = {
        "schema_version": 1,
        "binary": {
            "name": exe_path.name,
            "path": str(exe_path),
            "sha256": sha256,
            "disk_size": len(raw),
            "size_of_image": pe.size_of_image,
            "machine": f"0x{pe.machine:04X}",
            "magic": f"0x{pe.magic:04X}",
            "linker": f"{pe.linker_major}.{pe.linker_minor}",
            "timestamp": f"0x{pe.timestamp:08X}",
            "image_base": f"0x{pe.image_base:08X}",
            "entry_rva": f"0x{pe.entry_rva:08X}",
            "entry_va": f"0x{pe.image_base + pe.entry_rva:08X}",
            "aslr": bool(pe.dll_characteristics & 0x0040),
            "dep": bool(pe.dll_characteristics & 0x0100),
            "base_reloc_size": reloc_sz,
            "tls_dir_size": tls_sz,
            "delay_import_size": delay_sz,
        },
        "sections": [
            {
                "name": s["name"],
                "va_rva": f"0x{s['va_rva']:08X}",
                "va": f"0x{s['va']:08X}",
                "virtual_size": s["virtual_size"],
                "raw_offset": s["raw_offset"],
                "raw_size": s["raw_size"],
                "characteristics": f"0x{s['characteristics']:08X}",
                "executable": s["executable"],
                "readable": s["readable"],
                "writable": s["writable"],
            }
            for s in pe.sections
        ],
        "imports_summary": {
            "dll_count": len(by_dll),
            "function_count": len(iat_map),
            "per_dll": {dll: len(entries) for dll, entries in by_dll.items()},
        },
        "resolved_ordinals": resolved_ordinals,
        "imports": by_dll,
        "iat": iat_map,
        "manual_overrides": {
            "extra_function_seeds": [],
            "bad_function_starts": [],
            "noreturn_functions": [],
        },
    }

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")

    print(f"Verified SHA-256: {sha256}")
    print(f"ImageBase: 0x{pe.image_base:08X}, EntryVA: 0x{pe.image_base + pe.entry_rva:08X}")
    print(f"Sections: {len(pe.sections)}, Static DLLs: {len(by_dll)}, Static Imports: {len(iat_map)}")
    for dll, info in resolved_ordinals.items():
        print(f"Resolved {dll} ordinals (from {info['source']}):")
        for o, n in info["ordinals"].items():
            print(f"  #{o} -> {n}")
    print(f"Wrote: {out_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
