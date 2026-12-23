# `tools/build/`

Permanent host Windows x64, Android ARM64 NDK, and code/shader generation build scripts:

- `build_win.ps1` — Configure, build, and optionally PGO/ThinLTO-optimize the Windows x64 host executable under `build/win/`
- `build_android.ps1` — Configure, cross-compile `arm64-v8a` native libraries (`-O2`, `-ThinLto`, `-PgoProfile`, and `-ArmV80` for phones with an ARMv8.0 CPU), generate `BuildConfig.java`, and package/sign Release, Beta (`-Beta`), or Closed Test Track (`-BetaTrack`) APKs under `build/android/`
- `gen_d3d9_bridge.py` — Generate 32-to-64 COM vtable wrappers (`runtime/graphics/d3d9_bridge_gen.cpp`) for the 15 D3D9 interfaces
- `gen_fsr_spv.py` — Compile AMD FidelityFX FSR 1.0 GLSL shaders (`android/jni/shaders/`) into `android/jni/ff13_fsr_spv.h` via NDK `glslc`
