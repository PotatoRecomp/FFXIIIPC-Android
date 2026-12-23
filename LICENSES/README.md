# `LICENSES/`

License texts and third-party copyright notices for components referenced or used by `ff13-recomp`.

## Contents

| File | Description |
|---|---|
| `THIRD-PARTY-NOTICES.md` | Inventory of upstream references, libraries, and attribution requirements |
| `Skyrim_Android-LICENSE.txt` | Upstream license notice from `refs/Skyrim_Android/LICENSE.md` (Toby Tomkinson) |
| `pcrecomp-MIT.txt` | Upstream MIT license from `refs/pcrecomp/LICENSE` (sp00nz) |

## Notes
- **Project Root License:** GNU General Public License v3.0 (`GPL-3.0-only`), full text in [`../LICENSE`](../LICENSE). It covers this project's own code. The components listed in `THIRD-PARTY-NOTICES.md` keep their upstream licenses.
- **Files derived from `Skyrim_Android`:** `runtime/cpu/{x86.h,fpu.c,lift_prelude.h}`, `runtime/com/xaudio2.c`, `tools/build/gen_d3d9_bridge.py` with its output `runtime/graphics/{d3d9_bridge_gen.cpp,d3d9_ifaces.h}`, and `tools/recomp/discover.py`. Upstream does not name a standard open-source license for its source code, so these files stay under the upstream terms until its author permits GPLv3 or they are rewritten.
- **Game Assets & Executable:** *Final Fantasy XIII* (`ffxiiiimg.exe`, `white_*.win32.bin`, `.wmp`, `.sdat`) is copyright Square Enix. No game files, recompiled game C code, or compiled binaries containing lifted game code are stored or distributed in this repository.
