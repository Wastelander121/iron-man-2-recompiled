# Headless tests

`tools\test.ps1` builds and runs focused headless test groups. No test opens a window, starts the game or uses a real device unless stated.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\test.ps1 -Group CrashDiagnostics
```

The groups `Installer`, `InstallBuildDiagnostics`, `Icons`, `OfflineSave`, `RuntimeMemory`, `GpuStability`, `AudioXma`, `CrashDiagnostics`, `CpuRuntime`, `GpuPerformance`, `DisplayTiming`, `InputController`, `LauncherParity`, `Localization`, `LauncherRobustness`, `SavesProfilesAchievements`, `UpdaterHardening`, `BugReportFeedback`, `LinuxVulkanParity`, `BuildTestReleaseHardening` and `AdvancedGraphics` use `out\build\win-amd64-tests` by default, separate from the game build; `-BuildDir` overrides it. The script loads Visual Studio with Clang, configures the folder when needed and builds the group's tests incrementally before running them. Groups that use the runtime also check the installed runtime and copy its DLLs next to the tests.

On Linux, `bash tools/test.sh` builds and runs the same compiled groups without PowerShell:

```bash
bash tools/test.sh --list
bash tools/test.sh CrashDiagnostics LinuxVulkanParity
```

It reads the groups, targets and CTest labels from `tools/test.ps1`. The tests build in `out/build/linux-amd64-tests` with clang-20, run one at a time with time limits, and use the runtime in `tools/rexglue/linux-amd64` once it is current. `IM2_BUILD_JOBS` limits the compile jobs (default 4). The checks of `tools/test.ps1` that only read files still run on Windows, or under `pwsh` on Linux. Exit codes: 0 all passed, 1 a failure or a group that was not run.

Environment of a Linux run:

- `IM2_LINUX_PREPARED_DIR` names the Linux-patched SDK source tree for the checks that read one; without it they report `NOT RUN`.
- The Direct3D 12 source checks read a Windows-patched SDK source tree. When `out/` holds only the Linux one, set `IM2_WINDOWS_SDK_SOURCE` to a copy of the Windows tree (the test tree is reconfigured when it changes).
- Run as a normal user. Root reads files without permission, so the save tests that hold a file with `chmod` cannot simulate it. Where only root is available, `setpriv --bounding-set -dac_override,-dac_read_search bash tools/test.sh` makes root obey the permission bits.
- `BugReportFeedback` needs Node.js with `node:sqlite` (Node 22.5 or newer) on `PATH`; without it the group is reported `NOT RUN` and the exit code is 1. Ubuntu 20.04 has none: download the official Linux x64 tarball from nodejs.org (it needs glibc 2.28), check it against the release's `SHASUMS256.txt` and its signature, extract it into a folder of your own and put that folder's `bin` first on `PATH` for the run. Nothing is installed system-wide.
- `UpdaterHardening` runs its Retry-After checks with any curl. The transport reads the header with `%header{}` on curl 7.84 or newer and from a header dump (`-D /dev/stderr`) on older curl, such as the 7.68 of Ubuntu 20.04, and a fake-curl fixture covers both.
- The PowerPC instruction tests need the SDK's assembler and its `rexglue` code generator, which start only on glibc 2.34 and 2.38 or newer; CMake reports `NOT RUN` on Ubuntu 20.04. They run on Windows. The assembler is a development tool and does not raise the game's glibc requirement.

## Groups

### Media

`-Group Media -Iso <file>` verifies the media identity read-only.

### InstallBuildDiagnostics

Runs only in temporary folders, with synthetic media. Covers:

- recognition of XDVDFS images, extracted folders, XEX, XEXP, STFS packages (CON, LIVE and PIRS, including Title Updates and DLC), and unknown and truncated files;
- reading XEX, PE, imports and ordinals, and classifying the version;
- the locators of the functions used by the frame rate, Skip Intro and ultrawide hooks;
- blocking unknown versions before copying;
- read, write, flush, rename and verification failures with the previous game left intact;
- case collisions, the lock shared with the updater, and the report's limits and privacy.

With `game/xex/default.xex` present, it also checks read-only that every locator finds the supported version.

### Runtime

`-Group Runtime` checks the SDK patch order and the installed runtime.

### ReXGlueSdkMigration

`-Group ReXGlueSdkMigration` checks, by reading files only, the ReXGlue v0.13.1 stack: the active selector, the baseline, the modular runtime layout, the order of the Windows and Linux series, the decision recorded for each v0.10 patch (matched to the carried patch by name), every patch added afterwards, and the spatial upscaler patches. It does not validate the host port or any build. The same group also runs the settings infrastructure checks (registration, duplicates, aliases, defaults, persistence), the achievement toast decision path and the save persistence tests on the real v0.13.1 runtime. The decisions are in [rexglue-v0.13-migration-ledger.md](rexglue-v0.13-migration-ledger.md).

### CpuRuntime

Tests the guest clock, the timer queue, waits, guest interrupt locks, MMIO, WAIT_REG_MEM, fences and vblank on the installed runtime, recompiles PowerPC fixtures with the installed `rexglue`, and checks the patch series and the generated sources.

### GpuPerformance

Without a window or graphics device, tests the GPU helpers of the installed plugin:

- bulk register writes, unchanged constants, valid pages of shared memory, dirty EDRAM tiles and stencil bits;
- draw and sampler memos, deferred resolve writeback;
- the bounded D3D12 submission queue with fences and device loss.

It also checks the default values and sources of the GPU options, the patch series and ThinLTO/PGO, that the command processor has no guest-word wake, and prints informational microbenchmarks.

`iron_man_2_gpu_presentation_tests` checks the presenter's downsampling passes and that the title's threads stop before the GPU detaches. It recomputes the hashes of the game's screen swizzle shader microcode, checks the pixel each host pixel reads at 1x to 4x render resolution and which draws shade every sample, and that the development-only frame profile, frame capture and automatic diagnostics are gone from the runtime and the host. On Windows it also runs the presenter's bilinear shader on the Direct3D 12 software adapter, without a window, and compares the reduced synthetic image with the exact average. The Vulkan presentation path has no image test.

### DisplayTiming

Without a window or graphics device, tests:

- the guest vblank cadence from 15 to 240 FPS with delays, stalls and sleeps;
- the D3D12 swap chain frame latency;
- the presenter's letterbox/pillarbox fit at 4:3, 16:10, 16:9, 21:9 and 32:9;
- the Vulkan presentation modes for VSync;
- the frame rate choices (30, 60 by default and 90 to 240), their fallback for other values including the removed Unlimited, the host limiter, the recompiled frame timer at 300 to 1000 FPS, the recompiled hover step at 30 to 240 FPS, the recompiled D3D read-pointer wait ending on a stop request, and the recompiled D3D GPU waits polling without sleeping at every call site;
- the real recompiled functions of the D3D flip callback (under the frame rate hook) and of the game's frame timer;
- the game's aspect, projection (Hor+ with a fixed vertical FOV) and EDRAM tile rules on the `default.xex` image in `game/analysis` (15 to 240 FPS, stalls and pause; aspect from 4:3 to 32:9);
- the functions observed by the ultrawide diagnostics;
- the independence of the window, resolution, internal resolution, aspect and presentation options;
- the runtime and plugin defaults and the patch series;
- with the SDK draw utilities, internal resolution at 100%, 75% and 50% at scales 1x to 4x (EDRAM size and scaled resolve buffers, viewport, scissor and half texel, extents, tiles and guest memory of resolves, pitch, mips and texture alignment);
- deduplication and overlap of EDRAM in the render target diagnostics.

### InputController

Without a window or real devices, tests keyboard remapping and conflicts, option persistence in a temporary folder, Xbox and PlayStation button names, the cursor, focus, the optional SDL controller database and logging of unrecognized devices, controller assignment, rumble (including with several controllers), InputSystem hotplug with simulated drivers, reading the launcher's controllers through the runtime's SDL, that F3, F4 and Backtick no longer open ReXGlue's developer overlays and Backtick can be bound, and the patch series. A concurrency test runs the real InputSystem and the patched SDL input driver, with SDL and the UI thread simulated, to check that no caller holding the input lock waits for the UI thread (title calls, focus changes, hotplug, overlays and shutdown); a second build of the driver without patch `0207` must deadlock. On Linux it also navigates the launcher with SDL virtual controllers (Xbox, DualShock 4, DualSense, hotplug, several controllers, dead zones and mapping precedence). Requires the TRG checkout.

### LauncherParity

Without a window or network access, tests the real launcher:

- page order and icons;
- keyboard, mouse and controller navigation (focus order, links, PLAY, key capture and restored focus);
- the Play gate, Save, Ctrl+S, Quit and the dialogs;
- the Play, Achievements and Bug Report pages, and the About links and folders through simulated calls;
- sizes at 100%, 150% and 225%, and fitting the game window;
- the Portuguese translations and persistence in a temporary folder;
- graphics card identity (including identical cards and the real adapter query);
- Render resolution limits (1x to 4x) and the conversion of larger saved values;
- Render resolution and Anti-aliasing from the dropdown through the settings file to the renderer settings and the window title;
- FPS with synthetic time, the title, the counter and the F2 key;
- saved F3, F4 and Backtick overlay bindings dropped from the settings file, with F2 and F7 kept;
- Skip intro on the real recompiled functions of the game's video player.

Requires the TRG checkout and the generated sources.

### Localization

Without a window or the game, only in temporary folders, tests:

- the single **Language** setting: order, labels, English default, and the conversion of the earlier launcher and game language settings (idempotent, with a backup);
- the removed Aspect Ratio row and Button prompts option and their settings;
- the embedded Portuguese (Brazil) text: every entry translated, matching placeholders, tags and line breaks, accented letters the game font can draw;
- reading, rebuilding and recompressing a synthetic `DVD_StringTables.pkg`, with the other languages untouched, unknown or changed texts kept in English, capacity overflow and corrupt headers refused, and the cache file written atomically;
- the 50 achievement translations, with IDs, points, icons and flags unchanged.

When the game is installed and Python is available, it also runs `tools/localization/ptbr.py coverage` read-only against the installed English table and the game's achievement data; otherwise that check is reported as not run.

### LauncherRobustness

Without a window, tests:

- the launcher's 60 FPS pacing on 60 to 240 Hz monitors (absolute deadlines, stalls, minimized window and idle mode) and UI loop performance samples;
- showing the window with the first frame on Windows and Linux, and the position applied before it;
- background graphics card detection (slow detection, stale result discarded, list kept, failure, shutdown during detection and several threads);
- graphics failure messages and clearing the chosen card in a temporary folder;
- monitor refresh (order, primary, resolution, DPI, desktop area, disconnection and identical monitors);
- the saved window position (negative coordinates, disconnected monitor and extreme values);
- releasing launcher textures after the frame that uses them;
- DPI, F11, the controller and the launcher lifecycle, plus the patch series and the installed runtime.

### SavesProfilesAchievements

Without a window, only in temporary folders with synthetic saves, tests:

- creating, re-reading byte for byte and replacing saves through the installed runtime's content and file functions;
- real faults produced by the operating system against the runtime's `ContentManager` (patch 0191): a refused write (a byte-range lock on Windows, a file size limit on POSIX), a flush refused at `XamContentClose` (a read-only or unreadable new file), a set-aside copy that cannot be discarded or renamed, and a header that cannot be replaced. Each case checks that the fault was hit, that the close reports `ERROR_FUNCTION_FAILED` or the creation is refused, that the previous save has the same SHA-256 afterwards, that nothing stays set aside, that other saves and the achievement store are unchanged and that a retry saves;
- partial writes and a shortened file;
- repeated or interrupted recovery, and forced termination of a child process of the test itself during a write;
- isolation between profiles and titles, deletion, refused names and enumeration;
- the local profile (sign-in, XUID and profile settings);
- the real achievements read from the `default.xex` image in `game/analysis` (50 achievements, 1000G, icons, languages and secret ones) and loaded by the runtime from a temporary copy of `game/xex/default.xex`;
- truncated or corrupted achievement databases;
- unlocking through the game's XGIUserWriteAchievements with per-title persistence and one-time notices, the summary and the percentage;
- the `user_data` migration (verified copy that keeps the old folder, Unicode paths, conflicts, failures, incomplete or corrupted copy, interruption, read-only folder and `--user_data_root`).

The `OfflineSave` group runs it too.

### UpdaterHardening

Without a window, only in temporary folders, tests the updater:

- strict selection of the stable release and its packages, SHA-256 files and the address policy;
- safe ZIP extraction (path traversal, absolute paths, UNC, drive letters, ADS, reserved names, duplicates, case collisions, links, CRC, size and compression bombs);
- protected data;
- the install transaction with disk space, files in use, backup, rollback, journal, lock and recovery from an interrupted install;
- the modular runtime package on synthetic packages: a valid package, a missing module or GPU plugin, a missing or damaged stamp, stale and stock modules, a program built against another runtime, a mix with the v0.10 files, a development module and a v0.10 package, and a v0.10 launcher refusing the modular package without installing anything;
- an update from a v0.10 install and from a modular install: the v0.10 runtime files removed inside the transaction, restored by rollback and by recovery from an interruption, a file in use refused before anything changes, unknown DLLs and files of the player kept byte for byte, and manifests of the previous format still installed;
- the controller against a local HTTP server on a free port (404 without a release, timeouts, stalls, redirects, size, automatic retries with `Retry-After`, cancellation and shutdown);
- on Windows, the real `trg-updater` with a substitute program that only writes a file;
- the `IM2_UPDATE_TEST*` variables, against `update_config.cpp` compiled as Release compiles it (ignored) and with the development overrides (honored).

Requires the TRG checkout.

### Launcher, BringUp and Codegen

- `-Group Launcher -TrgDir <checkout>` applies the TRG patch series to a temporary copy.
- `-Group BringUp -SdkDir <sdk> -TrgDir <checkout>` checks temporary folder cleanup, the development flow without a media argument, the host and the launcher.
- `-Group Codegen` validates `config/overrides.toml` and `config/discovered-functions.toml` and checks the discovered functions against the generated sources.

### Worker and BugReportFeedback

The `Worker` group requires Node.js with `node:sqlite`.

`-Group BugReportFeedback` runs without a window, only in temporary folders. It tests the Bug Report client (package identical to the preview, privacy filter, discovery and verification of the session dump, history, messages and replies, background tasks) against the real Worker code on 127.0.0.1 on a free port:

- complete report and dump, lost response without a duplicate report, pending state resumed after restarting the client;
- exact preview against an old and a new service;
- unknown build diagnostics without a valid installation;
- dump changed after the report, dump resume, cancellation;
- fix confirmation, wrong receipt and stale request.

The same group checks the plain HTTP request the tests make to that service, on Windows and Linux, against a scripted loopback server: fragmented and chunked replies, replies cut short, invalid chunk sizes, the 16 KiB body limit and a connection held open.

It also runs the Worker's full Node suite (receipts, messages, confirmation, dumps, dashboard, retention and limits with a synthetic clock) and `tests/worker_script_tests.ps1` (deploy, `-DryRun`, `-ConfigureSecret`, the masked password through standard input, exit codes and service checks) with a substitute `npx` and a loopback service, plus the real `DryRun` when wrangler is installed. `tests/worker_cleanup_tests.ps1` covers the failure paths of that run: a cleanup that cannot finish fails the test, and no service or temporary folder stays behind. Nothing is published. See [bug-reports.md](bug-reports.md).

### LinuxVulkanParity

Without a window, graphics device or Linux, only in temporary folders, tests the parity of the Linux/Vulkan path:

- the Linux (101) and Windows (116) patch series applied in order on the SDK baseline;
- the Vulkan patches for occlusion query pairing, unchanged and bulk constant writes, and the index buffer memo;
- the exact 2-10-10-10 render target format on Vulkan (falling back to 8 bits when the driver does not accept it);
- the driver pipeline cache (GPU, driver and title identity, CRC-32, refusal of truncated, corrupted or foreign-GPU files, atomic write, and a location outside the AppImage and the saves);
- the RenderDoc and Vulkan layer policy (only an already loaded library is used, with `RTLD_NOLOAD` on POSIX) in the prepared Linux tree;
- removal, from the process's own environment only, of implicit capture and debug Vulkan layers (`VK_INSTANCE_LAYERS`, `VK_LAYER_PATH`, `VK_ADD_LAYER_PATH` and the `VK_LOADER_LAYERS_*` filters), keeping the Steam Overlay and Gamescope layers and allowing requested layers with `IM2_ALLOW_VULKAN_DIAGNOSTIC_LAYERS=1`;
- the AppImage restart command, the package's 256x256 icon (PNG file, `.DirIcon`, `hicolor` folder and the shortcut's `Icon=`), and the embedded C++ library choice made by `AppRun`;
- the AppDir rules (`tools/check-appdir.sh`, including the licenses and the versioned `README.txt`) and the glibc 2.31 baseline (`tools/check-glibc-baseline.sh`) on synthetic AppDirs and ELF files, read with Git for Windows' `readelf`, never through WSL;
- the Linux build scripts: the syntax of `tools/build.sh`, `tools/test.sh`, `tools/check-guest-code.sh` and `tools/setup-linux-build-env.sh`; that `tools/test.sh --list` names the same groups as this script; that the build and test scripts refuse to run off Linux; and the generated code check against the codegen record. That check runs on a synthetic checkout (current, a changed nested include, an edited generated file, Linux-only and new codegen patches, a wrong XEX, a changed entry point, an include outside the checkout) and, when it exists, on the real record.

The group also runs the modular Linux runtime scripts (`tools/build-patched-rexruntime.sh --check` and `--list`, the stack selector and staged names) on a synthetic SDK with a stand-in compiler, which is not a Linux build. No Linux binary is built or run by this group: the GLIBC, GLIBCXX and CXXABI symbols and the RUNPATH of the real build, and the Linux build, link and runtime (POSIX waits, shared memory, Vulkan, VSync, headless, AppImage and Steam Deck) are reported as `NOT RUN` and depend on a build and manual tests on Linux.

### AdvancedGraphics

Without a window, graphics device or Linux, only in temporary folders, tests:

- the five Graphics page options, their order and choices;
- the removal of retired graphics options from the page, settings, translations, diagnostics and saved files;
- that the port never reads or changes the system's HDR or color settings;
- MSAA and the render target path against the SDK code;
- the settings (saving, restart, Portuguese texts, and log and Bug Report metadata);
- patches 0201 to 0204, the DXBC and SPIR-V shader bytecode, the offline compilation of the NIS shader with fxc when installed, and the licenses.

Nothing was built or run on Linux.

### BuildTestReleaseHardening

Without a window, only in temporary folders, tests the build, test and release flow:

- the CPU requirement decision on synthetic CPUID and XGETBV and on the computer's CPU (compiled);
- shader file integrity (guest microcode limit and truncation, pipeline file identity by description, translator and layout versions, in temporary files, and the sources produced by patches 0198 to 0200);
- the runtime patch series (platform selection, order, fingerprint, stamp, original SDK files, stale files, staging, mixed configuration, interrupted copy and timestamp preservation), and modular staging of exactly the Release modules and the stamp;
- incremental builds on fixtures (preserved timestamps, publishing only the changed codegen output with restore on failure, stale configuration cache and a graph without codegen);
- cross-checking guest symbols (declared, defined and registered), and the absence of AVX in the build files and outside the code dispatched by the standard library in every installed debug ReXGlue module;
- the test runner (progress bar, ETA with a synthetic clock, history in `out\test-history` without paths, 1 to 4 jobs depending on CPU and RAM without ever waiting, real timeouts that end the process tree, a working folder that is free as soon as its owned processes are stopped, paths with spaces and accents, PowerShell 5.1 and 7);
- release naming (the single version in `CMakeLists.txt`, the names the updater looks for, SHA-256, the content scanner, ZIP safety and the transactional swap of the package and its hash), one module list for CMake, staging, packaging, the scanner and the updater, and license notices that match the runtime that ships;
- release hardening: stack protection and version information in the build files, ASLR and DEP of a packaged program, updater test overrides refused from a package, and packaging staged outside `dist`.

Nothing was built or run on Linux, and no real package was generated. `tools\check-cpu-baseline.ps1 -Binary <dll> -Strict` and `tools\check-guest-symbols.ps1` run the same checks manually.
