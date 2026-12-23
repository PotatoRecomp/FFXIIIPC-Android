# Third-Party Notices

`ff13-recomp` itself is licensed under the GPLv3 (see [`../LICENSE`](../LICENSE)). The components below keep their own licenses, all of which allow use in a GPLv3 program.

## Part of the source or the APK

| Component | Author | License | How it is used |
|---|---|---|---|
| DXVK-Native 1.9.2b (`libdxvk_d3d9.so`) | Philip Rebohle, Joshua Ashton and DXVK contributors | zlib/libpng, [DXVK-zlib.txt](DXVK-zlib.txt) | Translates Direct3D 9 to Vulkan on Android. Built from the official sources. **Altered:** `android/jni/dxvk_patches/` holds our changed copies of DXVK files, our additions, and a patch for the other files. |
| Direct3D 9 headers in DXVK-Native | Jason Edmeades and the Wine project | LGPL-2.1-or-later | Declarations only, at compile time |
| Vulkan headers | The Khronos Group | Apache-2.0 | Declarations only, at compile time |
| SDL2 2.30.9 (`libSDL2.so`, `org.libsdl.app`) | Sam Lantinga and SDL contributors | zlib, [SDL2-zlib.txt](SDL2-zlib.txt) | Window, input and audio on Android. Unmodified. |
| `libadrenotools`, `linkernsbypass` | Billy Laws | BSD-2-Clause, [libadrenotools-BSD-2-Clause.txt](libadrenotools-BSD-2-Clause.txt) | Loads the player's own Vulkan driver. In `android/jni/third_party/libadrenotools/`. |
| `lsfg-vk-android` with `volk`, `pe-parse` and the DXVK shader compiler | `lsfg-vk` / FrankBarretta, Arseny Kapoulkine, Trail of Bits, DXVK contributors | MIT and zlib/libpng, [lsfg-vk-MIT.txt](lsfg-vk-MIT.txt) | Optional frame generation with the player's own `Lossless.dll`. In `android/jni/third_party/lsfgvk/`. No proprietary shaders are included. |
| FidelityFX Super Resolution 1.0 | Advanced Micro Devices, Inc. | MIT, [FidelityFX-FSR-MIT.txt](FidelityFX-FSR-MIT.txt) | `android/jni/shaders/fsr_easu.frag` and `fsr_rcas.frag` implement its EASU and RCAS passes. |
| XRC (`ps4star/XRC`) | ps4star | Unlicense (public domain), [XRC-Unlicense.txt](XRC-Unlicense.txt) | Faster versions of game functions, adapted in `runtime/loader/xrc_bvh_simd_overrides.c`, `xrc_crt_zlib_overrides.c` and `xrc_compat.h`. |

## Used while building

| Component | Author | License | How it is used |
|---|---|---|---|
| Capstone | Capstone project | BSD-3-Clause | Disassembler for `tools/recomp/` and `tools/verify/`, installed as a Python package |

## Read as a reference

No code of these projects is part of `ff13-recomp`.

| Project | Author | License | What we learned from it |
|---|---|---|---|
| `Skyrim_Android` | Toby Tomkinson | Own terms | How a recompiled 32-bit Windows game can run on Android: CPU state in a C struct, a 4 GiB memory window, Direct3D 9 through DXVK. |
| `pcrecomp` | sp00nz | MIT, [pcrecomp-MIT.txt](pcrecomp-MIT.txt) | Patterns for replacing Win32 and Bink functions |

Early versions of `ff13-recomp` used the lifter of `Skyrim_Android` and code derived from its CPU helpers, audio mixer, heap, Direct3D 9 bridge and its generator, function discovery and some runtime helpers, and were built with its copy of DXVK. All of it was replaced by our own implementation on 23 December 2026, written from the Intel, Microsoft and DirectX SDK documentation and from the recorded behaviour of the old code, which it reproduces. It is a rewrite checked by equivalence tests, not a formal clean-room process. The old code was also removed from the Git history.
