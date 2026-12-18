# Third-Party Notices

This project builds on and studies several open-source projects. Each component remains subject to its own copyright and license terms.

| Component / Reference | Upstream Author / Project | License | Local License File | How Used in `ff13-recomp` |
|---|---|---|---|---|
| Lifter base (`lift.py`) & CPU runtime heritage (`x86.h`) | Toby Tomkinson (`Skyrim_Android`) | Custom Open-Source / All Rights Reserved for binaries | [Skyrim_Android-LICENSE.txt](Skyrim_Android-LICENSE.txt) | Static lifter base imported by `tools/recomp/lift.py` (local `refs/Skyrim_Android`); design heritage for `runtime/cpu/` |
| Static recompilation & Win32/Bink HLE reference | sp00nz (`pcrecomp`) | MIT License | [pcrecomp-MIT.txt](pcrecomp-MIT.txt) | Read-only design reference for Win32/Bink/trace HLE patterns |
| Capstone Disassembly Engine | Capstone Project | BSD-3-Clause | *(installed via Python package `capstone`)* | Used at build/analysis time by `tools/recomp/` and `tools/verify/difftest.py` |
| Simple DirectMedia Layer 2 (SDL2 2.30.9) | Sam Lantinga (`libsdl-org/SDL`) | zlib License | [SDL2-zlib.txt](SDL2-zlib.txt) | Built out-of-tree (`libSDL2.so`) for Android windowing, Vulkan surface, AAudio/SDL2 audio, GameController, and multi-touch input |
| DXVK-Native 1.9.2b (`dxvk_d3d9`) | Philip Rebohle, Joshua Ashton & DXVK contributors | zlib/libpng License | *(referenced out-of-tree from `refs/Skyrim_Android/android/app/jni/dxvk`)* | Built out-of-tree (`libdxvk_d3d9.so`) to translate D3D9 calls from `d3d9_bridge` to Vulkan on Android ARM64 |
| `libadrenotools` & `linkernsbypass` | Billy Laws (`bylaws/libadrenotools`) | BSD-2-Clause | [libadrenotools-BSD-2-Clause.txt](libadrenotools-BSD-2-Clause.txt) | Vendored under `android/jni/third_party/libadrenotools/` for loading user-supplied Turnip/custom Vulkan drivers on Android ARM64 |
| `lsfg-vk-android` (`framegen`, `extract`, `volk`, `pe-parse`, `dxbc`) | `lsfg-vk` / FrankBarretta, Trail of Bits, Arseny Kapoulkine, DXVK contributors | MIT & zlib/libpng | [lsfg-vk-MIT.txt](lsfg-vk-MIT.txt) | Vendored under `android/jni/third_party/lsfgvk/` for optional Android Vulkan frame generation using the player's own `Lossless.dll` (no proprietary shaders included) |
