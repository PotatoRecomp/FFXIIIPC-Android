#!/usr/bin/env python3
"""Compiles the GLSL shaders of DXVK with glslc from the Android NDK into the C headers its sources include.

usage: gen_dxvk_shaders.py <DXVK src folder> <output folder>
"""
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_fsr_spv import find_glslc

def compile_shader(glslc: Path, source: Path, out_dir: Path) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        spv = Path(tmp) / "out.spv"
        cmd = [str(glslc), "--target-env=vulkan1.0", "-O0", str(source), "-o", str(spv)]
        result = subprocess.run(cmd, capture_output=True, text=True)
        if result.returncode:
            raise RuntimeError(f"{source}:\n{result.stderr}")
        data = spv.read_bytes()
    words = struct.unpack(f"<{len(data) // 4}I", data)
    rows = [", ".join(f"0x{w:08x}" for w in words[i : i + 8]) for i in range(0, len(words), 8)]
    header = f"#pragma once\n#include <cstdint>\n\nconst uint32_t {source.stem}[] = {{\n  " + ",\n  ".join(rows) + "\n};\n"
    target = out_dir / f"{source.stem}.h"
    if not target.exists() or target.read_text() != header:
        target.write_text(header, newline="\n")


def main() -> int:
    src, out_dir = Path(sys.argv[1]), Path(sys.argv[2])
    out_dir.mkdir(parents=True, exist_ok=True)
    glslc = find_glslc()
    folders = (src / "d3d9", src / "dxvk")
    shaders = [p for f in folders for p in sorted(f.rglob("*")) if p.suffix in (".vert", ".geom", ".frag", ".comp")]
    with ThreadPoolExecutor(6) as pool:
        list(pool.map(lambda p: compile_shader(glslc, p, out_dir), shaders))
    print(f"[gen_dxvk_shaders] {len(shaders)} shaders -> {out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
