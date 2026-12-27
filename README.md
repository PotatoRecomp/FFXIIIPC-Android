# Final Fantasy XIII for Android

An unofficial port of *Final Fantasy XIII* (PC, English) to Android (arm64).

The game's x86 code is recompiled to C ahead of time on a PC and built into a native app. A runtime stands in for the parts of Windows the game needs, and [DXVK](https://github.com/doitsujin/dxvk) draws its Direct3D 9 graphics on Vulkan. Nothing is emulated on the phone.

Port made by xu@shiinobu and coded by Claude and Antigravity.

> [!NOTE]
> This repository contains no game assets and no game code. You need your own legally acquired PC copy of the game.
>
> This is an unofficial fan project, not affiliated with or endorsed by Square Enix. Final Fantasy XIII, its characters and its logo belong to Square Enix.

**Contents:** [Status](#status) · [Benchmark](#benchmark) · [Features](#features) · [Getting started](#getting-started) · [Mods](#mods) · [Coming from the Beta](#coming-from-the-beta) · [Saves](#saves) · [Reporting a problem](#reporting-a-problem) · [Building](#building) · [Credits](#credits) · [License](#license)

## Status

**1.0** (December 2026) is the first release. Download it from [Releases](../../releases/latest).

The game plays with sound, movies, saving and loading. Not every chapter has been played through yet.

> [!WARNING]
> **PowerVR GPUs** (for example Dimensity 7025): some phones play, others close at the start with an older GPU driver.
>
> **Cheats and mods** can change your save for good. Back it up first.

### Known issues

- Google Play Protect stops the installation, because the app targets an older Android version. Tap **More details**, then **Install anyway**.
- PowerVR: parts of a character can appear a moment late in a new area while its shaders compile.
- Turnip drivers can stutter in new areas on recent Snapdragon phones. The phone's own driver is smoother there.
- Frame generation: characters can blur or flicker in fast moves when the real frame rate is low.
- Widescreen: the main menu background, the battle results and the area names stay 16:9.
- The title screen sometimes has a black background. Restart the game to bring the picture back.
- After you minimise the game, go back through the recent apps. The app icon opens the launcher instead.
- A long session on a hot phone can slow down.

## Benchmark

Real frame rate in 3D scenes, measured by the app in 155 play sessions on 24 phones (16 hours, Beta 18 to 30). Generated frames are not counted. "Slowest moments" is the frame rate that 5% of the frames stay at or below. Areas, settings and heat differ, so read it as a guide.

All sessions with a chart: [FF13 benchmark](https://claude.ai/artifact/4jbhLp6L3me9xBkqkFj6Mn).

**Without a cap, or with a cap of 60:**

| Phone | Chip / GPU | Average | Slowest moments | Resolution | Version |
|---|---|---|---|---|---|
| POCO F8 Pro | Snapdragon 8 Elite / Adreno 830 | **58 fps** | 49 fps | 1080p | Beta 29 |
| realme RMX3371 | Snapdragon 870 / Adreno 650 | **56 fps** | 49 fps | 720p | Beta 29 |
| Xiaomi 15 | Snapdragon 8 Elite / Adreno 830 | **53 fps** | 45 fps | 1080p | Beta 29 |
| Xiaomi 15T Pro | Dimensity 9400+ / Mali-G925 MC12 | **52 fps** | 40 fps | 720p | Beta 26 |
| POCO X8 Pro | Dimensity 8500 / Mali-G720 | **52 fps** | 37 fps | 540p | Beta 22 to 25 |
| POCO F6 | Snapdragon 8s Gen 3 / Adreno 735 | **44 fps** | 30 fps | 720p to 1080p | Beta 26 to 29 |
| Infinix X6837 | Helio G99 / Mali-G57 MC2 | **40 fps** | 28 fps | 540p | Beta 22 to 28 |
| Infinix X6876 | Dimensity 7300 / Mali-G615 MC2 | **37 fps** | 29 fps | 576p to 1080p | Beta 22 to 30 |
| OPPO CPH2631 | Snapdragon 680 / Adreno 610 | **32 fps** | 22 fps | 240p to 360p | Beta 28 |
| Infinix X6885 | Helio G99 / Mali-G57 MC2 | **32 fps** | 24 fps | 540p | Beta 22 |
| Xiaomi M2003J15SC | MediaTek MT6768 / Mali-G52 | **30 fps** | 21 fps | 480p to 540p | Beta 26 to 29 |
| Infinix X6815D | MediaTek MT6877 / Mali-G68 MC4 | **29 fps** | 25 fps | 576p | Beta 22 |
| Redmi 14C | MediaTek MT6768 / Mali-G52 MC2 | **28 fps** | 18 fps | 480p to 540p | Beta 26 |
| Xiaomi 2409FPCC4G | Dimensity 7025 / PowerVR BXM-8-256 | **27 fps** | 16 fps | 480p to 540p | Beta 26 to 30 |
| itel A666LN | Unisoc T606 / Mali-G57 | **27 fps** | 19 fps | 480p | Beta 22 to 24 |
| realme RMX3195 | Helio G85 / Mali-G52 MC2 | **24 fps** | 14 fps | 480p | Beta 29 |
| Infinix X6725 | Unisoc UMS9230 / Mali-G57 | **23 fps** | 15 fps | 480p to 720p | Beta 24 to 28 |
| realme RMX3710 | MediaTek MT6768 / Mali-G52 MC2 | **17 fps** | 11 fps | 540p | Beta 22 to 26 |

**With a lower cap, frame generation or an older build:**

| Phone | Chip / GPU | Average | Measured with | Resolution | Version |
|---|---|---|---|---|---|
| LG G7 | Snapdragon 845 / Adreno 630 | 36 fps | 40 FPS cap | 540p | Beta 29 |
| Redmi Note 12 Pro | Snapdragon 732G / Adreno 618 | 30 fps | 30 FPS cap | 540p | 1.0 |
| Infinix X6886 | MediaTek MT6789 / Mali-G57 MC2 | 28 fps | 30 FPS cap | 540p | Beta 29 |
| POCO X6 Pro | Dimensity 8300 / Mali-G615 | 27 fps | no cap, an older build | 576p | Beta 20 |
| Infinix X6827 | Helio G96 / Mali-G57 MC2 | 26 fps | 30 FPS cap | 480p to 540p | Beta 26 |
| Infinix X6882 | Helio G99 / Mali-G57 MC2 | 17 fps | frame generation 4× | 480p | Beta 18 to 29 |

Your phone is not here, or runs differently? Play for about 10 minutes and send a log (see [Reporting a problem](#reporting-a-problem)).

## Features

| Area | What it has |
|---|---|
| **Launcher** | Checks your game files, picks settings for your phone, and has four quality presets. It tells you about new versions and installs them. English and Indonesian. |
| **In-game menu** | Tap the gear. The game pauses, and most changes apply at once. |
| **Graphics** | 240p to 1080p, FSR upscaling, MSAA, optional widescreen, draw distance, and a switch for each effect (shadows, bloom, depth of field, blur, light shafts, particles, fog). |
| **Performance** | FPS cap or no cap, shaders prepared before play, thermal control, experimental frameskip, performance overlay. |
| **Frame generation** | 2×, 3×, 4× or adaptive, with `Lossless.dll` from your own copy of Lossless Scaling. |
| **GPU drivers** | Import Turnip or PanVK drivers. If one crashes the game, the app goes back to the phone's own driver. |
| **Controls** | Touch buttons that also show the keyboard key the game asks for, a layout editor, button remapping, and gamepads. |
| **Cheats** | 13 cheats, off by default: God Mode, One-Hit Kill, damage and CP multipliers, maximum Gil, seven accessories and more. |
| **Mods** | File mods, trainers and Cheat Engine tables behind one switch (see [Mods](#mods)). |
| **Saves** | Back up, restore, import and share (see [Saves](#saves)). |

## Getting started

**Requirements:** Android 9 or newer, arm64, Vulkan 1.1. 6 GB of RAM is recommended. The game takes about 8.6 GB, or 29 GB with all movies.

1. Download the APK for your phone from [Releases](../../releases/latest) and install it. Do not use APKs from anywhere else.

   | APK | For |
   |---|---|
   | `ff13-recomp-<version>-android-arm64.apk` | Most phones |
   | `ff13-recomp-<version>-armv80-android-arm64.apk` | Older CPUs (ARMv8.0), such as Snapdragon 680 and 685 |

   Not sure? Install the first one. It tells you when your phone needs the other.
2. Open the app and allow access to all files. It creates the folder `FFXIIIPC` on your phone.
3. Copy the folder `white_data` of your PC game into `FFXIIIPC`. The movies in `white_data/movie` are optional: without them, tap **SKIP** when a movie would play.
4. Wait for the green **CLEAN Verified** in the launcher, then tap **Play**.
5. The first start prepares the shaders, which takes about 2 to 7 minutes. Later starts are quick.

**Game files:** only the unmodified English (US) PC version works. The launcher checks these files:

| File | SHA-256 |
|---|---|
| `prog/win/bin/ffxiiiimg.exe` | `0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75` |
| `prog/win/bin/bink2w32.dll` | `6FCA2816B77584A5CFC96F567C0B808890CDEB85CBB390810CE26FA7CB531E66` |

A longer guide, in English and Indonesian: [FF13 Android guide](https://claude.ai/artifact/8eJDqKu2dju1Yfkt688pT4).

The launcher tells you when a new version is out and can install it. You can also install a new APK over the old one yourself. Both keep your settings. Your game files and saves stay in `FFXIIIPC`.

## Mods

Turn on **Mods** in the launcher or the in-game menu first. It is off by default.

- **File mods:** one folder per mod in `FFXIIIPC/Mods/`, with only the changed files under their path in `white_data`. Your game files stay untouched. Each mod has a switch, and the upper one wins when two change the same file. Restart the game after a change.
- **Trainers and Cheat Engine tables:** put `.exe` or `.CT` files into `FFXIIIPC/Mods/Exe/`. They are read, never run, and each cheat gets its own switch. Protected trainers and Lua scripts do not work.

## Coming from the Beta

The release is its own app, next to FF13 Beta:

1. Install the release and tap **Auto-Detect** in the launcher. It finds the folder of the Beta, so you do not have to copy the game or your saves again.
2. Set your settings again, and import your GPU driver again if you used one.
3. Then uninstall FF13 Beta. Keep the folder `FF13-Recomp-Beta`: your game and saves are in it.

## Saves

Saves are in `FFXIIIPC/Saves`, or in `Saves` next to your game files when you picked another folder. In the in-game menu, tab **Saves**:

- **Back Up** writes a `.zip` to `FFXIIIPC/Saves_Backup`. Copy it to a PC or a cloud drive to keep it safe.
- **Restore** and **Import** replace the save on the phone and restart the game.
- **Share** sends a save to another app.

## Reporting a problem

At the bottom of the launcher, tap **View / Share Log**, then **Share Log**. It puts the logs and your device info in one zip. Send it with your phone model and what you were doing to either:

- a new [GitHub issue](../../issues), or
- the Telegram channel: [t.me/indonesiarecompcomunity](https://t.me/indonesiarecompcomunity), or
- the Telegram bug-report bot: [@PotatoRecompsBot](https://t.me/PotatoRecompsBot), or
- the Discord server: [discord.gg/QUMGWeJDbr](https://discord.gg/QUMGWeJDbr)

A screenshot or a video helps with anything you can see on screen.

## Building

For developers, on Windows. You need:

- your own PC copy of the game
- Python 3.10 or newer with `capstone`
- Visual Studio 2022 Build Tools with `clang-cl`, CMake and Ninja
- Android SDK 34, NDK 28 and JDK 17

```powershell
# Sources of DXVK-Native and SDL2
git clone --depth 1 --branch native-1.9.2b https://github.com/Joshua-Ashton/dxvk-native refs/dxvk-native
git clone --depth 1 --branch release-2.30.9 https://github.com/libsdl-org/SDL refs/SDL2

# x86 -> C (generated/)
$env:FF13_EXE = "D:\path\to\white_data\prog\win\bin\ffxiiiimg.exe"
python tools/recomp/pe_analyze.py
python tools/recomp/discover.py
python tools/recomp/lift.py
python tools/recomp/lift_bink2.py
python tools/verify/difftest.py

# Android APK (build/android/). Add -ArmV80 for older CPUs.
powershell -ExecutionPolicy Bypass -File tools/build/build_android.ps1 -Beta -BetaNumber 30

# Windows build for testing (build/win/ff13_host.exe)
powershell -ExecutionPolicy Bypass -File tools/build/build_win.ps1
```

Your own APK is a Beta build: a release build needs the project's signing key. The released APKs are also optimised with a recorded profile (PGO and ThinLTO) that is not in this repository, so your build can be slower.

| Path | Contents |
|---|---|
| `android/` | Android app: launcher, in-game menu, touch controls, DXVK changes, FSR and frame generation |
| `runtime/` | Windows, Direct3D 9, sound, input and movie runtime, cheats and mods |
| `tools/` | Recompiler, checks and build scripts |
| `config/` | Game configuration |

How the pieces fit together: [ARCHITECTURE.md](ARCHITECTURE.md). Every change with its measurements: [CHANGELOG.md](CHANGELOG.md).

## Credits

- **[DXVK](https://github.com/doitsujin/dxvk)** and **[DXVK-Native](https://github.com/Joshua-Ashton/dxvk-native)**: Direct3D 9 on Vulkan.
- **[SDL2](https://github.com/libsdl-org/SDL)**: window, input and sound on Android.
- **[XRC](https://github.com/ps4star/XRC)** by ps4star: parts of the runtime, and knowledge about how the game works.
- **[libadrenotools](https://github.com/bylaws/libadrenotools)**: custom GPU drivers.
- **[lsfg-vk-android](https://github.com/FrankBarretta/lsfg-vk-android)**: frame generation.
- **[FidelityFX FSR](https://github.com/GPUOpen-Effects/FidelityFX-FSR)** by AMD: upscaling.
- **[Capstone](https://www.capstone-engine.org/)**: disassembler used by the recompiler.
- `Skyrim_Android` by Toby Tomkinson and `pcrecomp` by sp00nz: used as references.
- The testers, whose logs and videos found the bugs and filled the list of phones above.

Full third-party license details: [LICENSES/THIRD-PARTY-NOTICES.md](LICENSES/THIRD-PARTY-NOTICES.md).

## License

GNU General Public License v3.0, see [LICENSE](LICENSE). This covers the port's own code only. The game, its code and its assets belong to Square Enix and are not part of this repository.
