<img width="1905" height="825" alt="file_000000006bd48207b650d01676a91f4e" src="https://github.com/user-attachments/assets/3e0070f5-d76f-4ccd-b62e-3cb41cf7a1d9" />

*`Luckystar is a placeholder name for the Private Repository that i build the game.`*

  A native arm64 Android port of <b>Ultimate Spider-Man (PC, 2005)</b>, built by statically recompiling the original game code.<br>
  <sub>Bring your own game files. Nothing of the game is included in this repository.</sub>
</p>

<img width="960" height="544" alt="banner" src="https://github.com/user-attachments/assets/dc983359-e067-4a3c-bbe0-2e6b6259427d" />

<p align="center">
  <img alt="License: GPL v3" src="https://img.shields.io/badge/license-GPLv3-blue.svg">
  <img alt="Android 8.0+" src="https://img.shields.io/badge/Android-8.0%2B-3DDC84.svg">
  <img alt="arm64" src="https://img.shields.io/badge/ABI-arm64--v8a-informational.svg">
</p>

---

## What is this?

The game's own code (`USM.exe`) is translated instruction by instruction into portable C, then compiled for Android together with a runtime that emulates what the game expects from Windows: Direct3D 9 (translated to OpenGL ES 3.0), DirectInput, DirectSound (AAudio) and the Win32 APIs. There is no emulator and no x86 translation at run time.

This port shares its recompiler and game-side code with the [Nintendo Switch port](https://github.com/the-deshpande/usm_switch); the Android layer replaces the Switch-specific parts (libnx, Horizon memory, EGL/GL 4.3, audout, Joy-Con input).

See [Virus Scan](https://www.virustotal.com/gui/file/cd9d78baa050de781625dfcd2cb68c9daec2d5f7ca66c095fde255d89ce2cd88?nocache=1)

## Source Codes

See [Source Codes](https://github.com/suzuya-akari/Ultimate-Spider-Man/blob/main/usmdroid.7z)

## Features

- **Native arm64 build**, OpenGL ES 3.0 renderer, low-latency AAudio output
- **Selectable internal resolution** from 480p to 1080p, with aspect ratio options (16:9, 18:9, 19.5:9, 21:9, 4:3, match screen)
- **Frame rate modes**: 20, 30 (original), 40, 60 interpolated, **60 native** (see below)
- **On-screen touch controls** in three styles (Default, Xbox pad, DualShock 4 pad) with a layout editor (position, size, opacity)
- **Gamepad support** (Xbox layout); the touch overlay hides when a pad is used
- **In-game overlay menu** for view distance, fog, particle detail, FXAA, sharpening, traffic and pedestrian density, camera invert, FPS counter and more
- Bink video cutscenes and positional 3D audio

## Requirements

| | Minimum | Recommended |
|---|---|---|
| **Android** | 8.0 (API 26) | 11 or newer |
| **CPU** | MediaTek Helio G series or Snapdragon 6xx | Snapdragon 7xx / 8xx or better |
| **RAM** | 4 GB | 6 GB or more |
| **GPU** | OpenGL ES 3.0 | Adreno 6xx or better |
| **Architecture** | arm64-v8a | arm64-v8a |
| **Storage** | A few GB free for the game files | |

You also need **your own legal copy** of *Ultimate Spider-Man* (PC, 2005): `USM.exe` (SHA-256 `5d554ef69e8066eed9e327a4fe331992124aee6de16af54bd7ac5c5dcb0488b8`) and the `Data/` folder.

<img width="1406" height="1406" alt="7a2a59e1-d3ae-4785-8014-ce82a50c719a" src="https://github.com/user-attachments/assets/0ae8d3c4-e040-4b1f-b331-aeca40bb917e" />
*Make sure it has a No-CD Patch*

> [!NOTE]
> The game logic runs on a single thread, so **CPU speed matters more than GPU speed**. Lowering the resolution helps less than you might expect on mid-range chips; lowering view distance and traffic/pedestrian density helps more.

## Performance

Reported working: Snapdragon 720G at 1080p with the 60 FPS mode. Results vary a lot between chips and scenes (the city is far heavier than menus).

| Frame rate mode | What it does | Cost |
|---|---|---|
| 20 / 30 | Game runs at that rate (30 is the original) | Lowest |
| 40 | 30 real frames plus generated frames | Low |
| **60 (interpolated)** | 30 real frames plus 30 blended frames. Looks smoother, adds about one frame of input lag | Same as 30 plus a cheap shader pass |
| **60 (native)** | Game logic and rendering at 60 Hz, no blending, no added lag | About double the CPU and render work per second |

> [!WARNING]
> **60 (native) is experimental.** It switches the game's fixed 1/30 s logic step to 1/60 s. It needs a fast CPU to reach 60 and may expose timing issues in physics, animation or scripted sequences, because the original game was tuned for 30 Hz. If something looks wrong, switch back to 30 or to the interpolated mode.

## Installation

1. Build the APK (see [Building](#building)) or take one from your own CI run, and install it.
2. Open the app and tap **Import game files**, then pick the folder containing `USM.exe` and `Data/`. Only those two are copied.
   Alternatively copy them yourself to `/sdcard/Android/media/com.usm.android/game/` so that `game/USM.exe` and `game/Data/...` exist (open the app once first so the folder is created).
3. Choose your options in the launcher and tap **Play**.

## Controls

On a gamepad (Xbox layout):

| Button | Action |
|---|---|
| Left stick / Right stick | Move / Camera |
| A | Jump |
| B | Action |
| X / Y | Punch / Kick |
| LB, LT | Web zip |
| RB, RT | Web swing |
| L3 | Map |
| R3 | Recenter camera |
| Start / Back | Pause |
| Select | Open the overlay menu |

Touch controls offer the same actions on screen. Pick the style in the launcher under **Controls**; each style keeps its own layout, which the layout editor edits.

## Building

In short:

```bash
# 1. recompile your USM.exe to C (writes ~230 MB into src/recomp/gen, git-ignored)
USM_EXE=/path/to/USM.exe python3 tools/recomp/recomp.py src/recomp/gen all

# 2. build the APK
cd android
gradle wrapper --gradle-version 8.9      # once; or open android/ in Android Studio
./gradlew assembleRelease                # -> app/build/outputs/apk/release/app-release.apk
adb install -r app/build/outputs/apk/release/app-release.apk
```

Needs Python 3 with `capstone` (`pip install capstone`), JDK 17, Android SDK 35, NDK r27 or newer and CMake 3.22. A GitHub Actions workflow (`.github/workflows/android.yml`) can build the APK for you in a private repository and caches the recompiled C, so only the first build is slow.

To debug: `adb logcat -s USM`.

## Known limitations

- Ultrawide aspect ratios are experimental; the game was made for 16:9.
- The game accepts at most 1920x1080 internally, so very wide plus very high settings are reduced.
- Not implemented: shader binary cache, rumble, mouse pointer lock, the Switch clock/overclock menu (the entries remain but do nothing).
- Gameplay speed and feel at 60 native depend on how well the game's timing code copes with a 60 Hz step.

## Bugs?

See [Troubleshooter](https://github.com/suzuya-akari/Ultimate-Spider-Man/blob/main/Troubleshooting.md)

## License

The source code of this project is licensed under the **GNU General Public License v3.0**. See [LICENSE](LICENSE) for the full text.

```
Copyright (C) 2026 Akari Suzuya

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
```

Third-party components keep their own licenses. In particular, the bundled FFmpeg sources in `vendor/ffmpeg` are under the LGPL v2.1 (see `vendor/ffmpeg/COPYING.LGPLv2.1`).

## Disclaimer

This is an unofficial fan project, not affiliated with or endorsed by Activision, Marvel, Treyarch or any other rights holder. *Ultimate Spider-Man*, its characters, artwork and trademarks belong to their respective owners. This repository contains **no game code or assets**: the game's code is generated on your machine from your own copy of `USM.exe`, and you must supply the game data yourself. The artwork in `docs/images` is used for illustration only.

## Credits

- Based on the statically recompiled Nintendo Switch port of Ultimate Spider-Man (see [Switch Port](https://github.com/the-deshpande/usm_switch)).
- Original game by Treyarch.
