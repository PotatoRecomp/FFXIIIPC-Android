# HANDOFF — Final Fantasy XIII Static Recompilation Port (`ff13-recomp`)

> Tanggal handoff: **2026-12-18**  
> Referensi wajib: [`RULES.md`](RULES.md), [`ARCHITECTURE.md`](ARCHITECTURE.md), [`CHANGELOG.md`](CHANGELOG.md), [`ROADMAP.md`](ROADMAP.md), [`LICENSES/`](LICENSES/).

---

## 1. Status Proyek Saat Ini
- **M0 (Binary Census & Workspace Setup):** `[x]` Selesai.
- **M1 (Function Discovery, Lifter & Difftest):** `[x]` Selesai 100% (`62,329` fungsi, `99.817%` `.text`, `61,928` ter-lift, `0` user-mode trap, **`46/46`** hardware x86-32 difftest).
- **M2 (Host Validation Build — Windows x64):** `[x]` Selesai 100% (`--stop-at-d3d9` regression gate lulus `exit code 0`).
- **M3 (Host Full Bring-Up — Windows x64):** `[x]` Selesai 100% (live verified 3.400 frame dari First `Present()`, Title Screen, Settings, Chapter 1 3D Hanging Edge, hingga live 3D Manasvin Warmech ATB battle + XAudio2; ditambah fix mouse lock di `user32.c`/`dinput8.c` dan fix local save di `sgw.c`).
- **M4 (Android ARM64 Bring-Up):** `[x]` **SELESAI 100% (5/5 — TERVERIFIKASI LIVE 3D DI PERANGKAT ANDROID NYATA!)**
  - **M4.1 Cross-Compile & ARM64 Silicon Difftest:** Seluruh 64 chunk C + runtime terkompilasi bersih ke ARM64 (`NDK 28.2.13676358`, Clang 19.0.1, `libmain.so` `84.95 MB`, `exit code 0`). Difftest `dut_arm64` di CPU Snapdragon 732G nyata (`2209116AG` / `sm6150`) lulus `45/46` identik bit-per-bit (1 selisih tunggal adalah sign bit default qNaN IEEE-754 untuk `sqrtf(-4.125f)`).
  - **M4.2 DXVK-Native + Universal BC1–BC5 Software Fallback:** `libdxvk_d3d9.so` (`24.63 MB`) dibangun out-of-tree dari `refs/Skyrim_Android/android/app/jni/dxvk`. Ditambahkan fallback dekompresi software transparan BC1–BC5 (`DXT1`–`DXT5`, `ATI1`/`ATI2`) → `A8R8G8B8` di `d3d9_bridge.cpp` & `d3dx9.cpp` (`D3DXLoadSurfaceFromMemory`, `LockRect`/`UnlockRect`, `CreateTexture`, `CreateCubeTexture`, `CheckDeviceFormat`) sehingga GPU mobile tanpa `textureCompressionBC` (termasuk Adreno 618 stock) merender seluruh tekstur dan cubemap 3D secara bersih.
  - **M4.3 Platform Layer Android:** `platform_sdl.c` (SDL2 Vulkan window, GameController, multi-touch terverifikasi live), `xaudio2.c` (SDL2/AAudio 48 kHz stereo PCM non-zero live), `diag_posix.c`, `entry_android.c`, POSIX `kernel32.c`/`winmm.c`/`bink2.c`, `d3dx9.cpp` zlib PNG decoder + fix sub-rect, dan `LauncherActivity`/`FF13Activity`.
  - **M4.4 APK & Deploy:** `build/android/ff13-recomp-debug.apk` (`118.96 MB`) lolos `apksigner verify --verbose` (`exit code 0`) dan ter-install via `adb install -r` (`Success`).
  - **M4.5 Live 3D Verification (`2209116AG` / Redmi Note 12 Pro 4G, Snapdragon 732G, Adreno 618 Vulkan, Android 13 API 33, RAM 6 GB):** Berjalan stabil **4.290+ frame nonstop (0 crash, `TOTAL PSS 1.00 GB`, `Graphics 592 MB`)** melalui `LauncherActivity`, First `Present()`, animasi kristal logo, Title Screen bersih, navigasi sentuh `NEW GAME` → `NORMAL MODE` → `Yes`, pencarian save lokal, AAudio aktif, **1.300+ shader SM3.0**, **200+ tekstur & cubemap BC**, hingga **render 3D real-time Chapter 1 Hanging Edge (Lightning & Manasvin Warmech)**.
- **Target Berikutnya:** **M5 — Profiling (`simpleperf`/`Perfetto`), Optimasi Performa (NEON, `-O2`/`-O3` lifted chunks, Vulkan pipeline cache, opsi `libadrenotools`/Turnip), dan Bink2 `KB2i` Video Playback (rekompilasi statis `bink2w32.dll`)**.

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
