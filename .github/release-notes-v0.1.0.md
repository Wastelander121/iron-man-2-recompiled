## First Official Release

The first release of an unofficial native PC port of *Iron Man 2* for Xbox 360. The game's own Xbox 360 code is statically recompiled to native PC code with the ReXGlue SDK, so this is a native program and not an emulator. It runs on Windows x64, and experimentally on Linux and Steam Deck as an x86_64 AppImage.

**No game files are included.** You need your own Iron Man 2 Xbox 360 disc, in the exact version listed below.

## Highlights

- **Exclusive Brazilian Portuguese translation**: menus, objectives, subtitles, on-screen text, achievements and launcher, in a language the original game does not offer.
- **Native Xbox 360 recompilation**: the game's own code, not an emulator.
- **Windows x64** with **Direct3D 12**, and a **Linux x86_64 AppImage** with **Vulkan** for Linux and Steam Deck (**experimental**).
- **Resolution scaling** up to 4x the original 1280×720.
- **Up to 240 FPS**: 60 FPS is the recommended default, and the rates above it are experimental.
- **Offline achievements**: the game's 50 achievements.
- **Quality of life**: Subtitles, Skip intro, Exit Game in the game's menus and a frame counter.
- **TRG Launcher** that installs the game from your own disc.
- **Automatic updates** and a **Bug Report** page in the launcher.

## Exclusive Brazilian Portuguese Translation

Iron Man 2 never included Brazilian Portuguese on Xbox 360. This option does not exist in the original game: the translation was made for this port.

- **1,415 distinct game texts**: menus, objectives, subtitles and other on-screen text.
- The **launcher** and the names and descriptions of all **50 achievements**.
- Available on **Windows** and on the experimental **Linux** AppImage.
- Select **Português (Brasil)** directly in the launcher. No external patch is needed, and your original game files are never modified.

The voices stay in the original English; there is no dubbing. Text drawn inside textures or videos stays in English.

## Downloads

| Platform | File |
| --- | --- |
| Windows x64 | [IronMan2Recompiled-v0.1.0-windows-x64.zip](https://github.com/saulob/iron-man-2-recompiled/releases/download/v0.1.0/IronMan2Recompiled-v0.1.0-windows-x64.zip) ([SHA-256](https://github.com/saulob/iron-man-2-recompiled/releases/download/v0.1.0/IronMan2Recompiled-v0.1.0-windows-x64.zip.sha256)) |
| Linux x86_64 (experimental) | [IronMan2Recompiled-v0.1.0-x86_64.AppImage](https://github.com/saulob/iron-man-2-recompiled/releases/download/v0.1.0/IronMan2Recompiled-v0.1.0-x86_64.AppImage) ([SHA-256](https://github.com/saulob/iron-man-2-recompiled/releases/download/v0.1.0/IronMan2Recompiled-v0.1.0-x86_64.AppImage.sha256)) |

## Features

- **Native PC recompilation** of the game's own code.
- **Windows x64** with Direct3D 12, and a **Linux x86_64 AppImage** (experimental) with Vulkan, without Proton or Wine.
- **TRG launcher** with Play, Display, Graphics, Gameplay, Controls, Achievements, Bug Report and About pages.
- **Game installation** from your own disc image or extracted folder, with drag and drop, version checks and progress that can be cancelled.
- **Automatic updates** from this project's releases, verified by SHA-256, with nothing installed until you confirm.
- **Bug Report** page with a preview of exactly what is sent, and **My reports** with status and developer replies.
- **Crash reporting**: a fatal error adds a report to the session log, with a minidump on Windows.
- **Portable user data**: settings, saves, achievements and logs stay next to the program.

## Graphics and Performance

- **Render resolution**: Original (1280×720), 2x, 3x or 4x, separate from the window size.
- **Frame rate**: 30 FPS (the original), 60 FPS (recommended, the default), and the experimental 90, 120, 144, 165 and 240 FPS. Every option draws new frames, with no interpolation or frame generation, and the game keeps its speed.
- **Graphics card selection**, remembered by the card's identity.
- **Display mode** (windowed or borderless fullscreen), **window size**, **monitor** and **VSync**.
- **Presentation**: Letterbox (keeps 16:9) or Stretch.
- **Anti-aliasing** (FXAA), **multisampling** (2x or 4x) and **anisotropic texture filtering** up to 16x.

## Controls and Quality of Life

- **Controllers**: Xbox and PlayStation controllers through SDL, without DS4Windows or Steam Input.
- **Keyboard** play with key remapping.
- **Subtitles** (on by default), kept in sync with the game's own subtitle option.
- **Skip intro**: skips only the startup logos.
- **Exit Game** as the last option of the title and pause menus.
- **F2** frame counter, **F7** achievement list, **F11** fullscreen.
- Frame rate and render resolution in the window title.

## Achievements

- **Offline achievements**: the game's 50 achievements (1000G) with their original icons, notifications, progress and an in-game list on **F7**. Progress is saved on your PC; there is no Xbox Live connection.

## Language Support

Choose the language in the launcher: **English**, **Português (Brasil)**, **French**, **German**, **Italian** or **Spanish**.

Português (Brasil) is this port's exclusive translation, described above, applied when the game starts. The other languages are the game's own.

## Supported Game Versions

Only this version is supported:

| | |
| --- | --- |
| Game | Iron Man 2, Xbox 360 |
| Title ID | `53450836` |
| Media ID | `2DF670B9` |
| Version | `0.0.0.1` |
| Region | Region free (`USA, Europe`; English, French, German, Spanish and Italian) |
| `default.xex` | 9,285,632 bytes, SHA-256 `EA0353A957D3C7367544131605D3EEDF04FA1A2911A94465E93F3F688A6F9A3C` |

The launcher checks your files and explains if they are a different version. Title Updates and DLC are not applied.

## Installation

### Windows

1. Extract the ZIP anywhere you can write to and run **iron_man_2.exe**.
2. On the launcher's **Play** page choose **Install from ISO...** and pick your own Iron Man 2 `.iso` or a folder with its extracted files. Dropping either on the window also works.
3. When the page shows **Ready to play**, press **PLAY**.

The programs are not code-signed, so Windows may show a warning. Download releases only from this repository and compare each file with its SHA-256 below.

### Linux and Steam Deck (Experimental)

1. Put the AppImage in a folder you can write to and make it executable (right-click > **Properties** > **Permissions** > **Is executable**, or `chmod +x`).
2. Run it and install your own disc image from the **Play** page. The game files go in a `game` folder next to the AppImage.
3. On a Steam Deck, do this in **Desktop Mode**, then add the AppImage with **Games > Add a Non-Steam Game to My Library** and play it from **Game Mode**.

FUSE is not required: without it the AppImage extracts itself for that run.

### Requirements

- **Windows:** 64-bit Windows, a Direct3D 12 graphics card and the [Microsoft Visual C++ 2015-2022 Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe).
- **Linux:** x86_64 with glibc 2.31 or newer, a Vulkan driver, an X11 or Wayland desktop with a file chooser (the XDG portal, zenity or kdialog), and curl for the in-program update.
- **Processor:** x86-64-v2 (SSE4.2 and POPCNT). AVX2 is not required.

## Known Limitations

- The Windows executable is unsigned and has an unresolved antivirus detection.
- **Linux and Steam Deck are experimental**: the AppImage is built and checked headlessly, but gameplay has not been tested on a real Linux PC or a Steam Deck. Linux writes no minidump, and its freeze report has no thread stacks.
- Frame rates above 60 FPS are experimental; animations, physics, effects and cutscenes may behave differently.
- The picture is 16:9.
- There is no Xbox Live, online leaderboards, Marketplace, DLC or Title Update support.
- The game's own button icons stay Xbox 360.
- With Português (Brasil), text drawn inside textures or videos stays in English, and some longer texts may not fit their original space.
- Installing an update from the launcher has not yet been exercised against a published release.
- This version has no cheats.
- The programs are not code-signed.

## Reporting Problems

Use the launcher's **Bug Report** page, or open an [issue](https://github.com/saulob/iron-man-2-recompiled/issues) with the newest `iron_man_2_*.log` file from the `logs` folder next to the program (next to the AppImage on Linux) and a line about what you were doing. For Linux, please also say your distribution and graphics card, and whether you start the AppImage from Steam.

## SHA-256 Checksums

| File | SHA-256 |
| --- | --- |
| `IronMan2Recompiled-v0.1.0-windows-x64.zip` | `a0a8add8a113901f746f7700876687d3ddc4aebb09e5da59bfdead979ff9f50e` |
| `IronMan2Recompiled-v0.1.0-x86_64.AppImage` | `0624b55244867f84ecf9e30b9f41cb584e5f1c81b696b7f42ff603d7d75e4914` |
| `iron_man_2.exe` (inside the ZIP) | `abd5e4e33ee8fb23999b0c4755ba4997f1996815f797e7cffb62c4dd3eb96ebd` |
| `trg-updater.exe` (inside the ZIP) | `76ab7a302682782a6500da8ec4f952d063c07c5642dd65d625641a65e3c6f9a2` |

To support the project: [GitHub Sponsors](https://github.com/sponsors/saulob).

This is an unofficial fan-made PC port. It is not affiliated with or endorsed by Sega, Marvel or any other rights holder.
