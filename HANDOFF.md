# HANDOFF — Final Fantasy XIII Static Recompilation Port (`ff13-recomp`)

> Tanggal handoff: **2026-12-18**  
> Referensi wajib: [`RULES.md`](RULES.md), [`ARCHITECTURE.md`](ARCHITECTURE.md), [`CHANGELOG.md`](CHANGELOG.md), [`ROADMAP.md`](ROADMAP.md), [`LICENSES/`](LICENSES/).

---

## 1. Status Proyek Saat Ini
- **M0 (Binary Census & Workspace Setup):** `[x]` Selesai.
- **M1 (Function Discovery, Lifter & Difftest):** `[x]` Selesai 100% (`62,329` fungsi, `99.817%` `.text`, `61,928` ter-lift, `0` user-mode trap, fix SSE2 `movsd [mem], xmm`, **`46/46`** hardware x86-32 difftest).
- **M2 (Host Validation Build — Windows x64):** `[x]` Selesai 100% (regresi `--stop-at-d3d9` tetap lulus `exit code 0`).
- **M3 (Host Full Bring-Up — Windows x64):** `[x]` Selesai 100% (live verified 3.400 frame dari First `Present()`, Title Screen, Settings, Chapter 1 Hanging Edge 3D cutscene, hingga live 3D Manasvin Warmech ATB battle + XAudio2 audio). Ditambah perbaikan windowed mouse lock (`user32.c`, `dinput8.c`) dan perbaikan local save (`sgw.c` `IsCloudEnabled() -> 0` agar save menulis ke `generated/data/saves/SquareEnix/FinalFantasyXIII/save/ff13-%02d.dat`).
- **M4 (Android ARM64 Bring-Up):** `[~]` **M4.1–M4.4 SELESAI, M4.5 LIVE APK DI PERANGKAT MENUNGGU PERSETUJUAN USER.**
  - **M4.1 Cross-Compile & ARM64 Silicon Difftest:** Seluruh 64 chunk C ter-lift + runtime HLE terkompilasi bersih ke ARM64 (`NDK 28.2.13676358`, Clang 19.0.1, `aarch64-linux-android28`, `libmain.so` `84.83 MB`, `exit code 0`). Difftest ARM64 nyata (`dut_arm64`) di CPU Snapdragon 732G (`2209116AG` / `sm6150`, Android 13 API 33, RAM 6 GB) lulus **`45/46` identik bit-per-bit** melawan oracle x86-32 (1 selisih tunggal hanyalah sign bit default quiet NaN IEEE-754 untuk `sqrtf(-4.125f)`: `0xFFC00000` di x86-32 vs `0x7FC00000` di AArch64).
  - **M4.2 DXVK-Native (D3D9 → Vulkan):** `libdxvk_d3d9.so` (`24.63 MB`) dibangun out-of-tree dari `refs/Skyrim_Android/android/app/jni/dxvk` dan terhubung langsung ke `d3d9_bridge.cpp` (`-DDXVK_NATIVE`, `DXVK_WSI_SDL2`).
  - **M4.3 Platform Layer Android:** `runtime/platform/platform_sdl.c` (SDL2 Vulkan window, GameController + pemetaan DIK, zona sentuh multi-touch), `runtime/com/xaudio2.c` (SDL2/AAudio 48 kHz stereo), `runtime/loader/{diag_posix.c,entry_android.c}`, `runtime/win32/{kernel32.c,user32.c,winmm.c}` POSIX/Android, `runtime/graphics/d3dx9.cpp` decoder PNG berbasis `zlib`, serta `FF13Activity` / `LauncherActivity`.
  - **M4.4 Signed Debug APK:** `build/android/ff13-recomp-debug.apk` (`118.85 MB`) berhasil dikemas dengan Android SDK Build-Tools (`aapt2`, `javac`, `d8`, `zipalign`, `apksigner`) dan lulus `apksigner verify --verbose` (`v3 scheme: true`, `exit code 0`).
  - **M4.5 Pending:** Instalasi APK (`adb install`) pada `2209116AG`, salin aset non-movie `white_data` (~9.3 GB) ke `/sdcard/ff13`, dan verifikasi live First `Present()` / Title Screen / Gameplay 3D + `adb logcat`.

---

## 2. Target Binary & Perangkat Terverifikasi
- **Binary PC:** `D:\[[ Game Instal ]]\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe`
  - **SHA-256:** `0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75`
- **Perangkat Android Terdeteksi (`adb devices -l`):**
  - Model `2209116AG` (`sweet_id2` / Redmi Note 12 Pro 4G), SoC `sm6150` (Snapdragon 732G), GPU `adreno` Vulkan, Android `13` (API `33`), ABI `arm64-v8a`, RAM `5,701,476 kB` (~6 GB).

---

## 3. Build & Verification Commands (Terverifikasi)
- Build Windows x64 host: `powershell -ExecutionPolicy Bypass -File tools/build/build_win.ps1` (`exit code 0`)
- Build & sign Android ARM64 APK: `powershell -ExecutionPolicy Bypass -File tools/build/build_android.ps1 -LiftedOpt -O1 -LiftedJobs 3` (`exit code 0`)
- Difftest x86-32 hardware vs 64-bit C: `python tools/verify/difftest.py` (`46/46 PASSED`, `exit code 0`)
- Regresi M2 gate Windows: `.\build\win\ff13_host.exe --stop-at-d3d9 -FullScreenMode=Disable -Width=1280 -Height=720` (`exit code 0`)

---

## 4. Langkah Berikutnya
1. **Verifikasi Save Game Windows:** Uji simpan/muat di Save Station Chapter 1 pada `build/win/ff13_host.exe` (setelah perbaikan `sgw.c` `IsCloudEnabled() -> 0`).
2. **M4.5 Deploy & Bring-Up Live di `2209116AG`:** Atas izin user, jalankan `adb install -r build/android/ff13-recomp-debug.apk`, salin `white_data` (tanpa `.wmp` 20.36 GB untuk uji cepat) ke `/sdcard/ff13`, beri izin `MANAGE_EXTERNAL_STORAGE`, lalu pantau `adb logcat -s ff13 SDL dxvk` hingga First `Present()` dan Gameplay 3D.
3. **M5 (Profiling & Bink2 Video):** Optimasi hot functions (NEON), frame pacing 59.94 FPS, `libadrenotools`/Turnip jika diperlukan Adreno 618, dan playback video Bink2 `KB2i` (`.win32.wmp` — terukur memakai RAD Bink 2, kandidat terbersih adalah recompilasi statis `bink2w32.dll`).
4. **File Legacy M2 di Disk:** `runtime/graphics/d3d9_boot.c` dan `runtime/input/dinput8_stub.c` masih belum dihapus sampai disetujui user.
