# HANDOFF — Final Fantasy XIII Static Recompilation Port (`ff13-recomp`)

> Tanggal handoff: **2026-12-18**  
> Referensi wajib: [`RULES.md`](RULES.md), [`ARCHITECTURE.md`](ARCHITECTURE.md), [`CHANGELOG.md`](CHANGELOG.md), [`ROADMAP.md`](ROADMAP.md), [`LICENSES/`](LICENSES/).

---

## 1. Status Proyek Saat Ini
- **M0 (Binary Census & Workspace Setup):** `[x]` Selesai.
- **M1 (Function Discovery, Lifter & Difftest):** `[x]` Selesai 100% (`62,329` fungsi, `99.817%` `.text`, `61,928` ter-lift, `0` user-mode trap, fix SSE2 `movsd [mem], xmm`, **`46/46`** hardware x86-32 difftest).
- **M2 (Host Validation Build — Windows x64):** `[x]` Selesai 100% (regresi `--stop-at-d3d9` tetap lulus `exit code 0`).
- **M3 (Host Full Bring-Up — Windows x64):** `[x]` **SELESAI 100% (7/7)**.
  - **Grafis:** 297-method / 15-interface D3D9 32-to-64 COM bridge (`tools/build/gen_d3d9_bridge.py`, `runtime/graphics/d3d9_bridge*.cpp`) + lengkap 13 fungsi `d3dx9_43.dll` (`d3dx9.cpp` dengan parser SM3.0 `CTAB` dan proxy routing `0xB00BEED0`).
  - **Audio:** XAudio2 2.7 COM HLE (`runtime/com/xaudio2.c`) mendukung `CLSID_XAudio2_27`, `CLSID_AudioReverb`, `CLSID_AudioVolumeMeter`, decoding MS-ADPCM + PCM16, 8 submix voice, output WinMM `waveOut` (`submits=1824`, `nonzero_passes=5284/7724`, `max_peak=32767/32767`).
  - **Input & Windowing:** `DINPUT8` (`IDirectInput8A` / `IDirectInputDevice8A`) + real Win32 `HWND` & guest message pump (`user32.c`) + high-res multimedia timers (`winmm.c`).
  - **Performa & Stabilitas:** Bitmap halaman 128 KiB O(1) di `mem.c` (60× speedup ke ~60 FPS), `GUEST_MAX_THREADS=128`, CRT native overrides (`memset`/`memcpy`/`memmove`), fix lifter SSE2 `movsd`, dan dummy 1-frame double-buffered Bink2 skip (`bink2.c`).
  - **Verifikasi Live Game (`ff13_host.exe`, 1280×720, `exit code 0`):** First `Present()` (Square Enix logo) → Title Screen interaktif → `Settings` & `Keyboard Settings` → `New Game` (`Normal Mode`) → Chapter 1 Hanging Edge real-time 3D cutscene (Lightning, Sazh, Purge Train, Manasvin Warmech) → **Live 3D Battle Manasvin Warmech** (ATB gauge, COMMANDS HUD, 978 PS / 594 VS / 412 textures / 7 cube textures / 350.646 `DrawIndexedPrimitive` dalam 3.400 frame, save path terisolasi ke `generated/data/saves`).
- **Target Berikutnya:** **M4 — Android ARM64 Bring-Up (NDK `arm64-v8a` + DXVK-Native Vulkan + SDL2/AAudio/Gamepad/Touch + APK)**.

---

## 2. Target Binary Terverifikasi
- **Path:** `D:\[[ Game Instal ]]\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe` (override lewat env `FF13_EXE` atau `--exe`)
- **SHA-256:** `0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75`
- **Format:** `PE32` x86-32, MSVC 9.0 (static CRT), fixed `ImageBase = 0x00400000`, `EntryVA = 0x01013B3C`, `BaseReloc = 0`, 15 static DLL (271 imports) + dynamic `sgw.dll` & XAudio2 2.7 COM.

---

## 3. Build & Run Commands (Terverifikasi)
- Build Windows x64 host: `powershell -ExecutionPolicy Bypass -File tools/build/build_win.ps1` (`exit code 0`)
- Difftest x86-32 hardware vs 64-bit C: `python tools/verify/difftest.py` (`46/46 PASSED`, `exit code 0`)
- Jalankan game interaktif (1280×720 windowed):
  `.\build\win\ff13_host.exe -FullScreenMode=Disable -Width=1280 -Height=720`
- Jalankan M2 regression gate:
  `.\build\win\ff13_host.exe --stop-at-d3d9 -FullScreenMode=Disable -Width=1280 -Height=720` (`exit code 0`)

---

## 4. Catatan Penting untuk M4 (Android ARM64)
1. **M4.1 Cross-Compile `arm64-v8a` & Difftest ARM64:** Konfirmasi target perangkat Android (`adb shell getprop` — SoC, GPU Adreno/Mali, API level, RAM). Siapkan toolchain CMake NDK `arm64-v8a` dan audit LP64 (`long` 64-bit, `wchar_t` 32-bit, alignment) di seluruh `runtime/`.
2. **M4.2 DXVK-Native (D3D9 → Vulkan):** Build DXVK-Native D3D9 untuk Android ARM64 (referensi `refs/Skyrim_Android` & `refs/mafia2-re/android/patches/dxvk19-native-android.patch`), sambungkan `d3d9_bridge.cpp` ke DXVK-Native + `ANativeWindow`, dan integrasikan `libadrenotools` bila target GPU Adreno.
3. **M4.3 Platform Layer Android:** Sambungkan `user32.c` ke SDL2/NativeActivity, `xaudio2.c` ke AAudio/SDL2 Audio (mixer software sudah 100% portabel!), `dinput8.c` ke Android Gamepad + Touch Overlay, dan verifikasi uji simpan/muat di Save Station Chapter 1.
4. **File Legacy M2 di Disk:** `runtime/graphics/d3d9_boot.c` dan `runtime/input/dinput8_stub.c` sudah tidak di-compile di `CMakeLists.txt` (masih disimpan di disk sementara sampai user setuju untuk dihapus).
