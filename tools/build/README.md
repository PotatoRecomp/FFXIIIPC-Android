# `tools/build/`

Reserved for permanent host Windows (M2+) and Android ARM64 NDK (M4+) build, CMake flag, and staging driver scripts:

- `build_win.ps1` (M2) — Configure, build, and run Windows x64 host target under `build/win/`
- `build_android.ps1` (M4) — Configure, build, and stage `arm64-v8a` native libraries under `build/android/` and `build/android-native/`
- `NativeBuildFlags.ps1` (M2/M4) — Shared CMake/Clang compiler flags for lifted C chunks and runtime targets
