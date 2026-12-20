# Changelog

All notable changes to `ff13-recomp` are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/). Every notable change or commit must add an entry under `[Unreleased]` (or the active milestone/release heading).

---

## [Unreleased] — Beta 13 (LSFG Zero-Leak Per-Slot Pool & Smooth Pacing, Unified Single-Gate Settings + Restart Warnings & `RadialBlur` Live-Toggle Fix)

> **Scope note:** Addresses all Beta 10–12 field reports packaged into **Beta 13 (`versionCode 13`, `ff13-beta13-android-arm64.apk`)**, verified live on Redmi Note 10 Pro (`2209116AG`, Adreno 618, System Stock Vulkan 1.1).

### Added
- **Unified Single-Gate Settings Architecture (Storage + UI) & Mandatory Restart Warnings ([AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java), [SettingsPanel.java](android/app/src/main/java/com/shiinobu/ff13/SettingsPanel.java), [SettingsDialog.java](android/app/src/main/java/com/shiinobu/ff13/SettingsDialog.java), [LauncherActivity.java](android/app/src/main/java/com/shiinobu/ff13/LauncherActivity.java), [FF13Activity.java](android/app/src/main/java/com/shiinobu/ff13/FF13Activity.java), [FF13Log.java](android/app/src/main/java/com/shiinobu/ff13/FF13Log.java)):**
  - Replaced deprecated cross-process `SharedPreferences` (`MODE_MULTI_PROCESS`) with an atomic file-backed `CrossProcessStore` (`files/ff13_settings.properties`, auto-migrated from legacy prefs, mtime+length live reload across `main` / `:game` / `:precompile`, atomic `.tmp.<pid>` + `sync()` + `renameTo()`), eliminating Launcher ↔ In-Game settings desyncs.
  - Built shared `SettingsPanel` controller used by both `LauncherActivity` (removing ~300 lines of duplicated cards) and `SettingsDialog`, featuring unmistakable high-contrast emerald `ON` / dark-slate `OFF` pill toggles, `ACTIVE: DEFAULT / PERFORMANCE / ULTRA RAW / CUSTOM` preset badges, an amber `PostFX Master is OFF` banner that dims its 4 bypassed child toggles (`Bloom`, `DOF`, `Blur`, `VolLight`), and `LIVE` / `RESTART` pill tags.
  - Added `RestartSnapshot` tracking from `FF13Activity.onCreate()`, a persistent amber top banner (`⚠ Restart required to apply: <list> [Restart Now]`) across all Quick Menu tabs, and a mandatory `Restart Required` confirmation modal when clicking `Resume` with pending restart-only changes.
  - Added `FpsCap=` and `Preset=` to `FF13Log.deviceBanner()` and `[d3d9] fps_cap` runtime logging.

### Fixed
- **Fatal LSFG Memory Leak (`+7.56 MB/s` on ARM Mali) & Smooth MAILBOX Frame Pacing ([commandpool.hpp](android/jni/third_party/lsfgvk/framegen/include/core/commandpool.hpp), [commandpool.cpp](android/jni/third_party/lsfgvk/framegen/src/core/commandpool.cpp), [commandbuffer.hpp](android/jni/third_party/lsfgvk/framegen/include/core/commandbuffer.hpp), [v3.1p_include/v3_1p/context.hpp](android/jni/third_party/lsfgvk/framegen/v3.1p_include/v3_1p/context.hpp), [v3.1p_src/context.cpp](android/jni/third_party/lsfgvk/framegen/v3.1p_src/context.cpp), [v3.1_include/v3_1/context.hpp](android/jni/third_party/lsfgvk/framegen/v3.1_include/v3_1/context.hpp), [v3.1_src/context.cpp](android/jni/third_party/lsfgvk/framegen/v3.1_src/context.cpp), [ff13_lsfg.cpp](android/jni/ff13_lsfg.cpp)):**
  - Root cause: `lsfgvk` `Context::present()` allocated 2 `VkCommandBuffer`s + `VkSemaphore` + `VkFence` every frame from a single `VkCommandPool` without ever calling `vkResetCommandPool()`, leaking ~`7.56 MB/s` of command-stream arena pages on Mali until device freeze.
  - Moved a dedicated `Core::CommandPool` into each of the 8 `RenderData` ring slots (declared before command buffers for LIFO destruction), pre-allocated `cmdBuffer1`, `cmdBuffers2`, `internalSemaphores`, and `completionFences` once in both constructors, and recycled each slot via `fence.wait()` + `fence.reset()` + `commandPool.reset()` (`vkResetCommandPool`, zero per-frame Vulkan allocations/frees, without `TRANSIENT_BIT` for Adreno/Mali 1.1 safety).
  - Replaced the binary `workOutsideNs >= 4ms` pacing cliff (`0.0ms <-> 13.0ms` oscillation) in `ff13_lsfg.cpp` with a continuous pacing ramp bounded by `workerWaitNs` and a `3.5 ms` minimum MAILBOX separation floor.
- **Live Preset Toggle `SIGSEGV (0x0C0C0C19)` in `RadialBlur::IsActive` & Mid-Frame Race ([rt.h](runtime/loader/rt.h), [crt_overrides.c](runtime/loader/crt_overrides.c), [d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp)):**
  - Buffered live `g_rt_gfx` mutations in `g_rt_gfx_pending` and latched them atomically at frame boundaries via `rt_gfx_latch_frame()` from `on_present_completed()`, deduplicated `[gfx] opts:` logs, and added pointer-bounds guards in `rt_wrap_CC37A0` (`RadialBlur::IsActive`).
  - Updated `bc_probe_mode_for()` in `d3d9_bridge.cpp` to query `CheckDeviceFormat(DXT1 / ETC2)` before texture creation, eliminating spurious `err: D3D9: Cannot create texture` log entries on Stock Vulkan.

### Verified (Live Redmi `2209116AG` Beta 13)
- **Build:** `tools/build/build_android.ps1 -LiftedOpt -O2 -ThinLto -PgoProfile ".../ff13_android.profdata" -LiftedJobs 3 -Beta -BetaNumber 13` (`exit code 0`, `ff13-beta13-android-arm64.apk`, `137.43 MB`, `versionCode 13`, v3-signed).
- **Live on Redmi `2209116AG` (Adreno 618, System Stock Vulkan `1.1.128`, `1024×576`, `Save Data 01` Hanging Edge 3D):**
  - **LSFG Zero-Leak & Smooth Pacing:** 60s 3D soak test & 13+ min (`27,420+` frames) held `TOTAL PSS` flat (`763–787 MB`, `0 MB/s` climb); Title `pace=4.1–5.7 ms` (`100.4–116.8 fps`), 3D Hanging Edge `Default` `pace=3.5–4.7 ms` (`39.9–40.4 fps` from `19.9–20.1 FPS` native), and live `LSFG 2x -> Off -> 2x` toggle completed with `0` `VK_ERROR_DEVICE_LOST` / `0` freeze.
  - **Runtime & Single-Gate UI:** Live `Ultra Raw -> Default` preset switch in 3D Hanging Edge passed with `0` crash (`RadialBlur` fix verified); `app_process64_d3d9.log` recorded `0` `Cannot create texture` errors; Restart Required top banner + `Resume` modal triggered on `Resolution` and `Shadow Map Size` edits; cross-process `:game -> main` Launcher sync confirmed `Preset=Default LSFG=2x`.

---

## [Beta 12] — 2026-12-20 (LSFG `error -2` Pyramid Clamp & Slab Suballocator Hardening + FP16 Pixel Shaders v2 Visual Fix)

> **Scope note:** Covers all changes from the **LSFG hardening pass** through the **FP16 v2 visual fix** packaged into **Beta 12 (`versionCode 12`, `ff13-beta12-android-arm64.apk`)**, verified live on Redmi Note 10 Pro (`2209116AG`, Adreno 618, System Stock Vulkan 1.1).

### Fixed
- **LSFG `VK_ERROR_OUT_OF_DEVICE_MEMORY (-2)` at `432p`/`480p` + `Flow Scale 25%`, Slab Suballocator & 6 Core `lsfgvk` Bugs ([ff13_lsfg.cpp](android/jni/ff13_lsfg.cpp), [image.cpp](android/jni/third_party/lsfgvk/framegen/src/core/image.cpp), [image.hpp](android/jni/third_party/lsfgvk/framegen/include/core/image.hpp), [buffer.hpp](android/jni/third_party/lsfgvk/framegen/include/core/buffer.hpp), [descriptorpool.cpp](android/jni/third_party/lsfgvk/framegen/src/core/descriptorpool.cpp), [lsfgvk/framegen/src/core/*.cpp](android/jni/third_party/lsfgvk/framegen/src/core/), [v3.1_src](android/jni/third_party/lsfgvk/framegen/v3.1_src/), [v3.1p_src](android/jni/third_party/lsfgvk/framegen/v3.1p_src/)):**
  - Clamped all LSFG optical-flow pyramid image extents to `>= 1×1` (`(extent.width >> i) ? ... : 1u`) across `image.cpp` and `v3.1`/`v3.1p` `{beta,mipmaps}.cpp`, fixing the root cause of `naaaa_7`'s Beta 10 `error -2` crash where `432p`/`480p` at `25%` flow scale produced `27 >> 5 == 0` / `30 >> 5 == 0` -> zero-sized `vkAllocateMemory(0)`.
  - Added `findSafeImageMemoryType()` to skip `VK_MEMORY_PROPERTY_PROTECTED_BIT` and `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT` memory types (with safe fallback) and implemented a `weak_ptr`-tracked `ImageMemorySlab` suballocator (`16 MiB` -> `8 MiB` -> dedicated fallback, `>= 4096 B` alignment) that collapses `150–250` per-image `vkAllocateMemory` kernel BOs down to `1–2` slabs.
  - Fixed Vulkan destruction ordering in `image.hpp` and `buffer.hpp` (`memory` before `image`/`buffer` before `view` for strict LIFO `vkDestroyImageView -> vkDestroyImage -> vkFreeMemory`), right-sized `DescriptorPool` (`16,384 -> 512` sets, `4,096×4 -> 1,024×4` descriptors), made `v3.1`/`v3.1p` `initialize()`/`finalize()` exception-safe with full rollback (preventing permanent LSFG wedge after a failed init), and fixed missing `delete ptr;` host heap leaks across all 13 `framegen/src/core/*.cpp` `shared_ptr` deleters.
  - Updated `ff13_lsfg.cpp` to distinguish OOM (`error -2`) from SPIR-V 1.6 incompatibility, auto-fallback `LSFG 3.1 -> 3.1P` on OOM without falsely downgrading SPIR-V version, and log full `(lsfg=WxH mult flow)` context in `Logs/lsfg.log`.
- **FP16 Pixel Shaders v2 Visual Oversaturation Fix ([dxso_compiler_mali.cpp](android/jni/dxvk_patches/dxso_compiler_mali.cpp), [AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java)):**
  - Live Redmi 3D verification of Beta 11's initial `FF13_DXVK_FP16=1` pass exposed oversaturated neon-red hair and neon-green metallic glints on Lightning caused by relaxing transcendental EFU ops and float comparisons to FP16.
  - Preserved `OpExtInst` transcendentals (`Pow`, `Exp2`, `Log2`, `Sqrt`, `InverseSqrt`, `Sin`, `Cos`, `Normalize`, `Cross`, `Reflect`), all non-safe `OpExtInst` operands, and float comparison operands (`OpFOrd*`/`OpFUnord*`) at highp FP32, and bumped `shaderConfigSignature()`'s FP16 suffix from `:fp16=1` to `:fp16=2` so existing FP16 caches re-compile once without invalidating FP32 caches.

### Verified (Isolated Checks & Live Redmi `2209116AG` Beta 12)
- **Isolated checks:** 30/30 LSFG pyramid extents (`240p..720p × 25%..100%` all `>= 1×1`), slab suballocator (`150 -> 1` slab, `250 -> 2` slabs), and `findSafeImageMemoryType()` (`exit code 0`).
- **Build:** `tools/build/build_android.ps1 -LiftedOpt -O2 -ThinLto -PgoProfile ".../ff13_android.profdata" -LiftedJobs 3 -Beta -BetaNumber 12` (`exit code 0`, `ff13-beta12-android-arm64.apk`, `versionCode 12`, v3-signed).
- **Live on Redmi `2209116AG` (Adreno 618, System Stock Vulkan `1.1`, `1024×576`, `Save Data 01` Hanging Edge 3D):**
  - **LSFG `2x` · `432p` (`768×432`) · `Flow Scale 25%`:** `LSFG 3.1P` initialized cleanly in `1.56 s` with **`0` `error -2`**, output **`70.4 fps` avg (`LSFG 75` HUD, `lsfg_gpu=20.16 ms`)**, clean interpolated frames, and only **`+23.7 MB` Graphics RAM overhead** (`189.6 MB -> 213.3 MB`).
  - **FP16 Pixel Shaders v2 (`FF13_DXVK_FP16=1`, `Full-v5[027a4144]`):** `6,709/6,709` pipelines compiled in `130 s` (`0` shader/SPIR-V errors); live 3D Hanging Edge ran at **`37.0–39.6 FPS`** with natural pink Lightning hair and dark metallic gunblade hilt (100% visually identical to FP32).

---

## [Beta 11] — 2026-12-20 (Draw Distance v2, Experimental FP16 Pixel Shaders & 100.00% Shader Pipeline Coverage + Low-RAM `:precompile`)

> **Scope note:** Consolidates **Draw Distance v2**, the initial **Experimental FP16 Pixel Shaders** opt-in toggle, **100.00% SM3.0 shader scanner & `6,709`-entry seed coverage**, **OOM-proof Hybrid `:precompile`**, and the **Mesa PanVK** auto-preset fix.

### Added
- **Draw Distance v2 Live Prop/Object Culling ([crt_overrides.c](runtime/loader/crt_overrides.c), [rt.h](runtime/loader/rt.h), [platform_sdl.c](runtime/platform/platform_sdl.c), [FF13Activity.java](android/app/src/main/java/com/shiinobu/ff13/FF13Activity.java), [AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java), [LauncherActivity.java](android/app/src/main/java/com/shiinobu/ff13/LauncherActivity.java), [SettingsDialog.java](android/app/src/main/java/com/shiinobu/ff13/SettingsDialog.java)):**
  - Implemented `near_dist_sq` safe prop/object culling with 5 live presets (`Full / High / Med / Low / ULow`, no restart required) while preserving floor, walls, skybox, and characters.
- **Experimental FP16 Pixel Shaders Toggle ([dxso_compiler_mali.cpp](android/jni/dxvk_patches/dxso_compiler_mali.cpp), [AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java), [FF13Activity.java](android/app/src/main/java/com/shiinobu/ff13/FF13Activity.java), [LauncherActivity.java](android/app/src/main/java/com/shiinobu/ff13/LauncherActivity.java), [SettingsDialog.java](android/app/src/main/java/com/shiinobu/ff13/SettingsDialog.java)):**
  - Added opt-in `FF13_DXVK_FP16=1` SPIR-V `DecorationRelaxedPrecision` pass with backward highp tainting for UV/dref/depth/FragCoord/`OpFDiv`/`OpPhi`/`OpBitcast`/`OpIsNan`/`OpIsInf` (superseded by Beta 12's FP16 v2 transcendental/comparison fix).
- **Expanded `6,709`-Pipeline Seed Cache & `Full-v5` Marker ([ff13_seed.dxvk-cache](android/app/src/main/assets/ff13_seed.dxvk-cache), [AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java)):**
  - Losslessly merged Rara's Beta 10 state cache (`+796` unique pipelines, `+5 VS`, `+103 PS`) into `assets/ff13_seed.dxvk-cache` -> **`6,709` unique valid DXVK v10 entries (`1,734,523 B`, `0` duplicates, `0` SHA-1 errors)** and bumped `precompileMarkerPrefix()` to `Full-v5[`.

### Fixed
- **100.00% SM3.0 Shader Coverage in Built-In Scanner ([ff13_shader_scanner.cpp](runtime/graphics/ff13_shader_scanner.cpp)):**
  - Added `sys/white_scru.win32.bin` (`730 MB`, `3,783` battle/enemy/event SM3.0 shaders previously skipped) under `FF13_SCAN_SYS`.
  - Replaced comment-stripped 64-bit hash dedup with 128-bit full-bytecode `FullShaderKey` (preserving distinct DXVK SHA-1 keys that differ only in `CTAB` comments).
  - Increased zlib read window from `4 MiB` (reload `< 512 KiB`) to `8 MiB` (reload `< 4 MiB`), eliminating truncation of `3,453` compressed packs (including `95` real gameplay pixel shaders) and lifting seed coverage from `63.5%` to **`100.00%` (`47/47 VS`, `858/858 PS`, `6,709/6,709` pipelines)**.
- **Low-RAM `:precompile` OOM Elimination & `O(c²)` Dedup ([dxvk_state_cache_custom.cpp](android/jni/dxvk_patches/dxvk_state_cache_custom.cpp), [dxvk_graphics_async.cpp](android/jni/dxvk_patches/dxvk_graphics_async.cpp), [dxvk_precompile.cpp](android/jni/dxvk_patches/dxvk_precompile.cpp), [dxvk_pipecache_custom.cpp](android/jni/dxvk_patches/dxvk_pipecache_custom.cpp), [ShaderPrecompileActivity.java](android/app/src/main/java/com/shiinobu/ff13/ShaderPrecompileActivity.java)):**
  - Deduplicated `m_pipelineMap` in `readCacheFile()` (`6,709 -> 891` shader combos, eliminating `1,034,061` redundant `compilePipeline` calls), added duplicate-registration guard in `registerShader()`, switched progress counters to actual pipeline entries (`0 -> 6,709`) with periodic `VkPipelineCache` flush every `256` entries, immediately destroyed transient driver `VkPipeline` handles during `FF13_PRECOMPILE_MODE=1` (keeping lightweight tombstones while retaining compiled binaries in `VkPipelineCache`), streamed the Hybrid `onFound` shader filter (`~75 MB -> ~3 MB`), bypassed the anti-shrink guard during `:precompile` (`sz >= 4096`), and added `FF13_PRECOMPILE_LOW_RAM=1` (2 scanner/compiler threads on `ActivityManager.isLowRamDevice()` or `<= 4,608 MB` RAM).
- **Mesa PanVK Forced Into Proprietary Mali Safe Preset ([d3d9_options_custom.cpp](android/jni/dxvk_patches/d3d9_options_custom.cpp)):**
  - Removed `|| (vendorId == 0x13B5)` from `isMaliGpu` so open-source Mesa **PanVK** (`Mali-G615 MC2`) is no longer forced into the slow proprietary ARM Mali safe preset (`floatEmulation=1, strictPow=1, lenientClear=0, invariantPosition=1, forceSamplerTypeSpecConstants=1`).

### Verified (Isolated Checks & Live Redmi `2209116AG`)
- **Isolated checks:** C++ `ff13_shader_scanner.cpp` vs all 56 `white_data` archives + `ff13_seed.dxvk-cache`: `files=56, packs=21,716, seen=72,651, uniq_vs=183, uniq_ps=21,314`, **`VS=47/47, PS=858/858, entries=6,709/6,709 (100.00%)`** (`exit code 0`); Windows x64 host build (`exit code 0`).
- **Live on Redmi `2209116AG` (Adreno 618, System Stock Vulkan `1.1`, `1024×576`):**
  - Lossless seed auto-merge: `1,541,640 B -> 1,734,523 B` (`6,709` valid entries).
  - Hybrid `Full-v5[b6f9af70]` `:precompile`: `registered VS=47 PS=858, skipped unused=20,592`, **`6,709/6,709` pipelines compiled in `108 s`** (`vk_pipeline_cache_7152dad1.bin` `44.3 MB`), scan peak `229.5 MB PSS` and **compile-phase peak only `167.6 MB PSS` (`214.1 MB RSS`)** (vs Beta 10 `289.3 MB PSS` for `3,567` pipelines).
  - Live `Save Data 01` Hanging Edge 3D: **`37.8–39.4 FPS`** (`Full` draw distance, `665 MB` PSS, `37°C`) -> **`38.5–41.7 FPS`** (`ULow` live toggle `dd=4`, zero missing floor/skybox/characters).

---

## [Beta 5–10] — 2026-12-20 (XRC Overrides, Mali/PanVK Hardening, Vulkan 1.1 LSFG, 1:1 Swapchain Scaling, `VS texldl` SPIR-V Fix, 5,913-Entry Seed Cache & Low-RAM Hybrid Pre-Compile)

> **Scope note:** Consolidates field fixes and optimizations across **Beta 5 through Beta 10 (`versionCode 10`, `ff13-beta10-android-arm64.apk`)** driven by real-device ARM Mali (`Mali-G57 MP1` UNISOC T606 / `Mali-G57 MC2` Helio G99, Android 13–16) and Adreno 618 tester logs.

### Added
- **88 XRC BVH/SIMD/CRT/Zlib Overrides & Camera-Cut Shadow Refresh ([xrc_bvh_simd_overrides.c](runtime/loader/xrc_bvh_simd_overrides.c), [xrc_crt_zlib_overrides.c](runtime/loader/xrc_crt_zlib_overrides.c), [xrc_compat.h](runtime/loader/xrc_compat.h), [crt_overrides.c](runtime/loader/crt_overrides.c), [overrides.json](config/ff13/overrides.json), [lift_summary.json](config/reports/lift_summary.json), [CMakeLists.txt](CMakeLists.txt), [android/jni/CMakeLists.txt](android/jni/CMakeLists.txt)):**
  - Ported 88 verified BVH/SIMD/CRT/zlib hot-function overrides adapted from `ps4star/XRC` into portable C/NEON/SSE2 (`xrc_bvh_simd_overrides.c`, `xrc_crt_zlib_overrides.c`, `xrc_compat.h`) and re-lifted impacted chunks.
  - Added `rt_gfx_notify_camera_cut()` in `crt_overrides.c` so Half-Rate Shadows immediately refresh across cutscene hard camera cuts without single-frame shadow lag.
- **Expanded 5,913-Pipeline Seed Cache, Lossless Auto-Merge & `Share Log` Cache Bundling ([ff13_seed.dxvk-cache](android/app/src/main/assets/ff13_seed.dxvk-cache), [AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java), [FF13Log.java](android/app/src/main/java/com/shiinobu/ff13/FF13Log.java), [LauncherActivity.java](android/app/src/main/java/com/shiinobu/ff13/LauncherActivity.java)):**
  - Merged and SHA-1-deduplicated `assets/ff13_seed.dxvk-cache` from `1,615` (`415 KB`) to **`5,913` unique pipelines** (`1.53 MB`, `3.65×` coverage) incorporating Chapter 1 Mali/Adreno state-cache records.
  - Upgraded `seedDxvkStateCacheIfNeeded()` to perform lossless DXVK v10 deduplicating merges (`existing + seed`, guarded by `.seed_merged_tag`) so existing users gain all new seed pipelines without losing their own discovered entries.
  - Added `Logs/lsfg.log` and `Cache/Dxvk/app_process64.dxvk-cache` (`<= 16 MiB`) to `FF13Log.shareLogZip()`, added `TBDR=` & `Cfg=` to the device banner, surfaced **Texture Detail (Mipmap LOD Bias)** in `LauncherActivity`, and gated `EXTRA_RESTART` behind `needsFirstTimePrecompile()`.

### Fixed
- **ARM Mali `r49p1`/`r54p1` `VK_ERROR_INITIALIZATION_FAILED (-3)` on `VS_ff711023... + FS_785e7b06...` ([dxso_compiler_mali.cpp](android/jni/dxvk_patches/dxso_compiler_mali.cpp)):**
  - Disassembly of `VS_ff7110234213076d386da852ac2e000a0c0dacd5` (`white_imgu.win32.bin`) revealed an `8×8` `texldl` vertex-texture-fetch (`vfxDepthMap`) lens-flare occlusion shader. Upstream DXVK 1.9.2b only emitted `m_ps.samplerTypeSpec` in `emitPsInit()`, yet `emitDclSampler()` / `emitTextureSample()` did not restrict `forceSamplerTypeSpecConstants` to `DxsoProgramType::PixelShader`, emitting illegal SPIR-V ID `0` (`OpBitFieldUExtract ... %0`) in vertex shaders. Restricted implicit sampler spec-constant dispatch strictly to Pixel Shaders.
- **PanVK Blackscreen & 2 GB RAM Bloat, Mali G99-Stable Auto-Preset & Adreno Proprietary Guard ([dxvk_adapter_ahb.cpp](android/jni/dxvk_patches/dxvk_adapter_ahb.cpp), [dxvk_precompile.cpp](android/jni/dxvk_patches/dxvk_precompile.cpp), [d3d9_options_custom.cpp](android/jni/dxvk_patches/d3d9_options_custom.cpp), [dxvk_graphics_async.cpp](android/jni/dxvk_patches/dxvk_graphics_async.cpp)):**
  - Gated PanVK (`driverID == 20`) off experimental 4-part GPL onto proven Hybrid monolithic pipelines unless `FF13_DXVK_GPL_FORCE=1`.
  - Applied the Helio G99-stable D3D9 preset automatically for proprietary ARM Mali GPUs (`strictPow=1, floatEmulation=1, lenientClear=0, forceSamplerTypeSpecConstants=1, maxFrameLatency=2, invariantPosition=1`), while forcing `forceSamplerTypeSpecConstants=0` on Qualcomm Adreno proprietary Vulkan 1.1 to guard `QGLCCompileToIRShader`.
  - Added `NullStreamIdx` (`binding >= 16 && stride == 0`) retry with `VkResult` logging in `dxvk_graphics_async.cpp`.
- **Looping `Re-compile required` (`Cfg` Hash Flip-Flop) & Schema Migration ([AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java), [ShaderPrecompileActivity.java](android/app/src/main/java/com/shiinobu/ff13/ShaderPrecompileActivity.java)):**
  - Rewrote `shaderConfigSignature()` to parse and hash **only** DXSO shader-affecting keys (`strictPow`, `floatEmulation`, `forceSamplerTypeSpecConstants`, `invariantPosition`, `longMad`, `alphaTestWiggleRoom`, `deviceLocalConstantBuffers`, `shaderModel`), so changing `dxvk.numCompilerThreads`, `d3d9.maxFrameLatency`, `d3d9.lenientClear`, `d3d9.presentInterval`, comments, or whitespace never invalidates the pre-compile marker (`Full-v4`).
  - Added `PREFS_SCHEMA_VERSION = 5` (`migrateAutoDxvkConfToV5()`) to re-sync stale auto-generated `Config/dxvk.conf` files without touching manual edits or `dxvk_override.conf`.
- **Low-RAM Hybrid `:precompile` (`-76%` Peak PSS) & Duplicate Entry Guard ([dxvk_precompile.cpp](android/jni/dxvk_patches/dxvk_precompile.cpp), [dxvk_state_cache_custom.cpp](android/jni/dxvk_patches/dxvk_state_cache_custom.cpp)):**
  - Filtered Hybrid `:precompile` shader compilation against keys actually referenced in `DxvkStateCache` (`ff13_dxvk_state_cache_needs_shader()`), skipping `~94–97%` unused shaders (`13,847 / 14,237`), releasing raw bytecode buffers immediately after registration, deduplicating entries on load via `entry.hash = hash`, capping Hybrid pre-compile workers to `4`, and skipping eager runtime re-queuing when `FF13_HYBRID_PREWARMED=1` (`0` workers, writer active).
- **D3D9 Bridge Prewarm Cooldown Underflow, Mipmap Preservation & Safe Partial Lock ([d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp)):**
  - Fixed unsigned underflow in `on_present_completed()` (`present_us` duration -> `d3d_now_us()` monotonic timestamp) and lowered default `FF13_SHADER_PREWARM_MS` to `400 ms`.
  - Kept `D3DTEXF_POINT` (never `D3DTEXF_NONE`) in `Fastest` texture filter so mipmapping stays active, enforced `D3DSAMP_MIPMAPLODBIAS` on active 3D texture stages even when Crystal Tools omits explicit sampler-state calls, and stopped injecting `D3DLOCK_NOOVERWRITE` on partial vertex/index buffer locks that lacked the flag.
- **1:1 Swapchain Surface Sizing, Image Count Cap & Vulkan 1.1 LSFG Compatibility ([FF13Activity.java](android/app/src/main/java/com/shiinobu/ff13/FF13Activity.java), [vulkan_presenter_lsfg.cpp](android/jni/dxvk_patches/vulkan_presenter_lsfg.cpp), [ff13_lsfg.cpp](android/jni/ff13_lsfg.cpp), [lsfgvk](android/jni/third_party/lsfgvk/)):**
  - Matched `SurfaceView` fixed buffer size (`setFixedSize`) to internal render resolution when FSR is off (avoiding `2176×1224` swapchains at `240p/360p/576p`) and stopped bumping `minImageCount + 1` when mobile drivers already mandate `>= 4` swapchain images.
  - Added SPIR-V `1.3` + `Logical GLSL450` memory-model fallback for Vulkan 1.1 devices, `VK_FORMAT_R8_UNORM` storage-image support check, and `Logs/lsfg.log` diagnostics in `libff13_gpu_lsfg.so`.

### Verified (Isolated Checks & Live Redmi `2209116AG` Beta 10)
- **Isolated checks:** `VS_ff711023...` / `FS_785e7b06...` SM3.0 disassembly via `d3dcompiler_47.dll` (`hr=0x00000000`, `exit code 0`); SHA-1 audit of `assets/ff13_seed.dxvk-cache` (`5,913` unique entries, `0` dupes, `0` corrupt, `exit code 0`).
- **Build:** `tools/build/build_android.ps1 -LiftedOpt -O2 -ThinLto -PgoProfile ".../ff13_android.profdata" -LiftedJobs 3 -Beta -BetaNumber 10` (`exit code 0`, `ff13-beta10-android-arm64.apk`, `137.04 MB`, v3-signed).
- **Live on Redmi `2209116AG` (Adreno 618, System Stock Vulkan `1.1`, `1024×576`):**
  - Lossless seed auto-merge: `existing=1770 (uniq=1724) -> merged=5913 (1529623 B)`.
  - Hybrid `:precompile`: `registered VS=38 PS=352, skipped unused=13847` (`0.31 s`), compiled **`3,567` pipelines** (`74 s`, `vk_pipeline_cache_7152dad1.bin` `19.22 MB`, marker `Full-v4[b6f9af70]`), **peak `:precompile` PSS `289.3 MB`** (down `-76%` from `1,223 MB` in Beta 9).
  - Live `FF13Activity`: `DXVK: Read 5913 valid state cache entries`, `TBDR render-pass opt: ON`, **`59.7 FPS`**, `d3d_present=0 ms`, `0` crash; `dxvk.numCompilerThreads = 4 -> 2` kept `Cfg=b6f9af70` with `Re-compile required = False`.

---

## [M7 — Beta 4] — 2026-12-19 (M7 Track 10 + Track 11 + ARM Mali-G57 `shaderClipDistance=0` Crash Fix)

> **Scope note:** Bundles all M7 Track 10 (Zero-Record GPL + Hybrid Shader Pre-Compilation) and Track 11 (`720p` Stable & Low-End Mobile GPU Optimization) changes plus the critical ARM Mali-G57 (`shaderClipDistance=0`, Unisoc `ums9230` & MediaTek `mt6789` / Android 16 `r49p1`) compiler crash fix into **Beta 4 (`versionCode 4`, `ff13-beta4-android-arm64.apk`)**.

### Fixed
- **ARM Mali-G57 `SIGSEGV (NULL+0x50)` in `libGLES_mali.so!cmpbe_v2_compile_multiple_shaders` on Frame #2 ([dxvk_adapter_ahb.cpp](android/jni/dxvk_patches/dxvk_adapter_ahb.cpp), [dxso_compiler_mali.cpp](android/jni/dxvk_patches/dxso_compiler_mali.cpp), [d3d9_fixed_function_mali.cpp](android/jni/dxvk_patches/d3d9_fixed_function_mali.cpp), [dxvk_precompile.cpp](android/jni/dxvk_patches/dxvk_precompile.cpp), [CMakeLists.txt](android/jni/CMakeLists.txt)):**
  - Diagnosed via Track 9's ARM64 FP backtrace on `TECNO KN3` (`ums9230_KN3`, Unisoc Mali-G57 Driver `49.1.0`, Vulkan `1.3.278`, Android 16 API 36 — identical to `Infinix X6885` Helio G99 Mali-G57 Android 16): Mali-G57 reports `VkPhysicalDeviceFeatures::shaderClipDistance = 0`, yet upstream DXVK 1.9.2b unconditionally emitted `OpCapability ClipDistance` + `BuiltIn ClipDistance` + 6 `OpStore` writes in every vertex shader (`VUID-VkShaderModuleCreateInfo-pCode-08740`), crashing `cmpbe_v2_compile_multiple_shaders+0x9e8` at `NULL + 0x50` on the first draw call of Frame #2.
  - Added out-of-tree `g_dxvkHasShaderClipDistance` gating (plus `FF13_FORCE_NO_CLIP_DISTANCE=1` test override) across `DxsoCompiler::emitVsInit/emitVsClipping`, `D3D9FFShaderCompiler::setupVS/emitVsClipping`, and `:precompile`'s `VSClipPlanes` descriptor slot while preserving `DecorationInvariant` on `oPos`, and disabled unused `VK_EXT_transform_feedback` when `transformFeedback == 0`.

### Added
- **Decoupled LSFG Compute Resolution with Crisp Full-Res Native Frames ([ff13_lsfg.h](android/jni/ff13_lsfg.h), [ff13_lsfg.cpp](android/jni/ff13_lsfg.cpp), [platform_sdl.c](runtime/platform/platform_sdl.c), [AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java), [FF13Activity.java](android/app/src/main/java/com/shiinobu/ff13/FF13Activity.java), [LauncherActivity.java](android/app/src/main/java/com/shiinobu/ff13/LauncherActivity.java), [SettingsDialog.java](android/app/src/main/java/com/shiinobu/ff13/SettingsDialog.java)):**
  - Added `ff13_lsfg_set_max_height()` / `FF13_LSFG_MAX_H` (`432p / 480p / 540p / Native`, default `480p` -> `848×480` 8-aligned) via JNI #26 `nativeSetLsfgMaxHeight(jint)` and lowered default mobile Flow Scale from `75%` to `35%` (`25% / 35% / 50% / 75% / 100%`).
  - Allocated 2 device-local UBWC-compressed `LocalNativeImage` buffers (`S.nativeCopies[2]`) at full native game resolution (`1280×720` or `1024×576`) whenever LSFG compute height is capped below native, copying full-res native frames alongside the downscaled AHB blit and presenting full-res native frames directly (`crisp-native-copy`) so real frames retain 100% native sharpness while LSFG optical-flow compute shrinks ~3×.
- **`576p FSR Q` (`1024×576`, 80% of 720p) & Live Half-Rate Shadows ([user32.c](runtime/win32/user32.c), [rt.h](runtime/loader/rt.h), [crt_overrides.c](runtime/loader/crt_overrides.c), [platform_sdl.c](runtime/platform/platform_sdl.c), [AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java), [LauncherActivity.java](android/app/src/main/java/com/shiinobu/ff13/LauncherActivity.java), [SettingsDialog.java](android/app/src/main/java/com/shiinobu/ff13/SettingsDialog.java)):**
  - Registered `{ 1024u, 576u, 60u }` (`576p FSR Q`, `-36%` pixel shading vs 720p) in `user32.c` and Launcher/Quick Menu resolution presets.
  - Upgraded `g_rt_gfx.shadows` to 3 modes (`0=Off`, `1=Full`, `2=Half-Rate`): on odd frames in Half-Rate mode, `rt_wrap_ECC280` skips `DrawShadow` (`[this+0x870]=0`) while keeping `[this+0x874]=1` so the previous shadow map stays bound with zero flicker and cuts shadow draws by 50%.
- **Custom FourCC `R11G11B10F` & Opt-In RT Audit ([d3d9_format_etc2.cpp](android/jni/dxvk_patches/d3d9_format_etc2.cpp), [d3d9_bridge.h](runtime/graphics/d3d9_bridge.h), [d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp)):**
  - Added `FF13_RT_AUDIT=1` live RenderTarget/DepthStencil census and opt-in `FF13_FAST_HDR_RT=1` (`A16B16G16R16F -> VK_FORMAT_B10G11R11_UFLOAT_PACK32`). Ground-truth Windows RT audit confirmed FF13 allocates zero 64-bit `A16B16G16R16F` RTs (all color RTs are 32-bit `A8R8G8B8` RGBM/Log HDR, float RTs are 32-bit `R32F`, depth surfaces are `D24S8`/`D24X8`).
- **Bit-Exact NEON/C Culling Cluster Overrides ([crt_overrides.c](runtime/loader/crt_overrides.c), [overrides.json](config/ff13/overrides.json)):**
  - Added `host_overrides` for top `720p` `simpleperf` culling hotspots `f_75E920` (`AABB_GetCenter`), `f_F13F50` (`Frustum_TestAABB`, `10,000/10,000` vectors verified bit-exact), `f_F04630` (`Octree_FindFirstLeaf`), `f_F0EE60` (`Octree_CullNode`), and `f_F0F340` (`Octree_CullList`), plus an `O(N)` presorted fast-check before libc 3-way `qsort` in `f_1011D90`.

### Changed
- **Mobile `mediump` AMD FSR 1.0 & `<=720p` EASU Intermediate ([fsr_easu.frag](android/jni/shaders/fsr_easu.frag), [fsr_rcas.frag](android/jni/shaders/fsr_rcas.frag), [ff13_fsr_spv.h](android/jni/ff13_fsr_spv.h), [ff13_fsr.cpp](android/jni/ff13_fsr.cpp)):**
  - Switched color/luma/weight math in `fsr_easu.frag` and `fsr_rcas.frag` to `precision mediump float;` (2× `fp16` ALU throughput and wave occupancy on Adreno/Mali) while keeping UV/texel coordinates `highp`.
  - Capped the `EASU+RCAS` intermediate render target `midImg` to `<= 1280×720` when `srcH < 720 && swapH > 720` (`-56%` EASU pixels & RAM bandwidth on `1920×1080` screens; `RCAS` sharpens and hardware-upscales directly to the swapchain in one pass), slashing `FSR EASU+RCAS` overhead on Adreno 618 from `+15–16 ms/frame` down to `<1 ms`.
- **TBDR `D24S8` Fast Depth Clear, Zero-Stall Dynamic VB/IB, Expanded `D3d9StateCache` & `maxFrameLatency=3` ([dxvk_renderpass_tbdr.cpp](android/jni/dxvk_patches/dxvk_renderpass_tbdr.cpp), [d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp), [d3d9_bridge_gen.cpp](runtime/graphics/d3d9_bridge_gen.cpp), [entry_android.c](runtime/loader/entry_android.c), [AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java), [LauncherActivity.java](android/app/src/main/java/com/shiinobu/ff13/LauncherActivity.java)):**
  - Full-surface `Clear(D3DCLEAR_ZBUFFER)` on `D24S8`/`INTZ` auto-clears stencil (`0`) on DXVK TBDR, paired with `dxvk_renderpass_tbdr.cpp` converting stale stencil `LOAD -> DONT_CARE` (`initialLayout=UNDEFINED`) and omitting redundant `0->0` feedback self-dependencies on depth-only shadow passes.
  - Promoted `D3DPOOL_DEFAULT` (non-SWVP) VBs/IBs to `D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY` on DXVK-Native and injected `D3DLOCK_DISCARD` on full-surface dynamic `LockRect(flags==0)`, eliminating `D3D9DeviceEx::WaitForResource` GPU drain stalls.
  - Added inline `com_host_fast()`, 64-bit pair constant compare (`d3d9_vec4_eq`), and state dedup for `SetRenderTarget(1..3)`, `SetDepthStencilSurface`, `SetViewport`, `SetScissorRect`, `SetFVF`, and `SetVertexShaderConstantB`; raised default `d3d9.maxFrameLatency` from `2` to `3`; kept `Performance` preset pill single-line in `LauncherActivity`.

### Verified (Windows x64, Isolated Checks & Live Redmi `2209116AG` A/B)
- **Live Redmi `2209116AG` (`Save Data 01` Hanging Edge 3D bridge, Default Visuals all effects ON, `Shadow=1024`, `MSAA=0`, Turnip Vulkan `1.3.363` GPL):**
  - **`720p` Native (`LSFG Off`):** `24.0–24.2 FPS` (`41.48 ms`, `dedup/f` `26,330 -> 27,368`, `SetVertexShaderConstantF` `-49%`, `__memcpy` `-39%`, `com_host` / `RecursiveSpinlock` / `WaitForResource` / `f_F0EE60` / `f_F0F640` / `f_457E50` eliminated from top 20 `simpleperf` hotspots).
  - **`720p` + Half-Rate Shadows (`LSFG Off`):** **`25.2–25.3 FPS`** (`39.63 ms`, `-2.07 ms/f`, `draws/f` `291 -> 264`, zero shadow flicker).
  - **`720p` + `LSFG 2x` (`480p` / `35%`, `crisp-native-copy`):** Native **`14.0 -> 19.5–19.6 FPS` (`+39%`)**, `lsfg_gpu` **`66.13 -> 46.21 ms` (`-30%`)**, output **`27.4 -> 38.0–39.3 fps` (`+41%`)**, full-res `720p` native sharpness verified.
  - **`720p` + `LSFG 2x` (`432p` / `25%`, `crisp-native-copy`):** Native **`14.0 -> 19.9–20.1 FPS` (`+43%`)**, `lsfg_gpu` **`66.13 -> 44.94 ms` (`-32%`)**, output **`27.4 -> 39.7 fps` (`+45%`)**.
  - **`576p FSR Q` (`1024×576`) + `FSR Off` (`LSFG Off`, Default Visuals):** **`30.5–31.6 FPS`** (`31.64–32.19 ms`, `slow(>51)=0`, **`+29%`** vs `720p`).
  - **`576p FSR Q` + `FSR EASU+RCAS` (`mediump` + `720p midImg`, `LSFG Off`):** **`30.3–30.8 FPS`** (`32.43–33.00 ms`, `pres=0.19–1.51 ms`, `slow(>51)=0`, up from `19.0 FPS` / `52.59 ms` pre-fix!).
  - **`576p FSR Q` + `FSR EASU+RCAS` + `LSFG 2x` (`480p` / `35%`):** Native **`23.1–23.5 FPS`** (`43.16 ms`, `worker_fence` `17.32 -> 0.99 ms` `-94%`, `lsfg_gpu=36.70 ms`), output **`45.4–47.0 fps`** (`+90%` vs pre-fix `24.7 fps`, `+72%` vs Baseline #2 `720p` LSFG `27.4 fps`).

---

## [M7 — Track 10] — 2026-12-19 (Zero-Record Built-In SM3.0 Shader Pre-Compilation via `VK_EXT_graphics_pipeline_library` + Hybrid Non-GPL Fallback)

> **Scope note:** Implements Track 10 end-to-end across the portable `White_Data/` SM3.0 shader scanner, out-of-tree DXVK `VK_EXT_graphics_pipeline_library` (GPL) 4-library fast-linking & standalone pre-compiler, and the isolated `:precompile` Android Launcher UI. Verified live on Redmi `2209116AG` across both Turnip Vulkan 1.3 (GPL) and System Stock Vulkan 1.1 (Hybrid Fallback).

### Added
- **Portable Built-In SM3.0 Shader Scanner ([ff13_shader_scanner.h](runtime/graphics/ff13_shader_scanner.h), [ff13_shader_scanner.cpp](runtime/graphics/ff13_shader_scanner.cpp), [CMakeLists.txt](CMakeLists.txt)):**
  - Streams `prog/win/bin/ffxiiiimg.exe`, `sys/white_imgu.win32.bin`, and `zone/white_z*u_img.win32.bin` (`0x800`-sector-aligned `0x78 0xDA` zlib resource packs) directly from the user's legal `White_Data/` installation (0 bytes of Square Enix shaders shipped in the APK), strictly validates SM3.0 bytecode (`vs_3_0` / `ps_3_0`), deduplicates by comment-stripped instruction hash, and supports Quick Ch.1 (`FF13_SCAN_QUICK`), Full (`FF13_SCAN_ALL`), and 4-thread parallel archive scanning (`FF13_SCAN_MULTITHREAD`) using system `zlib` on Android/POSIX and an embedded 9-bit Huffman RFC-1950/1951 inflater on Windows.
- **Out-of-Tree DXVK `VK_EXT_graphics_pipeline_library` (GPL) Fast-Linking & Pre-Compiler ([dxvk_adapter_ahb.cpp](android/jni/dxvk_patches/dxvk_adapter_ahb.cpp), [dxvk_gpl_cache.h](android/jni/dxvk_patches/dxvk_gpl_cache.h), [dxvk_gpl_cache.cpp](android/jni/dxvk_patches/dxvk_gpl_cache.cpp), [dxvk_graphics_async.cpp](android/jni/dxvk_patches/dxvk_graphics_async.cpp), [dxvk_device_cached.cpp](android/jni/dxvk_patches/dxvk_device_cached.cpp), [dxvk_pipecache_custom.cpp](android/jni/dxvk_patches/dxvk_pipecache_custom.cpp), [dxvk_precompile.cpp](android/jni/dxvk_patches/dxvk_precompile.cpp), [CMakeLists.txt](android/jni/CMakeLists.txt)):**
  - Dynamically probes and enables `VK_KHR_pipeline_library` + `VK_EXT_graphics_pipeline_library` (requiring `graphicsPipelineLibraryFastLinking == VK_TRUE`, with automatic non-GPL retry on `vkCreateDevice` failure and `FF13_DXVK_GPL=0` override) so Vulkan 1.1/1.2 phones upgraded via custom Turnip Vulkan 1.3 drivers automatically receive GPL while Stock Vulkan 1.1/1.2 / non-GPL Mali drivers remain seamlessly on the proven Hybrid Fallback (`vk_pipeline_cache_<driver>.bin` + `ff13_seed.dxvk-cache`).
  - Splits eligible D3D9 graphics pipelines into 4 reusable GPL sub-libraries (`VERTEX_INPUT_INTERFACE`, `PRE_RASTERIZATION_SHADERS`, `FRAGMENT_SHADER`, `FRAGMENT_OUTPUT_INTERFACE`) with transparent monolithic fallback, shares compiled `FRAGMENT_SHADER` libraries across all vertex shaders paired with the same pixel shader, and raises the persistent `VkPipelineCache` ceiling to `256 MiB`.
  - Adds standalone parallel pre-compiler `ff13_dxvk_precompile_white_data()`, driver probe `ff13_dxvk_probe_gpl_support()`, and JNI exports for `ShaderPrecompileActivity`, compiling all built-in SM3.0 shaders via DXVK's exact `DxsoModule` pipeline into `vk_pipeline_cache_<driver>.bin` + `MESA_SHADER_CACHE_DIR` with periodic disk checkpoints and clean cancellation.
- **Isolated Mandatory 1× Full Shader Pre-Compiler UI ([ShaderPrecompileActivity.java](android/app/src/main/java/com/shiinobu/ff13/ShaderPrecompileActivity.java), [AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java), [LauncherActivity.java](android/app/src/main/java/com/shiinobu/ff13/LauncherActivity.java), [AndroidManifest.xml](android/app/src/main/AndroidManifest.xml)):**
  - Runs in dedicated `android:process=":precompile"` with identical `AppSettings` / `GpuDrivers` environment as `:game`, enforces mandatory 1× Full 13-chapter pre-compilation per active GPU driver (no Quick/Skip bypass; cancelling saves partial cache and returns cleanly to Launcher), writes per-driver `.done` or `.hybrid` markers keyed by exact FNV-1a driver hash, and exposes **Pre-compile Shaders (Full)** + **Vulkan GPL Fast-Link** in Launcher.
- **Universal Driver Hardening & Non-GPL 1× Full Hybrid Seed Pre-Warm ([dxvk_pipecache_custom.cpp](android/jni/dxvk_patches/dxvk_pipecache_custom.cpp), [dxvk_precompile.cpp](android/jni/dxvk_patches/dxvk_precompile.cpp), [dxvk_gpl_cache.cpp](android/jni/dxvk_patches/dxvk_gpl_cache.cpp), [dxvk_state_cache_custom.cpp](android/jni/dxvk_patches/dxvk_state_cache_custom.cpp), [ff13_gpu_driver.cpp](android/jni/ff13_gpu_driver.cpp), [AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java), [GpuDrivers.java](android/app/src/main/java/com/shiinobu/ff13/GpuDrivers.java), [LauncherActivity.java](android/app/src/main/java/com/shiinobu/ff13/LauncherActivity.java)):**
  - Validated Vulkan 1.0 32-byte `VkPipelineCacheHeaderVersionOne` (`vendorID`, `deviceID`, 16-byte `pipelineCacheUUID`) before passing disk blobs to `vkCreatePipelineCache` and added an anti-shrink guard so temporary `1×1` probe devices never overwrite warm caches with empty blobs across OS OTA updates or custom `.zip` driver swaps.
  - Extended `ShaderPrecompileActivity` + `dxvk_precompile.cpp` to also run a 6-core **1× Full Hybrid Seed Pre-Warm** on non-GPL drivers (System Stock Vulkan 1.1/1.2, Mali Stock, non-GPL custom `.zip` drivers), scanning all 55 archives (`14,237` shaders) and compiling all matched `app_process64.dxvk-cache` / `ff13_seed.dxvk-cache` monolithic pipelines upfront into `vk_pipeline_cache_<hash>.bin`.
  - Added runtime GPL circuit-breaker (`fallbackCount >= 8` -> automatic monolithic fallback), pre-compile failure-rate abort (`>8` fails in first `32` shaders), proprietary ARM Mali GPL safe gate, per-driver isolated `MESA_SHADER_CACHE_DIR` / `XDG_CACHE_HOME` (`<driver_hash>/`, wiped cleanly by **Clear DXVK Cache**), and live capability badges (`[Vk 1.3 · GPL · BC · AHB]` / `[Vk 1.1 · Hybrid · ETC2 · AHB]`) in **Switch Driver**.

### Fixed
- **Per-Driver `VkPipelineCache` Hash Isolation, Pre-Compile Driver Guard & GPL Loading Stall ([dxvk_pipecache_custom.cpp](android/jni/dxvk_patches/dxvk_pipecache_custom.cpp), [ShaderPrecompileActivity.java](android/app/src/main/java/com/shiinobu/ff13/ShaderPrecompileActivity.java), [d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp)):**
  - Read `FF13_GPU_DRIVER` (matching `GpuDrivers.applyToGame()`) before falling back to `"system_stock"` so Turnip (`d2843654`) and System Stock (`7152dad1`) maintain isolated `vk_pipeline_cache_<hash>.bin` files matching their `.done`/`.hybrid` markers.
  - Cleared the `GpuDrivers` crash-guard marker (`GpuDrivers.endedOnPurpose()`) on clean `:precompile` completion, and gated `ff13_dxvk_wait_shader_prewarm()` to non-GPL Hybrid Fallback mode with a 6-quiet-frame + 10 s cooldown guard to prevent repeated 2 s loading-screen stalls during async zone streaming.

### Verified (Windows x64 Direct3D 9, Android ARM64 Build & Live Redmi `2209116AG`)
- **Windows Direct3D 9 Built-In Shader Verification (`test_shader_scanner.exe` against all 55 archives / 7.3 GB of CLEAN `white_data/`):** `18,661` packs inflated, `49,089` shaders seen, **`157/157` `vs_3_0` OK (`0` fail) + `14,080/14,080` `ps_3_0` OK (`0` fail) = `14,237` unique SM3.0 shaders (`50.34 MB`)** in `83.23 s` multi-threaded (`exit code 0`).
- **Builds & Audits:** `python tools/verify/difftest.py` (`46/46 PASSED`, `exit code 0`), Windows `ff13_host.exe` (`exit code 0`) + `--stop-at-d3d9` smoke test (`exit code 0`), Android Beta 3 `ff13-beta3-android-arm64.apk` (`136.37 MB`, `PGO+ThinLTO`, v3-signed, `13/13` GPL/precompile/JNI exports in `libdxvk_d3d9.so`, `25/25` `FF13Activity` JNI exports in `libmain.so`, `:precompile` activity verified via `aapt2`, `exit code 0`).
- **Live on Redmi `2209116AG` (Adreno 618, Android 13):**
  - **Turnip Vulkan `1.3.363` (Mandatory Full GPL):** `GPL ENABLED (fastLink=1 indepInterp=1)`, full 55-archive (`7.3 GB`) pre-compile **`14,237/14,237` (`157 VS + 14,080 PS`, `0` fail, `100.000%`) completed in `111 s`** (`23.6 s` scan + `87.3 s` 6-core IR3 compile -> `vk_pipeline_cache_d2843654.bin` `74.59 MB` + `gpl_precompile_d2843654.done`); Title **`59 FPS`**, Ch.1 recap **`49 FPS`**, live `1280×720` (LSFG Off) 3D combat **`29 FPS` / `34 ms` / `CPU 17%` / `35°C`** with **`2,750+` GPL fast-linked pipelines (`1,361` in-memory FS reuse hits, `fallbacks=0`, `0` character blink, `0` crash)**.
  - **System Stock Vulkan `1.1.128` (Mandatory Full Hybrid):** `:precompile` detected `GPL=0`, scanned all 55 archives (`14,237` shaders in `26.5 s`), compiled **`1,164` full monolithic pipelines (`4.12 MB`) in `44 s`** into isolated `vk_pipeline_cache_7152dad1.bin` + `gpl_precompile_7152dad1.hybrid`, preserved `4.12 MB` across the `1×1` probe device via the anti-shrink guard, and auto-launched `FF13Activity` (`57 FPS` / `18 ms` Title, zero regressions).

---

## [M7 — Track 9 / Beta 3] — 2026-12-19 (CPU-Bound Recompiler Codegen, Async LSFG Worker, Mali Safe D3D9 Preset, Persistent `VkPipelineCache` + `MESA_SHADER_CACHE_DIR` & Upfront Shader Pre-Warming)

> **Scope note:** Implements full CPU-bound static-recompilation optimizations, async LSFG optical-flow threading, Mali Safe D3D9 defaults, persistent Vulkan pipeline & Mesa disk shader caches, and maps upcoming Tracks 10 (Zero-Record GPL Shader Pre-Compiler) and 11 (720p Stable Low-End GPU) in `ROADMAP.md` and `HANDOFF.md`.

### Added
- **Persistent Per-Driver `VkPipelineCache` & Mesa Disk Shader Cache ([dxvk_pipecache_custom.cpp](android/jni/dxvk_patches/dxvk_pipecache_custom.cpp), [dxvk_state_cache_custom.cpp](android/jni/dxvk_patches/dxvk_state_cache_custom.cpp), [AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java), [build_android.ps1](tools/build/build_android.ps1), [ff13_seed.dxvk-cache](android/app/src/main/assets/ff13_seed.dxvk-cache)):**
  - Replaced DXVK 1.9.2b's ephemeral empty `DxvkPipelineCache` (`initialDataSize = 0`) with an out-of-tree persistent per-driver `VkPipelineCache` (`Cache/Dxvk/vk_pipeline_cache_<driver_hash>.bin`) loaded on device creation and atomically flushed (`tmp -> rename`) whenever shader pre-warming completes, every 256 compiled pipelines, and on shutdown.
  - Exported `FF13_VK_PIPE_CACHE_DIR`, `MESA_SHADER_CACHE_DISABLE=false`, `MESA_SHADER_CACHE_MAX_SIZE=512M`, `MESA_SHADER_CACHE_DIR`, and `XDG_CACHE_HOME` to fast internal app storage (`ext4`/`f2fs`) so Turnip/Mesa retains compiled GPU machine code across launches.
  - Bundled GPU-agnostic `assets/ff13_seed.dxvk-cache` (`415 KB`, non-destructively seeded on fresh installs) via `aapt2 link -A`, added one-shot post-burst zone shader pre-warming (`FF13_SHADER_PREWARM_MS`, default `2000 ms`) in [d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp), and added the amber `SHADERS <N>` indicator in [TouchOverlayView.java](android/app/src/main/java/com/shiinobu/ff13/TouchOverlayView.java) via JNI #25 `nativeGetShaderCompilePending()` ([platform_sdl.c](runtime/platform/platform_sdl.c), [FF13Activity.java](android/app/src/main/java/com/shiinobu/ff13/FF13Activity.java)).
- **ARM Mali Safe D3D9 Preset ([d3d9_options_custom.cpp](android/jni/dxvk_patches/d3d9_options_custom.cpp), [dxvk_adapter_ahb.cpp](android/jni/dxvk_patches/dxvk_adapter_ahb.cpp), [CMakeLists.txt](android/jni/CMakeLists.txt)):**
  - Automatically applies `strictPow=1`, `floatEmulation=1`, `lenientClear=0`, and `invariantPosition=1` on proprietary ARM Mali Vulkan drivers (`vendorID == 0x13B5`, non-PanVK; opt-out via `FF13_MALI_SAFE_PRESET=0`).
- **Lite Edition FMV Hint & `LSFG N/A` HUD Warning ([bink2.c](runtime/middleware/bink2.c), [rt.h](runtime/loader/rt.h), [platform_sdl.c](runtime/platform/platform_sdl.c), [FF13Activity.java](android/app/src/main/java/com/shiinobu/ff13/FF13Activity.java), [TouchOverlayView.java](android/app/src/main/java/com/shiinobu/ff13/TouchOverlayView.java)):**
  - Tracked active dummy Bink2 handles (`nativeIsBinkDummy()`) to show `"Lite Edition (No FMV) · Tap SKIP"` when missing FMVs fall back for >= 2 s, and surfaced `LSFG N/A` badge + one-time toast when LSFG is requested on an unsupported driver.

### Changed
- **Lifted Codegen & Indirect Call Dispatch Optimization ([lift_prelude.h](runtime/cpu/lift_prelude.h), [lift.py](tools/recomp/lift.py), [dispatch.c](runtime/loader/dispatch.c), [CMakeLists.txt](android/jni/CMakeLists.txt)):**
  - Cached global `MEM` into function-local `uint8_t *const rt_mem_` (`RT_MEM_LOCAL`) to eliminate global base-pointer reloads under `-fno-strict-aliasing`, replaced over-broad ARM64 `volatile` `TL*`/`TS*` macros with plain loads/stores matching Windows x64 (paired with `RT_PAUSE()` `yield` + memory barrier for x86 `pause`; opt-in `FF13_VOLATILE_TSO` preserved), and promoted used `xmm0..xmm7` vectors per function to local `Xmm` variables (`61,928` functions re-lifted, shrinking `libmain.so` from `91.67 MB` to `82.86 MB` / `-9.6%`).
  - Cached COM/D3D9/Win32 thunks in `g_thunk_fn_entries[]` so 30,000+ per-frame D3D9 COM vtable calls hit the per-site inline cache directly, upgraded `g_fn_cache` to 2-way set-associative `64K` `RELAXED` entries, and enabled LLD `--call-graph-profile-sort=cdsort` for ThinLTO+PGO.
- **Expanded `D3d9StateCache`, THP Huge Pages & LITTLE-Core Compiler Isolation ([d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp), [d3d9_bridge_gen.cpp](runtime/graphics/d3d9_bridge_gen.cpp), [mem.c](runtime/loader/mem.c), [kernel32.c](runtime/win32/kernel32.c), [dxvk_state_cache_custom.cpp](android/jni/dxvk_patches/dxvk_state_cache_custom.cpp), [dxvk_graphics_async.cpp](android/jni/dxvk_patches/dxvk_graphics_async.cpp)):**
  - Added deduplication for `SetTexture`, `SetVertexDeclaration`, `SetVertexShader`, `SetPixelShader`, `SetIndices`, and bitwise dirty-range trimming for `SetVertexShaderConstantF` (`256` vec4) & `SetPixelShaderConstantF` (`224` vec4) with `SetFVF`/`StateBlock` invalidation.
  - Added `madvise(..., MADV_HUGEPAGE)` on contiguous guest commits `>= 2 MiB` (`mem.c`) and pinned `dxvk-shader` (max 4 workers), `dxvk-writer`, and `AsyncPipelineCompiler` threads to Android LITTLE cores (`rt_affinity_pin_little_cores()` / `sched_setaffinity`).
- **Async LSFG Optical-Flow Worker & Anti-Feedback-Loop Pacer ([ff13_lsfg.h](android/jni/ff13_lsfg.h), [ff13_lsfg.cpp](android/jni/ff13_lsfg.cpp), [vulkan_presenter_lsfg.cpp](android/jni/dxvk_patches/vulkan_presenter_lsfg.cpp)):**
  - Moved `LSFG_3_1P`/`3_1` compute off `dxvk-submit` onto a dedicated 1-frame pipelined async worker thread, passed `VkPresentModeKHR` so FIFO mode skips redundant software sleep, prevented pacing feedback loops on `smoothIntervalNs`, and added periodic 120-frame `async perf` telemetry.

### Fixed
- **ARM64 Native Crash Backtrace & `debuggerd` Chaining + Lazy `DXVK_LOG_PATH` ([diag_posix.c](runtime/loader/diag_posix.c), [dxvk_log_android.cpp](android/jni/dxvk_patches/dxvk_log_android.cpp), [AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java)):**
  - Preserved Android's prior `debuggerd_signal_handler` `sigaction` (without `SA_RESETHAND`) and chained synchronous hardware faults cleanly so tombstones are recorded; added safe non-blocking pipe-probed ARM64 `X29/FP` stack walking; exported `DXVK_LOG_PATH`/`DXVK_LOG_LEVEL=info` early and lazily opened `*_d3d9.log` in `Logger::emitMsg()`.

### Verified (Build, Difftest & Live Android `2209116AG`)
- **Builds & Checks:** `python tools/recomp/lift.py` (`61,928/62,329` lifted, `0` user-mode traps, `exit code 0`), `python tools/verify/difftest.py` (`46/46 PASSED`, `exit code 0`), Windows `cmake --build build/win --target ff13_host --parallel 4` (`90/90`, `exit code 0`), Android Beta 3 `ff13-beta3-android-arm64.apk` (`134.55 MB`, `PGO+ThinLTO`, `25/25` JNI exports, `assets/ff13_seed.dxvk-cache`, v3-signed, `exit code 0`).
- **Live on `2209116AG` (Adreno 618, Turnip `26.2.99` Vulkan `1.3.363`, Async LSFG 2x):**
  - `simpleperf` 3D gameplay (`SDLThread`): `f_F0EE60` `1.72% -> 0.99%` (`-42.4%`), `f_5168E0` `1.00% -> 0.53%` (`-47.0%`), `rt_call_ic` + `f_D26D20` + `f_EA3B50` + 10 other top lifted hotspots all dropped below `0.5%`, `[kernel.kallsyms]` `11.10% -> 8.79%`, Chapter 1 recap `27 -> 35 FPS` (`+30%`), `1280×720` Hanging Edge steady **`CPU 18%`**, `719 MB`, `40°C`, `LSFG 34.4–35.2 fps` (`dxvk_present=3.23–4.82ms`, `0` character blink, `0` crash).
  - Persistent `VkPipelineCache` verified across 2 cold boots: Boot #1 saved `2.3 MB -> 4.5 MB` (`vk_pipeline_cache_7152dad1.bin`), Boot #2 hit **`571` pipelines in `90 ms` (`0.09 s`)**.

---

## [M7 — Track 8.1 / Beta 2 Hotfixes] — 2026-12-19 (10 MHz Guest QPC Character Blink Fix, System Stock Vulkan FC/ETC2/FPS Fixes, `MSAA=0` Hair `ATOC` Fix, Audio Crackling Fix & Launcher Scroll Preservation)

> **Scope note:** Live-verified Beta 2 field hotfixes on Redmi Note 10 Pro (`2209116AG`, Adreno 618, Android 13) resolving all remaining gameplay regressions reported on System Stock Vulkan and Beta 2 builds.

### Fixed
- **3D Character Disappearing / Pop-In Blinking (`1–7.5 s`) on Android ([kernel32.c](runtime/win32/kernel32.c), [crt_overrides.c](runtime/loader/crt_overrides.c)):**
  - Root cause: non-Windows `QueryPerformanceCounter`/`QueryPerformanceFrequency` previously exposed raw `1,000,000,000 Hz` (1 GHz) `CLOCK_MONOTONIC` uptime ticks. Crystal Tools computes `(qpc * 1,000,000LL) / qpf` in signed 64-bit integer arithmetic (`f_43D500`, `f_CB1B30`, `f_DCD4D0`, `f_EA62D0`) and stores raw low-32-bit QPC in `[SceneObject + 0x108]` (`f_EE7310`). At 1 GHz, `qpc * 1,000,000` overflows `int64_t` after only `2.56` hours of Android device uptime (`56.9 h` on test Redmi) and wraps low-32-bit QPC every `4.29 s` (signed flip every `2.15 s`), dropping character draws (`-49` to `-74` draws/frame) before popping all characters back in on a single frame.
  - Added shared `rt_guest_qpc_now()` using Windows 10/11 standard **10 MHz (`10,000,000 Hz`, 100 ns/tick)** rebased to process start (`+1 s` so QPC is always non-zero), giving `10.67` continuous days of overflow-free 64-bit microsecond math and `429.5 s` 32-bit wrap matching PC; routed `crt_qpc_raw()` in `crt_overrides.c` through the same clock so `FramePacer` remains synchronized with guest timers.
- **System Stock Vulkan Launch FC ([platform_sdl.c](runtime/platform/platform_sdl.c), [wsi_presenter_sdl2_custom.cpp](android/jni/dxvk_patches/wsi_presenter_sdl2_custom.cpp)):**
  - Restored `SDL_WINDOW_VULKAN` on Android window creation so SDL2 does not auto-inject `SDL_WINDOW_OPENGL` and bind an `EGLSurface` onto `ANativeWindow` (which caused `vkCreateAndroidSurfaceKHR` / `vkCreateSwapchainKHR` failures on System Stock Vulkan); added explicit `FF13Vk` error logging in `wsi_presenter_sdl2_custom.cpp`.
- **System Stock Vulkan ETC2 Character Corruption, 2,700+ Texture-Error FPS Drop & `MSAA=0` Hollow Hair ([d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp)):**
  - Added per-device BC/ETC2 probe caching to eliminate thousands of redundant `E DXVK: Cannot create texture` retries that severely throttled System Stock Vulkan FPS.
  - Rewrote `encode_etc2_color()` (pure Khronos DFS 1.3 Differential/Individual/Punchthrough modes) and `encode_eac_channel()` (1-table encoder) and restored `D3DPOOL_MANAGED -> DYNAMIC` VB/IB promotion with smart `DISCARD`/`NOOVERWRITE`, fixing corrupted 3D character textures and restoring System Stock Vulkan smoothness.
  - Suppressed `D3DRS_ADAPTIVETESS_Y` `ATOC`/`A2M1` alpha-to-coverage state while `MSAA=0` (`d3d9_msaa_disabled()`), preserving D3D9 alpha-test so Lightning's hair and eyelashes render solid instead of hollow/black-striped.
- **Beta 2 Audio Crackling & Distortion ([xaudio2.c](runtime/com/xaudio2.c)):**
  - Removed 24 kHz sample-hold decimation, added 5.1-to-2.0 downmix headroom + C1 soft-knee limiter, raised mixer thread priority (`nice -10`), tuned AAudio buffer/burst (`burst=1024`, `100 ms` queue), added a 5 ms fade-in ramp, and moved MS-ADPCM decoding out of the mixer lock.
- **Launcher Settings Scroll-to-Top Jump & Windows `d8` Command-Line Limit ([LauncherActivity.java](android/app/src/main/java/com/shiinobu/ff13/LauncherActivity.java), [build_android.ps1](tools/build/build_android.ps1)):**
  - Preserved `ScrollView` scroll offset across inline Launcher settings updates so changing options no longer snaps the page back to the top.
  - Bundled compiled `.class` files into `classes.jar` before invoking `d8` in `build_android.ps1` to prevent Windows command-line length overflow.

### Verified (Live Android `2209116AG`, Clean Final `PGO+ThinLTO` Beta 2 APK)
- **Build:** `tools/build/build_android.ps1 -LiftedOpt -O2 -LiftedJobs 3 -PgoProfile build/android/ff13_android.profdata -ThinLto -Beta -BetaNumber 2` (`exit code 0`, `ff13-beta2-android-arm64.apk` `142.75 MB`, v3-signed).
- **Live on `2209116AG` (Adreno 618, Android 13, 56.9 h uptime):**
  - System Stock Vulkan launches cleanly without FC; 3D characters, textures, and Lightning's hair (`0x MSAA`) render cleanly with smooth audio.
  - Character blink verification across **40/40** captured frames (**16/16** Hanging Edge stationary/running, **16/16** live ATB battle with Lightning + Sazh + 3 Pantherons + Battle Results, **8/8** post-10-minute session past the `429.5 s` 32-bit QPC wrap) and **1,082** telemetry frames: **`0` character blinks/disappearances**; verified again on the clean diagnostic-free final APK (**8/8** solid frames on Hanging Edge).

---

## [M7 — Track 8 / Beta 2] — 2026-12-19 (Unified Vulkan `1.1–1.3`, Hardware `BC1–BC5 -> ETC2/EAC` Transcoder, Mali Stock & `LSFG+FSR` Fixes, Save/Camera Fixes & ARM64 Native Crash Diagnostics)

> **Scope note:** Addresses Beta 1 field-tester findings (Mali Stock Vulkan, Adreno Stock Vulkan, `LSFG+FSR`, Save Game, Camera, `sgw.dll` Lite boot, and Android 16 crash diagnostics) under Milestone M7; M7 Track 4 remains intentionally deferred per user instruction.

### Added
- **Unified Vulkan Loader & Dynamic `1.1–1.3` API Negotiation ([ff13_gpu_driver.h](android/jni/ff13_gpu_driver.h), [ff13_gpu_driver.cpp](android/jni/ff13_gpu_driver.cpp), [vulkan_loader_custom.cpp](android/jni/dxvk_patches/vulkan_loader_custom.cpp), [dxvk_instance_custom.cpp](android/jni/dxvk_patches/dxvk_instance_custom.cpp), [dxvk_sdl2_exts_custom.cpp](android/jni/dxvk_patches/dxvk_sdl2_exts_custom.cpp), [dxvk_log_android.cpp](android/jni/dxvk_patches/dxvk_log_android.cpp), [platform_sdl.c](runtime/platform/platform_sdl.c), [GpuDrivers.java](android/app/src/main/java/com/shiinobu/ff13/GpuDrivers.java)):**
  - Routed DXVK, LSFG ([instance.cpp](android/jni/third_party/lsfgvk/framegen/src/core/instance.cpp), [device.cpp](android/jni/third_party/lsfgvk/framegen/src/core/device.cpp)), and driver probes through a single loader entrypoint `ff13_vk_get_instance_proc_addr()` and dynamic `1.3 -> 1.2 -> 1.1` version negotiation (`ff13_vk_select_api_version()`) without duplicate SDL2 `libvulkan.so` handles or Vulkan 1.2 `pNext` structs on 1.1 drivers.
  - Added out-of-tree Android DXVK logger (`dxvk_log_android.cpp`) forwarding DXVK Info/Warn/Error lines to `logcat` (`DXVK`) and `<workspace>/Logs/*_d3d9.log`.
- **Hardware `BC1–BC5 -> ETC2/EAC` Texture Transcoder for System Stock Vulkan ([d3d9_bridge.h](runtime/graphics/d3d9_bridge.h), [d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp), [d3dx9.cpp](runtime/graphics/d3dx9.cpp), [dxvk_format_etc2.cpp](android/jni/dxvk_patches/dxvk_format_etc2.cpp), [d3d9_format_etc2.cpp](android/jni/dxvk_patches/d3d9_format_etc2.cpp)):**
  - When mobile GPUs lack desktop `textureCompressionBC` but support mandatory mobile `textureCompressionETC2` (System Stock Vulkan on Adreno, Mali, and Xclipse), transcodes `DXT1 -> ETC2_R8G8B8A1`, `DXT2..5 -> ETC2_R8G8B8A8`, `ATI1 -> EAC_R11`, and `ATI2 -> EAC_R11G11` at 1:1 block footprint (4×–8× lower VRAM than `A8R8G8B8` software fallback), mapped via custom DXVK FourCCs (`ETC1`, `ETC2`, `EAC1`, `EAC2`).
- **ARM64 Native Crash Backtrace, Tombstone Re-Raise & DXVK Log Bundling ([diag_posix.c](runtime/loader/diag_posix.c), [android/jni/CMakeLists.txt](android/jni/CMakeLists.txt), [FF13Log.java](android/app/src/main/java/com/shiinobu/ff13/FF13Log.java)):**
  - Upgraded `crash_signal_handler()` to record thread name (`prctl(PR_GET_NAME)`), `pid`/`tid`, `si_code`, ARM64 `PC`/`LR`/`SP`/`FP`/`PSTATE`/`X0..X30`, `dladdr()` module+offset/symbol resolution, and 24-frame `_Unwind_Backtrace`, flushing registers via `rt_log_sync_to_master(0)` before unwinding and re-raising the fatal signal (`SIG_DFL` + `tgkill`) so Android `debuggerd` captures `REASON_CRASH_NATIVE` and `last_crash_tombstone.pb`.
  - Extended `FF13Log.shareLogZip()` to bundle `Logs/*_d3d9.log` / `Logs/dxvk*` and `Config/dxvk_override.conf` (when present) alongside `Logs/ff13.log` and `last_crash_tombstone.pb`.
- **Side-by-Side `.pgorec` Package & `sgw.dll` Lite MD5 Bypass (`fe3a23f`, `1498fa5`):**
  - Assigned `.pgorec` Application ID suffix and `PGO` label to PGO Recorder builds so testers can install PGO Recorder side-by-side with Beta/Release APKs sharing one workspace; added `0x00C1BC10` (`SgwWrapper_Init`) offline HLE override in [sgw.c](runtime/middleware/sgw.c) and [overrides.json](config/ff13/overrides.json) so CLEAN Lite installs without `sgw.dll` boot directly.

### Fixed
- **Mali Proprietary Stock Vulkan Vertex Stretch & Dynamic VB Race ([dxvk_adapter_ahb.cpp](android/jni/dxvk_patches/dxvk_adapter_ahb.cpp), [d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp)):**
  - Disabled `VK_EXT_extended_dynamic_state` (`vkCmdBindVertexBuffers2EXT` `pSizes` clamping bug) and `VK_EXT_robustness2` on proprietary ARM Mali drivers (`vendorID == 0x13B5`, non-PanVK) and removed unsafe `D3DLOCK_NOOVERWRITE` injection on `flags == 0` vertex buffer locks.
- **Vulkan `LSFG + FSR` Corruption & Compatibility ([ff13_lsfg.h](android/jni/ff13_lsfg.h), [ff13_lsfg.cpp](android/jni/ff13_lsfg.cpp), [vulkan_presenter_lsfg.cpp](android/jni/dxvk_patches/vulkan_presenter_lsfg.cpp), [ff13_fsr.cpp](android/jni/ff13_fsr.cpp)):**
  - Matched `VK_IMAGE_USAGE_STORAGE_BIT` on shared `AHardwareBuffer` images (UBWC/AFBC layout consistency), added one-time `VK_IMAGE_LAYOUT_GENERAL` init and symmetric `VK_QUEUE_FAMILY_EXTERNAL` handoff, removed dual-swapchain `directNativePass`, dropped false `VK_EXT_robustness2` requirement so System Stock Vulkan Adreno can run LSFG via `fallbackDescriptorImage`, fixed FSR fallback double-acquire, and expanded FSR descriptor ring from `8` to `32`.
- **Save Game Creation & Camera Rotation Unlock ([kernel32.c](runtime/win32/kernel32.c), [entry_android.c](runtime/loader/entry_android.c), [user32.c](runtime/win32/user32.c)):**
  - Implemented recursive parent directory creation in `CreateFileA` (`O_CREAT`) / `CreateDirectoryA`, mapped missing parent paths to `ERROR_PATH_NOT_FOUND (3)` (matching FF13 `f_839A60`), and pre-created `Saves/SquareEnix/FinalFantasyXIII/save` at Android startup; logged a warning when a user `Config/dxvk_override.conf` overrides `d3d9.shaderModel`.
  - Dispatched `WM_ACTIVATEAPP`, `WM_ACTIVATE (WA_ACTIVE)`, and `WM_SETFOCUS` on main window show in non-Win32 builds so FF13's `WndProc` sets `*(uint8_t*)0x283EAD0 = 1`, unlocking `SysMouse` camera rotation for both touchscreen swipe and right analog stick.

### Verified (Offline, Build & Redmi Launcher/Workspace)
- **PGO Profile Merge & Builds:** Merged 3 live sessions including tester `ff13.profraw` (`18.41 MB`) into `build/android/ff13_android.profdata` (`67,434` functions, `exit code 0`); Windows host `cmake --build build/win --target ff13_host` (`exit code 0`); Android **Beta 2** `ff13-beta2-android-arm64.apk` (`142.74 MB`, `PGO+ThinLTO`, v3-signed, `exit code 0`) and `ff13-beta2-pgorec-android-arm64.apk` (`197.47 MB`, `PGO-Recorder+ThinLTO`, v3-signed, `exit code 0`).
- **Isolated Checks:** Khronos DFS v1.3 Section 18 ETC2/EAC reference decoder test (`0/16` punchthrough alpha mismatch, `39.89 dB` gradient PSNR, `exit code 0`); NDK `llvm-nm -D` dynamic symbol audit across `libff13_gpu_lsfg.so`, `libdxvk_d3d9.so`, and `libmain.so` (`dladdr@LIBC`, `prctl@LIBC`, `sigprocmask@LIBC`, `ff13_vk_*`, `ff13_lsfg_*`, `ff13_fsr_*` clean, `exit code 0`).
- **On-Device Status (`Xiaomi 2209116AG`, Android 13):** Installed both Beta 2 APKs (`Success`), pushed CLEAN Lite `White_Data` (`99/99` zones) to `/sdcard/FF13-Recomp-Beta/White_Data/`, and verified cold Launcher boot (`1042 ms`, `CLEAN Verified · Lite Edition`). Live 3D in-game verification of Beta 2 (System Stock Vulkan `ETC2/EAC`, camera, save slot, `LSFG+FSR`) and Android 16 Mali (`mt6789` API 36 `SIGSEGV host 0x50` follow-up) remain pending live device runs.

---

## [M7 — Track 7] — 2026-12-19 (Package Migration `com.shiinobu.ff13`, Beta Channel & `BetaGate`, Title-Case CLEAN Workspace, DOAX3S Portrait Launcher & Quick Menu, Auto-Pause & Top-Center Performance Overlay)

> **Scope note:** Added under Milestone M7 to prepare public Beta distribution; M7 Track 4 remains intentionally deferred per user instruction.

### Added
- **Release / Beta / Closed Test Channel Architecture & `BetaGate` ([BetaGate.java](android/app/src/main/java/com/shiinobu/ff13/BetaGate.java), [build_android.ps1](tools/build/build_android.ps1), [build.gradle](android/app/build.gradle), [AndroidManifest.xml](android/app/src/main/AndroidManifest.xml)):**
  - Migrated Android package namespace to `com.shiinobu.ff13` (Release), `com.shiinobu.ff13.beta` (Public Beta, side-by-side installable), and `com.shiinobu.ff13.beta.<track>` (Closed Test Tracks), with build-time generated `BuildConfig.java` and staged manifest `versionCode`/`versionName` substitution (`-Beta`, `-BetaNumber`, `-BetaLabel`, `-BetaTrack`, `-VersionName`, `-VersionCode`; outputs `ff13-recomp-android-arm64.apk` / `ff13-beta<N>-android-arm64.apk`).
  - Added remote Beta kill-switch & minimum-version gate (`BetaGate.java`) backed by public repository `https://github.com/shiinobu/ff13-beta-android` (`beta-channel.json` and `beta-channel-<track>.json`, plus `debug.ff13.beta_url` override and persistent `betaEnded` lock).
- **Title-Case CLEAN Workspace & Unified Newest-First Logging ([AppSettings.java](android/app/src/main/java/com/shiinobu/ff13/AppSettings.java), [FF13Log.java](android/app/src/main/java/com/shiinobu/ff13/FF13Log.java), [LogShareProvider.java](android/app/src/main/java/com/shiinobu/ff13/LogShareProvider.java), [entry_android.c](runtime/loader/entry_android.c), [dispatch.c](runtime/loader/dispatch.c), [diag_posix.c](runtime/loader/diag_posix.c), [rt.h](runtime/loader/rt.h)):**
  - Standardized internal workspace at `/sdcard/FF13-Recomp/` (Release) and `/sdcard/FF13-Recomp-Beta/` (Beta) with Title-Case folders: `White_Data/` (automatic lowercase `white_data/` fallback), `Saves/`, `Cache/Dxvk/`, `Cache/Lsfg_Spv/`, `Config/`, `Logs/ff13.log`, `Mods/` (`.nomedia`), `Texture/` (`.nomedia`), bilingual EN+ID `README.txt`, and non-destructive legacy save migration.
  - Added unified newest-first `Logs/ff13.log` (`2 MiB` cap, atomic prepend) combining Launcher logs, timestamped native `rt_log` (`[YYYY-MM-DD HH:MM:SS.mmm]`), Java uncaught exceptions (`Launcher` & `:game`), POSIX signal crashes (`rt_log_sync_to_master`), package-filtered `ApplicationExitInfo` (`ctx.getPackageName()`), Android 12+ native tombstone `.pb` archival, and one-tap `Share Log (.zip)` via pure-Framework read-only `LogShareProvider`.
- **DOAX3S-Style Portrait Launcher, Custom Branding & 2-Column Landscape Quick Menu ([LauncherActivity.java](android/app/src/main/java/com/shiinobu/ff13/LauncherActivity.java), [SettingsDialog.java](android/app/src/main/java/com/shiinobu/ff13/SettingsDialog.java), [FF13Activity.java](android/app/src/main/java/com/shiinobu/ff13/FF13Activity.java)):**
  - Redesigned `LauncherActivity` (portrait-locked) with custom hero banner (`drawable-nodpi/ff13_banner.png`, `1266×350`) and app icon (`drawable-nodpi/ic_launcher.png`, `512×512`), inline scrollable cards (CLEAN SHA-256 game-data verifier with `Browse` / `Auto-Detect` / `Re-Verify`, Graphics, Effects, Performance/Audio, GPU/DXVK, simplified `Frame Generation (Lossless)` auto-disabling sub-controls when `Lossless.dll` is missing or `Off`, `View / Share Log`, `Reset Settings`), sticky bottom `Play` bar, and seamless `EXTRA_RESTART` handoff.
  - Redesigned in-game `SettingsDialog` as a 2-column landscape Quick Menu (`Display`, `Effects`, `Performance`, `GPU & DXVK`, `LSFG`, `Controls`) with `● GAME PAUSED` status badge, dark-styled custom selectors, simplified `LSFG` auto-disable, `Edit Layout`, `Restart`, true `Exit Game` (returns straight to Android Home Screen and terminates `:game`), and `Resume`.
- **Native Game Auto-Pause & Top-Center 1 Hz Performance Overlay ([d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp), [platform_sdl.c](runtime/platform/platform_sdl.c), [TouchOverlayView.java](android/app/src/main/java/com/shiinobu/ff13/TouchOverlayView.java)):**
  - Added `rt_d3d9_set_game_paused()` and `nativeSetGamePaused` (`23` JNI exports total, migrated to `Java_com_shiinobu_ff13_FF13Activity_*`) so opening in-game Settings or Layout Editor cleanly pauses `T1` and resets frame timing on resume; routed Android PGO recorder flushes (`FF13_PGO_GENERATE`) to internal storage `<workspace>/PGO/ff13.profraw` (`FF13_PGO_DIR`, `-pgorec` APK suffix) for easy sharing.
  - Hid the `PAD` toggle button, centered `⚙` (`x=0.50`) flanked by `SKIP` (`0.415`) and `PAUSE` (`0.585`), and implemented a MangoHud-style Top-Center glass-pill Performance Overlay (`Off`, `Minimal`, `Compact`, `Full + Graph` with 48-sample frametime sparkline) driven by a smoothed `1 Hz` integer-only (`0`-decimal) FPS/frametime calculator with automatic vertical spacing above `SKIP / ⚙ / PAUSE`.

### Verified (Live Android `2209116AG` & Beta Channel Repository)
- **Android Build & ELF/JNI Audit:** `tools/build/build_android.ps1 -LiftedOpt -O2 -LiftedJobs 4` (`exit code 0`, `ff13-recomp-android-arm64.apk` `133.26 MB`, v3-signed, `23/23` `Java_com_shiinobu_ff13_FF13Activity_*` JNI exports verified via `llvm-nm`).
- **Live on `2209116AG` (Snapdragon 732G, Adreno 618, Android 13):**
  - Verified Portrait DOAX3S Launcher (`CLEAN Verified · Partial FMV (2/18)`), Title-Case `/sdcard/FF13-Recomp/` directory creation (`.nomedia`, bilingual `README.txt`), and package-filtered newest-first `Logs/ff13.log`.
  - Verified hidden `PAD` toggle, centered `SKIP — ⚙ — PAUSE`, and native auto-pause during Settings (`0` presents over 3 seconds, CPU dropped `21% -> 4%`, resumed immediately at `59.8 FPS`).
  - Verified 2-column landscape Quick Menu, `LSFG` auto-disable when `Lossless.dll` is missing/off, `Restart` (`:game` PID `28513 -> 28681`), `Exit Game` returning cleanly to `com.miui.home/.launcher.Launcher` with `:game` terminated, and Top-Center `Compact` / `Full + Graph` Performance Overlay with zero overlap.
- **Public Beta Channel Repo:** Created `https://github.com/shiinobu/ff13-beta-android` (`093c6d5` on `main`) and verified `https://raw.githubusercontent.com/shiinobu/ff13-beta-android/main/beta-channel.json` returns HTTP 200 valid JSON.

---

## [M7 — Track 6] — 2026-12-18 (PC 65k-Function PGO Census, Engine Frame-Pacer Unlock, 24 Bit-Exact C/NEON/SSE2 Overrides, D3D9 State Deduplication, Flicker-Free `dxvk-async` & Full PGO + ThinLTO)

> **Scope note:** Added under Milestone M7 per user instruction; M7 Track 4 remains intentionally deferred.

### Added
- **Full-Program PGO (`-fprofile-instr-generate` / `-fprofile-instr-use`) + ThinLTO (`-flto=thin`) Build Pipeline ([CMakeLists.txt](CMakeLists.txt), [android/jni/CMakeLists.txt](android/jni/CMakeLists.txt), [build_win.ps1](tools/build/build_win.ps1), [build_android.ps1](tools/build/build_android.ps1)):**
  - Enabled AST-keyed frontend PGO instrumentation (`-O1 -fprofile-instr-generate`, periodic 300-frame + `onPause()` atomic `rt_pgo_flush()` in [d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp) & [platform_sdl.c](runtime/platform/platform_sdl.c)) feeding `-O2 + ThinLTO` across all 64 lifted C chunks (`ff13_00.c..ff13_63.c`, `bink2_lifted.c`) and runtime (`--thinlto-cache-dir`, `--thinlto-jobs=4`, `-ffunction-sections -fdata-sections`, `--gc-sections`, IR `-mllvm,-hot-cold-split=true`, `-fvisibility=hidden`; deliberately omitting `-fsplit-machine-functions` on NDK r28c Clang 19).
- **Per-Frame CPU/Wait/Present/Draw Telemetry ([d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp), [kernel32.c](runtime/win32/kernel32.c), [rt.h](runtime/loader/rt.h)):**
  - Added `[perf]` 120-frame window telemetry tracking `wall_ms`, `busy_ms`, `wait_ms` (`T1` `WaitForSingleObject`/`Sleep`/pacer waits), `pres_ms`, slow-frame histograms (`>34ms / >51ms / >100ms`), `draws/f`, `consts/f`, `states/f`, and `dedup/f` (opt-in on Android via `FF13_PERF_STATS=1` or `<save_dir>/perf_stats.on` so normal gameplay incurs zero overhead).
- **Engine `16.683 ms` (`59.94 Hz`) Step Frame-Pacer Unlock & 1s DirectInput Rescan Elimination ([crt_overrides.c](runtime/loader/crt_overrides.c), [overrides.json](config/ff13/overrides.json)):**
  - Wrapped `0x00E8D220` (`FramePacer::On1msTimerTick`), `0x00E8D460` (`FramePacer::FlipAndWait`), and `0x00822690` (`DInput::ContinuousControllerRescan`), plus live Android UI toggle `Unlock Engine Frame Pacer (Fix 20/30 FPS Step Lock, live)` (`nativeSetFramePacerUnlock`, `21` JNI exports total):
    - Sets `[pacer + 0x00] = 250000.0f` so `0x00E8D490` quantizes `vblank_step = (int)(300000.0f / 250000.0f) = 1` (`3.33 µs`, breaking the `60 -> 30 -> 20 -> 15 FPS` quantization trap), eliminates `WaitForSingleObject(INFINITE)` boot stalls on ARM64, sleeps `0.00 ms` when behind target FPS, and gives Crystal Tools's `[pacer + 0x38]` (`0x0040E880`) job-queue worker pump up to `4 ms`/frame during active streaming bursts (`< 2 µs` exit when queues are empty, preventing post-attack cutscene/tutorial streaming starvation).
- **20 New Disassembly-Verified & Bit-Exact Tested `host_overrides` + `0x00BED460` `wrap_override` ([crt_overrides.c](runtime/loader/crt_overrides.c), [overrides.json](config/ff13/overrides.json)):**
  - Surfaced by a full 65,614-function / 3,400-frame PC `llvm-profdata` census (`20,469` active game functions) and verified across `>170,000` randomized differential test vectors (`10,000` per math/algorithmic function) with **`0` bit mismatches** against original lifted x86 C:
    - `0x0100DD36` (`__security_check_cookie`, `45.90M` calls / `7,686` sites), `0x00EC1FF0` (`RenderResourceTable_Remove`, `1.025B` blocks — #1 loop in FF13, 4-wide NEON/SSE2 backwards 32,768-slot scan), `0x00BED460` (`ScriptSymbol_LookupXorTable`, `856.5M` blocks — #2 in FF13, in-place `0xAB` XOR lookup), `0x00536990` (`Mat4_Inverse`, `149.6M` blocks), `0x004633A0` (`Buffer5000_Zero`, `111.3M` blocks), `0x00743C70` (`Quat_Mul`, `92.6M` blocks), `0x0041E450` (`StrCmp_Signed`, `7.26M` calls), `0x00EA58D0` (`RbTreeU32_EqualRange`, `3.58M` calls), `0x00515C00` (`Mat3x4_ToQuat`, `65.0M` blocks), `0x00517130` (`Mat4_FromQuat2`, `41.1M` blocks), `0x00744160` (`Mat4_FromQuat`, `39.5M` blocks), `0x005148B0` (`Vec4_RsqrtNR`, `25.8M` blocks), `0x00536830` (`Vec4_RcpNR`), `0x00455880` (`Vec4_LoadCopy`, `6.92M` calls / `8,551` sites), `0x00534B70` (`Mat4_Assign`, `5.35M` calls), `0x00456970` (`Mat4_Mul`, `4.41M` calls eliminating `17.66M` nested `f_4559B0` calls), `0x00637D40` (`Vec4_ClearW`, `2.58M` calls), `0x00515BB0` (`Vec4_Ctor4`, `1.86M` calls), `0x00456F30` (`Vec3_Dot3Vec`), `0x00517C80` (`Vec4_Negate`), and `0x00727710` (`Vec4_Scale`).
- **D3D9 Redundant State Shadow Cache ([d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp), [gen_d3d9_bridge.py](tools/build/gen_d3d9_bridge.py), [d3d9_bridge_gen.cpp](runtime/graphics/d3d9_bridge_gen.cpp)):**
  - Added `D3d9StateCache` deduplicating redundant `SetRenderState`, `SetSamplerState` (post-filter/LOD override), `SetStreamSource`, and `SetStreamSourceFreq` calls (`13,400–20,302` redundant COM/DXVK calls eliminated **per frame** in 3D scenes; `SetStreamSourceFreq` reduced `3,504,016 -> 16`, `-99.9995%`), with spec-exact Stream 0 invalidation on `DrawPrimitiveUP`/`DrawIndexedPrimitiveUP` (slots `83`/`84`), `CreateDevice`, `Reset`, and `com_forget`.
- **Out-of-Tree Flicker-Free `dxvk-async` Pipeline Compiler ([dxvk_graphics_async.cpp](android/jni/dxvk_patches/dxvk_graphics_async.cpp), [AppSettings.java](android/app/src/main/java/com/ff13recomp/app/AppSettings.java), [SettingsDialog.java](android/app/src/main/java/com/ff13recomp/app/SettingsDialog.java)):**
  - Compiles `VkPipeline` objects outside `m_mutex` for lock-free parallel `DxvkStateCache` warm-up and offloads non-depth-writing alpha-blended 3D VFX/particle pipelines (`blendEnable && !writesDepth`) to 3 background workers (`nice +2`, `FF13_DXVK_ASYNC=1` default) while keeping opaque/depth-writing 3D character, enemy, world, and 2D UI/FMV draws strictly synchronous so characters and enemies never blink out on new pipeline permutations (`refs/` untouched).

### Verified (Offline, Windows x64 Host & Live Android `2209116AG`)
- **Offline & Windows x64 `-O2 + PGO + ThinLTO` (`build/win/ff13_host.exe`):**
  - `python tools/recomp/lift.py` (`61,928 / 62,329` lifted, generated C shrunk by `~115,000` lines to `5,973,668` lines / `287.34 MB`, `exit code 0`), `python tools/verify/difftest.py` (`46/46 PASSED`), standalone differential test (`>170,000` randomized vectors, `0` bit mismatches), M2 gate `--stop-at-d3d9` (`exit code 0`).
  - 3,400-frame automated gameplay benchmark (boot -> Title -> Chapter 1 3D Hanging Edge -> Manasvin Warmech 3D Battle): total wall time dropped **`91,578 ms -> 57,718 ms`** (`58.9 FPS` average from cold boot, **`1.59×` faster**); `T1` CPU `busy_ms` per draw dropped **`0.060–0.075 ms/draw -> 0.029–0.031 ms/draw`** (**`>2.0×` faster per draw**); 12 consecutive `424x240 Ultra Low` battle frames (`frame_3600..3605`, `frame_3900..3905`) verified 100% solid (`>100,700 / 101,760` non-black pixels, `0` flicker).
- **Live on `2209116AG` (Snapdragon 732G, Adreno 618, Turnip T30, Android 13, `-O2 + PGO + ThinLTO` APK `141.72 MB`, `libmain.so` `87.33 MB`):**
  - Merged two authentic live 3D gameplay PGO profiles (`ff13_android.profdata`, `67,398` functions, `4,116,527,152` execution counts covering Title, Chapter 1 3D Hanging Edge, Manasvin Warmech Battle, Sazh Mid-Battle Cutscene, Hanging Edge Field Exploration, and Pantheron Battle).
  - **3D Cutscenes & Mid-Battle Cinematics (`424x240 Ultra Raw`, Turnip T30):** jumped from **`22.0–28.9 FPS`** (M7 Track 5) to **`32.0–44.4 FPS`** (`busy=16.76–20.46 ms`, `pres=0.15–0.18 ms`, `0` post-attack streaming stalls, `0` character blink-outs).
  - **Steady Full-HUD 3D ATB Battle (`224–264 draws/f`, Sazh + Lightning vs Manasvin Warmech):** jumped from **`17.0–20.0 FPS` step-locked** (M7 Track 5) to **`27.4–32.0 FPS`** (`30.4 FPS` 120-frame window average, `busy=25.67–28.57 ms`, `dedup/f=13,228–15,947` redundant D3D9 calls eliminated per frame, `TOTAL PSS 1,084 MB`, `37–39°C`).
  - **Controlled Live In-Game A/B Pacer Toggle (`Hanging Edge Field Bridge`, identical `218 draws/f`, `7,050 consts/f`, `14,004 dedup/f` camera shot on same PID):**
    - `Unlock Engine Frame Pacer = OFF`: **`19.3–19.7 FPS`** (`51.84 ms` wall: `busy=34.45 ms`, `wait=17.21 ms` vblank step-lock).
    - `Unlock Engine Frame Pacer = ON`: **`29.7–31.4 FPS`** (`33.71 ms` wall: `busy=26.67 ms`, `wait=6.89 ms`, **`+54%` to `+60%` instant FPS gain**, Lightning 100% solid across consecutive seconds).
  - **Live 6s `simpleperf` on 3D ATB Battle:** `__memcpy` dropped **`4.54% -> 1.52%` (-67%)**, `rt_call` dropped **`0.86% -> 0.42%` (-51%)**, all 20 new overrides vanished from top 30 (`<0.35%` each), and no game function in `ffxiiiimg.exe` exceeds `1.45%` CPU.

---

## [M7 — Track 5] — 2026-12-18 (Raw Performance: Engine Effect Toggles, 240p, Native `-MSAA`/`-Shadow`, Audio Low-CPU & `f_FFFFB0`)

> **Scope note:** Added under Milestone M7 per user instruction; M7 Track 4 remains intentionally deferred.

### Added
- **Reversible Lifter `wrap_overrides` Mechanism ([lift.py](tools/recomp/lift.py), [overrides.json](config/ff13/overrides.json)):**
  - Emits original lifted functions as `static void f_XXXXXX_orig(CPU *c)` and delegates `f_XXXXXX` to `rt_wrap_XXXXXX(c, f_XXXXXX_orig)` so engine-level graphics toggles are 100% live-reversible with zero behavior change when enabled.
- **9 Verified Engine-Level Live Graphics Toggles ([crt_overrides.c](runtime/loader/crt_overrides.c), [rt.h](runtime/loader/rt.h), [d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp)):**
  - `0x00E51460` (`PostEffectManager::Draw`): saves/masks `[inner+0x24..0x2D]` (`+0x24` Volumetric Light, `+0x25` Glare/Bloom, `+0x26` DOF, `+0x28/+0x2A/+0x2B/+0x2C/+0x2D` Blur/Filters; all 10 bytes when PostFX Master is OFF) around `orig(c)`.
  - `0x00CC37A0` (`RadialBlur::IsActive`): returns `0` when Blur or PostFX is OFF.
  - `0x00ECC280` (`DrawManager::DrawShadow`) & `0x00ECD120` (`DrawManager::DrawProjectionShadow`): clears native shadow flags `[ecx+0x870]`/`[ecx+0x874]` and skips projection shadows when Shadows are OFF.
  - `0x00ED73A0` (`LightEnv::DrawLights`), `0x00F82DB0` (`VertexLight::ApplyParam`), & `0x00F85B20` (`PixelLight::ApplyParam`): disables dynamic point lights via `DrawContext+0x8FC=1` (preserving directional + ambient lighting so characters remain brightly lit) when Lighting Mode >= Reduced.
  - `0x00C5CEC0` (`VfxParticleSubmit`): skips VFX particle submission when Particles are OFF.
  - `0x00F82610` (`FogShaderDriver::ApplyParam`): pushes `DrawContext+0x1C8` fog start/end to `1e6f` around `orig(c)` when Fog is OFF.
  - Live `SetSamplerState` overrides in [d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp) / [gen_d3d9_bridge.py](tools/build/gen_d3d9_bridge.py) (Texture Filtering: Game Default / Fast Bilinear AF=1 / Point Mip; Mipmap LOD Bias: `0 / +1 / +2`) and auto-clamping `SetViewport` fallback for ultra-low resolutions.
- **240p (`424x240`), Native `-MSAA=` & `-Shadow=`, Audio Low-CPU & `f_FFFFB0` Spinlock Backoff:**
  - Added `424x240 @ 60Hz` display mode in [user32.c](runtime/win32/user32.c), native `-MSAA=0/2/4` (default `0`, eliminating FF13's hidden default 4x MSAA `g_msaa=2` at `0x026E4F38`) and `-Shadow=256/512/1024` (default `512`) in [entry_android.c](runtime/loader/entry_android.c).
  - Added `rt_xaudio2_set_perf_mode()` in [xaudio2.c](runtime/com/xaudio2.c) (`0=Normal 48kHz`, `1=Low-CPU 2x-decimated`, `2=Silent Drain` preserving `XBuf` queue events).
  - Added `f_FFFFB0` (`SpinlockListTransfer`, `0.89%` post-M7 / `1.74%` pre-M7 `simpleperf`) atomic `yield`/`sched_yield` backoff + exact doubly-linked-list override in [crt_overrides.c](runtime/loader/crt_overrides.c).
- **Android UI `Effects` Tab & 1-Click Presets ([AppSettings.java](android/app/src/main/java/com/ff13recomp/app/AppSettings.java), [SettingsDialog.java](android/app/src/main/java/com/ff13recomp/app/SettingsDialog.java), [FF13Activity.java](android/app/src/main/java/com/ff13recomp/app/FF13Activity.java), [LauncherActivity.java](android/app/src/main/java/com/ff13recomp/app/LauncherActivity.java), [platform_sdl.c](runtime/platform/platform_sdl.c)):**
  - Added 6th Settings tab `Effects` with 1-click `Default` / `Performance` / `Ultra Raw FPS` presets and all live effect toggles, `424x240 (240p)` + `3D MSAA` + `Shadow Map Size` in `Display`, `Audio CPU Mode` in `Controls`, and 2 new JNI exports (`nativeSetGfxOpts`, `nativeSetAudioPerfMode`, `20` total).

### Verified (Offline, Windows Host & Live Android `2209116AG`)
- **Offline / Windows Host:** `python tools/recomp/lift.py` (`61,928 / 62,329` lifted, `0` user traps, `exit code 0`), `python tools/verify/difftest.py` (`46/46 PASSED`, `exit code 0`), isolated `check_m7_raw.py` (`f_FFFFB0` list transfer + `SetViewport` clamp, `exit code 0`), `build_win.ps1` (`exit code 0`, 0 warnings), M2 gate `--stop-at-d3d9` (`exit code 0`), Windows `424x240 -MSAA=0 -Shadow=256` Ultra Raw 500-frame render (`60.0 FPS`, `frame_460.bmp` `424x240`, `100,912 / 101,760` non-black pixels, `exit code 0`), and `build_android.ps1 -LiftedOpt -O2 -LiftedJobs 4` (`exit code 0`, v3-signed `135.39 MB` APK, `20/20` JNI exports).
- **Live on `2209116AG` (Snapdragon 732G, Adreno 618, Android 13, LSFG Off, FSR Off):**
  - **`960x540 Ultra Raw` (Turnip T30, `-MSAA=0 -Shadow=256`):** Title Screen bright white `29.8–30.0 FPS` (`35°C`); 3D Hanging Edge & Manasvin Warmech Battle **`18.5–29.2 FPS`** (steady battle **`19.3–19.9 FPS`**, `d3d_present=0 ms`, `TOTAL PSS 985 MB`, `36°C`). Live mid-game A/B toggle on same PID (`Ultra Raw -> Default` at `-MSAA=0`) dropped steady battle FPS immediately from **`19.7–19.9 FPS` to `15.6–15.9 FPS`** (~`+26%` raw lift from effect toggles alone, `0` crashes).
  - **`simpleperf` 6s on live 3D Battle (`540p Ultra Raw`):** total samples dropped **`8,945 → 8,588`** despite ~30% higher FPS; `f_FFFFB0`, `route_voice`, and `next_frame` vanished from top 35; `engine_pass` dropped `1.30% → 0.72%` (-45%); `rt_call` dropped `1.25% → 0.86%`.
  - **`424x240 (240p) Ultra Raw` (Turnip T30 vs System Stock Vulkan A/B):**
    - Turnip T30: bright white Title `30.0 FPS`, 3D Hanging Edge cutscene **`22.0–28.9 FPS`**, steady Manasvin Warmech Battle **`17.0–20.0 FPS`** (`d3d_present=0–1 ms`, `TOTAL PSS 1,034 MB` / `Graphics 544 MB`).
    - System Stock Vulkan: bright white Title `30.0 FPS`, 3D Hanging Edge cutscene **`24.9–27.7 FPS`**, steady Manasvin Warmech Battle **`16.9–20.4 FPS`** (`d3d_present=0–1 ms`, `TOTAL PSS 1,224 MB` / `Graphics 696 MB`, `+190 MB` RAM from software BC decode).
  - **Root-Cause Diagnosis of Gameplay Instability:** Both Turnip T30 (`1.4 FPS` / `d3d_present=303 ms`) and System Stock Vulkan (`0.4 FPS` / `2482 ms` / `d3d_present=379 ms`) hit identical severe first-time shader compilation stutters at shader waves `#1150..#1350` because DXVK 1.9.2b compiles new `VkPipeline` objects synchronously (no `dxvk.enableAsync`/GPL), and cutting pixels `5.1×` (`540p -> 240p`) yielded nearly identical steady battle FPS (`~19.5 FPS` at `d3d_present=0–1 ms`), proving steady gameplay is `T1` CPU-bound (`__memcpy` `4.54%`, `f_F14110` `2.13%`, `f_515C00` `1.70%`, `f_536990` `1.51%`, `f_743C70` `1.49%`), not caused by the Turnip driver.

---

## [M7 — Tracks 1–3] — 2026-12-18 (DXVK TBDR, AMD FSR 1.0, LSFG 4-Slot & FMV Auto-Bypass, 4 NEON Overrides, Lifecycle & Thermal Control)

> **Scope note:** M7 Track 4 (removal of legacy M2 files `d3d9_boot.c`/`dinput8_stub.c`, Launcher Save Manager, release-signed APK & cleanup) is intentionally deferred per user instruction.

### Added
- **Track 1 — Out-of-Tree DXVK TBDR Optimization (`refs/` untouched):**
  - Added [dxvk_renderpass_tbdr.cpp](android/jni/dxvk_patches/dxvk_renderpass_tbdr.cpp) (swapped via [android/jni/CMakeLists.txt](android/jni/CMakeLists.txt), controlled by `FF13_DXVK_TBDR=0/1`, default `1`): applies `VK_ATTACHMENT_STORE_OP_NONE` (`1000301000`) on read-only depth render passes, sets `stencilLoadOp`/`stencilStoreOp = DONT_CARE` for depth-only formats, and fixes upstream DXVK 1.9.2b setting `VK_IMAGE_ASPECT_STENCIL_BIT` on depth-only clear masks.
  - Extended [dxvk_adapter_ahb.cpp](android/jni/dxvk_patches/dxvk_adapter_ahb.cpp) to probe and enable `VK_KHR_load_store_op_none` / `VK_EXT_load_store_op_none` (`FF13Tbdr` logcat tag), and bumped `kMaxCachedFramebuffers` from `64` to `128` in [dxvk_device_cached.cpp](android/jni/dxvk_patches/dxvk_device_cached.cpp).
- **Track 1 — AMD FidelityFX FSR 1.0 (EASU + RCAS) Vulkan Presenter:**
  - Added GLSL shaders [fsr_fullscreen.vert](android/jni/shaders/fsr_fullscreen.vert), [fsr_easu.frag](android/jni/shaders/fsr_easu.frag), and [fsr_rcas.frag](android/jni/shaders/fsr_rcas.frag), SPIR-V build tool [gen_fsr_spv.py](tools/build/gen_fsr_spv.py) (compiling via NDK 28 `glslc` into [ff13_fsr_spv.h](android/jni/ff13_fsr_spv.h)), and Vulkan presenter engine [ff13_fsr.h](android/jni/ff13_fsr.h) + [ff13_fsr.cpp](android/jni/ff13_fsr.cpp) (modes `Off`, `RCAS`, `EASU+RCAS`; sharpness `0–100%`; renders directly into swapchain `VkImageView`s both standalone and integrated with LSFG AHB views).
- **Track 1 — 4 New Measured NEON/C CPU Overrides:**
  - Added `f_457E50` (`AABB_TransformMat4`, 8-corner NEON transform, `1.60%` baseline `simpleperf`), `f_455D80` (`Mat4_Copy`, `0.54%`), `f_455840` (`Vec4_Assign`, `0.41%`), and `f_458460` (`Vec4_Add`, `0.41%`) in [crt_overrides.c](runtime/loader/crt_overrides.c) with provenance recorded in [overrides.json](config/ff13/overrides.json).
- **Track 2 & 3 — Android Lifecycle, Audio Focus, FMV Auto-Bypass & Thermal Control:**
  - Wired `rt_bink2_is_playing()` / `rt_bink2_last_close_frame()` in [bink2.c](runtime/middleware/bink2.c) and [rt.h](runtime/loader/rt.h) to notify `ff13_lsfg_set_fmv_active(1/0)` automatically during real Bink2 FMVs (keeps LSFG chain warm for `0 ms` instant resume and resets `frameNo = 0`).
  - Added 8-frame post-`BinkClose` confirm/skip key guard in [dinput8.c](runtime/input/dinput8.c) to prevent accidental Title Screen fade-in aborts.
  - Added `rt_xaudio2_set_paused()` in [xaudio2.c](runtime/com/xaudio2.c) (`SDL_PauseAudioDevice` + `SDL_ClearQueuedAudio`), `AudioFocusRequest` + `onPause()`/`onResume()` + `clearTouchState()` in [FF13Activity.java](android/app/src/main/java/com/ff13recomp/app/FF13Activity.java) and [TouchOverlayView.java](android/app/src/main/java/com/ff13recomp/app/TouchOverlayView.java).
  - Added Android thermal & battery temperature polling (`PowerManager.getCurrentThermalStatus()` + `BatteryManager.EXTRA_TEMPERATURE`), API 31+ `PerformanceHintManager` (ADPF, with graceful fallback on devices without vendor HAL support), progressive non-`T1` worker `Sleep(0)` thermal backoff (`100 → 250 → 500 → 1000 µs`) via `rt_k32_set_thermal_level()` in [kernel32.c](runtime/win32/kernel32.c) & [entry_android.c](runtime/loader/entry_android.c), 5 new JNI exports in [platform_sdl.c](runtime/platform/platform_sdl.c) (18 total), and live UI controls/HUD telemetry in [AppSettings.java](android/app/src/main/java/com/ff13recomp/app/AppSettings.java), [SettingsDialog.java](android/app/src/main/java/com/ff13recomp/app/SettingsDialog.java), and [TouchOverlayView.java](android/app/src/main/java/com/ff13recomp/app/TouchOverlayView.java).

### Changed
- **LSFG 4-Slot Pipelined Ring, Zero-Blit Native Pass-Through & Compute-Aware Pacer:** upgraded [ff13_lsfg.h](android/jni/ff13_lsfg.h), [ff13_lsfg.cpp](android/jni/ff13_lsfg.cpp), and [vulkan_presenter_lsfg.cpp](android/jni/dxvk_patches/vulkan_presenter_lsfg.cpp) to a 4-slot command/fence ring (eliminating post-present `waitFences` GPU stalls), zero-blit `directNativePass` when `FSR=Off && swapImageCount >= 3`, direct AHB `VkImageView` handoff to FSR 1.0, and a compute-time-aware frame pacer with `[8 ms, 120 ms]` outlier clamping.

### Verified (Offline, Windows Host & Live Android `2209116AG`)
- **Offline / Windows Host:** `python tools/build/gen_fsr_spv.py` (`exit code 0`), `python tools/recomp/lift.py` (`61,928 / 62,329` lifted, `0` user traps, `exit code 0`), isolated scratch check `check_m7_overrides.py` (`500/500` randomized `AABB_TransformMat4` bit-exact matches, `exit code 0`), `python tools/verify/difftest.py` (`46/46 PASSED`, `exit code 0`), `build_win.ps1` (`exit code 0`, 0 warnings), M2 gate `--stop-at-d3d9` (`exit code 0`), Windows 700-frame Title render (`frame_680.bmp` `960x540`, `510,127 / 518,400` non-black pixels, `exit code 0`), and `build_android.ps1 -LiftedOpt -O2 -LiftedJobs 4` (`exit code 0`, v3-signed `135.35 MB` APK, `18` JNI / `15` GPU+LSFG+FSR exports, `0` leaked SPIR-V symbols).
- **Save `.dat` Enumeration (Windows & Android):** confirmed `SHGetFolderPathA(0x001C)` + `FindFirstFileA("*.dat")` cleanly enumerates `ff13-00.dat` on both Windows (`generated/data/saves/SquareEnix/FinalFantasyXIII/save/`) and Android (`/sdcard/Android/data/com.ff13recomp.app/files/saves/SquareEnix/FinalFantasyXIII/save/`).
- **Live on `2209116AG` (Snapdragon 732G, Adreno 618, Turnip T30, Android 13):**
  - `FF13Tbdr: Enabled VK_KHR_load_store_op_none` active; `FF13Fsr: FSR 1.0 pipelines ready (swap=1920x1080 fmt=37 imgs=5)`.
  - **`simpleperf` 6s on live 3D Hanging Edge (`cpu-clock -f 1000`):** total samples dropped **`9,941 → 8,945` (-10.0%)**; `f_457E50` dropped `1.60% → 0.48%` (-73%); `f_455D80`, `f_455840`, and `f_458460` disappeared from top hotspots (`<0.1%`).
  - **Live 3D Manasvin Warmech Battle (`960x540`, Turnip T30, TBDR ON):** FSR 1.0 EASU+RCAS standalone at `FPS 13.6`, FSR 1.0 + LSFG 2x (`3.1P`) at **`FPS 10.3 (97.3ms) | LSFG 20`** (`PurpleVK publi · FSR · 40°C`, `TOTAL PSS 1.06 GB`), and LSFG 2x + FSR Off (`directNativePass`) at **`FPS 12.4 (80.7ms) | LSFG 25`** (zero-blit saved ~16.6 ms/frame with 0 flicker).
  - **LSFG FMV Auto-Bypass:** confirmed live `LSFG auto-bypassed for active Bink2 FMV (native 60fps)` and instant `LSFG resumed after Bink2 FMV` (`0 ms` re-init) with HUD `| LSFG FMV`.
  - **Android Lifecycle & Thermal:** confirmed live `onPause()` -> `abandonAudioFocus()` -> `AAudioStream_requestPause()` -> `onStop()` -> `onStart()` -> `onResume()` -> `requestAudioFocus()` on same PID (`0` crash); `PowerManager` thermal status & battery temperature (`36°C–40°C`) live on HUD (MIUI Android 13 HAL returned `Session creation failed` for ADPF `PerformanceHintManager`, handled via clean null fallback).
  - **Root Cause Note (Low-Res Title Black Background):** reproduced on Redmi that `854x480` and `640x360` fail to draw Crystal Tools's white Title background quad (menu text/cursor still draw), whereas `960x540` and `1280x720` always draw bright white Title + Crystal logo.

---

## [M6] — 2026-12-18 (Full Touch Controls, Settings UI, Turnip Custom Driver, Vulkan LSFG & On-Device Bink2 FMV)

### Added
- **M6.1 Full On-Screen Touch Gamepad + Interactive Layout Editor (Android):**
  - Expanded [TouchOverlayView.java](android/app/src/main/java/com/ff13recomp/app/TouchOverlayView.java), [touch_layout.h](runtime/platform/touch_layout.h), and [platform_sdl.c](runtime/platform/platform_sdl.c) to a full 16-button + dual-stick FF13 gamepad (Left Stick Fixed/Dynamic, Right Camera Stick + free-screen swipe, 4-way D-Pad, `A/B/X/Y`, `LB/RB/LT/RT`, `L3/R3`, `SKIP/PAUSE`), physical gamepad auto-hide detection (`nativeHasPhysicalGamepad` with `uinput-fpc` fingerprint pseudo-gamepad filter), configurable per-button DIK key remapping (`nativeSetKeyMap`), and live telemetry HUD keeping **Native FPS** strictly native (`FPS xx.x (yy.yms)` + GPU driver) with a separate cyan **`| LSFG xx`** badge (`2x 3.1P`, etc.) shown beside it only when LSFG is active.
  - Added floating in-game [LayoutEditor.java](android/app/src/main/java/com/ff13recomp/app/LayoutEditor.java) supporting drag-to-move, pinch/slider resize (`55%–175%`), opacity (`15%–100%`), per-button hide/show, presets (`Full`, `Compact`, `Minimal`), top/bottom toolbar flip, and JSON layout persistence.
- **M6.2 Full Settings UI & Live Runtime Controls (Android + Runtime):**
  - Added [AppSettings.java](android/app/src/main/java/com/ff13recomp/app/AppSettings.java) and tabbed pure-Android-Framework [SettingsDialog.java](android/app/src/main/java/com/ff13recomp/app/SettingsDialog.java) (with responsive landscape scroll height so footer controls never clip) accessible from both [LauncherActivity.java](android/app/src/main/java/com/ff13recomp/app/LauncherActivity.java) and in-game [FF13Activity.java](android/app/src/main/java/com/ff13recomp/app/FF13Activity.java) (`android:process=":game"`, version `0.6-m6` / `versionCode 3`): internal resolution (`360p/480p/540p/720p/1080p`), aspect ratio (`16:9 Fit` via `SurfaceView` layout vs `Fill / Stretch`), FPS cap (`Unlimited/30/40/60`), DXVK tweaks (`maxFrameLatency`, VSync, compiler threads, lenientClear, floatEmulation, cache clear), master audio volume/mute, and button remapping.
  - Wired live runtime hooks into [d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp) (`rt_d3d9_set_fps_cap`, `rt_d3d9_get_frametime_ms`), [xaudio2.c](runtime/com/xaudio2.c) (`rt_xaudio2_set_master_volume`), [user32.c](runtime/win32/user32.c) (`960x540`, `854x480`, `640x360` display modes; preserves guest `-Width/-Height` instead of overwriting with physical SDL2 window size), and [entry_android.c](runtime/loader/entry_android.c).
- **M6.3 Custom Vulkan GPU Driver Loader (`libadrenotools` / Turnip):**
  - Vendored `libadrenotools` under `android/jni/third_party/libadrenotools/` (BSD-2-Clause recorded in [LICENSES/libadrenotools-BSD-2-Clause.txt](LICENSES/libadrenotools-BSD-2-Clause.txt)) and added [GpuDrivers.java](android/app/src/main/java/com/ff13recomp/app/GpuDrivers.java) (`.zip` import/scan, `caps.txt` capability readout, 20-second crash-guard auto-revert to System Vulkan) + [ff13_gpu_driver.cpp](android/jni/ff13_gpu_driver.cpp).
  - Added out-of-tree DXVK patches [vulkan_loader_custom.cpp](android/jni/dxvk_patches/vulkan_loader_custom.cpp) and [wsi_presenter_sdl2_custom.cpp](android/jni/dxvk_patches/wsi_presenter_sdl2_custom.cpp) so DXVK and `VkSurfaceKHR` route cleanly through the active custom Turnip Vulkan loader while keeping `refs/` read-only; staged all 4 `libadrenotools` hook `.so` files in [build_android.ps1](tools/build/build_android.ps1).
- **M6.4 Verified `f_C77820` (`zlib_inflate_fast`) Hotspot Override:**
  - Added bit-exact native C override for `0x00C77820` (MSVC `/Od` zlib 1.1.4 `inffast.c`, `2.47%` in M5.2 `simpleperf`) in [crt_overrides.c](runtime/loader/crt_overrides.c) and [overrides.json](config/ff13/overrides.json).
- **M6.5 Vulkan Lossless Frame Generation (LSFG 3.1 / 3.1P):**
  - Vendored `lsfg-vk-android` (`framegen`, `extract`, `volk`, `pe-parse`, `dxbc`, MIT & zlib/libpng recorded in [LICENSES/lsfg-vk-MIT.txt](LICENSES/lsfg-vk-MIT.txt)) under `android/jni/third_party/lsfgvk/` and isolated it + `libadrenotools` inside `libff13_gpu_lsfg.so` (`-Wl,-Bsymbolic`, `--exclude-libs,ALL`, zero symbol collision with DXVK 1.9.2b).
  - Added [ff13_lsfg.cpp](android/jni/ff13_lsfg.cpp) (AHardwareBuffer ping-pong sharing sized to game render resolution max 720p — e.g. `960x536` — with `VK_FILTER_LINEAR` blit to/from swapchain for 3× faster Adreno 618 compute, on-disk SPIR-V shader cache from user-supplied `Lossless.dll`, smooth monotonic frame pacer, live status/output FPS telemetry) and out-of-tree DXVK patches [dxvk_adapter_ahb.cpp](android/jni/dxvk_patches/dxvk_adapter_ahb.cpp) + [vulkan_presenter_lsfg.cpp](android/jni/dxvk_patches/vulkan_presenter_lsfg.cpp).

### Verified (Windows Host & Live Android `2209116AG`)
- **Offline / Windows Host:** `python tools/verify/difftest.py` (`46/46 PASSED`, `exit code 0`), `python tools/recomp/lift.py` (`61,928 / 62,329` lifted, `0` user traps, `exit code 0`), `build_win.ps1` (`exit code 0`, 0 warnings), M2 gate `--stop-at-d3d9` (`exit code 0`), Windows 30-frame `-Width=960 -Height=540` smoke test (`125` textures, `exit code 0`), and `build_android.ps1 -LiftedOpt -O2 -LiftedJobs 4` (`exit code 0`, v3-signed `135.11 MB` APK, `13/13` JNI & `12/12` GPU/LSFG exports, 0 leaked `SpirvModule` symbols).
- **Live on `2209116AG` (Snapdragon 732G, Adreno 618, Android 13):**
  - **Custom Turnip Driver (`turnip_mrpurple_T30.zip`):** loaded via `libadrenotools` (`PurpleVK 26.3.0-devel`, `Vulkan 1.3.359`, **`HW_BC=1`**, **`Rob2(nullDesc)=1`**, **`AHB=1`**, 0 software BC fallbacks, 20s crash-guard cleared).
  - **Real Bink2 `KB2i` FMVs on Android ARM64:** `z000_us.win32.wmp` (`LMV`, `1280x736`, 5,160 frames) + 5.1 XAudio2 audio ran at locked **59.6–60.5 FPS (`16.7 ms`)**; `z016_us.win32.wmp` (`OPN`, `1280x736`, 6,480 frames) decoded & rendered live (`m6_hud_lsfg_opn.png`).
  - **True `960x540` + Turnip HW BC (LSFG Off):** 3D Hanging Edge rose from `10.6–14.5 FPS` (M5.2 720p stock) to **`18.0–27.9 FPS`** (`d3d_present=0–1 ms`, `m6_3d_live.png`); Title Screen bright white at `30.0 FPS` (`m6_test_early_skip2.png`); Layout Editor & Settings UI verified live.
  - **Vulkan LSFG `3.1P (2x)` + `Lossless.dll`:** 26 DXBC->SPIR-V shaders cached (`spv_cache_hits=26, translated=0` on warm boots); internal `960x536` AHB path sped up 3× over 1080p LSFG (`d3d_present=10–21 ms`); verified separate HUD **`FPS 20.6 (48.6ms)` | `| LSFG 41`** (`2x 3.1P`) on Title Screen (`m6_lsfg_coldboot_title.png`), **`FPS 19.8 (50.4ms)` | `| LSFG 40`** on `z016` FMV (`m6_hud_lsfg_opn.png`), and **`FPS 12.8–14.8` | `| LSFG 25–28`** during live 3D Manasvin Warmech battle (`m6_hud_lsfg_3d_steady.png`, `TOTAL PSS 1.01 GB`, 0 crashes).

---

## [M5.2] — 2026-12-18 (3D CPU/GPU Stall Elimination)

### Added
- Out-of-tree `VkFramebuffer` 64-entry LRU cache ([android/jni/dxvk_patches/dxvk_device_cached.cpp](android/jni/dxvk_patches/dxvk_device_cached.cpp), swapped via [android/jni/CMakeLists.txt](android/jni/CMakeLists.txt) while keeping `refs/` read-only): eliminates ~90% of `DxvkCsThread` CPU time and Adreno KGSL kernel `ioctl` overhead inside `qglinternal::vkCreateFramebuffer()`.
- 3 additional verified ARM64 NEON math overrides in [runtime/loader/crt_overrides.c](runtime/loader/crt_overrides.c) and [config/ff13/overrides.json](config/ff13/overrides.json): `f_711F40` (`Mat3x4_TransformVec3`, 3.19% of T1), `f_710860` (`Vec4_Dot4Splat`, 2.71% of T1), and `f_4584C0` (`Mat4_TransformPoint3`, 1.12% of T1).

### Changed
- **Eliminated `D3D9DeviceEx::FlushBuffer()` staging `memcpy` (40.6% of T1 `__memcpy`):** promoted `D3DPOOL_MANAGED` vertex/index buffers on Android unified memory (`#ifdef DXVK_NATIVE`) to `D3DPOOL_DEFAULT | D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY` with automatic `D3DLOCK_DISCARD` (full lock) / `D3DLOCK_NOOVERWRITE` (partial lock) and skipped uncached GPU-RAM readbacks in [runtime/graphics/d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp), [runtime/graphics/d3d9_bridge_gen.cpp](runtime/graphics/d3d9_bridge_gen.cpp), and [tools/build/gen_d3d9_bridge.py](tools/build/gen_d3d9_bridge.py).
- **Eliminated `f_EAFD50` synchronous `D3DQUERYTYPE_TIMESTAMP` GPU-drain stall (37% of frame off-CPU time):** extended `FastEventQuery` in [runtime/graphics/d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp) to answer `TIMESTAMP`, `TIMESTAMPDISJOINT`, and `TIMESTAMPFREQ` immediately without draining the Vulkan pipeline, measured real `SwapChain::Present()` latency (`d3d_present`), and disabled `d3d9_note_dev_method` atomics on Android.
- **Eliminated PLT/atomic/dispatch overhead:** added `-Wl,-Bsymbolic` to `libmain.so` (removing 62,000 PLT stubs, cutting `3.19%` `@plt` to `0.00%` and shrinking `libmain.so` by `1.34 MB`), compiled `libdxvk_d3d9.so` with `-march=armv8.2-a` (`__aarch64_cas4_acq` -> `0.00%`), fast-pathed `rt_call`/`rt_call_ic` in [runtime/loader/dispatch.c](runtime/loader/dispatch.c), kept `T1` low-latency on `Sleep(0)` barriers in [runtime/win32/kernel32.c](runtime/win32/kernel32.c), and switched POSIX `timeSetEvent` to drift-free `clock_nanosleep(TIMER_ABSTIME)` in [runtime/win32/winmm.c](runtime/win32/winmm.c).

### Verified
- `python tools/verify/difftest.py`: `46/46 PASSED` (`exit code 0`); `build_win.ps1`: `exit code 0`; `build_android.ps1 -LiftedOpt -O2 -LiftedJobs 4`: `exit code 0` (`119.15 MB`, `libmain.so` `85.11 MB`).
- Live on `2209116AG` (720p, Adreno 618 stock driver): Title/Intro reached **58.1–59.8 FPS**, menus/load **46.2–59.6 FPS**, early 3D Hanging Edge **21.6–24.8 FPS**, and heaviest close-up hair/bloom cutscene rose from **7.4–8.0 FPS -> 10.6–14.5 FPS** (`d3d_present` 14–163 ms confirming remaining bottleneck is Adreno 618 GPU fillrate/uncompressed RGBA8 bandwidth at 720p); zero functions > 2.5% remain in `simpleperf`.

---

## [M5] — 2026-12-18 (Performance Optimization, ARM64 NEON, Touch HUD & Static Bink2 `KB2i` Video Playback)

### Added
- **Static recompilation of `bink2w32.dll` (`KB2i` `.win32.wmp` video + 5.1 XAudio2 audio):**
  - Added [tools/recomp/lift_bink2.py](tools/recomp/lift_bink2.py) relocating verified `bink2w32.dll` (`SHA-256: 6FCA2816B77584A5CFC96F567C0B808890CDEB85CBB390810CE26FA7CB531E66`, `3,675` `HIGHLOW` relocations) to `0x04000000`, discovering `665` functions (including all 22 FF13 imports and function-pointer SIMD decoder dispatch tables) and `21` jump tables, and lifting `659` functions with `0` `rt_unimpl()` traps (`traps={}`, adding SSE2/SSSE3 `pmulhw`, `pavgb`, `pavgw`, `pcmpgtb`, `pcmpgtw`, `psubb`, `psrldq`, `pmaddubsw`).
  - Added `rt_load_bink2_pe()` in [runtime/loader/loader.c](runtime/loader/loader.c), `g_fn_table_bink2` dispatch routing in [runtime/loader/dispatch.c](runtime/loader/dispatch.c), 7 `KERNEL32` imports required by `bink2w32.dll` (`DisableThreadLibraryCalls`, `SetThreadAffinityMask`, `ResumeThread`, `GetEnvironmentVariableA`, `GetWindowsDirectoryA`, `SetErrorMode`, `GetSystemInfo`) in [runtime/win32/kernel32.c](runtime/win32/kernel32.c), and real-to-fallback dispatching in [runtime/middleware/bink2.c](runtime/middleware/bink2.c) (plays real `KB2i` video + XAudio2 audio when `.win32.wmp` exists, and seamlessly falls back to the 1-frame dummy skip if `white_data/movie/` is omitted on Android).
- **Native Android Touch Gamepad HUD + live FPS badge:** created [TouchOverlayView.java](android/app/src/main/java/com/ff13recomp/app/TouchOverlayView.java) and [runtime/platform/touch_layout.h](runtime/platform/touch_layout.h), wired onto `SDLActivity.mLayout` in [FF13Activity.java](android/app/src/main/java/com/ff13recomp/app/FF13Activity.java) with zero-overhead JNI bindings (`nativeSetTouchInput`, `nativeGetFps`) in [runtime/platform/platform_sdl.c](runtime/platform/platform_sdl.c). Added `<profileable android:shell="true" />` to [AndroidManifest.xml](android/app/src/main/AndroidManifest.xml) for non-debuggable `simpleperf` profiling.
- **Verified ARM64 NEON & native `qsort` hot-function overrides** in [runtime/loader/crt_overrides.c](runtime/loader/crt_overrides.c) and [config/ff13/overrides.json](config/ff13/overrides.json) targeting the top 4 `simpleperf`-measured lifted hotspots (~14.9% total CPU): `f_4559B0` (7.97%, unaligned `Mat4*Vec4`), `f_455F00` (1.29%, aligned `Mat4*Vec4`), `f_4586C0` (0.79%, `AABB::Expand`), and `f_1011D90` + `f_EC4440` (4.84%, MSVC 9.0 `qsort` with direct `uint32_t` comparator fast-path + guest callback bridge).

### Changed
- **Eliminated `Waitable` thundering herd & lock-barging starvation** in [runtime/win32/kernel32.c](runtime/win32/kernel32.c) and [runtime/loader/rt.h](runtime/loader/rt.h): replaced global `g_wlock`/`g_wcond` with per-`Waitable` lock + condvar + fair `handoff` flag so tight loops cannot starve background asset/shader threads, plus `Sleep(0)` spin-backoff (150 us after 8 consecutive yields) and automatic Android big-core CPU affinity (`cpu6..7` @ 2.30 GHz for `T1`, all 8 cores for workers and DXVK compiler threads).
- **Eliminated D3D9 GPU flush stall & COM mutex overhead** in [runtime/graphics/d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp), [runtime/graphics/d3d9_bridge_gen.cpp](runtime/graphics/d3d9_bridge_gen.cpp), and [tools/build/gen_d3d9_bridge.py](tools/build/gen_d3d9_bridge.py): added lock-free `std::atomic<void *> g_obj_slots[65536]` for `com_host()`, `FastEventQuery` for `D3DQUERYTYPE_EVENT` (cutting `f_EB1670` `vkGetEventStatus` spin from `5.36% -> 0.00%` and kernel spin `29.65% -> 2.72%`), cached VB/IB sizes in `unordered_map`, and exact multiply-shift BC1–BC5 decoding (`div3_exact`/`div5_exact`/`div7_exact`).
- **XAudio2 ARM64 NEON + sparse mixer** in [runtime/com/xaudio2.c](runtime/com/xaudio2.c): skips silent/zero-gain voices and vectorizes 6-channel mixing (`route_voice` dropped `4.77% -> <1.0%`).
- **Mobile DXVK tuning & persistent state cache** in [runtime/loader/entry_android.c](runtime/loader/entry_android.c) (`d3d9.maxFrameLatency = 2`, `d3d9.presentInterval = 0`, `d3d9.lenientClear = True`, `d3d9.strictPow = False`, `d3d9.floatEmulation = False`, `dxvk.numCompilerThreads = 4`) and silenced per-frame `IDirectInput8A::EnumDevices` log spam in [runtime/input/dinput8.c](runtime/input/dinput8.c).
- **ARMv8.2-A + LSE atomics + `-O2` lifted / `-O3` runtime** in [android/jni/CMakeLists.txt](android/jni/CMakeLists.txt) (`__aarch64_swp4_acq_rel` dropped `2.41% -> 0.00%`), bumped Android app version to `0.5-m5` (`versionCode 2`).

### Verified
- **Real Bink2 `KB2i` video + 5.1 audio playback live on Windows x64 (`ff13_host.exe`, `exit code 0`):** opened real `LMV` (`1280x736`, `5,160 frames`), created 4 XAudio2 48 kHz source voices (`submits=654`, `nonzero_passes=807/1161`, `max_peak=906/32767`), and rendered artifact-free 1280x720 Gran Pulse FMV frames at locked **60.0 FPS** (`generated/runs/m5_win_bink2_kb2i_fmv.bmp`).
- **Live on-device Android ARM64 verification (`2209116AG`, Snapdragon 732G, Adreno 618 Vulkan, Android 13):**
  - Built & signed `build/android/ff13-recomp-debug.apk` (`120.38 MB`, `libmain.so` `86.44 MB`, `-O2 -march=armv8.2-a`, `apksigner verify` v3 valid, `exit code 0`) and installed via `adb install -r` (`Success`).
  - Confirmed `[affinity] detected 2 big cores @ 2304000 kHz`, `[bink2] statically recompiled bink2w32.dll loaded @ 0x04000000 (3675 relocs, 67/101 imports, DllMain=1)`, and clean fallback on `REAL BinkOpen("LMV"/"OPN")` when `movie/` is omitted.
  - **`simpleperf` before vs after:** total 4s CPU samples dropped **9,841 -> 4,546 (-53%)**; all 4 overridden functions (`f_4559B0`, `f_455F00`, `f_4586C0`, `f_1011D90`+`f_EC4440`) dropped out of top lifted hotspots.
  - **Measured FPS:** Intro/Title rose from **9.7 FPS -> 25–43.2 FPS**; Chapter 1 3D Hanging Edge ran at **21.3–28.0 FPS** (`TOTAL PSS 595 MB`, `Graphics 261 MB`, 0 crashes).
- **Regression checks:** `python tools/verify/difftest.py` (`46/46 PASSED`, `exit code 0`), `build_win.ps1` (`exit code 0`, 0 warnings), and M2 gate `ff13_host.exe --stop-at-d3d9` (`exit code 0`).

---

## [M4] — 2026-12-18 (Android ARM64 Bring-Up Complete — Live 3D on Snapdragon 732G / Adreno 618 Vulkan)

### Added
- Transparent software **BC1/BC2/BC3/BC4/BC5 (`DXT1`–`DXT5`, `ATI1`/`ATI2`) to `A8R8G8B8` texture fallback** in [runtime/graphics/d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp), [runtime/graphics/d3d9_bridge.h](runtime/graphics/d3d9_bridge.h), [tools/build/gen_d3d9_bridge.py](tools/build/gen_d3d9_bridge.py), and [runtime/graphics/d3dx9.cpp](runtime/graphics/d3dx9.cpp) (`CreateTexture`, `CreateCubeTexture`, `GetSurfaceLevel`, `GetCubeMapSurface`, `CheckDeviceFormat`, `LockRect`/`UnlockRect`, and `D3DXLoadSurfaceFromMemory`): uses hardware BC zero-copy when available, and seamlessly decodes on mobile Vulkan drivers without `textureCompressionBC` (such as stock Adreno 618).
- Android ARM64 NDK CMake build ([android/jni/CMakeLists.txt](android/jni/CMakeLists.txt)) and offline APK packaging script ([tools/build/build_android.ps1](tools/build/build_android.ps1)) building `libSDL2.so`, `libdxvk_d3d9.so` (DXVK-Native 1.9.2b out-of-tree against `refs/Skyrim_Android`), all 64 lifted ARM64 C chunks (`ff13_00.c`..`ff13_63.c`), and `libmain.so` into a zipaligned, v3-signed debug APK (`build/android/ff13-recomp-debug.apk`).
- Android Java launcher and SDL2 activity ([android/app/src/main/AndroidManifest.xml](android/app/src/main/AndroidManifest.xml), [LauncherActivity.java](android/app/src/main/java/com/ff13recomp/app/LauncherActivity.java), [FF13Activity.java](android/app/src/main/java/com/ff13recomp/app/FF13Activity.java), Gradle project files under `android/`).
- SDL2 Android platform layer ([runtime/platform/platform_sdl.c](runtime/platform/platform_sdl.c), [runtime/loader/entry_android.c](runtime/loader/entry_android.c)) implementing Vulkan window creation (`DXVK_WSI_SDL2`), `SDL_GameController` hotplug and FF13 DIK key mapping, and multi-touch control zones.
- POSIX/Android crash signal handler and watchdog ([runtime/loader/diag_posix.c](runtime/loader/diag_posix.c)) logging `SIGSEGV`/`SIGBUS`/`SIGILL`/`SIGABRT`/`SIGFPE` guest VAs and 64-entry ICALL rings to `stderr`, log files, and Android `logcat`.
- Portable non-Windows PNG decoder in [runtime/graphics/d3dx9.cpp](runtime/graphics/d3dx9.cpp) backed by Android system `zlib` (`-lz`), supporting `SrcDataSize=0xFFFFFFFF` and 8-bit RGB/RGBA/Gray/Gray+A/Palette PNGs, plus portable `D3DXLoadSurfaceFromSurface` (sub-rect width-clamped) and `D3DXLoadSurfaceFromMemory` (including `A2B10G10R10` and BC1–BC5 decoding).
- Third-party license text [LICENSES/SDL2-zlib.txt](LICENSES/SDL2-zlib.txt) and SDL2/DXVK-Native entries in [LICENSES/THIRD-PARTY-NOTICES.md](LICENSES/THIRD-PARTY-NOTICES.md).

### Changed
- Ported [runtime/win32/kernel32.c](runtime/win32/kernel32.c), [runtime/win32/winmm.c](runtime/win32/winmm.c), [runtime/middleware/bink2.c](runtime/middleware/bink2.c), [runtime/loader/dispatch.c](runtime/loader/dispatch.c), [runtime/loader/main.c](runtime/loader/main.c), and [runtime/graphics/d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp) to full POSIX/Android LP64 compatibility (case-insensitive POSIX path resolution, `pthread_create`, `opendir`/`fnmatch`, `pread` file mappings, `clock_gettime`, `pthread_cond_timedwait`, and `__android_log_vprint`).
- Wired `#ifdef FF13_USE_SDL2` paths in [runtime/win32/user32.c](runtime/win32/user32.c), [runtime/input/dinput8.c](runtime/input/dinput8.c), and [runtime/com/xaudio2.c](runtime/com/xaudio2.c) (`SDL_OpenAudioDevice` 48 kHz stereo S16 over AAudio).

### Fixed
- [runtime/middleware/sgw.c](runtime/middleware/sgw.c): changed `sgw::vtable[2]` (`IsCloudEnabled`, verified at `sgw.dll` RVA `0x11D0`) from returning `1` to `0` so Final Fantasy XIII disables Steam Cloud and reads/writes local saves under `SHGetFolderPathA` (`SquareEnix/FinalFantasyXIII/save/ff13-%02d.dat`).
- [runtime/win32/user32.c](runtime/win32/user32.c): stopped `SetCursorPos` from warping/locking the host mouse cursor and kept host cursor visibility intact in `ShowCursor` (virtual guest counter only) so windowed play never traps the user's pointer.
- [runtime/input/dinput8.c](runtime/input/dinput8.c): gated DirectInput8 mouse polling to when the game window is the foreground window.

### Verified
- Android ARM64 NDK build + APK packaging (`powershell -ExecutionPolicy Bypass -File tools\build\build_android.ps1 -LiftedOpt -O1 -LiftedJobs 3`, `exit code 0`): produced `libmain.so` (`84.95 MB`), `libdxvk_d3d9.so` (`24.63 MB`), `libSDL2.so` (`5.86 MB`), `libc++_shared.so` (`9.24 MB`), and `build/android/ff13-recomp-debug.apk` (`118.96 MB`, verified via `apksigner verify --verbose`, `exit code 0`).
- Standalone ARM64 difftest ELF (`build/tests/difftest/dut_arm64`, `EM_AARCH64`) executed directly on real Snapdragon 732G ARM64 hardware (`2209116AG` / `sm6150`, Android 13 API 33) vs x86-32 hardware oracle (`oracle32.exe`): `45/46` exact bit-for-bit match, with the sole 1-bit difference being the IEEE-754 default quiet NaN sign bit on `sqrtf(-4.125f)` (`0xFFC00000` on x86-32 vs `0x7FC00000` on AArch64).
- **Live physical Android device verification (`2209116AG`, Snapdragon 732G `sm6150`, Adreno 618 Vulkan, Android 13 API 33, 6 GB RAM):** installed via `adb install -r` (`Success`) and verified continuously across **4,290+ frames (0 crashes, `TOTAL PSS 1.00 GB`, `Graphics 592 MB`)** through `LauncherActivity`, First `Present()`, crystal intro animation, pixel-clean Title Screen, multi-touch navigation (`NEW GAME` -> `NORMAL MODE` -> `Yes`), local save directory lookup, AAudio non-zero PCM audio output, 1,300+ SM3.0 shaders, 200+ software-decoded BC1–BC5 textures and cubemaps, and **live real-time 3D Chapter 1 Hanging Edge (Lightning & Manasvin Warmech)**.
- Windows x64 regression checks: `powershell -ExecutionPolicy Bypass -File tools\build\build_win.ps1` (`exit code 0`), `python tools/verify/difftest.py` (`46/46 PASSED`, `exit code 0`), and `ff13_host.exe --stop-at-d3d9` (`exit code 0`).

---

## [M3] — 2026-12-18

### Added
- Native Windows x64 Direct3D 9 32-to-64 COM bridge: [tools/build/gen_d3d9_bridge.py](tools/build/gen_d3d9_bridge.py), [runtime/graphics/d3d9_bridge.h](runtime/graphics/d3d9_bridge.h), [runtime/graphics/d3d9_bridge.cpp](runtime/graphics/d3d9_bridge.cpp), [runtime/graphics/d3d9_bridge_gen.cpp](runtime/graphics/d3d9_bridge_gen.cpp), and [runtime/graphics/d3d9_ifaces.h](runtime/graphics/d3d9_ifaces.h) covering **297 COM methods across 15 D3D9 interfaces** (including full forwarding of `StateBlock` and `Query` APIs), hand-marshalling for all 5 layout-divergent x86-vs-x64 D3D9 structs, automatic unwrapping of Crystal Tools's `0xB00BEED0` C++ COM proxies (`[proxy + 8]`), method usage telemetry, `--max-presents`, multi-frame `--dump-frame`, `--trace-d3d`, and `--timeout` watchdog.
- Complete `d3dx9_43.dll` HLE ([runtime/graphics/d3dx9.cpp](runtime/graphics/d3dx9.cpp)) covering all 13 imports with exact `SysWOW64\d3dx9_43.dll` stdcall arg counts, portable SM3.0 `CTAB` shader constant table parser (`ID3DXConstantTable` with guest `GetBufferPointer`/`GetBufferSize`), and guest `pDevice->CreateTexture` vtable routing so Crystal Tools's `0xB00BEED0` texture proxy wrapper remains intact.
- Portable XAudio2 2.7 COM HLE + software mixer ([runtime/com/xaudio2.c](runtime/com/xaudio2.c), hooked via [runtime/com/ole.c](runtime/com/ole.c) `CoGetClassObject`/`CoCreateInstance`) handling measured `CLSID_XAudio2_27`, `CLSID_AudioReverb`, and `CLSID_AudioVolumeMeter`, decoding MS-ADPCM and PCM8/16/24/32/F32 through submix/mastering voices to 48 kHz stereo 16-bit PCM via WinMM `waveOut`.
- DirectInput8 HLE ([runtime/input/dinput8.c](runtime/input/dinput8.c)) implementing `DirectInput8Create`, `IDirectInput8A` (11 slots), and `IDirectInputDevice8A` (32 slots) backed by Win32 keyboard/mouse state, plus optional `--script-keys` automated bring-up input driver.
- Host-native MSVC 9.0 static CRT overrides ([runtime/loader/crt_overrides.c](runtime/loader/crt_overrides.c), [config/ff13/overrides.json](config/ff13/overrides.json), `host_overrides` support in [tools/recomp/lift.py](tools/recomp/lift.py)) for `memset` (`0x0100DF80`), `memcpy` (`0x0100F9D0`), and `memmove` (`0x01010CE0`).

### Changed
- Upgraded [runtime/win32/user32.c](runtime/win32/user32.c) to real Win32 `HWND` creation (`FF13RecompHostWindow`), thread-safe guest message ring (`DispatchMessageA` -> guest `WndProc`), non-blocking cross-thread window updates, and real Win32 keyboard/cursor queries.
- Upgraded [runtime/win32/winmm.c](runtime/win32/winmm.c) `timeSetEvent`/`timeKillEvent` to real high-resolution waitable timer threads (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`).
- Replaced per-call `VirtualQuery()` kernel syscalls in [runtime/loader/mem.c](runtime/loader/mem.c) `rt_mem_is_valid_ptr()` with a lock-free 128 KiB committed-page bitmap (**60x speedup**: ~950 ms/frame -> ~16 ms/frame / 60 FPS).
- Raised `GUEST_MAX_THREADS` from `32` to `128` in [runtime/loader/rt.h](runtime/loader/rt.h) to accommodate Crystal Tools worker thread pools.
- Upgraded [runtime/middleware/bink2.c](runtime/middleware/bink2.c) to a verified double-buffered 1-frame neutral-black YUV dummy handle (`TotalFrames=2`, `Frames=2`) so attract movies (`LMV`) and story FMVs (`OPN`) complete cleanly through Crystal Tools's movie state machine (`0x010081FE`, `0x01009180`, `0x0100A4B4`).

### Fixed
- [tools/recomp/lift.py](tools/recomp/lift.py): fixed upstream `Skyrim_Android` lifter bug where SSE2 `movsd [mem], xmm` (1,022 occurrences in `ffxiiiimg.exe`) and `cmpsd xmm, ...` were mis-dispatched to x86 string `lift_string()`. Added `sse2_movsd_load_store` regression test to [tools/verify/difftest.py](tools/verify/difftest.py).

### Verified
- Full re-lift (`61,928` functions, `0` user-mode traps) and Windows x64 build (`powershell -ExecutionPolicy Bypass -File tools/build/build_win.ps1`, `exit code 0`).
- Hardware x86-32 difftest (`python tools/verify/difftest.py`): **`46/46 PASSED, 0 FAILED`** (`exit code 0`).
- M2 regression gate (`ff13_host.exe --stop-at-d3d9`): exited cleanly at `Direct3DCreate9 #2` (`exit code 0`).
- Live Windows x64 gameplay verification (`ff13_host.exe`, 1280x720, 3,400 frames, `exit code 0`): verified First `Present()` (Square Enix logo), interactive Title Screen, `Settings` / `Keyboard Settings`, `New Game` (`Normal Mode`), Chapter 1 Hanging Edge real-time 3D cutscene (Lightning, Sazh, Purge Train, Manasvin Warmech), and **live interactive 3D Manasvin Warmech battle** (ATB gauge, `Auto-battle`/`Abilities`/`Items` HUD, 978 pixel shaders, 594 vertex shaders, 412 textures, 7 cube textures, 350,646 `DrawIndexedPrimitive` calls, 40 unique `IDirect3DDevice9` methods), XAudio2 2.7 audio mixing (`submits=1824`, `nonzero_passes=5284/7724`, `max_peak=32767/32767`), and save directory isolation (`SHGetFolderPathA(0x001C)` -> `generated/data/saves`).

---

## [M2] — 2026-12-17

### Added
- Root [CMakeLists.txt](CMakeLists.txt) and Windows build driver [tools/build/build_win.ps1](tools/build/build_win.ps1) (Ninja + `clang-cl` x64 + `lld-link`, `JOB_POOLS` `lifted_pool=3`, `/clang:-g0` on lifted chunks, `/Z7` + `/DEBUG` on runtime, 8 MiB host stack).
- Portable loader, memory, and bring-up diagnostics runtime under `runtime/loader/`:
  - `rt.h`, `sha256.h/.c` (dependency-free FIPS 180-4 SHA-256 verification of `ffxiiiimg.exe`), `mem.c` (4 GiB contiguous guest VA window, boundary-tag guest heap, `VirtualAlloc`/mapping allocator), `loader.c` (PE32 section & static `.tls` mapper + 271-entry IAT binder), `dispatch.c` (atomic ICALL cache, 64-entry per-thread ICALL ring buffer, `--firsthit`, `--calltrace`, `--trace-imports`, thunk deduplication, `setjmp`/`longjmp`, thread/TEB/static-TLS allocator), `diag_win.c` (Windows VEH crash handler + `DbgHelp` host backtrace), `main.c`, and `entry_win.c`.
- Complete M2 Win32, COM, middleware, and boot-graphics HLE surface covering all 271 static imports plus dynamic `sgw.dll`:
  - `runtime/win32/`: `kernel32.c` (135 imports + `EncodePointer`/`DecodePointer`/`IsProcessorFeaturePresent`, unconditional failed `CreateFileA`/`FindFirstFileA` logging), `user32.c` (52), `gdi32.c` (10), `winmm.c` (6), `misc_win32.c` (`ADVAPI32`, `VERSION`, `SHELL32` isolated save dir, `IMM32`, `WS2_32` offline stubs).
  - `runtime/com/ole.c`: `ole32` (6) with portable `IDxDiagProvider`/`IDxDiagContainer` + `OLEAUT32` (5 resolved ordinals + `VariantChangeType`).
  - `runtime/middleware/`: `bink2.c` (22 clean skip stubs) and `sgw.c` (verified `0x118`-byte offline C++ object with 12 measured vtable slots returning `"english"`).
  - `runtime/graphics/d3d9_boot.c` (D3DCAPS9 probe #1 + M2 exit-gate stop at engine `Direct3DCreate9 #2` + 13 loud `d3dx9_43` stubs) and `runtime/input/dinput8_stub.c`.

### Fixed
- `runtime/cpu/x86.h`: defined `_USE_MATH_DEFINES` before `<math.h>` with C11 fallbacks (`M_PI`, `M_LN2`, etc.) required by lifted CRT x87 functions under MSVC UCRT.
- `tools/recomp/discover.py`: recognized MSVC 9.0 stack-slot switch bounds (`cmp [ebp+disp], imm` + `mov reg, [ebp+disp]`), capped jump tables at adjacent byte-index tables, and added locality guard for unbounded tables. Rescued `0x00405120` and ~20 switch functions, raising `.text` coverage from `99.747%` to `99.817%` (`62,329` discovered, `61,928` lifted).

### Verified
- Full build of `build/win/ff13_host.exe` (`82.05 MB`, all 64 lifted C chunks + runtime) passed with `exit code 0`.
- Re-ran hardware x86-32 difftest (`tools/verify/difftest.py`): **`45/45 PASSED, 0 FAILED`** (`exit code 0`).
- Live boot test (`ff13_host.exe --stop-at-d3d9 -FullScreenMode=Disable -Width=1280 -Height=720`) passed CRT init, `sgw.dll`, `IDxDiagProvider`, `SHGetFolderPathA(csidl=0x001C)`, `Direct3DCreate9 #1` caps probe, created `SQEX.CDev.Engine.Framework.MainWindow` (`1280x720`), spawned 8 worker threads (`T2`..`T9`), and exited cleanly at engine **`Direct3DCreate9 #2` (`0x00EB8D74`, `HOST_EXIT=0`)**.

---

## [M1-Docs] — 2026-12-17

### Added
- Root [README.md](README.md) summarizing project scope, verified M0–M1 status, target binary identity, layout, pipeline commands, and legal notices.
- Root [CHANGELOG.md](CHANGELOG.md) to track all project changes.
- Root [LICENSES/](LICENSES/) directory with `README.md`, `THIRD-PARTY-NOTICES.md`, and upstream license texts (`Skyrim_Android-LICENSE.txt`, `pcrecomp-MIT.txt`).

### Changed
- Moved and renamed `docs/architecture.md` to root [ARCHITECTURE.md](ARCHITECTURE.md).
- Temporarily added `/docs/` to [.gitignore](.gitignore) and untracked local research notes from Git while keeping them on disk.
- Updated [RULES.md](RULES.md), [ROADMAP.md](ROADMAP.md), and [HANDOFF.md](HANDOFF.md) to reflect root `ARCHITECTURE.md`, `CHANGELOG.md`, `LICENSES/`, and git-ignored `docs/`.

---

## [M1-Standards] — 2026-12-17

### Added
- Root [RULES.md](RULES.md) establishing mandatory directory, ground-truth, coding, verification, legal, and Git `Co-Authored-By:` trailer rules.
- `tools/paths.py` as the single source of truth for repository paths and verified target binary SHA-256.
- `config/ff13/overrides.json` template for bring-up overrides and directory READMEs (`config/`, `tools/`, `tools/build/`, local `generated/`, local `build/`).

### Changed
- Standardized repository folders:
  - `config/` split into `config/ff13/` and `config/reports/`.
  - `tools/` split into `tools/recomp/`, `tools/verify/`, and `tools/build/`.
  - `generated/` organized into `analysis/`, `lifted/`, `cache/`, `data/`, `logs/`, `runs/`, and `tasks/`.
  - `build/` organized into `win/`, `android/`, `android-native/`, and `tests/`.
- Untracked and git-ignored local `AGENTS.md` (kept intact on disk).
- Re-verified `tools/recomp/pe_analyze.py`, `tools/recomp/audit_opcodes.py` (`99.9876%`), and `tools/verify/difftest.py` (`45/45` hardware x86-32 pass).

---

## [M1] — 2026-12-17

### Added
- **M1.1–M1.4 (`1dca364`):**
  - Locked lifter decision **D1** (`CPU *c` struct + 4 GiB `MEM + addr` model).
  - PE32 stdlib analyzer (`pe_analyze`) producing `ff13_config.json` with SHA-256 verification, 271 static imports, and resolved `WS2_32.dll` (11) / `OLEAUT32.dll` (5) ordinals from `SysWOW64`.
  - Full `.text` function discovery (`62,366` functions, `1,133` jump tables, `3,390,376` unique instructions, `99.747%` non-padding coverage).
  - Opcode dry-run audit across all `312` unique mnemonics (`99.9876%` coverage).
- **M1.5–M1.6 (`12e0b9c`):**
  - `FF13Lifter` (`x86-32 -> C`) adding 7 missing FF13 SSE2 ops (`cvtss2sd`, `cvtsd2ss`, `cvtps2pd`, `cvtpd2ps`, `psubusw`, `minsd`, `movmskpd`, plus `maxsd`) -> `61,945` functions lifted across 64 C chunks (`5,968,506` lines), `271` IAT entries, and `0` user-mode `rt_unimpl()` traps.
  - Portable CPU runtime (`runtime/cpu/x86.h`, `rt_table.h`, `lift_prelude.h`, `fpu.c`), verified with `clang-cl` x64 (`0` warnings / `0` errors).
  - Hardware x86-32 silicon (`clang-cl -m32`) vs lifted 64-bit C (`clang-cl` x64) differential test harness passing `45/45` cases (39 ISA tests + 6 real `ffxiiiimg.exe` leaf functions).

---

## [M0] — 2026-12-17

### Added
- Initialized `ff13-recomp` Git repository (`fcc16c3`) with M0 binary census of `ffxiiiimg.exe`, `ROADMAP.md`, and `HANDOFF.md`.
