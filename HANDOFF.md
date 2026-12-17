# HANDOFF — Final Fantasy XIII Static Recompilation Port (`ff13-recomp`)

> Tanggal handoff: **2026-12-17**  
> Referensi wajib: [`RULES.md`](RULES.md), [`ARCHITECTURE.md`](ARCHITECTURE.md), [`CHANGELOG.md`](CHANGELOG.md), [`ROADMAP.md`](ROADMAP.md), [`LICENSES/`](LICENSES/).

---

## 1. Status Proyek Saat Ini
- **M0 (Binary Census & Workspace Setup):** `[x]` Selesai.
- **M1 (Function Discovery, Lifter & Difftest):** `[x]` Selesai 100% (6/6).
  - `62,366` fungsi ditemukan (`99.747%` cakupan non-padding `.text`, `1,133` jump table).
  - `61,945` fungsi ter-lift ke 64 chunk C (`generated/lifted/`, `5,968,506` baris / `287.15 MB`), `271` entri IAT (`ff13_iat.c`), **`0` user-mode `rt_unimpl()` trap** (7 SSE2 ops ditambal di `FF13Lifter`).
  - `runtime/cpu/` (`x86.h`, `rt_table.h`, `lift_prelude.h`, `fpu.c`) lulus `clang-cl` x64 (`exit code 0`) dan **`45/45` hardware x86-32 difftest** (`tools/verify/difftest.py`).
- **Standarisasi Repositori:** `[x]` Selesai.
  - `config/`, `tools/`, `generated/`, dan `build/` ditata rapi dengan `tools/paths.py` sebagai sumber path tunggal.
  - Standar arsitektur dituangkan ke root `ARCHITECTURE.md`, aturan wajib proyek ke `RULES.md`, riwayat perubahan ke `CHANGELOG.md`, dan lisensi/notice ke `LICENSES/`.
  - `AGENTS.md` dan `docs/` sudah di-untrack dari Git dan masuk `.gitignore` (tetap ada secara lokal di disk).
  - Setiap commit wajib mencantumkan trailer `Co-Authored-By:` (mengikuti konvensi `D:\Data\Vscode\re4wii-android`).
- **Target Berikutnya:** **M2 — Host Validation Build (Windows x64)**.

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

## 4. Langkah Terverifikasi Berikutnya (M2)
1. **M2.1:** Buat `CMakeLists.txt` (Ninja + `clang-cl` x64) + `tools/build/` driver untuk compile & link penuh 64 chunk hasil lift ke `build/win/`.
2. **M2.2–M2.3:** Implementasi `runtime/loader/` (PE mapper 4 GiB, SHA-256 check, stack & simulated TIB `FS:[0]`) + diagnostik VEH crash handler, ICALL ring buffer, dan logger `CreateFileA`.
3. **M2.4–M2.7:** Implementasi Win32 core HLE fase boot + stub middleware (`sgw.dll`, `bink2w32.dll`, `WS2_32.dll`, `OLEAUT32.dll`), lalu jalankan boot test sampai lolos CRT init, baca arsip `white_data`, dan berhenti terkontrol di `Direct3DCreate9`.
