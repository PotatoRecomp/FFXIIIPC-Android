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
- **Follow-up Opsional (Pasca-M5):**
  1. Tambahkan pemilih resolusi render internal (`1280×720` / `960×540` / `854×480`) di `LauncherActivity` (~2× fillrate GPU di Adreno 618 untuk target 25–30 FPS stabil tanpa slow motion di battle berat).
  2. Integrasi `libadrenotools` + driver Turnip (sudah ada zip Turnip di `/sdcard/Download/` HP user) agar Adreno 618 memakai hardware `textureCompressionBC` (4× lebih hemat bandwidth tekstur + shader `ir3` lebih cepat).
  3. Salin folder `white_data/movie/` (atau sampel `z000_us.win32.wmp`) ke `/sdcard/ff13/white_data/movie/` jika user ingin uji FMV `KB2i` langsung di HP Android.
  4. File legacy M2 `runtime/graphics/d3d9_boot.c` dan `runtime/input/dinput8_stub.c` masih dipertahankan sampai disetujui user untuk dihapus.

---

## 2. Target Binary & Perangkat Terverifikasi
- **Binary PC:** `D:\[[ Game Instal ]]\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe` (`SHA-256: 0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75`)
- **Perangkat Android Terverifikasi:** `2209116AG` (`sweet_id2`), SoC `sm6150` (Snapdragon 732G), GPU Adreno 618 Vulkan, Android 13 (API 33), `arm64-v8a`, RAM 6 GB (`5,701,476 kB`). Aset inti + Chapter 1 (`4.2 GB`) sudah berada di `/sdcard/ff13/white_data/`.

---

## 3. Build & Verification Commands (Terverifikasi)
- Build Windows x64 host: `powershell -ExecutionPolicy Bypass -File tools/build/build_win.ps1` (`exit code 0`)
- Build & sign Android ARM64 APK: `powershell -ExecutionPolicy Bypass -File tools/build/build_android.ps1 -LiftedOpt -O1 -LiftedJobs 3` (`exit code 0`)
- Install Android APK: `adb install -r build/android/ff13-recomp-debug.apk` (`Success`)
- Difftest x86-32 hardware vs 64-bit C: `python tools/verify/difftest.py` (`46/46 PASSED`, `exit code 0`)

---

## 4. Catatan untuk M5
1. **Performa & Visual HUD Sentuh:** Pada M4.5 (lifted `-O1`, Adreno 618 stock, BC software decode), game berjalan stabil ~10 FPS saat kompilasi shader awal. Di M5: kompilasi lifted chunks dengan `-O2`/`-O3` + LTO, profiling `simpleperf`, hilangkan spam log `IDirectInput8A::EnumDevices` per frame (saat ini terlog ratusan kali!), aktifkan Vulkan pipeline cache & evaluasi `libadrenotools`/Turnip (yang mendukung hardware `textureCompressionBC` di Adreno 618), serta tambahkan overlay visual tombol sentuh (on-screen gamepad).
2. **Bink2 `KB2i` (`.win32.wmp`):** Terukur memakai format proprietary RAD Bink 2 (`KB2i`), sehingga FFmpeg standar tidak dapat mendekodenya; opsi terbersih di M5 adalah rekompilasi statis `bink2w32.dll` (ukuran kecil) atau decoder Bink2 lintas platform.
3. **File Legacy M2 di Disk:** `runtime/graphics/d3d9_boot.c` dan `runtime/input/dinput8_stub.c` masih belum dihapus sampai disetujui user.
