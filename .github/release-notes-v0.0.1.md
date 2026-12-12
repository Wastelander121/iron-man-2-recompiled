# Iron Man 2 Recompiled v0.0.1

Iron Man 2 for Xbox 360 as a native PC recompilation, with higher render resolutions, selectable frame rates, modern display options, a full launcher, offline achievements and a Brazilian Portuguese translation. It runs natively on Windows, and experimentally on Linux and Steam Deck as an AppImage. This is the first release.

## Highlights
- **Native Windows PC recompilation** (Direct3D 12): the game's own code, not an emulator.
- **Native Linux / Steam Deck AppImage (Experimental)**: Vulkan, no Proton or Wine.
- **Render Resolution up to 4x** of the original 1280×720.
- **30 / 60 / 90 / 120 / 144 / 165 / 240 FPS**, with 60 FPS recommended and the higher rates experimental.
- **Offline achievements** with the original icons and Gamerscore (**F7**), with no Xbox Live connection.
- **Language selector**: English, Português (Brasil), French, German, Italian and Spanish.
- **Subtitles**, **Skip intro**, **Exit Game** in the title and pause menus, and a full launcher.

## Graphics & Display
- **Render Resolution**: Original (1280×720), 2x, 3x or 4x, separate from the window size.
- **Presentation**: Letterbox (keeps 16:9) or Stretch.
- **Graphics card selection**, remembered by the card's identity.
- **Display mode**, **window size**, **monitor** and **VSync**.
- Anti-aliasing (FXAA), Multisampling and Texture filtering options.
- **Window title options**: frame rate and render resolution.

## Performance
- **Frame rate**: 30 (Original), 60 (Recommended, the default), 90, 120, 144, 165 or 240. The game derives each update step from the measured frame time, so its speed does not depend on the frame rate. Above 60, animations, physics, effects and cutscenes may behave differently.
- Every option draws new frames; there is no interpolation or frame generation.

## Quality of Life
- **Subtitles** (on by default), kept in sync with the game's own subtitle option.
- **Skip intro**: skips only the startup logos.
- **Exit Game** as the last option of the title and pause menus.
- **Launcher** with an installer for your own disc image or extracted files, and display, graphics, gameplay and control options.
- **FPS counter** (**F2**), keyboard remapping, and PlayStation and Xbox controllers through SDL, without DS4Windows or Steam Input.
- Portable `user_data` folder for saves, settings and achievements, next to the program.
- **Bug Report** page with a preview of exactly what is sent, and a stable-channel updater verified by SHA-256.

## Language
Select the language from the launcher: English, Português (Brasil), French, German, Italian or Spanish. Português (Brasil) is this port's own translation of the game's text, subtitles, achievements and launcher, applied in memory when the game starts; the voices stay in English and your game files are never modified. The other languages are the game's own.

## Offline Achievements
Press **F7** while playing to open the achievements overlay, with the original icons, descriptions, Gamerscore, unlock status and progress. Progress is saved locally on your PC. There is no Xbox Live connection or synchronization.

## Linux / Steam Deck (Experimental)
Linux and Steam Deck support is **Experimental**. It is a native x86_64 build using Vulkan, shipped as an AppImage, and does not use Proton or Wine. It has the same launcher and game features as Windows. If the system cannot mount the AppImage with FUSE, it unpacks itself and runs from there. The AppImage is built and checked by automated scripts and tests, but it has not been tested on a real Linux PC or a Steam Deck yet. Reports are welcome.

## Known Issues
- Frame rates above 60 FPS are experimental.
- With Português (Brasil), text drawn inside textures or videos stays in English, and some longer texts may not fit their original space.
- The game's own button icons stay Xbox 360.
- Linux and Steam Deck have not been tested on real hardware yet.

## Installation
You need your own supported Iron Man 2 game files. **No copyrighted game data is included.** The launcher installs the game from your disc image or extracted files and checks that it is this exact version:

| | |
| --- | --- |
| Game | Iron Man 2, Xbox 360 |
| Title ID | `53450836` |
| Media ID | `2DF670B9` |
| Version | `0.0.0.1` |
| Region | Region free (`USA, Europe`) |
| `default.xex` | 9,285,632 bytes, SHA-256 `EA0353A957D3C7367544131605D3EEDF04FA1A2911A94465E93F3F688A6F9A3C` |

Title Updates and DLC are not applied.

Requirements:
- **Windows**: 64-bit Windows, a Direct3D 12 graphics card and the Microsoft Visual C++ 2015-2022 Redistributable (x64), which Windows usually already has.
- **Linux**: 64-bit x86 Linux with glibc 2.31 or newer (such as Ubuntu 20.04 or later), a Vulkan driver, an X11 or Wayland desktop with a file chooser (the XDG portal, zenity or kdialog), and curl for the in-program update.
- **Processor**: x86-64-v2 (SSE4.2 and POPCNT). AVX2 is not required.

## Downloads
**Windows**: **IronMan2Recompiled-v0.0.1-windows-x64.zip**
1. Unzip it anywhere you can write to.
2. Run **iron_man_2.exe**.
3. On the launcher's **Play** page click **Install from ISO...** and pick your own Iron Man 2 `.iso` or a folder with its extracted files. Dropping either on the window also works.
4. When the page shows **Ready to play**, press **PLAY**.

**Linux and Steam Deck (Experimental)**: **IronMan2Recompiled-v0.0.1-x86_64.AppImage**
1. Put it in a folder you can write to and mark it executable (right-click > **Properties** > **Permissions** > **Is executable**, or `chmod +x`).
2. Run it and install your own disc image from the **Play** page, as on Windows. The game files go in a `game` folder next to the AppImage.
3. On a Steam Deck, do this in **Desktop Mode**, then add the AppImage with **Games > Add a Non-Steam Game to My Library** and play it from **Game Mode**.

## Reporting Problems
Use the launcher's **Bug Report** page, or open an [issue](https://github.com/saulob/iron-man-2-recompiled/issues) and attach the newest `iron_man_2_*.log` file from the `logs` folder next to the program (next to the AppImage on Linux), with a line about what you were doing. For Linux reports, please also say your distribution and graphics card, and whether you start the AppImage from Steam.

## Checksums
SHA-256 files are published with the release for both downloads: `IronMan2Recompiled-v0.0.1-windows-x64.zip.sha256` and `IronMan2Recompiled-v0.0.1-x86_64.AppImage.sha256`.

| File | SHA-256 |
| --- | --- |
| `IronMan2Recompiled-v0.0.1-windows-x64.zip` | `db2043e0460d41137347a14bc9ee9075f7b18d18f3f98d32fbfaa6515f713447` |
| `IronMan2Recompiled-v0.0.1-x86_64.AppImage` | `fe65e35b99e9a9bd686558eb993f06dbe6dc3bec6ad89efbf53dd54009f08f3c` |
