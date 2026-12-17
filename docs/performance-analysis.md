# Analisis Performa: Base Mana yang Paling Cepat dan Kenapa?

Pertanyaan kunci dari riset ini: *"Apakah ada base yang lebih cepat daripada `Rinto02/rise-of-the-tomb-raider-android-aot`?"*

Untuk menjawab secara akurat tanpa menebak, kita harus memisahkan **empat faktor kecepatan** yang sering bercampur saat mem-porting game PC ke C++ atau ARM64 Android:
1. **Kecepatan eksekusi CPU hasil translasi** (kualitas machine code ARM64 yang dihasilkan).
2. **Overhead runtime Win32/Win64 HLE & sinkronisasi thread** (syscall, mutex, memory ordering).
3. **Overhead grafis (DirectX → Vulkan/GLES3 pada GPU mobile TBDR)**.
4. **Kecepatan kompilasi (build time & RAM)** — baik offline di PC maupun on-device di HP.

---

## 1. Perbandingan Kualitas Codegen CPU (Batas Atas FPS pada CPU-Bound)

Secara arsitektur compiler, urutan potensi kecepatan eksekusi CPU ARM64 dari yang paling tinggi ke paling rendah adalah:

```text
[Tercepat di CPU-bound]
1. Native C++ hand-written / fungsi panas diganti C++ (tujuan akhir SwARc / x86recomp / pcrecomp hybrid)
2. x86/x64 → LLVM IR (Rellume/Remill) atau x86 → C (pcrecomp/Skyrim_Android) → Clang/LLVM -O3 + ThinLTO + PGO
3. Hand-tuned ARM64 Dynarec + Disk Cache (FEXCore FEX_DISKCACHE / Box64 DynaCache)
4. x86-64 → Cranelift IR AOT/JIT (zwaetschge / Rinto02 / project-biohazard)
   └── (Dapat mendekati #3 dengan custom Cranelift register pinning seperti microlift + NEON vectorization)
5. Static C++ dengan SoftFloat strict per-instruksi (SwARc / x86recomp default sebelum di-fast-path)
```

### Mengapa Clang/LLVM (`-O3` + LTO) Mengalahkan Cranelift untuk Peak CPU Speed?
- **Dead-flag elimination lintas blok:** x86 mengubah flag (`CF`, `ZF`, `SF`, `OF`, `PF`) di hampir setiap instruksi aritmetika. Jika flag tidak benar-benar dibuang (*dead store elimination*), ARM64 akan membuang banyak siklus untuk menghitung flag yang tidak pernah dibaca. LLVM jauh lebih agresif mengeliminasi flag mati lintas basic block dan bahkan lintas fungsi (saat inlining/LTO) dibanding Cranelift yang didesain untuk kompilasi cepat per-fungsi.
- **Register allocation & instruction scheduling:** Cranelift (`regalloc2`) memprioritaskan kecepatan kompilasi (10x–30x lebih cepat dari LLVM) dengan mengorbankan sebagian kualitas optimasi global. Di loop panas (skinning, animasi, fisika CPU, pathfinding), kode keluaran LLVM `-O3` umumnya **15%–40% lebih cepat** daripada Cranelift (perkiraan umum arsitektur compiler; angka persis bergantung pada workload dan apakah vektorisasi NEON aktif).
- **Kemampuan mengganti fungsi panas dengan C++ native:** Pada base berbasis C/C++ (`pcrecomp`, `SwARc`, `x86recomp`, `Skyrim_Android`), begitu profiler Android (Simpleperf / Perfetto) menunjukkan `memcpy`, `zlib/oodle`, `PhysX`, atau `matrix_skinning` memakan 25% CPU, kamu tinggal men-hook VA fungsi tersebut dan menggantinya dengan C++ + intrinsik NEON asli. Di base AOT binary murni, interop ini tetap bisa dilakukan lewat import/thunk override di tabel fungsi, tetapi tidak sefleksibel codebase C/C++ penuh.

### Mengapa `FEXCore` / `Box64` Tetap Bisa Sangat Cepat?
- Mereka tidak membengkakkan instruksi x86 lewat C generik; emitter ARM64-nya ditulis tangan khusus pola x86 (mis. lazy flag evaluation, pemetaan langsung register XMM ke register V0–V15 NEON, dan native library thunks).
- Kelemahannya pada konteks *native Android port*: masih terikat lapisan Wine/container (overhead `wineserver`, RAM lebih besar, kontrol lebih terbatas atas optimasi spesifik game di DXVK/TBDR).

---

## 2. Di Android, Codegen CPU Sering BUKAN Bottleneck Terbesar!

Data pengukuran hardware nyata dari upstream `Rinto02` (**`zwaetschge/resident-evil-2-android`**, v0.3.2–v0.3.5) membuktikan pelajaran krusial bagi reverse engineer yang ingin porting ke Android:

| Sumber Bottleneck | Solusi Terverifikasi di `zwaetschge/resident-evil-2-android` | Dampak Terukur (dari README proyek) |
|---|---|---|
| **Tile-Based GPU (TBDR) Split di Adreno/Mali** | Render-pass-aware flush (`HP_DXVK_RP_SAFE_FLUSH=1`), `VK_ATTACHMENT_STORE_OP_NONE` untuk read-only depth, `LOAD_OP_DONT_CARE` pada fullscreen pass | Render pass turun `88 → 51–62`, color load `64 → 29–36`, depth load `46 → 19–25`, **GPU frame time turun `-41%`** di 900p Balanced (Tab S8 Ultra). |
| **Syscall Bionic pada EH / Fiber Switch** | Zero-syscall `_setjmp`/`_longjmp` (menghindari `SYS_rt_sigprocmask` Bionic) + lock-free atomic/futex SRW & `CRITICAL_SECTION` | Kernel `sys` CPU turun **`-79%`** (`224% → 145%`), idle CPU headroom naik hampir 3x (`86% → 248%`). |
| **Spin-Wait (`Sleep(0)` / `sched_yield`) → Thermal Throttling** | Adaptive `Sleep(0)` backoff (`100–300 µs`) + zero-spin `clock_nanosleep` frame pacer | Clock big-core turun **`2496 MHz → 1209–1440 MHz` (`-42%` s/d `-52%`)**, mencegah thermal throttling panjang. |
| **Memory Ordering (x86-TSO vs ARM64 Weak)** | Pakai instruksi ARM64 `ldar`/`stlr` (acquire/release) selektif (`SE64_JIT_TSO=3`), bukan full `dmb ish` di setiap memory access | Menjaga stabilitas multithreading x86 tanpa menghancurkan throughput memori ARM64. |
| **Guest Thread Contention (Kasus x86-to-C)** | Di `codepdbh/nfsmwpc-recompiled` v0.1.6: mengurangi frekuensi yield guest thread | **FPS naik ~30%** di Redmi Note 8. |
| **D3D9 → GLES3 vs DXVK untuk Game Lama** | Di `eendor/battle-realms-recomp`: menerjemahkan D3D9 langsung ke OpenGL ES 3 | Berjalan lancar di chipset mid-range lawas (Helio G95 / Mali-G76) tanpa butuh driver Vulkan Turnip. |
| **D3D9 → Vulkan 1.1 Native (`vk2`) vs DXVK** | Di `PedroCavalcanti-coder/RE5-SteamVersion-RecompAndroid` v0.2: mengganti jalur default DXVK dengan renderer Vulkan 1.1 native (`vk2`) + FSR 1.0 | Laporan README v0.2: sampai **~2x FPS dibanding DXVK di v0.1** pada beberapa perangkat (Galaxy A54 Mali-G68 mencapai 45 fps Area 1 / 32 fps Area 2). |

**Kesimpulan engineering:** Memakai compiler backend tercepat sekalipun (LLVM `-O3`) **akan tetap lambat / stutter / cepat panas** di Android jika DXVK tidak di-tuning untuk TBDR, sync masih penuh syscall, atau `Sleep(0)` masih busy-spin.

---

## 3. Audit Kritis: `Rinto02/rise-of-the-tomb-raider-android-aot` vs Alternatifnya

Berdasarkan inspeksi langsung `README.md`, `jit/Cargo.toml`, `jit/src/bin/aot_compile.rs`, dan `port/RECOMP_STATUS.md` per 2026-12-17:

1. **Belum terverifikasi jalan di HP:** `port/RECOMP_STATUS.md` secara eksplisit mencatat *"Boot/menu/gameplay NOT yet device-verified."* Jangan jadikan repo yang belum melewati boot-test sebagai fondasi utama proyek baru.
2. **AOT-only tanpa Lazy-JIT fallback itu rapuh untuk game besar:** Meskipun `ROTTR.exe` punya 72.050 entri `.pdata`, game Windows nyata sering memiliki *tail calls*, *cold chunks*, thunk dinamis, atau kode hasil unpacker/CRT/DLL pihak ketiga yang tidak tercakup rapi di `.pdata`. Di `Rinto02`, miss akan langsung trap (`[aot] MISS`). Sebaliknya, upstream-nya (`zwaetschge/resident-evil-2-android`) memakai **Self-Build AOT + Lazy-JIT fallback**, sehingga saat gameplay tetap 99%+ murni AOT tanpa stutter, tetapi tidak crash ketika menemui target tak terduga.
3. **Kelebihan yang patut dipertahankan dari keluarga `zwaetschge`/`Rinto02`:**
   - **Clean-room & legal:** APK tidak menyertakan byte/aset game; user membawa `.exe` sendiri.
   - **RAM kompilasi rendah:** `aot_compile.rs` melakukan streaming bundle ARM64 dengan `< 2 GB` RAM untuk puluhan/ratusan ribu fungsi — sesuatu yang **sangat sulit** dicapai jika meng-emit 300.000 fungsi ke C++ lalu meng-compile-nya dengan Clang/NDK (bisa memakan 16–64 GB RAM dan berjam-jam build).
   - **Lapisan Win64 HLE + TBDR DXVK-Native Android sudah siap pakai.**

---

## 4. Ide Arsitektur "Lebih Cepat" (Jalur Upgrade untuk Proyekmu Sendiri)

Jika kamu ingin **lebih cepat daripada base Cranelift `Rinto02`/`zwaetschge`** sambil tetap realistis untuk dikerjakan:

### Opsi A — Untuk Game 32-bit (`x86`, < 50 MB exe, DX8/DX9): Jalur C + Clang/LLVM NDK
- **Base:** `sp00nznet/pcrecomp` (atau pola `ttom795/Skyrim_Android` / `VinTeRuS/mafia2-re`).
- **Kenapa lebih cepat:** Ukuran binary 32-bit (5–30 MB, ~20k–60k fungsi) masih sanggup dikompilasi oleh Clang/LLVM Android NDK dengan `-O2`/`-O3` + ThinLTO. Hasil ARM64-nya lebih optimal daripada Cranelift, mudah di-profile, dan kamu bisa mengganti fungsi terpanas (dekompresi, fisika, matrix math) dengan C++ native.

### Opsi B — Untuk Game 64-bit (`x86-64`, > 30 MB exe, DX11): Base `zwaetschge` + Upgrade Bertahap
- **Base:** Mulai dari **`zwaetschge/resident-evil-2-android`** (MIT) + ambil fitur dual-DXVK & ADPF dari **`XHYN-PH/project-biohazard`** (MIT).
- **Cara membuatnya lebih cepat dari stock Cranelift:**
  1. **Adopsi fork Cranelift dengan register pinning** ala `microlift/microlift` (kurangi spill/reload `RegisterContext` antar blok).
  2. **Hybrid Hot-Function Replacement (C++ Native Shims):** Profile 20–50 fungsi terpanas game (biasanya allocator, memcpy/memset custom, skinning, physics solver, decompression) lalu ganti dengan implementasi C++ NEON di tabel dispatch — memberi lonjakan FPS paling besar dengan usaha paling kecil.
  3. **Offline LLVM AOT Backend untuk Hot Functions (Eksperimental / Advanced):** Pertahankan Cranelift untuk 95% fungsi dingin (*cold code*) agar build cepat dan fallback tetap aman, tetapi lift 5% fungsi terpanas lewat **`aengelke/rellume` → LLVM `-O3` AArch64** menjadi object `.o` yang di-link statis. Ini menggabungkan kecepatan build Cranelift dengan kecepatan eksekusi puncak LLVM!
  4. **Optimasi GPU TBDR & Driver:** Pertahankan `HP_DXVK_RP_SAFE_FLUSH=1`, pipeline cache persisten, dan `libadrenotools` (Auto-Turnip vs System Vulkan).
