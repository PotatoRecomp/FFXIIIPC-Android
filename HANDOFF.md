# HANDOFF — Final Fantasy XIII Static Recompilation Port (`ff13-recomp`)

> Tanggal handoff: **2026-12-18**  
> Referensi wajib: [`RULES.md`](RULES.md), [`ARCHITECTURE.md`](ARCHITECTURE.md), [`CHANGELOG.md`](CHANGELOG.md), [`ROADMAP.md`](ROADMAP.md), [`LICENSES/`](LICENSES/).

---

## 1. Status Proyek Saat Ini
- **M0 (Binary Census & Workspace Setup):** `[x]` Selesai.
- **M1 (Function Discovery, Lifter & Difftest):** `[x]` Selesai 100% (`62,329` fungsi, `99.817%` `.text`, `61,928` ter-lift, `0` user-mode trap, **`46/46`** hardware x86-32 difftest).
- **M2 (Host Validation Build — Windows x64):** `[x]` Selesai 100% (`--stop-at-d3d9` regression gate lulus `exit code 0`).
- **M3 (Host Full Bring-Up — Windows x64):** `[x]` Selesai 100% (live verified 3.400 frame dari First `Present()`, Title Screen, Settings, Chapter 1 3D Hanging Edge, hingga live 3D Manasvin Warmech ATB battle + XAudio2; ditambah fix mouse lock di `user32.c`/`dinput8.c` dan fix local save di `sgw.c`).
- **M4 (Android ARM64 Bring-Up):** `[x]` Selesai 100% (live 3D di `2209116AG`, 4.290+ frame, `dut_arm64` 45/46).
- **M5 (Profiling, Optimasi ARM64 NEON/DXVK, Touch HUD & Bink2 `KB2i` Video Playback):** `[x]` **SELESAI 100% (5/5 — TERVERIFIKASI LIVE DI WINDOWS x64 & ANDROID ARM64!)**
  - **Touch HUD & Live FPS:** `TouchOverlayView.java` native Android + JNI (`FF13Activity.java`, `platform_sdl.c`, `touch_layout.h`), 0 overhead D3D9/Vulkan, `<profileable android:shell="true" />`.
  - **Optimasi Runtime, Sync & DXVK:** per-`Waitable` lock/condvar + fair `handoff` (`kernel32.c`, `rt.h`), lock-free COM slot table & `FastEventQuery` (`d3d9_bridge.cpp`, `vkGetEventStatus` `5.36% → 0.00%`, kernel spin `29.65% → 2.72%`), XAudio2 NEON mixer (`4.77% → <1.0%`), big-core affinity (`cpu6..7` @ 2.30 GHz) + `Sleep(0)` backoff, persistent DXVK cache + `dxvk.conf` mobile, exact multiply-shift BC1–BC5, dan `-O2 -march=armv8.2-a` LSE atomics (`__aarch64_swp4_acq_rel` `2.41% → 0.00%`).
  - **Hot-Function ARM64 NEON & Native `qsort`:** `f_4559B0`, `f_455F00`, `f_4586C0`, dan `f_1011D90` (`0x00EC4440` fast-path) di `runtime/loader/crt_overrides.c` + `config/ff13/overrides.json` — semua hilang dari top lifted hotspots `simpleperf`; total CPU samples 4 detik turun **9.841 → 4.546 (-53%)**.
  - **Static Recompilation `bink2w32.dll` (`KB2i`):** `tools/recomp/lift_bink2.py` (`659` fungsi, `0` trap, relokasi `0x04000000`, `loader.c`, `dispatch.c`, `bink2.c`). **Live Windows x64:** FMV `LMV` (`1280×736`, 5.160 frame) terputar bening **60.0 FPS** + 5.1 XAudio2 audio (`submits=654`, `nonzero_passes=807`). **Live Android `2209116AG` (`0.5-m5`, `120.38 MB`):** `bink2w32.dll` ter-load native ARM64 (`DllMain=1`) + fallback bersih bila `white_data/movie/` belum disalin; Title **25–43.2 FPS**, 3D Hanging Edge **21.3–28.0 FPS**, `TOTAL PSS 595 MB`, 0 crash.
  - **Optimasi 3D Gameplay Lanjutan (M5.2 — Eliminasi Stall CPU/GPU):**
    - `android/jni/dxvk_patches/dxvk_device_cached.cpp`: 64-entry LRU cache `VkFramebuffer` (memotong `vkCreateFramebuffer` di `DxvkCsThread` dari ~90% -> 0%).
    - `d3d9_bridge.cpp`: promosi `D3DPOOL_MANAGED` VB/IB ke `DIRECT` (`DEFAULT|DYNAMIC|WRITEONLY`) + smart `DISCARD`/`NOOVERWRITE` (`FlushBuffer` `__memcpy` turun dari 41.87% T1 -> <1.5%), `FastEventQuery` diperluas ke `TIMESTAMP`/`TIMESTAMPDISJOINT`/`TIMESTAMPFREQ` (menghilangkan 37% GPU-drain stall `f_EAFD50`), dan pengukuran `d3d_present` asli.
    - `-Wl,-Bsymbolic` di `libmain.so` (`@plt` 3.19% -> 0%, ukuran `libmain.so` turun 1.34 MB -> `85.11 MB`), `-march=armv8.2-a` di `libdxvk_d3d9.so`, fast-path `rt_call`/`rt_call_ic`, 3 NEON override baru (`f_711F40`, `f_710860`, `f_4584C0`), `T1` low-latency `Sleep(0)`, dan `clock_nanosleep(TIMER_ABSTIME)` di `winmm.c`.
    - **Hasil Terukur Live di `2209116AG` (720p, Adreno 618 stock):** Title/Intro **58.1–59.8 FPS**, Menu/Load **46.2–59.6 FPS**, 3D Hanging Edge awal **21.6–24.8 FPS**, close-up berat (rambut/bloom/DOF) **10.6–14.5 FPS** (`d3d_present=14–163 ms` membuktikan batas akhir sekarang murni GPU fillrate/bandwidth Adreno 618 stock di 720p tanpa hardware BC).
- **M6 (Full Touch Controls, Settings UI, Custom GPU Driver, `f_C77820`, Vulkan LSFG & On-Device Bink2 FMV):** `[x]` **SELESAI 100% — TERVERIFIKASI LIVE DI WINDOWS x64 & ANDROID `2209116AG`:**
  1. **M6.1 Full Touch Gamepad + Layout Editor:** `TouchOverlayView.java`, `LayoutEditor.java`, `touch_layout.h`, `platform_sdl.c` — 16 tombol lengkap + dual analog stick + D-Pad 4 arah + free-screen swipe + auto-hide gamepad fisik (dengan filter `uinput-fpc`) + drag/pinch/opacity/hide/preset layout editor + DIK remap + HUD terpisah **`FPS xx.x (yy.yms)`** asli dan badge cyan **`| LSFG xx`** saat LSFG aktif.
  2. **M6.2 Full Settings UI:** `AppSettings.java`, `SettingsDialog.java`, `LauncherActivity.java`, `FF13Activity.java` (`android:process=":game"`, `0.6-m6`) + runtime hooks di `d3d9_bridge.cpp`, `xaudio2.c`, `user32.c` (preservasi `-Width/-Height`), `entry_android.c`.
  3. **M6.3 Custom Vulkan Driver (`libadrenotools` / Turnip):** vendored `android/jni/third_party/libadrenotools/`, `GpuDrivers.java`, `ff13_gpu_driver.cpp`, out-of-tree DXVK patches `vulkan_loader_custom.cpp` & `wsi_presenter_sdl2_custom.cpp`, 4 hook `.so` di APK + crash-guard 20s. Terverifikasi live dengan `turnip_mrpurple_T30.zip` (`PurpleVK 26.3.0-devel`, `Vulkan 1.3.359`, **`HW_BC=1`, `Rob2(nullDesc)=1`, `AHB=1`**, 0 software BC fallback).
  4. **M6.4 CPU/GPU Optimization (`f_C77820` + 540p Turnip):** override C `f_C77820` (zlib 1.1.4 `inflate_fast`) + true `960x540` + Turnip HW BC menaikkan 3D Hanging Edge dari `10.6–14.5 FPS` -> **`18.0–27.9 FPS`** (LSFG Off, `d3d_present=0–1 ms`).
  5. **M6.5 Vulkan LSFG (`lsfg-vk-android` 3.1 / 3.1P):** vendored `android/jni/third_party/lsfgvk/`, terisolasi di `libff13_gpu_lsfg.so` (`-Wl,-Bsymbolic`, `--exclude-libs,ALL`), `ff13_lsfg.cpp` (AHB ping-pong di resolusi render game max 720p `960x536` + SPIR-V cache `26/26 hit` dari `/sdcard/Download/Lossless.dll`). Terverifikasi live: Title **`FPS 20.6 (48.6ms)` | `| LSFG 41`**, `z016` FMV **`FPS 19.8 (50.4ms)` | `| LSFG 40`**, 3D Manasvin Warmech Battle **`FPS 12.8–14.8` | `| LSFG 25–28`** (`TOTAL PSS 1.01 GB`, 0 crash).
  6. **Real Bink2 `KB2i` FMV di Android ARM64:** `z000_us.win32.wmp` (`LMV`, 261 MB) **59.6–60.5 FPS** + audio 5.1 dan `z016_us.win32.wmp` (`OPN`, 1.6 GB) berjalan live di `/sdcard/ff13/white_data/movie/`.
  7. **Catatan Title Screen Black Background:** terverifikasi bukan bug LSFG/Turnip/540p — cold-boot & live toggle dengan LSFG Off/On menghasilkan Title Screen putih + logo normal (`m6_lsfg_coldboot_title.png`, `m6_test_early_skip2.png`); layar hitam hanya muncul sekali di `18:19:40` saat urutan logo-reveal Title ter-skip tepat di frame 0 setelah `BinkClose("LMV")`.
  8. **Catatan Legacy:** file legacy M2 `runtime/graphics/d3d9_boot.c` dan `runtime/input/dinput8_stub.c` masih dipertahankan (masuk M7 Track 4 yang ditunda user); seluruh M6 sudah ter-commit di `main` (`324ce59`).
- **M7 (3D Performance, DXVK TBDR, AMD FSR 1.0, LSFG Pipeline, Raw Performance FX Toggles & Thermal Control — Tracks 1–3 & 5):** `[~]` **TRACKS 1–3 & 5 SELESAI & TERVERIFIKASI LIVE DI WINDOWS x64 & ANDROID `2209116AG` (TRACK 4 DITUNDA SESUAI ARAHAN USER):**
  1. **Track 1 — DXVK TBDR, AMD FSR 1.0, LSFG 4-Slot & 4 NEON Overrides:**
     - Out-of-tree DXVK TBDR (`android/jni/dxvk_patches/dxvk_renderpass_tbdr.cpp`, `dxvk_adapter_ahb.cpp`, `dxvk_device_cached.cpp` 128-FB cache): `VK_KHR_load_store_op_none` aktif live di Turnip T30 (`FF13_DXVK_TBDR=1`).
     - AMD FidelityFX FSR 1.0 (EASU + RCAS) Vulkan presenter (`android/jni/shaders/*`, `tools/build/gen_fsr_spv.py`, `android/jni/ff13_fsr.{h,cpp}`, `ff13_fsr_spv.h`): live di FMV, Title, dan 3D Battle (standalone maupun terintegrasi dengan LSFG AHB).
     - LSFG 4-slot pipelined command/fence ring + zero-blit `directNativePass` (`ff13_lsfg.{h,cpp}`, `vulkan_presenter_lsfg.cpp`): live di 3D Battle **`FPS 10.3 | LSFG 20`** (FSR EASU+RCAS) dan **`FPS 12.4 | LSFG 25`** (FSR Off `directNativePass`, hemat ~16.6 ms/frame).
     - 4 NEON/C CPU overrides (`f_457E50` `AABB_TransformMat4` `500/500` bit-exact, `f_455D80`, `f_455840`, `f_458460`): `simpleperf` 6 detik 3D Hanging Edge turun **`9,941 → 8,945` (-10.0%)**, `f_457E50` turun `-73%`.
  2. **Track 2 — Save `.dat`, Title Guard & Android Lifecycle:**
     - Enumerasi `SHGetFolderPathA(0x001C)` + `FindFirstFileA("*.dat")` terverifikasi bersih pada Windows & Android; 8-frame post-`BinkClose` confirm-key guard di `dinput8.c`; `AudioFocusRequest` + `onPause()`/`onResume()` (`AAudioStream_requestPause`, `clearTouchState`) terverifikasi live di Redmi (PID tetap hidup, 0 crash).
     - Temuan ground-truth: latar hitam Title hanya muncul pada resolusi rendah `854×480` dan `640×360` di Crystal Tools; `960×540` dan `1280×720` selalu tampil putih + logo Crystal normal.
  3. **Track 3 — LSFG FMV Auto-Bypass, Frame Pacing & Thermal Control:**
     - Auto-bypass LSFG saat real Bink2 FMV aktif (`rt_bink2_is_playing()` -> `ff13_lsfg_set_fmv_active`, resume instan `0 ms` pasca-`BinkClose`, HUD `| LSFG FMV`), frame pacer sadar compute-time (`[8 ms, 120 ms]` clamp), serta thermal/battery HUD (`36–40°C`) + ADPF API 31+ (graceful null fallback di MIUI Android 13 `sm6150`) + progressive worker `Sleep(0)` thermal backoff (`kernel32.c`).
  4. **Track 4 (DITUNDA):** Penghapusan `d3d9_boot.c`/`dinput8_stub.c`, Launcher Save Manager, release-signed APK & cleanup ditunda sampai instruksi user berikutnya. Tracks 1–3 sudah ter-commit di `main` (`58078c0`).
  5. **Track 5 — Raw Performance (Engine Effect Toggles, 240p, `-MSAA`/`-Shadow`, Audio Low-CPU & `f_FFFFB0`):**
     - `wrap_overrides` di `lift.py` + `overrides.json` membungkus 9 fungsi grafis FF13 secara live-reversible (`PostEffectManager::Draw` `0x00E51460`, `RadialBlur::IsActive` `0x00CC37A0`, `DrawShadow`/`DrawProjectionShadow` `0x00ECC280`/`0x00ECD120`, `LightEnv::DrawLights`/`VertexLight`/`PixelLight` `0x00ED73A0`/`0x00F82DB0`/`0x00F85B20`, `VfxParticleSubmit` `0x00C5CEC0`, `FogShaderDriver` `0x00F82610`) + live `SetSamplerState` (Filter/LOD) & auto-clamping `SetViewport` (`d3d9_bridge.cpp`).
     - Resolusi `424×240` (`240p`) di `user32.c`, native `-MSAA=0/2/4` (default `0`, mematikan 4x MSAA bawaan FF13 `g_msaa=2 @ 0x026E4F38`) & `-Shadow=256..1024` di `entry_android.c`, Audio CPU Mode (`Normal` / `Low-CPU 2x` / `Silent Drain`) di `xaudio2.c`, `f_FFFFB0` spinlock backoff di `crt_overrides.c`, serta tab **`Effects`** dengan 1-click preset (`Default` / `Performance` / `Ultra Raw FPS`) dan 20 JNI exports.
     - **Live Android `2209116AG`:** `540p Ultra Raw` (Turnip T30) naik ke **`18.5–29.2 FPS`** (steady battle **`19.3–19.9 FPS`** vs live toggle `Default` `15.6–15.9 FPS`, `+26%`, `TOTAL PSS 985 MB`, `simpleperf` `8,945 → 8,588`); `240p Ultra Raw` Turnip **`22.0–28.9`** cutscene / **`17.0–20.0`** battle (`PSS 1,034 MB`) vs System Stock Vulkan **`24.9–27.7`** / **`16.9–20.4`** (`PSS 1,224 MB`, `+190 MB` RAM). **Diagnosis fluktuasi gameplay:** stutter berat (`1.4 FPS` Turnip / `0.4 FPS 2482 ms` Stock) disebabkan kompilasi `VkPipeline` sinkron DXVK 1.9.2b saat shader baru muncul (bukan Turnip), sementara batas steady `~19.5 FPS` di 540p & 240p murni CPU-bound `T1` (`__memcpy` `4.54%`, `f_F14110` `2.13%`, `f_515C00` `1.70%`, `f_536990` `1.51%`, `f_743C70` `1.49%`). Perubahan Track 5 belum di-commit.

---

## 2. Target Binary & Perangkat Terverifikasi
- **Binary PC:** `D:\[[ Game Instal ]]\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe` (`SHA-256: 0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75`)
- **Perangkat Android Terverifikasi:** `2209116AG` (`sweet_id2`), SoC `sm6150` (Snapdragon 732G), GPU Adreno 618 Vulkan, Android 13 (API 33), `arm64-v8a`, RAM 6 GB (`5,701,476 kB`). Aset inti + Chapter 1 (`4.2 GB`) sudah berada di `/sdcard/ff13/white_data/`.

---

## 3. Build & Verification Commands (Terverifikasi)
- Build Windows x64 host: `powershell -ExecutionPolicy Bypass -File tools/build/build_win.ps1` (`exit code 0`)
- Build & sign Android ARM64 APK: `powershell -ExecutionPolicy Bypass -File tools/build/build_android.ps1 -LiftedOpt -O2 -LiftedJobs 4` (`exit code 0`, `135.39 MB`)
- Install Android APK: `adb install -r build/android/ff13-recomp-debug.apk` (`Success`)
- Difftest x86-32 hardware vs 64-bit C: `python tools/verify/difftest.py` (`46/46 PASSED`, `exit code 0`)

---

## 4. Catatan untuk M5
1. **Performa & Visual HUD Sentuh:** Pada M4.5 (lifted `-O1`, Adreno 618 stock, BC software decode), game berjalan stabil ~10 FPS saat kompilasi shader awal. Di M5: kompilasi lifted chunks dengan `-O2`/`-O3` + LTO, profiling `simpleperf`, hilangkan spam log `IDirectInput8A::EnumDevices` per frame (saat ini terlog ratusan kali!), aktifkan Vulkan pipeline cache & evaluasi `libadrenotools`/Turnip (yang mendukung hardware `textureCompressionBC` di Adreno 618), serta tambahkan overlay visual tombol sentuh (on-screen gamepad).
2. **Bink2 `KB2i` (`.win32.wmp`):** Terukur memakai format proprietary RAD Bink 2 (`KB2i`), sehingga FFmpeg standar tidak dapat mendekodenya; opsi terbersih di M5 adalah rekompilasi statis `bink2w32.dll` (ukuran kecil) atau decoder Bink2 lintas platform.
3. **File Legacy M2 di Disk:** `runtime/graphics/d3d9_boot.c` dan `runtime/input/dinput8_stub.c` masih belum dihapus sampai disetujui user.
