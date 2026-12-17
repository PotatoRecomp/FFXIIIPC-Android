# Third-Party Notices

This project builds on and studies several open-source projects. Each component remains subject to its own copyright and license terms.

| Component / Reference | Upstream Author / Project | License | Local License File | How Used in `ff13-recomp` |
|---|---|---|---|---|
| Lifter base (`lift.py`) & CPU runtime heritage (`x86.h`) | Toby Tomkinson (`Skyrim_Android`) | Custom Open-Source / All Rights Reserved for binaries | [Skyrim_Android-LICENSE.txt](Skyrim_Android-LICENSE.txt) | Static lifter base imported by `tools/recomp/lift.py` (local `refs/Skyrim_Android`); design heritage for `runtime/cpu/` |
| Static recompilation & Win32/Bink HLE reference | sp00nz (`pcrecomp`) | MIT License | [pcrecomp-MIT.txt](pcrecomp-MIT.txt) | Read-only design reference for Win32/Bink/trace HLE patterns |
| Capstone Disassembly Engine | Capstone Project | BSD-3-Clause | *(installed via Python package `capstone`)* | Used at build/analysis time by `tools/recomp/` and `tools/verify/difftest.py` |

## Planned Dependencies (M3–M5)
License texts must be added to `LICENSES/` before vendoring or linking any new third-party dependency (for example: DXVK-Native, SDL2, FFmpeg, `libadrenotools`).
