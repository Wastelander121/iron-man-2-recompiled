<div align="center">

# Iron Man 2 Recompiled

### Iron Man 2 for Xbox 360, running natively on PC through static recompilation, with the TRG launcher and modern PC options

<sub>The original Xbox 360 game code, statically recompiled to native PC code with the <a href="https://github.com/rexglue/rexglue-sdk">ReXGlue SDK</a>. <b>No game files included</b>: bring your own Iron Man 2 Xbox 360 disc.</sub>

</div>

## Status

- **v0.0.1 is the first release, and it is experimental.** Expect bugs, and please report them from the launcher's **Bug Report** page.
- Built on **ReXGlue SDK 0.13.1** with this project's own patch series. Details are in [the migration ledger](docs/rexglue-v0.13-migration-ledger.md).
- **Windows** uses Direct3D 12. **Linux** uses Vulkan and is packaged as an AppImage. The Linux build is compiled and packaged against glibc 2.31, but it has not been tested on a Linux desktop or a Steam Deck yet.
- **60 FPS is the recommended frame rate.** The higher rates are experimental.
- Features marked as not validated below have only been tested headlessly. Rendering, controllers and gameplay are tested by hand.

## Features

- **Native static recompilation**: the game's own PowerPC code, recompiled to native x86-64. It is not an emulator.
- **TRG launcher** that installs the game from your own disc image or extracted folder, with drag and drop.
- **Graphics options**: graphics card selection, Render resolution up to 4x, post-process anti-aliasing, multisampling and texture filtering.
- **Display options**: display mode, window size, monitor, VSync, and Letterbox or Stretch presentation.
- **Frame rate**: 60 FPS by default, 30 FPS (the original) and experimental rates up to 240 FPS, keeping the game's speed.
- **PlayStation and Xbox controllers** through SDL, with no DS4Windows or Steam Input, and keyboard remapping.
- **Offline achievements**: the game's 50 achievements (1000G) on a single local profile, with notifications and an in-game list on **F7**.
- **Portable user data**: settings, saves, achievements and logs stay next to the program.
- **Diagnostics**: one log per session, crash reports, minidumps and freeze reports on Windows.
- **Bug Report page** with a preview of exactly what is sent.
- **Self-updater** for the stable channel, SHA-256 verified.
- **Brazilian Portuguese translation**: this port's own translation of the game's text, subtitles, achievements and launcher, applied at runtime over the English game. See [Languages](#languages).
- **Subtitles and Exit Game**: a Subtitles setting on by default controls the game's own subtitle system, and the title and pause menus gain an Exit Game option that exits directly.

## What you need

- 64-bit Windows with a Direct3D 12 graphics card and the Microsoft Visual C++ 2015-2022 Redistributable (x64), which Windows usually already has, **or** 64-bit Linux with Vulkan and glibc 2.31 or newer (experimental, not yet tested on real hardware).
- A processor with **SSE4.2 and POPCNT** (x86-64-v2: Intel Nehalem, AMD Bulldozer or newer). AVX2 is not required.
- **Your own Iron Man 2 Xbox 360 disc**, as an ISO image or a folder with its extracted files, this exact version:

| | |
| --- | --- |
| Game | Iron Man 2, Xbox 360 |
| Title ID | `53450836` |
| Media ID | `2DF670B9` |
| Version | `0.0.0.1` |
| Region | Region free (`USA, Europe`; English, French, German, Spanish and Italian) |
| `default.xex` | 9,285,632 bytes, SHA-256 `EA0353A957D3C7367544131605D3EEDF04FA1A2911A94465E93F3F688A6F9A3C` |

You do not need Visual Studio, CMake, LLVM, an SDK, Python, PowerShell or any extraction tool to play.

Before copying anything, the launcher examines your selection read-only. It recognizes disc images, extracted folders, XEX files, Title Updates (XEXP) and Xbox 360 packages (CON, LIVE and PIRS), but installs only the image or folder of the supported version. An unknown version, another disc, a Title Update, DLC or a package is refused without changing the installed game. The screen then shows the Title ID, Media ID, version and SHA-256, and the launcher log receives a technical report (the `IM2 BUILD DIAGNOSTICS` section, without personal paths) that you can send manually through the Bug Report page. Title Updates and DLC are never applied.

## Installing

### Windows

1. Download the Windows ZIP from the [latest release](https://github.com/saulob/iron-man-2-recompiled/releases/latest) and extract it anywhere you can write to.
2. Run `iron_man_2.exe`. The launcher opens.
3. On the **Play** page, select your disc's ISO image or a folder with its extracted contents (**Install from ISO...**). Dragging the file or folder onto the window also works.
4. Wait for the installation. The launcher shows the progress and can cancel without losing an earlier installation. The files are copied into the `game` folder next to the program.
5. When the page shows **Ready to play**, press **PLAY**.

Windows may warn the first time you run the program, because the release is not digitally signed. If you downloaded it from this repository's releases page, choose **More info**, then **Run anyway**.

### Linux and Steam Deck

**Experimental.** The AppImage is a native Linux x86_64 build that uses ReXGlue's Vulkan backend, without Proton or Wine, with the same launcher and game features as the Windows build. It is built and checked by automated scripts and tests, but it has not been tested on a real Linux PC or a Steam Deck yet. Reports are welcome.

1. Download the AppImage from the [latest release](https://github.com/saulob/iron-man-2-recompiled/releases/latest) and mark it executable (right-click > **Properties** > **Permissions** > **Is executable**, or `chmod +x`).
2. Run it, then install your disc from the **Play** page as on Windows. The game files go in a `game` folder next to the AppImage.
3. On a Steam Deck, do this in **Desktop Mode**, then add the AppImage with **Games > Add a Non-Steam Game to My Library** and play it from **Game Mode**.

If the system cannot mount AppImages with FUSE, the AppImage unpacks itself into a temporary folder and runs from there. `user_data` and `logs` are kept next to the AppImage.

**No game files are included** in either download.

### Saves and settings

Everything is kept next to the program and survives a reinstall or an update:

| Folder | Contents |
| --- | --- |
| `user_data\settings.toml` | Launcher and game settings |
| `user_data\` | Saves and the local profile |
| `user_data\achievements\` | Achievement progress |
| `logs\` | One `iron_man_2_NNN.log` per session, crash minidumps on Windows |
| `game\` | The installed game, copied from your own disc |

On first run, data from the system folder used by earlier versions is copied into `user_data`, verified byte for byte and flushed to disk before it is used. The old folder is never changed or deleted. Caches are not copied, and saves that already exist in `user_data` are never merged or overwritten. If the copy fails or is interrupted, the old folder stays in use and the migration is tried again on the next run. `--user_data_root` selects another folder and is never migrated.

## The launcher

The pages are **Play**, **Display**, **Graphics**, **Gameplay**, **Controls**, **Achievements**, **Bug Report** and **About**.

- **Save** or **Ctrl+S** stores your choices without starting the game. **PLAY** stores them and starts it.
- **Enter** and the controller's **Start** button start the game only when Play is unlocked.
- **Tab** and **Shift+Tab** move through pages, options, links, achievements and PLAY. **Enter** or **Space** activates the focused item. Enter only starts the game when nothing is focused or PLAY is focused, and still respects the lock.
- **Esc**, **B** or **Circle** cancels the open question or key capture. Questions open on **Cancel**, and focus returns to the item that opened them.
- **F11** toggles and remembers the launcher's own fullscreen.

Launcher navigation has been tested headlessly; its appearance has not yet been validated on screen.

### Display

- **Display mode**, **Window size**, **Monitor** and **VSync**. A window that does not fit the desktop, for example with 150% display scaling, is reduced when the game opens, without changing the saved choice.
- **Presentation**: **Letterbox** (the default, keeps 16:9 with bars on 4:3, 16:10, 21:9 and 32:9 screens) or **Stretch** (fills the screen). The game renders in 16:9 only, and Stretch distorts the picture.
- **VSync On** waits for the monitor. On Linux it limits Vulkan to FIFO mode, including with settings saved by earlier versions. The console vblank stays at 60 Hz regardless of the monitor and VSync.

When monitors are connected or disconnected, or the resolution, scaling, desktop area or arrangement changes, the launcher lists the monitors again. The monitor chosen for the game stays the same even if its number changes. If it is disconnected, the choice returns to **Default** (the primary monitor), with a notice, until Save or Play stores it.

### Graphics

- **Graphics card** lists the available GPUs and remembers the chosen one by its identity, not its position in the list. If it is unavailable, the first one is used until it returns, and choices from earlier versions are converted. Identical cards are told apart by PCI location on Windows and by Vulkan device UUID on Linux; when the system does not report it, their order is used. If the hardware is moved and the other identical card takes the saved location, the swap is not noticed.
- **Renderer**: Direct3D 12 on Windows and Vulkan on Linux. There is no renderer choice.
- **Render resolution**: Original (1280×720), 2x, 3x or 4x of the game's internal picture, separate from the window. Cards that support less show fewer options. A picture larger than the window or screen is filtered down to fit it, so it shows no more detail than the window has pixels for; use a larger window or fullscreen to see more of it. A saved value above 4x from earlier versions is converted to the highest supported value. Fire, explosions, shots, thrusters, smoke and other particle effects are drawn at the render resolution too; this has not been validated visually yet.
- **Anti-aliasing**: Off, FXAA or FXAA Extreme, applied to the finished frame.
- **Multisampling**: 2× MSAA (the default) or 4× MSAA (Compatibility) for the host render targets. Try 4× only if 2× shows graphics problems. On the ROV path (Direct3D 12) or FSI path (Vulkan) the samples are fixed, and the launcher shows that instead of the choice.
- **Texture filtering**: Game, Off, 2×, 4× (the default), 8× or 16× anisotropic filtering.

Render resolution requires restarting the game. Settings for graphics options offered by earlier versions are removed from the settings file, which is backed up first, so the game uses the renderer's defaults. None of the graphics options have been validated visually or measured in FPS. Technical details are in [docs/graphics.md](docs/graphics.md).

### Gameplay

- **Language**: English (the default), Português (Brasil), French, German, Italian or Spanish, for both the launcher and the game. The launcher switches as soon as it is chosen; the game uses it from the next start. See [Languages](#languages).
- **Subtitles** (on by default): shows the game's own subtitles during dialogue and cutscenes. It is applied to the game's native `ShowSubtitles` preference after the profile loads; changing the in-game option writes the choice back to the launcher, so neither side overwrites the other. The game's own Subtitle Options menus keep working.
- **Skip intro** (off by default): skips only the startup logos (SEGA, CRIWARE, Havok and Marvel). Cutscenes, menus and gameplay videos still play.
- **Frame rate**: **30 FPS (Original)**, **60 FPS (Recommended)**, the default, and the experimental **90**, **120**, **144**, **165** and **240 FPS**. Every option draws new frames; there is no interpolation or frame generation. The game derives each update step from the measured frame time, so its speed does not depend on the frame rate; below 25 FPS it caps the step at 40 ms and slows down, as on the console. 30 and 60 present on the console's 60 Hz vblank; 90 to 240 present immediately and are paced by the launcher with a high-resolution timer. An uncapped rate is not offered: at 300 FPS and above the game speed was not proven. With VSync On, the monitor's refresh rate limits what is shown. A saved value that is not one of these options, including the removed Unlimited, is read as 60. No rate has been validated in gameplay yet; above 60, animations, physics, effects and cutscenes may behave differently.
- **Frame rate in title** (on by default) and **Render resolution in title** (off by default) show the game's measured FPS and the render resolution in the window title.
- **Frame counter** shows the FPS in a screen corner and is toggled with **F2**.
- **Achievement notifications** (on by default) shows a notice once when an achievement unlocks.

The game's title menu and its in-game pause menu also gain **Exit Game** as their last option. Selecting it asks the runtime to stop the title immediately, without a confirmation dialog, through its official shutdown lifecycle and with an intentional `InGameQuit` exit classification. Each added row binds its own selection action to a dedicated event, so hovering, cancelling or selecting an original row never exits. The headquarters pause menu gains it in its previously hidden last row. Exit Game and the subtitle page have been tested headlessly; the menu rows have not yet been validated on screen.

Skip intro, the frame rate options, the window title and the frame counter have not been validated in gameplay yet.

### Controls

- Xbox controllers work without setup. PlayStation controllers (DualShock 4 and DualSense) and others recognized by SDL work in the game and the launcher, on Windows and Linux, without DS4Windows or Steam Input.
- The game is single-player, so every connected controller and the keyboard drive player 1. Rumble goes only to the controller used last.
- The game and the launcher ignore keyboard and controller input while their window is not focused. On Windows, the launcher falls back to XInput only when the runtime's SDL is unavailable. The mouse cursor hides when a controller is used and returns when the mouse moves.
- The **Controls** page remaps the keyboard and warns when a key is already used by another action.
- F3, F4 and Backtick do not open the runtime's developer overlays. Backtick can be assigned on the **Controls** page.
- Button names in the launcher pages and the achievements overlay follow the last controller used. The game's own button icons stay Xbox 360.
- An optional `gamecontrollerdb.txt` adds SDL mappings for unrecognized controllers. It is looked up in `user_data`, then in the game folder; without it, SDL's built-in mappings apply, and nothing is downloaded. The `hid_mappings_file` option points to another file. An unrecognized controller is logged once with its name, GUID, VID/PID and the reason.

PlayStation controllers in the launcher, several controllers at once and rumble with more than one controller have only been tested with virtual devices and simulated drivers; they have not yet been validated with physical controllers or in gameplay.

### Achievements

The game uses a single local profile, already signed in, for player 1. There is no Xbox Live, online leaderboards or Marketplace. Achievements come from the game's own data (50 achievements, 1000G) and are stored in `user_data/achievements`. The **Achievements** page shows each icon, name, description, points, state and the progress (count and percentage), with names and descriptions in Brazilian Portuguese when **Language** is Português (Brasil); a secret achievement's description stays hidden until it unlocks. **F7** opens the achievement list in game (**B**, **Esc** or **F7** closes it; the game receives no input while it is open).

The migration, saves, profile and achievements have been tested headlessly; the notification, the F7 list and unlocking in gameplay have not yet been validated on screen.

### Bug Report

See [Reporting problems](#reporting-problems).

### About

- Opens the game and user folders and shows the settings file.
- Restores the launcher settings after a confirmation; saves, achievements and game files are kept.
- **Detailed logging** and **Open logs folder**.
- The port, library and runtime versions, the project and author links, and **Sponsor on GitHub**.

### Window and graphics startup

The launcher draws at up to 60 frames per second, drops to 20 after 10 seconds without input and returns to 60 on any key, click, mouse movement or controller input; minimized, it draws 4 frames per second. The window stays hidden until the first frame (or at most 4 seconds): on Windows it appears after presenting it; on Linux it is mapped just before presenting it, because Vulkan may wait for a visible window. On Windows, the saved position, size and maximized state are applied to the hidden window before that frame; with the launcher's fullscreen saved, the window still resizes when it appears.

Graphics cards are detected in the background (on Windows from program start). Meanwhile the Graphics page shows **Detecting graphics cards...** and Play waits, and the last list found is kept if a new detection fails. Connecting or disconnecting monitors also detects the cards again; a card connected without a monitor only appears after reopening the launcher.

If graphics fail to start, the message says what failed (GPU plugin, graphics card or renderer) and where the log is. When a card was chosen, it asks whether to clear only that choice (the default is **No**), and the next start uses the first compatible card on Windows or the system's default Vulkan card on Linux. Saves, achievements, installed files and other settings are kept. This behavior has been tested headlessly and has not yet been validated on screen.

## Languages

**Português (Brasil)** is this port's own Brazilian Portuguese translation; the disc has no Portuguese. With it selected:

- the launcher is in Portuguese;
- the game runs in English and its text table (menus, objectives, subtitles and other on-screen text: 1,415 distinct texts) is replaced by the translation when the game starts. The voices stay in the original English; there is no dubbing;
- the names and descriptions of the 50 achievements are translated in the launcher, the notifications and the **F7** list. Their IDs, points, icons and progress do not change.

The translation is applied in memory and in a cache file under `user_data`: the installed game, `default.xex`, saves and profiles are never modified, and choosing another language undoes it on the next start. Text drawn inside textures or videos is not translated, and some longer texts may not fit their original space; this has not been validated on screen yet. If the installed text table differs from the supported version, the affected texts stay in English.

The other languages are the game's own (English, French, German, Italian and Spanish), with the launcher in English. Choices saved by earlier versions, which had separate launcher and game language settings, are converted to the single **Language** setting.

## Saves

When a save overwrites another, the previous save is kept aside and is only discarded once the new one is closed without any failed write and reaches the disk. If a write fails or is incomplete (a full disk, for example), if the new content cannot be flushed to disk, or if the game exits before closing the save, the previous save comes back. This protection does not cover a slot's first save, changes made without replacing the whole save, data the game never asked to write, or hardware failures and power loss.

## Updates

The updater points to `saulob/iron-man-2-recompiled` and uses the stable channel only. Release packages are named `IronMan2Recompiled-v<version>-windows-x64.zip` and `IronMan2Recompiled-v<version>-x86_64.AppImage`, each with a `<package name>.sha256` holding the SHA-256 of that exact package. When no newer release exists, the launcher reports that there is no update and Play stays available.

- When a new version exists, the banner shows the installed and available versions, the release notes, the size and a link to the release page. Nothing is downloaded or installed without confirmation.
- The download shows its progress in bytes, can be cancelled and retries temporary network failures a few times automatically, honoring `Retry-After`; after that, the banner offers to try again.
- The package is checked against its SHA-256 before extraction and again before installation. Packages with unsafe paths, links, duplicate files or abnormal sizes are refused.
- **Windows**: the separate installer waits for the launcher to close, checks the free disk space and whether files are in use, keeps a copy of the replaced files and rolls the swap back if anything fails. Saves, profiles, achievements, `user_data`, `settings.toml`, logs and the game files are never changed. If an update is interrupted (by a power loss, for example), the launcher detects it on startup and offers to restore the previous version before playing.
- **Windows runtime libraries**: a package is installed only when it has every runtime library of the build, each one is the file its runtime stamp records, and the program was built against them. The update also removes the libraries of the older single-library runtime (`rexruntime.dll`, `rexgpu-xenos.dll`), and a rollback restores them. A build on that older runtime cannot install the new package by itself; [docs/release.md](docs/release.md) explains the manual step.
- **Linux**: the running AppImage is replaced only after it has been verified.

Installing an update from the launcher has not yet been validated against a real published release.

## Logs, crash reports and freezes

- Each session writes a log in `logs`. On startup the game keeps the 10 most recent normal sessions and the 10 most recent failed sessions and removes older ones. A relaunch from the launcher continues the same log.
- A fatal error appends a report to the log and, on Windows, writes a `.dmp` minidump next to it. Startup failures are recorded in the log. On Windows, if the window or the game stops responding, the log receives a report with the thread stacks. On Linux, if the game draws no frame for 10 seconds while its window is focused and not minimized, the log receives a report with the name and state of each thread, without stacks; Linux writes no minidump. The Linux report has not yet been seen in a real Linux run.
- With **Detailed logging** off, the log keeps startup, warnings and errors, and is still kept. The `iron_man_2_discard_normal_logs` option (default `false`) deletes, with Detailed logging off, the log of a session that ended normally. Logs with a crash, freeze or minidump are never deleted by this option.
- The diagnostic report lists the CPU features (`Runtime CPU features`).

## Reporting problems

The launcher's **Bug Report** page sends reports only when you ask: a description, the choice of log, a preview identical to what is sent, the privacy filter, a shortened-log indicator, progress, cancellation and a **Report ID**. The game details (Title ID, Media ID, build, the XEX SHA-256 when identified, the port, launcher and runtime versions, the operating system and the renderer) go with the report, including the technical report for an unknown build.

- **Attach crash report** is off by default and sends only the dump of the chosen log's session, after you read the privacy notice.
- **My reports** keeps the local history and shows the status, messages from the developer, **What was sent**, and the question **Did this fix the issue?** when the developer asks for a new test.

Reports are sent to the project's service at `wss://iron-man-2-bug-reports.saulobenigno.workers.dev/reports`. If it cannot be reached, the launcher says so and Play is unaffected. The service, the dashboard and the service checks are described in [docs/bug-reports.md](docs/bug-reports.md).

## Building it yourself

Building is for maintainers and is independent of the player's installation in the launcher. On Windows, with Visual Studio 2022 (C++ x64 and Clang):

```powershell
.\tools\build.ps1
```

The recompiled C++ is generated from `default.xex` of your own disc. Set the path to your ISO once in `tools\local\dev-media.txt` or in the `IM2_DEV_ISO` variable. The full build flow, the ReXGlue SDK stack, the headless test groups and release packaging are described in:

- [docs/building.md](docs/building.md): build steps, codegen input, ReXGlue patch stacks and CPU requirements
- [docs/testing.md](docs/testing.md): `tools\test.ps1` and every headless test group
- [docs/release.md](docs/release.md): release packages for Windows and Linux
- [docs/graphics.md](docs/graphics.md): renderer, resolutions, diagnostics and shader storage
- [docs/bug-reports.md](docs/bug-reports.md): the Bug Report service, Worker and dashboard
- [docs/rexglue-v0.13-migration-ledger.md](docs/rexglue-v0.13-migration-ledger.md): the ReXGlue SDK v0.13.1 migration
- [docs/bring-up.md](docs/bring-up.md): media evidence and the ported components

## Sponsoring

Iron Man 2 Recompiled is maintained and developed in my free time. If you enjoy the project or find it useful, consider supporting its continued development.

<p align="center">
<a href="https://github.com/sponsors/saulob" target="_blank"><img src="https://img.shields.io/badge/GitHub%20Sponsors-Sponsor-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white" alt="GitHub Sponsors"></a>
</p>

## Credits

- Iron Man 2 by Sega (2010). This is an unofficial fan-made PC port. It is not affiliated with or endorsed by Sega, Marvel or any other rights holder, and it contains none of their files.
- [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) for the recompiler and runtime
- [TRG Launcher](https://github.com/TekRantGaming/trg-launcher) by TekRantGaming, the launcher interface
- The launcher icon credits are in [assets/launcher/icons/SOURCES.md](assets/launcher/icons/SOURCES.md)
- The media evidence and the components ported from other projects are listed in the [bring-up report](docs/bring-up.md)

## AI disclosure

AI tools were used to assist with code analysis, development, debugging and documentation. Changes were directed, tested and reviewed by the maintainer.

## License

Original code in this project is licensed under the GNU General Public License v2.0. See [LICENSE](LICENSE).

The licenses of the SDK and the reused components are in [packaging/licenses](packaging/licenses).

No game files are included. Iron Man 2 and its assets are not covered by this project's license.
