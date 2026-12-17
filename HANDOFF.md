# HANDOFF — Final Fantasy XIII Static Recompilation Port (`ff13-recomp`)

> Tanggal handoff: **2026-12-17**  
> Referensi wajib: [`RULES.md`](RULES.md), [`ARCHITECTURE.md`](ARCHITECTURE.md), [`CHANGELOG.md`](CHANGELOG.md), [`ROADMAP.md`](ROADMAP.md), [`LICENSES/`](LICENSES/).

---

## 1. Status Proyek Saat Ini
- **M0 (Binary Census & Workspace Setup):** `[x]` Selesai.
- **M1 (Function Discovery, Lifter & Difftest):** `[x]` Selesai 100% (6/6), ditingkatkan di M2 dengan fix 2-level switch MSVC 9.0 (`62,329` fungsi, `99.817%` cakupan non-padding `.text`, `61,928` ter-lift, `45/45` difftest x86-32).
- **M2 (Host Validation Build — Windows x64):** `[x]` Selesai 100% (7/7).
  - `CMakeLists.txt` + `tools/build/build_win.ps1` (Ninja + `clang-cl 19.1.5` + `lld-link`, `lifted_pool=3`) menghasilkan `build/win/ff13_host.exe` (`82.05 MB`, `exit code 0`).
  - Seluruh 271 static imports + dynamic `sgw.dll` + `IDxDiagProvider` terimplementasi di `runtime/{loader,win32,com,middleware,graphics,input}/`.
  - Boot nyata dengan `-FullScreenMode=Disable -Width=1280 -Height=720 --stop-at-d3d9` lolos CRT init, `sgw.dll`, `IDxDiagProvider`, `SHGetFolderPathA(csidl=0x001C)`, probe `Direct3DCreate9 #1` (`0x00EB93ED`), pembuatan `SQEX.CDev.Engine.Framework.MainWindow` (`1280x720`, `wndproc=0x00E91BB0`), spawn 8 worker thread (`T2..T9`), dan berhenti bersih di **`Direct3DCreate9 #2` (`0x00EB8D74`, `HOST_EXIT=0`)**.
- **Standarisasi Repositori:** `[x]` Selesai.
- **Target Berikutnya:** **M3 — Host Full Bring-Up (Native D3D9 Bridge + `d3dx9_43` + XAudio2 + DInput8 → First `Present()` & Gameplay)**.

---

## 2. Target Binary Terverifikasi
- **Path:** `D:\[[ Game Instal ]]\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe` (override lewat env `FF13_EXE`)
- **SHA-256:** `0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75`
- **Format:** `PE32` x86-32, MSVC 9.0 (static CRT), fixed `ImageBase = 0x00400000`, `EntryVA = 0x01013B3C`, `BaseReloc = 0`, `TLS = []`, 15 static DLL (271 imports) + 2 dynamic DLL (`sgw.dll`, `XAudio2_0.dll`).

---

## 3. Struktur Folder & Entry Points
- `RULES.md` — aturan wajib proyek, standar folder, verifikasi, legal, dan Git/commit trailer.
- `ARCHITECTURE.md` — arsitektur teknis, keputusan terkunci D1–D5, kontrak runtime & portabilitas.
- `CHANGELOG.md` — log kronologis setiap perubahan proyek.
- `LICENSES/` — `README.md`, `THIRD-PARTY-NOTICES.md`, dan teks lisensi upstream (`Skyrim_Android`, `pcrecomp`).
- `ROADMAP.md` — checklist M0–M5, daftar HLE, dan tabel `UNKNOWN`.
- `config/ff13/ff13_config.json`, `config/ff13/overrides.json`, `config/reports/*.json` — konfigurasi & laporan metrik ter-track.
- `tools/paths.py` — sumber path tunggal; `tools/recomp/{pe_analyze,discover,audit_opcodes,lift}.py`, `tools/verify/difftest.py`, `tools/build/`.
- `runtime/cpu/` — `x86.h`, `rt_table.h`, `lift_prelude.h`, `fpu.c`.
- `generated/` *(git-ignored)* — `analysis/`, `lifted/`, `cache/`, `data/`, `logs/`, `runs/`, `tasks/`.
- `build/` *(git-ignored)* — `win/`, `android/`, `android-native/`, `tests/{difftest,m1_check}/`.

---

## 4. Langkah Terverifikasi Berikutnya (M3)
1. **M3.1 (`runtime/graphics/d3d9_bridge.cpp`):** Hubungkan `Direct3DCreate9` ke native Windows `d3d9.dll` (bridge 32-to-64 COM vtable untuk `IDirect3D9`, `IDirect3DDevice9`, buffers, textures, surfaces, shaders, stateblocks, queries) dan ganti window virtual `user32.c` ke HWND Win32 nyata dengan message pump anti-deadlock.
2. **M3.2 (`d3dx9_43.dll`):** Implementasikan 13 fungsi `d3dx9_43` (prioritas `D3DXGetShaderConstantTable`, `D3DXCreateTexture*`, `D3DXLoadSurface*`) saat pertama kali terpanggil, dan verifikasi pembacaan arsip `white_*.win32.bin`.
3. **M3.4–M3.5 (`ole32`/XAudio2 & `DINPUT8`):** Tangkap CLSID/IID nyata XAudio2 di `CoCreateInstance`, implementasikan XAudio2 HLE + DirectInput8 + input keyboard/mouse sampai First `Present()`, Title Screen, dan 3D gameplay di Host Windows.
