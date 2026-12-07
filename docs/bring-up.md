# Bring-up report

## Original media

| Field | Local evidence |
| --- | --- |
| ISO | `Iron Man 2 (USA, Europe) (En,Fr,De,Es,It).iso` |
| Format | XGD2, 7,838,695,424 bytes, with XDVDFS in the game partition at `0x0FD90000` |
| ISO SHA-256 | `5F305063480BBF610115700736E3B5C45EFEE5EA4404E4D449E2EBD8DADCC3C9` |
| XDBF title | `Iron Man 2` |
| Execution ID | Title ID `53450836`, Media ID `2DF670B9`, disc 1 of 1 |
| Version and base version | `0.0.0.1` for both |
| Region | Region free, XEX mask `0xFFFFFFFF` |
| Executable | `Default.xex`, XEX2 PowerPC, 9,285,632 bytes |
| XEX SHA-256 | `EA0353A957D3C7367544131605D3EEDF04FA1A2911A94465E93F3F688A6F9A3C` |
| Original PE name | `RidersXenon-ReleaseDVD_Final.exe` |
| Image base and entry point | `0x82000000` and `0x82434F98` |
| Loaded image | `0xAD0000` bytes, SHA-256 `2977EC7E4ABF8654C09DEAE3D2D38659CF705E8262A183D604CCC995677F1C85` |
| TLS | 64 slots, initial data at `0x82A79600`, sizes `0x14` and `0x14` |
| Executable PE sections | `.text` at RVA `0x1A0000`, virtual size `0x69F5C4`. `PSFD00` at RVA `0x83F600`, virtual size `0x50F4` |
| Other PE sections | `.rdata`, `.pdata`, `.data`, `.tls`, `.XBMOVIE`, `.idata`, `.XBLD` and `.reloc` |
| XDBF | Resource `53450836` at `0x82A79880`, 68 entries, 50 achievements with 50 matching icons and 1,000 Gamerscore |

The XDVDFS holds 77 files. The root has one XEX, 52 `.pkg` packages, 21 `.usm` videos and `nxeart`. `$SystemUpdate` holds two system files. The installation uses the 75 root files, 6,388,297,312 bytes in total. Disc analysis found a single XEX module. A public search by Title ID and Media ID found no confirmed Title Update or Canary patch for this media. [Xenia compatibility entry](https://github.com/xenia-project/game-compatibility/issues/995) · [Xenia Canary Game Patches](https://github.com/xenia-canary/game-patches)

The binary carries the internal identifiers `RidersGame` and `GhRiders`, Havok `6.6.0-r1`, FMOD, FaceFX, CRI Movie `2.04`, CRI ADX `1.00.07`, zlib and libpng. The engine's public lineage and the FMOD and FaceFX versions remain undetermined. The static libraries include `XAPILIB`, `XAUDIO2`, `XAPOBA`, `D3DX9` and `D3D9LTCG` from the XDK `2.0.9328` family.

The videos use the CRID container. The credits video carries MPEG-1 at 1280×720 and 30 fps with 48 kHz six-channel ADX audio. Three audio packages hold FSB4 banks. The bank codec and the game's 3D resolution remain undetermined. The binary imports XMA, XAudio and video mode query functions.

The local SDK tables cover the 199 distinct imported ordinals, 141 from `xboxkrnl.exe` and 58 from `xam.xex`. The image holds 128 kernel thunks and 58 XAM thunks. Six imports use `REX_EXPORT_STUB` in the base SDK. That macro registers the symbol, logs a warning if it is called and leaves the PPC context intact, including `r3`.

| Library | Ordinal | Import | Behavior in the project's patch series |
| --- | --- | --- | --- |
| `xboxkrnl.exe` | `0x10F` | `ObReferenceObject` | Patch `0059` now uses the Crackdown implementation. It checks the readable address and the guest object signature, resolves the object under the kernel lock and retains the handle. |
| `xboxkrnl.exe` | `0x2B1` | `MicDeviceRequest` | Logs a warning and preserves the context. |
| `xboxkrnl.exe` | `0x2E1` | `RmcDeviceRequest` | Logs a warning and preserves the context. |
| `xam.xex` | `0x010` | `NetDll_WSAGetOverlappedResult` | Logs a warning and preserves the context. |
| `xam.xex` | `0x041` | `NetDll_XNetConnect` | Logs a warning and preserves the context. |
| `xam.xex` | `0x042` | `NetDll_XNetGetConnectStatus` | Logs a warning and preserves the context. |

Presence in the import table proves the static dependency. When the six imports are first called requires a trace. The host shows the launcher in `OnFinalizePaths` and only sets `callbacks.play` when the compiled guest matches the runtime fingerprint and the entry point. Otherwise Play stays locked and `ConstructRuntime` returns `false`. Codegen generated the guest sources without validation errors (26,400 registered functions). The game had not yet been built or started at the time of this report.

The Xenia report recorded missing menu fonts and 3D geometry in build `f89b462`. The related issue located the font regression between `1.0.1367` and `1.0.1368`, in the split of `texture_config` from the Vulkan cache. A later report recorded the game running with pixelation when scaling the resolution, without identifying the build used. The fix for this title and its equivalent in ReXGlue remain unconfirmed. [Xenia #995](https://github.com/xenia-project/game-compatibility/issues/995) · [Xenia #1197](https://github.com/xenia-project/xenia/issues/1197) · [Later report](https://github.com/xenia-project/game-compatibility/issues/995#issuecomment-1506196959)

## Reuse and adaptation

- **Installer**. The XDVDFS and SHA-256 readers come from Crackdown `81244cd`, with a namespace adjustment. `src/game_files.cpp` and `src/content_fs.cpp` keep the existing flow of staging, verification, swap with backup and recovery. The adaptation verifies the XEX IDs and SHA-256 before copying, uses the real media manifest, blocks concurrent installations into the same folder and refuses to replace a tree that holds unexpected files.
- **Launcher**. Base TMNT `337eefc`, TRG `b384a28c712c9320eea8f9d50639dec49981b6c1` with the 15 patches from Crackdown `8d88a21`: TMNT's twelve plus a scrollable sidebar, Sponsor before the footer note and dynamic render scaling. The Play page received Crackdown's drag and drop of an ISO or folder, and shows the supported version. Layout, navigation, DPI, fullscreen, settings, controls, eight pages, status, Save, cancellation, Sponsor, About, and the update and Bug Report controls were ported. The generic icons and the sponsor heart came from TMNT. The abstract red and gold art was created for this launcher. The in-game resolution and filters still need validation. The host uses the same launcher entry points and separates the location of the game data from the user data.
- **ReXGlue**. Pin `v0.10.0 / f5337cdc947ff6d4c4196737e2c807a48f2a1fc2`, shared by the local TMNT, Crackdown, Hard Corps, Geometry Wars, Marvel, Golden Axe and SSF2T references, so the launcher, the tools and the runtime variants start from the same ABI. The order is in `patches/rexglue-sdk/patches.txt`. At bring-up there were 95 patches, 84 selected on Windows and 73 on Linux. Of the 78 from TMNT, 71 keep their bytes and seven received identity adjustments. The eight from Crackdown keep their bytes. `0059` incorporates Crackdown's `0112-kernel-object-leaks-and-ob-ref.patch` and replaces the previous version, which already handled object leaks. Both complete series applied to the pinned SDK in temporary copies. The last nine (`0133` to `0141`) fix SDK compiler warnings. Adding patches invalidates the installed runtime's stamp, and the next `build.ps1` rebuilds it.
- **Overrides and discovered functions**. Five branch targets without a function (`0x82499074`, `0x824B3550`, `0x824B3668`, `0x825690B0` and `0x8276FBC0`) stopped the Validate phase. Three were shared `return 0` tails inside leaf functions without `.pdata`, one was the thunk that adjusts `this` by +8 and one was the stub that writes the vtable and jumps to another function. The five blocks go into `config/overrides.toml` with `end`, as in TMNT and Geometry Wars. `tools/find-missing-functions.py` comes from TMNT, with this image's size and base. It read 12,806 data targets and applied the 62 HIGH-confidence ones to `config/discovered-functions.toml`. `tools/check-function-config.py` validates both files, and the `Codegen` group of `test.ps1` runs it.
- **First boot: missing function in PSFD00**. Three decoder threads aborted on `Call to invalid or unregistered function at guest address 0x82840768` (`0xC0000409` with parameter 7 is the `abort()` of `REX_FATAL`). `0x82840768` is a leaf function in the executable `PSFD00` section (`0x8283F600`-`0x828446F4`), reached only through the pointers that `0x8274A1FC` builds with lis/addi in a callback table. The scanner treated only the `.text` before the import thunks as code, so it never saw it. It now covers every executable section, as in Golden Axe. Also ported from there: the noreturn set, shared tails, fragment absorption, in-code switch tables (`JUMPTABLE`), `--callbacks`, `--orphans` and `--self-check`. Two new rules: a target that only receives branches from inside its own body does not end the function, and an isolated data word that points past an instruction that does not end a block does not split a body. This adds `0x82840768`, `0x82371568` (vtable setter) and `0x824639A8` (VMX leaf returned by pointer). Result: 65 HIGH, 0 MEDIUM, 120 LOW, 101 EH, 406 JUMPTABLE and 26,403 registered functions, with no existing body changed. On Windows, the `SIGABRT` of `REX_FATAL` now writes the CRASH REPORT block with the indirect target and the neighboring registered functions.
- **Achievements and diagnostics**. The Achievements page uses the SDK's tools mode to read the XDBF from the installed XEX. The logging base, retention policy, crash capture and `user_data` come from TMNT, with Crackdown's minidump for Windows. The host's first log includes the media identity, the runtime fingerprint, the system and the adapter. In-session achievements, save persistence and guest failures still needed a boot.
- **Updater and Bug Report**. The updater client and helper come from TMNT. The Bug Report ports the preview, sanitization, history, private receipts and status messages. The Worker and dashboard reuse TMNT's storage and history, with their own identity and namespace, routes restricted to reports and sending disabled by default. The test mode uses in-memory SQLite.
- **Linux**. The SDK presets and RPATH, AppRun, the desktop file, the pinned AppImage runtime with a FUSE fallback and the glibc 2.31 checker were prepared. The build and the final AppImage assembly remain pending.

Documents consulted locally include `Hard Corps/docs/rexglue-reference/19-cross-project-porting-guide.md`, `TMNT/docs/cross-project-parity-audit.md` and `TMNT/docs/bug-reports.md`. The external references were used to check the SDK, launcher and disc installation patterns. [ReXGlue v0.10.0](https://github.com/rexglue/rexglue-sdk/releases/tag/v0.10.0) · [The Simpsons Game](https://github.com/YesterMester/TheSimpsonsGameRecomp) · [King Kong](https://github.com/TekRantGaming/king-kong-recompiled) · [Earthworm Jim HD](https://github.com/TekRantGaming/earthworm-jim-hd-recompiled)

## Validation performed

- 156 C++ checks passed in a temporary folder with GCC and warnings treated as errors. They cover XDVDFS, version, media, installation from synthetic ISOs and folders, staging, cancellation, concurrent locking, rollback and saves in a separate folder. The read-only validation accepted the real ISO. A full installation from the real ISO was left for manual testing.
- The development flow does not take the media as an argument. The codegen input comes from `tools/local/dev-media.txt` or `IM2_DEV_ISO`, and the `default.xex` extracted to `game/xex` matched the manifest SHA-256. That local file and the `game` folder are not versioned.
- The ported XEX utility reproduced the fingerprint of the analyzed image. The Worker's headless tests passed three scenarios. There was no connection to the Worker, no deployment and no report sent.
- Clang on Windows built the launcher library and the host translation unit and linked `trg-updater` without compiler warnings. The verification target refused the missing SDK. Seven synthetic scenarios confirmed the runtime fingerprint and artifact checks.
- PowerShell 5.1 ran the runner's groups. The Bash scripts passed a syntax check and the glibc version comparator passed its self-test. PowerShell 7, Linux, rendering, DPI, controllers and minidump capture still needed validation.
- In the kernel patch review, the `Media` group reconfirmed the XEX hash, the Windows series applied 75 patches and the Linux series 69. The five C++ units affected by the patch passed `clang++ -fsyntax-only -fno-char8_t -Werror` on Windows, with the SDK's `-fno-char8_t` option. The `Runtime` group verified the inventory and reported the binaries as pending because the project SDK was still absent.

The player and maintainer flows are in the [README](../README.md) and [building.md](building.md). At the time of this report, the full game build and first boot had not yet been run, and the changes lived in the worktree of the `feature/initial-bringup` branch.
