# ReXGlue SDK migration from v0.10.0 to v0.13.1

- **Previous baseline**: ReXGlue `v0.10.0` (`f5337cdc947ff6d4c4196737e2c807a48f2a1fc2`), stack `patches/rexglue-sdk`. Its
  SDK installation is kept in `tools/rexglue/win-amd64-0.10.0`. Going back is more than swapping the SDK folder; see
  [Rollback](#rollback).
- **New baseline**: ReXGlue `v0.13.1` (commit `0834472ee354e10b90555019c89a921dc14369f0`, tree
  `133b5acddcf5509a4c43fd560d954a525ba6ca1a`), stack `patches/rexglue-sdk-v0.13`.
- **Version string**: `VERSION 0.13.0` in the tag's `CMakeLists.txt` is only a floor; upstream derives the version from
  the `v*` tags of the source checkout (`cmake/rex_version.cmake`). A clone of tag `v0.13.1` reports `0.13.1`. A checkout
  that holds the `v0.13.1` tree but only the `v0.13.0` tag reports `0.13.0`, which CMake, the launcher footer and the
  codegen manifest then show; the SDK installed during the migration is such a build. Both strings are accepted when all
  version files agree. The identity is given by the commit and the tree (`sdk_commit` and the input fingerprint in
  `rexruntime-patch.txt`), not by the version string.
- **Cutover state**: the selector names `rexglue-sdk-v0.13`, the patched SDK is installed in `tools/rexglue/win-amd64`,
  and the host, launcher, settings migration, codegen and headless test suites run on v0.13.1. The game, the launcher and
  the real Linux build have not been run on v0.13.1: gameplay, hardware-specific behavior and Linux remain unvalidated.
- **Official downloads** (release digests, not downloaded or checked locally): `rexglue-sdk-0.13.1-win-amd64.zip`
  `A8BBB1FC3AA7A42044AF3E404D47770E06AA2EBFC99053D23C30B14893980D12`, `rexglue-sdk-0.13.1-linux-amd64.zip`
  `EA928EEEDA906E8E1B6D0BC3D67C0A8969E1C35BE42A349E3A2F94CDF003162C`. The hashes of the release's runtime files are not
  in `baseline.env` because no release file was verified.
- **Original inventory**: `158` patches (`133` Windows, `119` Linux).
- **v0.13.1 inventory at cutover**: `128` patches (`109` Windows, `94` Linux): the `115` carried from v0.10 with their
  original numbers, plus `13` patches added afterwards (see [Added patches](#added-patches)).
- **Active series today**: `162` patch files (`87` shared, `54` Windows only, `21` Linux only), so `141` patches apply on
  Windows and `108` on Linux (`tools\test.ps1 -Group LinuxVulkanParity` prints both counts).
- **Selector**: `patches/rexglue-sdk-stack.env` (`ACTIVE_SDK_STACK`), read by `tools/rexruntime-patch.ps1`
  (`Get-RexglueStackName`) and by `tools/rexglue-stack.sh`.

## Classification summary

| Classification | Patches | In the v0.13.1 series |
| :--- | ---: | :--- |
| STILL_REQUIRED | 65 | yes |
| REQUIRES_ADAPTATION | 40 | yes |
| UPSTREAM_PARTIAL | 10 | yes, only the part missing upstream |
| UPSTREAM_FULL | 27 | no |
| UPSTREAM_EQUIVALENT | 9 | no |
| OBSOLETE | 4 | no |
| ARCHITECTURE_CONFLICT | 3 | no, the launcher moves to an `IDialog` in the host |
| GAME_SPECIFIC | 0 | - |
| **Total** | **158** | **115** |

No patch was removed without proven equivalence: each removal cites the v0.13.1 file and behavior that replaces it, or
the Crackdown v0.13 patch whose analysis applies to the same diff.

## Method

1. The v0.10 series was reapplied patch by patch on tree `133b5acd`, first the Windows series and then the Linux one,
   with the same resolved commits for the shared patches. Where Crackdown had already ported the same diff (`IDENT`) or
   the same change (`SAMECHG`) to v0.13, its port was reused and checked against v0.13.1.
2. Both series apply with plain `git apply`, as the build scripts do, on the pristine tree: Windows results in tree
   `051c35606ca87d79c1d0ad40780942ef77337a62` and Linux in `00de197b44e73a0935f0cd9f13b877585ef5a6a5`.
3. The 15 Windows targets changed by the series (`rexbase`, `rexppc`, `rexkernel`, `rexxam`, `rexfilesystem`, `rexapu`,
   `rexhid`, `rexui`, `rexapu-sdl3`, `rexhid-sdl3`, `rexui-sdl3`, `rexgpu-xenos-null`, `rexgpu-xenos-vulkan`,
   `rexgpu-xenos-d3d12` and `rexglue`) were built in Release with Clang 22.1.3, `-march=x86-64-v2`, Tracy off and the
   SDK's `-Werror`, with 4 jobs. The submodules came from local clones at the same commits, without network access.
4. The build found one error: the new `MountEntry::write_failed` field (0191) triggered `-Wmissing-field-initializers`
   in the SDK's aggregate initializers. The field received `= {}`, as `FileTimes` does upstream, and the build finished
   without errors. The only two warnings come from the SDL3 link (`--version-script` and `--no-undefined` ignored by
   `lld-link`), from SDL3 itself.
5. The nine source files that the Linux series changes and that compile on Windows (Vulkan backend, command processor,
   kernel memory and the SDL3 UI driver) passed `-fsyntax-only` with the Linux tree's headers. `src/base/memory_posix.cpp`
   and the `#if REX_PLATFORM_LINUX` sections cannot be compiled on Windows and were reviewed by reading only; the Linux
   build was not done (WSL is not used).
6. Codegen was regenerated with the fixed `rexglue.exe`, in an isolated copy of the manifest, the configuration and
   `default.xex` (SHA-256 `EA0353A9…6F9A3C`), without touching `generated/`.

## Codegen

| | v0.10.0 (current) | v0.13.1 fixed |
| :--- | ---: | ---: |
| Files in `generated/default` | 241 | 242 |
| `recomp`/`funcs` partitions | 117 | 116 |
| Defined functions | 26,217 | 26,345 |

The current 26,217 functions are all still present; v0.13.1 discovers 128 more. The generated text changes (`u32`
instead of `uint32_t`, `REX_STACK_STORE_*` for stack accesses) and gains the files `codegen.stamp`,
`codegen.build.stamp` and `codegen.mmio.json`. Codegen writes `sdk_version = "0.13.0"` to the manifest. For that reason
the generated code can only be published together with the host cutover: mixing v0.13 code with v0.10 headers does not
compile.

The published `generated/default` holds 244 files: `sources.cmake`, the `_pch.h`, `_funcs.h`, `_init.h`, `_init.cpp` and
`_register.cpp` files, 117 `_funcs.N.h` and `_recomp.N.cpp` pairs (stable partitioning keeps the earlier assignment),
`codegen.partition.json`, `codegen.mmio.json` and the two generator stamps. `_init.h` includes the aggregate `_funcs.h`.
Publication refuses a generator file that is not on its list and an include that would not be published, and
`tools/test.ps1 -Group Codegen` compiles `_init.cpp`, `_register.cpp` and the first partition.

## Architecture conflicts

- **0187, 0188 and 0189, UI window pacing and showing**: v0.13.1 has no UI repaint scheduler, and windows are created by
  the SDL3 driver. Launcher pacing moves to the host, as in Crackdown (`launcher_pacing.h` and `launcher_startup.h` in a
  `rex::ui::IDialog`). This is part of the host port and has not been done yet.

## Spatial upscalers (0201 to 0204): user decision, preserve and adapt

The user decided to keep the Upscaling option (AMD FSR 1, AMD CAS, NVIDIA NIS, off by default). The v0.13.1 presenter
only had `kBilinear` and `kBilinearDither` (one effect per frame, `GuestOutputPaintConfig` built once from
`XenosSettings`, rectangle and letterbox from `ComputePresentRect`). Instead of restoring the v0.10 presenter, the chain
was reimplemented on top of it:

- `0201` (shared): `gpu.xenos.present_effect` (`bilinear`, `cas`, `fsr`, `nis`; default `bilinear`),
  `present_cas_additional_sharpness`, `present_fsr_max_upsampling_passes`, `present_fsr_sharpness_reduction` and
  `present_nis_sharpness`; `GuestOutputPaintConfig` with limits and `GetGuestOutputPaintFlow` with up to
  `kFsrMaxUpscalingPassesMax + 2` effects (chained EASU/NVScaler, RCAS, CAS or NVSharpen, bilinear at the end when the
  last effect does not cover the output), dither on the last effect and a log of the flow. The rectangle and the
  letterbox still come from `ComputePresentRect`, so there is no double scaling and no double sharpening: the chain has
  a single sharpening effect.
- `0202` (Windows): FSR 1 and CAS chain on D3D12 with R10G10B10A2 intermediate textures, an RTV and SRV per effect,
  merged barriers, textures replaced only after their last use completes, and an effect without a pipeline falls back
  to no effect. The FidelityFX pixel shaders (`d3d12_5_1`) are the v0.10 bytecode with renamed symbols.
- `0203` (Windows and Linux, the Vulkan plugin): the same chain on Vulkan, with a render pass, framebuffer and descriptor set per intermediate image.
  `nis` uses `fsr` on Vulkan, because NIS is D3D12 only. The FidelityFX SPIR-V is the v0.10 one.
- `0204` (Windows): NVIDIA Image Scaling through compute (chained NVScaler and NVSharpen), with UAVs on the
  intermediates and a final bilinear pass; without a compute pipeline, `nis` uses `fsr`. The sources (`NIS_Main.hlsl`
  from SDK 1.0.3, MIT) and the v0.10 `cs_5_1` bytecode were reused without recompiling.

Validation done: the series apply with plain `git apply` (at that point 96 Windows and 84 Linux patches), `rexgpu-xenos-d3d12` and
`rexgpu-xenos-vulkan` build in Release without errors, and the Vulkan files pass `-fsyntax-only` on the Linux tree.
There was no runtime validation (picture, resizing, device loss): that is manual testing.

## Renamed settings

v0.13.1 replaces cvars with `REX_SETTING` and qualified names. To keep accepting the old names, the host registers
aliases with `ISettingsRegistry::AddAlias` at cutover, as Crackdown does in `src/setting_access.cpp`:

| Old name | v0.13.1 name | Platform |
| :--- | :--- | :--- |
| `im2_d3d12_transfer_short_circuit` | `gpu.d3d12.transfer_short_circuit` | Windows |
| `im2_d3d12_sampler_memo` | `gpu.d3d12.sampler_memo` | Windows |
| `gpu_draw_state_memo` | `gpu.xenos.gpu_draw_state_memo` | both |
| `gpu_skip_unchanged_constant_writes` | `gpu.xenos.gpu_skip_unchanged_constant_writes` | both |
| `render_target_diagnostics` | `gpu.xenos.render_target_diagnostics` | both |
| `vulkan_2_10_10_10_exact` | `gpu.vulkan.exact_2_10_10_10` | Linux |
| `present_effect` | `gpu.xenos.present_effect` | both |
| `present_cas_additional_sharpness` | `gpu.xenos.present_cas_additional_sharpness` | both |
| `present_fsr_max_upsampling_passes` | `gpu.xenos.present_fsr_max_upsampling_passes` | both |
| `present_fsr_sharpness_reduction` | `gpu.xenos.present_fsr_sharpness_reduction` | both |
| `present_nis_sharpness` | `gpu.xenos.present_nis_sharpness` | both |

## Open work

- The host runs on `TitleApp`, `Setting` and the modular runtime. The headless groups Runtime, RuntimeMemory,
  GpuStability, AudioXma, CpuRuntime, GpuPerformance, DisplayTiming, InputController, LauncherParity,
  LauncherRobustness, OfflineSave, SavesProfilesAchievements, UpdaterHardening, InstallBuildDiagnostics,
  BugReportFeedback, LinuxVulkanParity, BuildTestReleaseHardening, AdvancedGraphics, Installer, Icons, CrashDiagnostics,
  Codegen, Launcher and BringUp pass on this host.
- Achievement notifications: patch `0205` adds `SetAchievementToastsEnabled` and the toast heading to the SDK toast;
  `src/achievement_toast_settings.cpp` applies the setting and the localized heading when a title starts. "Off" suppresses
  the toast only; the unlock is still recorded and persisted. `-Group LauncherParity` exercises the decision path.
  `src/achievement_toast.cpp` and `src/achievement_toast.h` are the unused v0.10 implementation. Nothing builds,
  includes or tests them, and they are to be deleted.
- Save persistence: `tests/save_persistence_tests.cpp` runs the real v0.13.1 `ContentManager` (patch 0191) through guest
  `XAM` exports on a tool-mode runtime (`tests/title_runtime_harness.h`). It covers creation, replacement, truncation,
  interrupted replacement and recovery, profile and achievement preservation and forced exits of a child process.
  It also injects faults through the operating system, without a hook in the runtime:
  - a write refused by a byte-range lock on Windows or a file size limit on POSIX;
  - a flush refused at the close because the new file is read-only or unreadable;
  - a set-aside copy that cannot be discarded at the close;
  - a set-aside rename and a header rename that fail at the creation.

  Each case checks that the fault was hit, the close or creation status, and the SHA-256 of the previous save after
  recovery. It also checks that nothing stays set aside, that other saves and the achievement store are unchanged, and
  that a retry saves. The SDK's unit tests never exercise 0191: no test refers to the set-aside copy or the write
  failure flag, and they are not built here.
- LZX: the installer diagnostics use the SDK decoder (`rex::filesystem::detail::LZXDecompress`, libmspack `lzxd`),
  compiled from the pinned SDK sources into `iron_man_2_lzx` because `rexfilesystem` does not export it.
  `-Group InstallBuildDiagnostics` decodes a synthetic LZX stream with it.
- The Linux scripts build the modular stack (`tools/build-patched-rexruntime.sh`, `tools/package-linux.sh`,
  `tools/check-appdir.sh`). They are checked on a synthetic SDK with a stand-in compiler and on synthetic AppDirs; no
  Linux build or run was done and WSL was not used. The Linux items of `-Group LinuxVulkanParity` report NOT RUN.
- The Windows release packaging (`tools/package-release.ps1`, `tools/release-check.ps1`) and the updater
  (`src/update_config.cpp`, `src/runtime_package.cpp`) take the module list from `baseline.env`, ship and check the
  runtime stamp, and refuse stock, stale, development and v0.10 files. An update removes the v0.10 `rexruntime.dll`
  and `rexgpu-xenos.dll` inside its transaction (manifest `format=3`, `retire` lines). A v0.10 launcher refuses the
  modular package, so moving from it is manual ([release.md](release.md)). No Release package has been built.
- The modular stack never reuses the v0.10 PGO profile. No profile for the v0.13.1 plugin
  (`patches/rexglue-sdk-pgo/rexgpu-xenos-0.13.1.profdata`) has been collected, so PGO is off there;
  `-Group BuildTestReleaseHardening` checks that a v0.10 profile is ignored.
- `-Group ReXGlueSdkMigration` checks the post-cutover state: the active selector, the modular layout, every carried
  patch by name, and every added patch against the table below. It reads files only.

## Rollback

Returning to v0.10.0 means restoring every input that the v0.13.1 migration changed, together, and then proving that
they agree. Restoring only the SDK folder and the selector leaves a tree that cannot build.

1. **Sources**: the host, launcher, settings, tests, CMake files and scripts of this branch use the v0.13.1 API
   (`TitleApp`, `Setting`, modular targets). Return them to the last v0.10.0 revision of the project.
2. **Selector and patches**: set `ACTIVE_SDK_STACK=rexglue-sdk` in `patches/rexglue-sdk-stack.env` so the baseline and the
   patch series (`patches/rexglue-sdk`) are chosen together.
3. **SDK**: move `tools/rexglue/win-amd64-0.10.0` back to `tools/rexglue/win-amd64`; the Linux SDK needs the matching
   0.10.0 archive.
4. **Runtime and GPU plugin**: rebuild the patched `rexruntime` and `rexgpu-xenos` with the v0.10.0 series; the
   modular libraries are not interchangeable with them.
5. **Headers**: the patched headers come with the SDK installation, so they follow step 3 and step 4.
6. **Settings**: the v0.13.1 migration rewrites player settings to the new names and keeps a backup beside the file.
   Restore the backup before running the v0.10.0 program.
7. **Generated code**: regenerate `generated/` with the v0.10.0 `rexglue` (`tools/codegen.ps1`). The v0.13.1 output
   targets other headers and registration functions.
8. **Fingerprints and stamps**: run the official builder so the runtime stamp (`rexruntime-patch.txt`), the generator stamp
   and the codegen stamp are written for the restored inputs; never edit or copy them.
9. **ABI**: delete nothing by hand. Rebuild the host so it links the restored runtime, and stage the runtime next to it.

The rollback was not executed.

## Added patches

Patches that are not in the v0.10 series. They reuse the numbers of v0.10 patches that were dropped
(`0161-codegen-vcmpbfp-nan-bounds.patch` and `0162-codegen-srad-sraw-carry-shift-all.patch`, both UPSTREAM_FULL), so the
ledger test matches patches by name, not by number.

| Patch | Platforms | Origin | Purpose |
| :--- | :--- | :--- | :--- |
| `0161-ui-export-image-decode.patch` | windows,linux | Crackdown | Exports `rex::ui::DecodeImageRGBA` from `rexui` in the public header `rex/ui/image_decode.h`, so the host decodes its own artwork with the SDK's stb copy |
| `0162-filesystem-open-xex-title-xdbf.patch` | windows,linux | Crackdown | Adds `IFileSystemFactory::OpenXEXTitleXDBF` (interface version 3) so the launcher reads a title's achievements from its XEX before the title loads |
| `0205-ui-achievement-toast-switch-and-heading.patch` | windows,linux | Crackdown | Exports `rex::ui::SetAchievementToastsEnabled` and `SetAchievementToastHeading` from `rexui` (public header `rex/ui/achievement_toast_text.h`), so `achievement_notifications` mutes the toast and the heading follows the selected language; Crackdown 0180 gave the heading, the switch and the bounded queue are added |
| `0206-present-thread-overlay-pacing.patch` | windows,linux | Crackdown | Paces overlay-only presents in `rexgpu` (`src/gpu/present_thread.cpp`) while no title frames arrive instead of blocking on the 100 ms title frame wait, exporting `rex/gpu/overlay_pacing.h` for host 60/20/4 Hz pacing, immediate wake on input/resize/restore and separate wait/present timing; derived from Crackdown 0171 |
| `0207-sdl-input-pump-does-not-wait-for-ui-thread.patch` | windows,linux | Crackdown | Queues the `rexhid-sdl3` event pump to the UI thread instead of waiting for it, because the input system holds its lock across the pump and the UI thread takes that lock when a window event releases the UI block; reuses Crackdown 0170 |
| `0208-presenter-supersampled-downsampling.patch` | windows,linux | Iron Man 2 | Halves a picture more than twice the output size in bilinear passes before the final scale, so the presenter no longer skips pixels when it reduces 3x or 4x per dimension; reuses the presenter's bilinear shaders |
| `0209-command-processor-failed-packet-report.patch` | windows,linux | Iron Man 2 | Adds the buffer, offset, packet, type, opcode and command processor state to the `indirect buffer failed to execute a packet` error |
| `0214-texture-mip-layout.patch` | windows,linux | Crackdown | Xenia Canary guest mip layout fixes (packed level 0 tail at `base_address`, separate `base_page` preserved for `kBaseMap` in both D3D12 and Vulkan, 2×1 X-packing, 2D array 4-slice alignment, 3D per-level depth and packed Z mip level); reused from Crackdown 0143 and Golden Axe 0077 |
| `0215-d3d12-index-buffer-view-memo.windows.patch` | windows | Marvel Ultimate Alliance | Keeps one D3D12 index buffer view across aligned guest DMA draws using `StartIndexLocation`, matching Vulkan `0195`; reused from Marvel 0135 |
| `0216-shader-guest-pixel-grid.patch` | windows,linux | Golden Axe: Beast Rider | Rounds `PsParamGen` down to whole guest pixels above 1x for the title's two screen swizzle pixel shaders (`ACA3348285D1DF4D`, `A457483E8AABADCA`), which choose a pixel of each group of four from `frac(PsParamGen / 4)`; a fractional position shifted the phase and drew vertical stripes in fire and other screen effects. DXBC and SPIR-V; reused from Golden Axe 0080 and its swizzle tests |
| `0217-command-processor-wait-stop-report.patch` | windows,linux | Iron Man 2 | A `WAIT_REG_MEM` ended by the command processor stop logs the memory address or register, last value, mask, comparison, reference and wait time, to identify the guest writer that stopped on exit; behavior unchanged |
| `0222-ui-developer-overlays-without-hotkeys.patch` | windows,linux | Iron Man 2 (TMNT `kRemovedSdkBinds`) | The debug, console and settings overlays register without a hotkey, so F3, Backtick and F4 reach the game and remapping and no `ui.bind.debug`, `ui.bind.console` or `ui.bind.settings` setting exists for a saved chord to restore; the overlays, the log capture and F7 achievements stay. The host drops those saved lines (`kRemovedSdkBinds` in `src/setting_migration.h`) |
| `0223-shader-sample-rate-effects.patch` | windows,linux | Iron Man 2 | New pixel shader modification bit `pixel.sample_rate`: interpolators, point coordinates and position at sample positions (DXBC `linear_sample`, SPIR-V `Sample`) so draws into the 4x MSAA aliases of 1x targets, where the title draws fire, smoke, thrusters and particles, shade every host sample instead of one value per guest pixel. The two screen swizzle shaders snap `PsParamGen` to the four-pixel group origin at every scale, replacing the `0216` rounding, because host render targets keep a pixel's samples adjacent. Old pipeline storage decodes the bit as 0 and stays valid |
| `0224-d3d12-sample-rate-effects.windows.patch` | windows | Iron Man 2 | Direct3D 12 sets `pixel.sample_rate` for host render target draws into 4x MSAA surfaces at a scaled draw resolution; pair of `0225` and `0226` |
| `0225-vulkan-sample-rate-effects.windows.patch` | windows | Iron Man 2 | Vulkan sets `pixel.sample_rate` under the same rule when the device supports `sampleRateShading`, and enables sample shading with a minimum of 1; pair of `0224` |
| `0226-vulkan-sample-rate-effects.linux.patch` | linux | Iron Man 2 | The `0225` change on the Linux Vulkan pipeline cache, after `0180`, `0196` and `0200`; pair of `0224` |
| `0227-graphics-interrupts-during-title-stop.patch` | windows,linux | Iron Man 2 | `RaiseGraphicsInterrupt` dropped every interrupt once the title was terminating, so the guest interrupt handler that releases the title's GPU-side `WAIT_REG_MEM` waits never ran while its guest threads stopped; interrupts now flow until the guest threads stop or are forced to stop and close at system detach, with test hooks in `test_access.h` |
| `0228-command-processor-shutdown-cancellation.patch` | windows,linux | Iron Man 2 | A `WAIT_REG_MEM` ended by the command processor stop marks the packet cancelled and the primary and indirect buffer loops report it as a cancellation through `ClassifyPacketOutcome`; a packet that fails while the processor runs is still an error |
| `0229-xma-control-register.patch` | windows,linux | Iron Man 2 | XMA register `0601` becomes `kControl`, classified with the kick, lock and clear registers, stored and read back, with no decoder action; unnamed and unhandled registers still warn |
| `0230-shader-haze-host-pixel-grid.patch` | windows,linux | Iron Man 2 | The heat haze shaders displace the pixel position, `floor` it and read the finished scene again there, so above 1x every guest pixel behind the haze repeated one scene texel and the armor dropped to 1280x720 in flight. The translators round to the center of the host pixel instead; 1x is unchanged. The shaders are found by their `floor` and inverse screen size instructions, because every material has its own hash. DXBC and SPIR-V |
| `0231-shader-dither-host-pixel-grid.patch` | windows,linux | Iron Man 2 | Glass, hair and fades discard pixels, and shadow lookups are jittered, by the phase `frac(PsParamGen.xy * 0.5)`; above 1x each cell covered a whole guest pixel and stayed visible. A `frac` operand equal to half the guest position becomes half the host position, so a cell is one rendered pixel with the same coverage; 1x is unchanged. DXBC and SPIR-V |
| `0233-d3d12-gpu-pass-timing.windows.patch` | windows | Iron Man 2 | `gpu.xenos.gpu_pass_timing` logs the GPU time of each kind of pass, and the slowest shaders, transfers and texture loads, of one frame in 120. Off by default |
| `0234-shader-haze-dither-phase.patch` | shared | Iron Man 2 | The haze of `0230` reads the scene at a corner of host pixels, an even number of pixels away, so it blends the dithered glass and hair like the full screen passes |
| `0235-d3d12-msaa-fill-at-1x.windows.patch` | windows | Iron Man 2 | Depth and stencil fills of a 4x alias are drawn into the 1x target that holds the memory, instead of copying the scene to 4x and back for every light. `gpu.d3d12.msaa_fill_at_1x=false` restores the copies |
| `0236-d3d12-float24-depth-only-shaders.windows.patch` | windows | Iron Man 2 | The built-in pixel shaders of `depth_float24_convert_in_pixel_shader` match the outputs of the translated vertex shaders, so depth-only pipelines can be created with it |
| `0237-d3d12-draw-flicker-log.windows.patch` | windows | Iron Man 2 | Opt-in `gpu.xenos.draw_flicker_log`: compares the draws of 24 consecutive frames and logs the ones that come and go or keep changing |
| `0238-d3d12-precise-vertex-depth.windows.patch` | windows | Iron Man 2 | `gpu.xenos.precise_vertex_depth` (on): vertex shaders that end in a matrix transform keep the rounding errors of depth and W, so nearly flush surfaces stop flickering |
| `0239-d3d12-resolve-copy-texture-regions.windows.patch` | windows | Iron Man 2 | `gpu.xenos.resolve_copy_texture_regions` (on): resolves into a part of a loaded texture are copied into it, and textures that differ only in mips share the base level by a copy, instead of loading whole textures again |
| `0240-d3d12-load-texture-regions.windows.patch` | windows | Iron Man 2 | With `gpu.xenos.resolve_copy_texture_regions`, parts of a texture that cannot be copied because of the channel order are loaded from the memory alone, and textures with mip levels take parts |
| `0241-d3d12-readback-unsampled-resolves.windows.patch` | windows | Iron Man 2 | `gpu.xenos.readback_resolve_unsampled` (on): small resolves no texture in use covers are read back a frame late, so the title can measure its exposure |
| `0242-d3d12-frame-capture.windows.patch` | windows | Iron Man 2 | Opt-in `gpu.xenos.frame_capture`: writes the registers and resolved images of single frames to files for offline analysis |
| `0243-resolve-fixed16-to-signed-integers.patch` | shared | Iron Man 2 | Resolves of `k_16_16` and `k_16_16_16_16` render targets to signed integers with an exponent bias of 10 keep their bits; the shadow maps lost all negative values and no shadows were visible |
| `0244-shadow-resolution.patch` | shared | Iron Man 2 | `gpu.xenos.shadow_resolution` (1 to 4): the shadow map blur and the jitter of the shadow lookup kept the width of the original 1024x1024 maps, which hid the detail of a scaled draw resolution; the setting narrows them, limited by the scale |
| `0245-d3d12-shadow-resolution.windows.patch` | windows | Iron Man 2 | Applies `0244` to the pixel shader constants on Direct3D 12 |
| `0246-vulkan-shadow-resolution.linux.patch` | linux | Iron Man 2 | Applies `0244` to the pixel shader constants on Vulkan |
| `0248-d3d12-frame-spike-log.windows.patch` | windows | Iron Man 2 | Opt-in `gpu.xenos.frame_spike_log`: writes frames that take much longer than usual to a file, with what the renderer waited for and what the system did |
| `0249-texture-cache-limit-scaled-images.patch` | shared | Iron Man 2 | `texture_cache_memory_limit_render_to_texture` is 96 MB instead of 24: at 3x the images of the title take 838 MB, above the soft limit and close to the hard one |
| `0250-d3d12-texture-heap-pool.windows.patch` | windows | Iron Man 2 | `gpu.d3d12.texture_heap_pool` (on): textures of the title are placed in heaps of 64 MB, as a committed resource took 0.42 ms to create and made frames uneven while textures were streamed |
| `0251-d3d12-shadow-map-speedup.windows.patch` | windows | Iron Man 2 | `gpu.xenos.shadow_map_speedup` (on): the 16 bit shadow maps are copied straight into the textures that sample them, layers of the stacked one included, and what the two draws that clear a map overwrite is not transferred first |
| `0252-d3d12-time-busy-frames.windows.patch` | windows | Iron Man 2 | While `gpu.xenos.frame_spike_log` records, the passes of frames that keep the graphics card busy for unusually long are timed |
| `0253-d3d12-specialized-effect-shaders.windows.patch` | windows | Iron Man 2 | `gpu.xenos.specialized_effect_shaders` (on): the shaders of fire, smoke and other effects are built for the kind of their textures, with the same results, instead of checking it in every sample |
| `0254-d3d12-resolve-copy-bands.windows.patch` | windows | Iron Man 2 | `gpu.xenos.resolve_copy_bands` (on): scene buffers resolved in bands are copied straight into their textures, and the memory of a resolve is written only for the rows that something else needs |
| `0255-d3d12-leave-unlit-pixels.windows.patch` | windows | Iron Man 2 | `gpu.xenos.leave_unlit_pixels` (on): the shaders of lights first check whether the light reaches a pixel and end there if it does not, with the same results |
| `0256-d3d12-keep-deferred-resolve-textures.windows.patch` | windows | any title | A texture that a deferred resolve is written to memory from is marked as used, so it is not destroyed while the GPU reads it |
| `0257-vulkan-keep-deferred-resolve-textures.linux.patch` | linux | any title | The same for Vulkan |
| `0258-d3d12-crash-pass-names.windows.patch` | windows | any title | The state of the GPU is logged when the presenter finds the device lost; `gpu.d3d12.crash_pass_names` (off) adds the names of the unfinished passes |
| `0259-d3d12-release-readback-buffers-after-use.windows.patch` | windows | any title | Readback buffers are released after the GPU finished with them, not while it may still copy to them, which hung it; `readback_resolve_unsampled` skips parts of atlases |

## Decisions per patch

The evidence cites the v0.13.1 files and functions and, when the port came from Crackdown, the patch and its analysis
there.

| v0.10 patch | Platform | Decision | v0.13.1 patch | Evidence |
| :--- | :--- | :--- | :--- | :--- |
| `0001-physical-release-order.patch` | shared | STILL_REQUIRED | `0001-physical-release-order.patch` | Same behavior as Crackdown 0003 (v0.10 diff differs only in comments/whitespace/order); reuses its v0.13 port |
| `0002-gpu-register-write-bulk-path.patch` | shared | UPSTREAM_PARTIAL | `0002-gpu-register-write-bulk-path.patch` | Reused Crackdown v0.13 0024-gpu-register-write-bulk-path.patch (IDENT): Partially absorbed. 33b6c1c writes type-0 packets as a register range with upstream `IsKnownRegister`; the patch keeps the `FromMem` context-range fast path [windows,linux] |
| `0003-gpu-waits-and-submissions.patch` | shared | UPSTREAM_PARTIAL | `0003-gpu-waits-and-submissions.patch` | Reused Crackdown v0.13 0019-command-processor-waits.patch (IDENT): Partially absorbed. c472de8, 4e4396f: WAIT_REG_MEM backs off between polls instead of sleeping `wait / 0x100` ms; the patch keeps `PollBackgroundWork` in the wait loop [windows,linux] |
| `0004-gpu-draw-path.patch` | shared | STILL_REQUIRED | `0004-gpu-draw-path.patch` | Reused Crackdown v0.13 0025-gpu-draw-path.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0005-render-target-transfer-performance.patch` | shared | STILL_REQUIRED | `0005-render-target-transfer-performance.patch` | Reused Crackdown v0.13 0030-render-target-transfer-performance.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0006-cpu-timers-and-waits.patch` | shared | REQUIRES_ADAPTATION | `0006-cpu-timers-and-waits.patch` | Ported in work/: timer and wait changes rebased onto the v0.13 kernel and base threading layout; no Crackdown equivalent [windows,linux] |
| `0007-render-target-stencil-regions.patch` | shared | STILL_REQUIRED | `0007-render-target-stencil-regions.patch` | Reused Crackdown v0.13 0031-render-target-stencil-regions.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0008-edram-dump-dirty-tiles.patch` | shared | STILL_REQUIRED | `0008-edram-dump-dirty-tiles.patch` | Reused Crackdown v0.13 0032-edram-dump-dirty-tiles.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0010-renderdoc-detect-loaded-only.patch` | shared | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0009-renderdoc-detect-loaded-only.patch (IDENT) ledger: f52b398e. Attach adds an ownership reference through GetModuleHandleExW or RTLD_NOLOAD and reports failure without loading RenderDoc. Close releases the referen |
| `0011-d3d12-submissions-and-occlusion.windows.patch` | windows | REQUIRES_ADAPTATION | `0011-d3d12-submissions-and-occlusion.windows.patch` | Ported in work/: D3D12 submission and occlusion changes rebased onto src/gpu/xenos/d3d12 (rexgpu-xenos-d3d12); no Crackdown equivalent [windows] |
| `0012-d3d12-render-target-transfers.windows.patch` | windows | STILL_REQUIRED | `0012-d3d12-render-target-transfers.windows.patch` | Reused Crackdown v0.13 0035-d3d12-render-target-transfers.windows.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows] |
| `0013-d3d12-stencil-regions.windows.patch` | windows | STILL_REQUIRED | `0013-d3d12-stencil-regions.windows.patch` | Reused Crackdown v0.13 0036-d3d12-stencil-regions.windows.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows] |
| `0014-d3d12-edram-dump-dirty-tiles.windows.patch` | windows | STILL_REQUIRED | `0014-d3d12-edram-dump-dirty-tiles.windows.patch` | Reused Crackdown v0.13 0037-d3d12-edram-dump-dirty-tiles.windows.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows] |
| `0015-windows-high-resolution-sleep.windows.patch` | windows | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0021-windows-high-resolution-sleep.windows.patch (IDENT) ledger: Class C: replaced. Compared source: base/threading_win.cpp SleepFor and AlertableSleep use a thread-local high-resolution waitable timer for duration minus a 25 |
| `0016-vulkan-submissions-and-occlusion.linux.patch` | linux | STILL_REQUIRED | `0016-vulkan-submissions-and-occlusion.linux.patch` | Reused Crackdown v0.13 0038-vulkan-submissions-and-occlusion.linux.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [linux] |
| `0017-vulkan-render-target-transfers.linux.patch` | linux | STILL_REQUIRED | `0017-vulkan-render-target-transfers.linux.patch` | Reused Crackdown v0.13 0039-vulkan-render-target-transfers.linux.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [linux] |
| `0018-vulkan-edram-dump-dirty-tiles.linux.patch` | linux | STILL_REQUIRED | `0018-vulkan-edram-dump-dirty-tiles.linux.patch` | Reused Crackdown v0.13 0040-vulkan-edram-dump-dirty-tiles.linux.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [linux] |
| `0019-linux-command-thread-wait.linux.patch` | linux | STILL_REQUIRED | `0019-linux-command-thread-wait.linux.patch` | Reused Crackdown v0.13 0027-linux-command-thread-wait.linux.patch (IDENT): Still required without changes. The worker loop is untouched upstream; only WAIT_REG_MEM changed [linux] |
| `0021-posix-wait-multiple-contention.linux.patch` | linux | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0028-posix-wait-multiple-contention.linux.patch (IDENT) ledger: Class C: replaced. Compared source: base/threading_posix.cpp WaitMultiple registers the calling thread's Waiter on every object, TryComplete locks the deduplica |
| `0022-resolve-copy-into-textures.patch` | shared | REQUIRES_ADAPTATION | `0022-resolve-copy-into-textures.patch` | Reused Crackdown v0.13 0041-resolve-copy-into-textures.patch (IDENT): Still required with adaptation. 79f3f99 adds `integer_scale_bits` to a texture binding; the resolve rebind now recomputes it after `SwapRedBlueSwizzle` [windows,linux] |
| `0023-d3d12-resolve-copy-into-textures.windows.patch` | windows | STILL_REQUIRED | `0023-d3d12-resolve-copy-into-textures.windows.patch` | Reused Crackdown v0.13 0042-d3d12-resolve-copy-into-textures.windows.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows] |
| `0024-vulkan-resolve-copy-into-textures.linux.patch` | linux | STILL_REQUIRED | `0024-vulkan-resolve-copy-into-textures.linux.patch` | Reused Crackdown v0.13 0043-vulkan-resolve-copy-into-textures.linux.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [linux] |
| `0025-wait-reg-mem-vblank-wake.patch` | shared | REQUIRES_ADAPTATION | `0025-wait-reg-mem-vblank-wake.patch` | Reused Crackdown v0.13 0020-wait-reg-mem-vblank-wake.patch (IDENT): Still required with adaptation. Composed with the upstream back-off of c472de8/4e4396f: the vblank-event wait applies only to long waits after 16 attempts with vsync on, otherwise `back_off()` [windows,linux] |
| `0026-vulkan-device-preference.patch` | shared | STILL_REQUIRED | `0026-vulkan-device-preference.patch` | Reused Crackdown v0.13 0011-vulkan-device-preference.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0027-d3d12-adapter-preference.windows.patch` | windows | STILL_REQUIRED | `0027-d3d12-adapter-preference.windows.patch` | Reused Crackdown v0.13 0010-d3d12-adapter-preference.windows.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows] |
| `0028-msaa-2x-host-log.patch` | shared | STILL_REQUIRED | `0028-msaa-2x-host-log.patch` | Reused Crackdown v0.13 0012-msaa-2x-host-log.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0029-ui-repaint-with-guest-frames.patch` | shared | STILL_REQUIRED | `0029-ui-repaint-with-guest-frames.patch` | Reused Crackdown v0.13 0023-ui-repaint-with-guest-frames.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0030-resolve-deferred-writeback.patch` | shared | STILL_REQUIRED | `0030-resolve-deferred-writeback.patch` | Reused Crackdown v0.13 0044-resolve-deferred-writeback.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0031-d3d12-resolve-deferred-writeback.windows.patch` | windows | STILL_REQUIRED | `0031-d3d12-resolve-deferred-writeback.windows.patch` | Reused Crackdown v0.13 0045-d3d12-resolve-deferred-writeback.windows.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows] |
| `0032-vulkan-resolve-deferred-writeback.linux.patch` | linux | STILL_REQUIRED | `0032-vulkan-resolve-deferred-writeback.linux.patch` | Reused Crackdown v0.13 0046-vulkan-resolve-deferred-writeback.linux.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [linux] |
| `0033-stop-title-threads.patch` | shared | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0008-stop-title-threads.patch (IDENT) ledger: Class C: replaced. Compared source: 0d31e7bf; kernel/process.cpp StopGuestThreads requests stop on every guest thread, resumes suspended ones, waits through Wai |
| `0034-spirv-texture-exp-adjust.linux.patch` | linux | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0013-spirv-texture-exp-adjust.linux.patch (IDENT) ledger: Confirmed upstream equivalence (71275d34). spirv_translator_fetch.cpp loads fetch constant word 3 as a signed int, extracts six signed bits at bit 13 with OpBit |
| `0035-cache-vulkan-swapchain-paint-pipeline.linux.patch` | linux | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0014-cache-vulkan-swapchain-paint-pipeline.linux.patch (IDENT) ledger: f52b398e. Caches the render pass format after successful creation and leaves failed creation eligible for retry. Compared source; runtime validation remains ope |
| `0039-lock-free-guest-clock.patch` | shared | UPSTREAM_EQUIVALENT | - | src/base/clock.cpp: seqlock TickState (ReadTickState pairs host tick with state inside the read section, RebaseTickStateLocked rebases at current guest time on ratio change); readers lock-free and monotonic; Crackdown 0068 same decision |
| `0040-d3d12-transfer-short-circuit.windows.patch` | windows | REQUIRES_ADAPTATION | `0040-d3d12-transfer-short-circuit.windows.patch` | No upstream short-circuit in PerformTransfersAndResolveClears; cvar ported to gpu.d3d12.transfer_short_circuit (REX_SETTING, hot reload), legacy alias kept |
| `0041-d3d12-sampler-memo.windows.patch` | windows | REQUIRES_ADAPTATION | `0041-d3d12-sampler-memo.windows.patch` | No upstream sampler memo in UpdateBindings; generation bumped on the same three fetch-constant write paths; anisotropic override read via GetGraphicsDriver().GetAnisotropicOverride(); setting gpu.d3d12.sampler_memo |
| `0042-shared-memory-fast-path.patch` | shared | REQUIRES_ADAPTATION | `0042-shared-memory-fast-path.patch` | No upstream lock-free validity; ported IM2 subset (AreRangesValidLockFree in RequestRanges + release store in OnPhysicalWrite) reusing Crackdown 0078 code; Crackdown expand-pages setting not taken (behavior change) |
| `0043-gpu-draw-state-memo.patch` | shared | STILL_REQUIRED | `0043-gpu-draw-state-memo.patch` | Reuses Crackdown 0080 v0.13 port (ownership memo in RenderTargetCache::Update, generation bumps); declares gpu.xenos.gpu_skip_unchanged_constant_writes shared for 0053/0193; IM2 description kept |
| `0044-d3d12-async-submission.windows.patch` | windows | STILL_REQUIRED | `0044-d3d12-async-submission.windows.patch` | Same behavior as Crackdown 0081 (v0.10 diff differs only in comments/whitespace/order); reuses its v0.13 port |
| `0045-imgui-mouse-cursors.patch` | shared | STILL_REQUIRED | `0045-imgui-mouse-cursors.patch` | Reused Crackdown v0.13 0084-imgui-mouse-cursors.patch (IDENT): Still required without changes. Context moved with the UI exclusive-input work (e6eb9e9); same change [windows,linux] |
| `0046-sdl-video-failure-guidance.linux.patch` | linux | STILL_REQUIRED | `0046-sdl-video-failure-guidance.linux.patch` | Reused Crackdown v0.13 0067-sdl-video-failure-guidance.linux.patch (SAMECHG): Still required without changes. No upstream change to the patched lines; rebased onto the new context [linux] |
| `0047-input-activity-callback.patch` | shared | REQUIRES_ADAPTATION | `0047-input-activity-callback.patch` | Reuses Crackdown 0094 v0.13 port: rex::hid::SetInputActivityCallback(PadDeviceID, bool synthetic, PadState); notify-on-change semantics unchanged; IM2 host callback must take the extra synthetic flag |
| `0048-gpu-side-effect-free-register-ranges.patch` | shared | REQUIRES_ADAPTATION | `0048-gpu-side-effect-free-register-ranges.patch` | Reused Crackdown v0.13 0079-gpu-side-effect-free-register-ranges.patch (IDENT): Still required with adaptation. Applies to the `FromMem` path that 0024 keeps; the type-0 path is upstream now [windows,linux] |
| `0049-d3d12-host-threads-avoid-cpu0.windows.patch` | windows | STILL_REQUIRED | `0049-d3d12-host-threads-avoid-cpu0.windows.patch` | Reused Crackdown v0.13 0083-d3d12-host-threads-avoid-cpu0.windows.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows] |
| `0050-draw-extent-scissor-signed-compare.patch` | shared | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0089-draw-extent-scissor-signed-compare.patch (IDENT) ledger: 653e7172. Both scissor edges are compared with a signed cast of the limit. Negative offsets do not falsely enter the unclipped draw branch. Compared source; run |
| `0051-inline-bit-scan-forward.patch` | shared | STILL_REQUIRED | `0051-inline-bit-scan-forward.patch` | Reused Crackdown v0.13 0097-inline-bit-scan-forward.windows.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0052-gpu-plugin-thinlto.windows.patch` | windows | STILL_REQUIRED | `0052-gpu-plugin-thinlto.windows.patch` | Same as Crackdown 0098 v0.13 port; context re-anchored (IM2 has no synchronization link at that point) |
| `0053-d3d12-unchanged-constant-writes.windows.patch` | windows | STILL_REQUIRED | `0053-d3d12-unchanged-constant-writes.windows.patch` | Reused Crackdown v0.13 0099-d3d12-unchanged-constant-writes.windows.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows] |
| `0054-texture-cache-resolve-target-index.patch` | shared | STILL_REQUIRED | `0054-texture-cache-resolve-target-index.patch` | Reused Crackdown v0.13 0154-texture-cache-resolve-target-index.linux.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0055-d3d12-per-draw-loops.windows.patch` | windows | STILL_REQUIRED | `0055-d3d12-per-draw-loops.windows.patch` | Reused Crackdown v0.13 0101-d3d12-per-draw-loops.windows.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows] |
| `0056-gpu-plugin-pgo.windows.patch` | windows | STILL_REQUIRED | `0056-gpu-plugin-pgo.windows.patch` | Reused Crackdown v0.13 0102-gpu-plugin-pgo.windows.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows] |
| `0057-local-user-display-names.patch` | shared | REQUIRES_ADAPTATION | `0057-local-user-display-names.patch` | Runtime plumbing reuses Crackdown 0151 v0.13 (kernel.local_player_N_name settings, XAMSettings, UserProfile::GetDisplayName/GetProfileID, XamUserGetName/GamerTag/SigninInfo); IM2 user_display_name.h kept verbatim (15 chars/15 bytes rules, AcceptUserDisplayNameEdit) in rex::xam |
| `0058-fpscr-host-init.patch` | shared | UPSTREAM_PARTIAL | `0058-fpscr-host-init.patch` | Upstream KernelThread::Execute calls fpscr.InitHost() before host_fn_ (covers the XThread::Execute hunk); SetCSR/LoadFromHost masking and FunctionDispatcher Run/RunInterrupt InitHost still required, reuses Crackdown 0110 v0.13 |
| `0059-kernel-release-object-leaks.patch` | shared | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0112-kernel-object-leaks-and-ob-ref.patch (IDENT) ledger: Class C: replaced by the v0.12 object table. Compared source: ObjectTable keeps a block address map (GetByAddress pins without reading guest memory) and a separ |
| `0060-filesystem-truncate-overwrites.patch` | shared | UPSTREAM_EQUIVALENT | - | src/filesystem/file_system.cpp replace() truncates in place and deletes only on failure (ACCESS_DENIED otherwise); HostNode::DeleteChildBacking and ContentManager delete verify not_found; XamContentCreate CREATE_ALWAYS/TRUNCATE_EXISTING return X_ERROR_ACCESS_DENIED when DeleteContent fails; CRT file module removed upstream (handle release obsolete) |
| `0061-xam-content-result-status.patch` | shared | UPSTREAM_EQUIVALENT | - | src/xam/xam_content.cpp and content_manager.cpp compare ToXResult(...) == X_ERROR_SUCCESS for create, thumbnail and header reads |
| `0062-xam-enumerate-zero-count.patch` | shared | UPSTREAM_EQUIVALENT | - | src/xam/xam_enum.cpp: XamEnumerate entry zero-initializes item_count; EnumerateItems reports the count only on X_ERROR_SUCCESS; Crackdown 0060 same decision (4756b076) |
| `0063-xma-context-guards.patch` | shared | STILL_REQUIRED | `0063-xma-context-guards.patch` | Reused Crackdown v0.13 0096-xma-context-stall-guards.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0064-kesave-restore-fpu-silent.patch` | shared | UPSTREAM_EQUIVALENT | - | src/kernel/xboxkrnl/xboxkrnl_threading.cpp implements KeSave/RestoreFloatingPointState with the DPC save area (FPRs + CSR), no stub log; Crackdown 0061 same decision (ded3f1e7) |
| `0065-utf8-path-cvars.patch` | shared | UPSTREAM_EQUIVALENT | - | ReXApp::SetupEnvironment removed; app.root/user_root/cache_root/title.game_root/update_root/metadata_root are Setting<std::filesystem::path> parsed by ParseSetting -> string::to_path (UTF-8 decode on Windows), src/base/settings/parse.cpp |
| `0067-excluded-audio-channels.patch` | shared | STILL_REQUIRED | `0067-excluded-audio-channels.patch` | Reused Crackdown v0.13 0004-excluded-audio-channels.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0068-xma-context-word-updates.patch` | shared | STILL_REQUIRED | `0068-xma-context-word-updates.patch` | Reused Crackdown v0.13 0007-xma-context-sync-fixes.patch (IDENT): Still required without changes. c170d3f adds `XMA_LOOP_DATA`/`SetLoopData` beside the patched lines; the change itself is unchanged [windows,linux] |
| `0069-xma-context-loop-layout-acquire-loads.patch` | shared | STILL_REQUIRED | `0069-xma-context-loop-layout-acquire-loads.patch` | Reused Crackdown v0.13 0050-xma-context-loop-layout-acquire-loads.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0070-sdl-audio-return-credit-on-failed-write.patch` | shared | STILL_REQUIRED | `0070-sdl-audio-return-credit-on-failed-write.patch` | Same behavior as Crackdown 0119 (v0.10 diff differs only in comments/whitespace/order); reuses its v0.13 port |
| `0071-audio-callback-pacing.patch` | shared | STILL_REQUIRED | `0071-audio-callback-pacing.patch` | Reused Crackdown v0.13 0051-audio-callback-pacing.patch (SAMECHG): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0072-xam-zero-size-profile-settings.patch` | shared | UPSTREAM_EQUIVALENT | - | include/rex/xam/user_profile.h Setting has virtual ~Setting() = default; src/xam/xam_user.cpp kBinary write zero-fills and copies only when ptr && size |
| `0073-vpkd3d128-in-place-source.patch` | shared | STILL_REQUIRED | `0073-vpkd3d128-in-place-source.patch` | Reused Crackdown v0.13 0005-vpkd3d128-in-place-source.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0074-vrsqrtefp-bit-exact-estimate.patch` | shared | STILL_REQUIRED | `0074-vrsqrtefp-bit-exact-estimate.patch` | Reused Crackdown v0.13 0052-vrsqrtefp-bit-exact-estimate.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0075-fused-vector-multiply-add.patch` | shared | UPSTREAM_PARTIAL | `0075-fused-vector-multiply-add.patch` | Upstream include/rex/ppc/fpu.h has the single-rounding (round-to-odd) vmaddfp/vnmsubfp/vmsum helpers behind vector_math kExact, default kFast; Crackdown 0095 v0.13 port selects kExact defaults (src/codegen/config.h), reused |
| `0076-codegen-vpku-saturate-in-temp.patch` | shared | UPSTREAM_FULL | - | Upstream 6319e23 is in v0.13.1: Build<PPC_INST_VPKUHUS>/<VPKUWUS> in src/codegen/builder/vector.cpp pack into VTemp then assign vD (same emitted code, plus VSCR saturation) |
| `0077-xam-profile-setting-type-from-id.patch` | shared | REQUIRES_ADAPTATION | `0077-xam-profile-setting-type-from-id.patch` | v0.13.1 xam_user.cpp still trusts setting.data.type; ported to Setting::Type::kDateTime/kUnset |
| `0078-xam-unset-title-setting-source-default.patch` | shared | REQUIRES_ADAPTATION | `0078-xam-unset-title-setting-source-default.patch` | v0.13.1 still uses is_set ternary for from; ProfileSettingSource ported to rex::xam::UserProfile |
| `0079-d3d12-per-draw-vertex-buffer-residency.windows.patch` | windows | REQUIRES_ADAPTATION | `0079-d3d12-per-draw-vertex-buffer-residency.windows.patch` | Crackdown v0.13 0134 reused; ShutdownContext/IssueDraw hunk re-anchored after IM2 0011/0041 |
| `0081-rexglue-vertex-fetch-zero-stride.patch` | shared | REQUIRES_ADAPTATION | `0081-rexglue-vertex-fetch-zero-stride.patch` | v0.13.1 translator still REX_ASSERTs equal/non-zero stride; ported to GetUcodeDataHash/u32 |
| `0082-posix-recompiled-module-library.linux.patch` | linux | UPSTREAM_FULL | - | src/kernel/module_registry.cpp uses DynamicLibrary::LoadNamed (src/base/library_name.cpp): adds lib prefix and .so, searches the rexbase library folder then the executable folder |
| `0083-recompiled-module-unload-key.patch` | shared | STILL_REQUIRED | `0083-recompiled-module-unload-key.patch` | Same behavior as Crackdown 0107 (v0.10 diff differs only in comments/whitespace/order); reuses its v0.13 port |
| `0084-heap-release-failure-address.patch` | shared | STILL_REQUIRED | `0084-heap-release-failure-address.patch` | Reuses Crackdown 0108 v0.13 port (failure address logging); also carries its out-of-bounds guard before indexing the page table (crash fix, returns false instead of UB) |
| `0085-xex-load-keeps-heap-regions.patch` | shared | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0109-xex-load-keeps-heap-regions.patch (IDENT) ledger: 23cf91e0, 099fafcd. No heap-wide reset. Load checks for an available image range and reserves only that image before decoding. Compared source; runtime validati |
| `0086-audio-unregister-waits-for-callback.patch` | shared | UPSTREAM_PARTIAL | `0086-audio-unregister-waits-for-callback.patch` | v0.13.1 APU guards register/submit/unregister bounds and wakes a parked worker in StopWorker; callback-exit wait and lock-free teardown reused from Crackdown v0.13 0122 |
| `0111-physical-heap-protect-and-watches.patch` | shared | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0111-physical-heap-protect-and-watches.patch (IDENT) ledger: 56cad34b, a2f7fc18, 34f99234. Prevalidates both heaps before invalidating watches, reconciles larger host pages and only restores writable guest-backed pages. T |
| `0113-gpu-device-loss-monitor.patch` | shared | STILL_REQUIRED | `0113-gpu-device-loss-monitor.patch` | Reused Crackdown v0.13 0113-gpu-device-loss-monitor.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0118-vulkan-device-lost-and-crash-guards.patch` | shared | STILL_REQUIRED | `0118-vulkan-device-lost-and-crash-guards.patch` | Reused Crackdown v0.13 0118-vulkan-device-lost-and-crash-guards.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0120-audio-sdl-device-sample-frames.patch` | shared | STILL_REQUIRED | `0120-audio-sdl-device-sample-frames.patch` | Reused Crackdown v0.13 0120-audio-sdl-device-sample-frames.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0123-xma-stream-packet-continuity.patch` | shared | STILL_REQUIRED | `0123-xma-stream-packet-continuity.patch` | Reused Crackdown v0.13 0123-xma-stream-packet-continuity.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0125-mmio-write-fault-callback-first.patch` | shared | REQUIRES_ADAPTATION | `0125-mmio-write-fault-callback-first.patch` | Crackdown v0.13 0125 reused; context re-anchored (IM2 lacks Crackdown read-page recovery) |
| `0132-guest-interrupt-lock-thread-state.patch` | shared | STILL_REQUIRED | `0132-guest-interrupt-lock-thread-state.patch` | Reused Crackdown v0.13 0132-guest-interrupt-lock-thread-state.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0133-texture-cache-raw-copies-and-lock-proofs.patch` | shared | UPSTREAM_EQUIVALENT | - | v0.13.1 TextureKey is trivially copyable (no user copy ops) and the global_lock proof parameters are gone; WatchCallback already marks invalidated_by_gpu [[maybe_unused]] |
| `0134-render-target-cache-init-order.patch` | shared | UPSTREAM_FULL | - | v0.13.1 RenderTargetCache initializes scales before draw_extent_estimator_ |
| `0135-xmemory-unused-host-page-parameter.patch` | shared | UPSTREAM_FULL | - | include/rex/kernel/heap.h IsHostPageWriteWatched has [[maybe_unused]] |
| `0136-runtime-config-by-field.patch` | shared | OBSOLETE | - | v0.13.1 codegen/rexglue tool no longer build a rex::RuntimeConfig |
| `0137-d3d12-heap-properties-full-initializers.windows.patch` | windows | UPSTREAM_FULL | - | d3d12_objects.h spells all D3D12_HEAP_PROPERTIES fields |
| `0138-d3d12-texture-load-slice-size-init.windows.patch` | windows | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0088-d3d12-texture-load-slice-size-init.windows.patch (SAMECHG) ledger: 653e7172. The renamed host_layer_size_base starts at zero in the pinned resident-memory load path. Compared source; runtime validation remains open. |
| `0139-d3d12-direct-resolve-unused-counters.windows.patch` | windows | STILL_REQUIRED | `0139-d3d12-direct-resolve-unused-counters.windows.patch` | Reused Crackdown v0.13 0090-d3d12-render-target-cache-unused-counters.windows.patch (SAMECHG): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows] |
| `0140-d3d12-command-processor-unused-names.windows.patch` | windows | UPSTREAM_FULL | - | no kQueryFinished capture; IssueSwap/LoadShader/IssueDraw parameters [[maybe_unused]] |
| `0141-d3d12-pipeline-cache-pessimizing-move.windows.patch` | windows | UPSTREAM_FULL | - | pipeline_cache.cpp assigns CreateDepthOnlyPixelShader() without std::move |
| `0142-self-suspend-guest-wait.patch` | shared | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0105-self-suspend-guest-wait.patch (SAMECHG) ledger: b0b39a81. SelfSuspend uses a stop-aware condition variable on both platforms and checks stop before and after the wait. SignalAndWait checks stop on each side a |
| `0143-guest-spinlock-title-termination.patch` | shared | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0106-guest-spinlock-title-termination.patch (SAMECHG) ledger: 5e5f7361. Kernel spin lock import checks for guest stop on failed acquire. Host teardown keeps its non-stoppable path. The guest CAS uses acquire ordering. Comp |
| `0144-xam-launch-title-owning-path.patch` | shared | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0086-xam-launch-title-owning-path.patch (SAMECHG) ledger: b025c4a8. The launch path is a std::string, including the result of joining a relative path to the loaded executable directory. Compared source; runtime validat |
| `0145-guest-fault-region-diagnostic.patch` | shared | REQUIRES_ADAPTATION | `0145-guest-fault-region-diagnostic.patch` | Crackdown v0.13 0063 reused without the [SAVE_CRASH] prefix and without Crackdown read-page recovery context; logs before kUnhandled in AccessViolationCallback |
| `0146-command-processor-wait-reg-mem-shutdown.patch` | shared | STILL_REQUIRED | `0146-command-processor-wait-reg-mem-shutdown.patch` | Same behavior as Crackdown 0127 (v0.10 diff differs only in comments/whitespace/order); reuses its v0.13 port |
| `0147-vsync-worker-one-vblank-per-wake.patch` | shared | UPSTREAM_PARTIAL | `0147-vsync-worker-one-vblank-per-wake.patch` | v0.13.1 DeliverVblanks caps catch-up at kMaxVblankCatchUp=4 then drops the backlog; IM2 keeps its validated one-per-wake by passing 1 |
| `0148-presenter-bounded-ui-tick-wait.windows.patch` | windows | REQUIRES_ADAPTATION | `0148-presenter-bounded-ui-tick-wait.windows.patch` | v0.13.1 presenter (src/gpu/xenos/host/presenter.cpp) still waits unbounded for the DXGI UI tick |
| `0149-pipeline-storage-pending-flush.patch` | shared | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0114-pipeline-storage-pending-flush.patch (SAMECHG) ledger: cdc0d042. Both writers take the mutex to consume flush flags and only wait if writes and both flushes are absent. Both flush on the next loop turn before examin |
| `0150-d3d12-fxaa-extreme-pipeline-check.windows.patch` | windows | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0146-d3d12-fxaa-extreme-pipeline-check.windows.patch (SAMECHG) ledger: Confirmed upstream equivalence. d3d12/command_processor.cpp creates fxaa_extreme_pipeline_ from kFXAAExtremeCS and the setup tests '!fxaa_extreme_pipeline_' (no |
| `0151-d3d12-device-lost-and-dred.windows.patch` | windows | REQUIRES_ADAPTATION | `0151-d3d12-device-lost-and-dred.windows.patch` | same change set as Crackdown 0115 (only hunk ordering differed); Crackdown v0.13 0115 reused, ShutdownContext and breadcrumb hunks re-anchored after IM2 0011/0079 |
| `0152-d3d12-vertex-fetch-and-3d-wrapper-safety.windows.patch` | windows | STILL_REQUIRED | `0152-d3d12-vertex-fetch-and-3d-wrapper-safety.windows.patch` | Same behavior as Crackdown 0116 (v0.10 diff differs only in hunk order); reuses its v0.13 port |
| `0153-vulkan-vram-fallback-and-device-fault.patch` | shared | STILL_REQUIRED | `0153-vulkan-vram-fallback-and-device-fault.patch` | Same behavior as Crackdown 0117 (v0.10 diff differs only in hunk order); reuses its v0.13 port |
| `0154-d3d12-scaled-buffer-and-view-size-guards.windows.patch` | windows | STILL_REQUIRED | `0154-d3d12-scaled-buffer-and-view-size-guards.windows.patch` | same change set as Crackdown 0144 (hunk ordering only); Crackdown v0.13 0144 reused unchanged |
| `0155-d3d12-scaled-mip-copy-extent.windows.patch` | windows | STILL_REQUIRED | `0155-d3d12-scaled-mip-copy-extent.windows.patch` | Reused Crackdown v0.13 0145-d3d12-scaled-mip-copy-extent.windows.patch (SAMECHG): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows] |
| `0156-sdl-input-hotplug-and-rumble-safety.patch` | shared | STILL_REQUIRED | `0156-sdl-input-hotplug-and-rumble-safety.patch` | Same behavior as Crackdown 0147 (v0.10 diff differs only in hunk order); reuses its v0.13 port |
| `0157-xdbf-bounds-validation.patch` | shared | STILL_REQUIRED | `0157-xdbf-bounds-validation.patch` | Same behavior as Crackdown 0150 (v0.10 diff differs only in comments/whitespace/order); reuses its v0.13 port |
| `0158-profile-and-content-atomic-io.patch` | shared | UPSTREAM_PARTIAL | `0158-profile-and-content-atomic-io.patch` | v0.13.1 retries host replaces with unique temp names and waits for content installs; write-through and content name checks kept via Crackdown v0.13 0149 (same change set as IM2 0158) |
| `0159-xam-read-profile-settings-null-ids.patch` | shared | REQUIRES_ADAPTATION | `0159-xam-read-profile-settings-null-ids.patch` | v0.13.1 XamUserReadProfileSettingsEx still reads setting_ids without a null check; moved to src/xam/xam_user.cpp |
| `0160-posix-private-guest-memory-unlink.linux.patch` | linux | UPSTREAM_PARTIAL | `0160-posix-private-guest-memory-unlink.linux.patch` | Reused Crackdown v0.13 0128-posix-private-guest-memory-unlink.linux.patch (SAMECHG): Partially absorbed. c26ba91 unlinks the shared memory name on macOS only; the patch adds the Linux branch [linux] |
| `0161-codegen-vcmpbfp-nan-bounds.patch` | shared | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0129-codegen-vcmpbfp-nan-bounds.patch (SAMENAME) ledger: Confirmed upstream equivalence (ab61f2e6). Build<PPC_INST_VCMPBFP> in src/codegen/builder/vector.cpp emits the same code as the original delta: andnot(cmple(a,b |
| `0162-codegen-srad-sraw-carry-shift-all.patch` | shared | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0130-codegen-srad-sraw-carry-shift-all.patch (SAMENAME) ledger: Confirmed upstream equivalence (02a002f8). Build<PPC_INST_SRAD> and Build<PPC_INST_SRAW> in src/codegen/builder/logical.cpp emit the same lines as the original: |
| `0163-codegen-fctid-saturate-2p63.patch` | shared | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0131-codegen-fctid-saturate-2p63.patch (SAMECHG) ledger: Confirmed upstream equivalence (c9f19382). Both fctid and fctidz forms in src/codegen/builder/floating_point.cpp emit '(f64 >= 0x1p63) ? LLONG_MAX' like the ori |
| `0164-thread-priority-header.patch` | shared | REQUIRES_ADAPTATION | `0164-thread-priority-header.patch` | v0.13.1 has no audio worker priority raise; helper moved to private src/kernel/audio_thread_priority.h (rex::kernel); Crackdown 0121 uses kHighest and guest priority mapping, not IM2's time-critical Windows-only raise |
| `0165-thread-priority-audio.patch` | shared | REQUIRES_ADAPTATION | `0165-thread-priority-audio.patch` | raise moved to kernel APU::WorkerMain (v0.13 APU owns the guest callback worker) |
| `0166-thread-priority-xma.patch` | shared | REQUIRES_ADAPTATION | `0166-thread-priority-xma.patch` | raise moved to kernel XMADecoder::WorkerThreadMain |
| `0167-posix-wait-multiple-event-driven.linux.patch` | linux | UPSTREAM_FULL | - | Not carried: v0.13.1 contains the change. Crackdown 0124-posix-wait-multiple-event-driven.linux.patch (IDENT) ledger: Class C: replaced. Compared source: no missed wakeup, the sequence is read after registration and before the state check, every Signal path wakes registered wai |
| `0168-write-watch-fault-poll-for-global-lock.patch` | shared | STILL_REQUIRED | `0168-write-watch-fault-poll-for-global-lock.patch` | Reused Crackdown v0.13 0126-write-watch-fault-poll-for-global-lock.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows,linux] |
| `0169-wait-reg-mem-and-vblank-helpers.patch` | shared | OBSOLETE | - | testability-only refactor; v0.13.1 already extracts vblank scheduling into src/gpu/xenos/vblank_pacing.h (one-per-wake kept by 0147) and rewrote the WAIT_REG_MEM loop with back-off; IM2 tests mirror the semantics instead of including SDK private headers |
| `0170-fence-wait-slices.patch` | shared | UPSTREAM_EQUIVALENT | - | v0.13.1 Vulkan CheckSubmissionFence and both submission trackers already wait in device-loss-checked slices and never report a failed wait as completion; the AwaitFence template was a testability refactor |
| `0171-d3d12-fence-wait-slices.windows.patch` | windows | REQUIRES_ADAPTATION | `0171-d3d12-fence-wait-slices.windows.patch` | v0.13.1 D3D12 CheckSubmissionFence still treats WAIT_FAILED as completion; AwaitFenceEvent ported without the shared template (D3D12 tracker already correct upstream) |
| `0172-gpu-performance-helpers.patch` | shared | REQUIRES_ADAPTATION | `0172-gpu-performance-helpers.patch` | only behavior change ported (empty guest range overlaps nothing in render_target/cache.cpp); header extraction for tests is obsolete against v0.13.1 (deferred resolves already leave the list before materializing) |
| `0173-vulkan-per-draw-vertex-buffer-residency.windows.patch` | windows | STILL_REQUIRED | `0173-vulkan-per-draw-vertex-buffer-residency.windows.patch` | Reused Crackdown v0.13 0137-vulkan-per-draw-vertex-buffer-residency.linux.patch (SAMECHG): Still required without changes. No upstream change to the patched lines; rebased onto the new context [windows] |
| `0174-d3d12-gpu-performance-helpers.windows.patch` | windows | REQUIRES_ADAPTATION | `0174-d3d12-gpu-performance-helpers.windows.patch` | bounded async submission (16, released by device loss) ported onto the v0.13 async submission thread; SamplerMemo refactor dropped (0041 memo kept inline) |
| `0175-vulkan-per-draw-vertex-buffer-residency.linux.patch` | linux | STILL_REQUIRED | `0175-vulkan-per-draw-vertex-buffer-residency.linux.patch` | Reused Crackdown v0.13 0137-vulkan-per-draw-vertex-buffer-residency.linux.patch (SAMECHG): Still required without changes. No upstream change to the patched lines; rebased onto the new context [linux] |
| `0176-d3d12-present-latency-wait.windows.patch` | windows | STILL_REQUIRED | `0176-d3d12-present-latency-wait.windows.patch` | same behavior as Crackdown 0103 (IM2 only extracted the constants for tests); Crackdown v0.13 0103 reused |
| `0177-presenter-output-fit-helper.patch` | shared | UPSTREAM_PARTIAL | `0177-presenter-output-fit-helper.patch` | v0.13.1 already extracts the fit into src/gpu/xenos/host/present_policy.h ComputePresentRect; only the 64-bit safe-area products are ported |
| `0178-internal-render-scale.patch` | shared | STILL_REQUIRED | `0178-internal-render-scale.patch` | same behavior as Crackdown 0047 (IM2 only moved the arithmetic into render_scale.h for tests); Crackdown v0.13 0047 reused |
| `0179-d3d12-internal-render-scale.windows.patch` | windows | STILL_REQUIRED | `0179-d3d12-internal-render-scale.windows.patch` | same behavior as Crackdown 0048; Crackdown v0.13 0048 reused |
| `0180-vulkan-internal-render-scale.linux.patch` | linux | STILL_REQUIRED | `0180-vulkan-internal-render-scale.linux.patch` | Reused Crackdown v0.13 0049-vulkan-internal-render-scale.linux.patch (SAMENAME): Still required without changes. No upstream change to the patched lines; rebased onto the new context [linux] |
| `0181-render-target-diagnostics.patch` | shared | REQUIRES_ADAPTATION | `0181-render-target-diagnostics.patch` | opt-in diagnostics ported: setting gpu.xenos.render_target_diagnostics, private diagnostics.h, RenderTargetCache members using xenos::RegisterFile/ResolveRequest |
| `0182-d3d12-render-target-diagnostics.windows.patch` | windows | REQUIRES_ADAPTATION | `0182-d3d12-render-target-diagnostics.windows.patch` | D3D12 Resolve calls the protected LogResolveDiagnostics after GetResolveInfo |
| `0183-vulkan-render-target-diagnostics.linux.patch` | linux | REQUIRES_ADAPTATION | `0183-vulkan-render-target-diagnostics.linux.patch` | src/gpu/xenos/vulkan/render_target_cache.cpp Resolve calls LogResolveDiagnostics after draw_state::GetResolveInfo (pair of 0182) |
| `0184-sdl-unmapped-controller-diagnostics.patch` | shared | UPSTREAM_PARTIAL | `0184-sdl-unmapped-controller-diagnostics.patch` | v0.13.1 SDL3 driver warns on unmapped joysticks and reads the mappings path as UTF-8 without throwing; per-GUID dedup with GUID/VID:PID and file-name-only logging (no user folder) ported to src/hid/sdl3/sdl3_input_driver.cpp |
| `0185-input-rumble-follows-active-pad.patch` | shared | REQUIRES_ADAPTATION | `0185-input-rumble-follows-active-pad.patch` | v0.13.1 InputSystem::SetVibration still drives every pad of the user; routing to the active device ported as State::RouteVibrationLocked with re-routing in GetState |
| `0186-rexruntime-export-sdl-gamepad-api.windows.patch` | windows | OBSOLETE | - | v0.13.1 runtime links SDL3 as the shared SDL3.dll staged next to the host (rexglue_target.cmake), so host and runtime share one SDL instance without re-exports |
| `0187-ui-frame-pacing-and-first-present-show.patch` | shared | ARCHITECTURE_CONFLICT | - | v0.13.1 presenter has no UI repaint scheduler and windows are created by the SDL3 UI driver; the launcher becomes a rex::ui::IDialog paced host-side (Crackdown launcher_pacing.h LauncherFramePacer + launcher_startup.h WindowRevealController), so ui_frame_rate_limit/window_show_after_first_present move to the host |
| `0188-d3d12-ui-present-timing.windows.patch` | windows | ARCHITECTURE_CONFLICT | - | depends on 0187 NoteUIPresentCall; frame timing moves to the host dialog loop with 0187 |
| `0189-vulkan-ui-present-timing.linux.patch` | linux | ARCHITECTURE_CONFLICT | - | depends on 0187 NoteUIPresentCall; frame timing moves to the host dialog loop with 0187 (pair of 0188) |
| `0190-display-configuration-generation.patch` | shared | OBSOLETE | - | SDL3 is one shared SDL3.dll in v0.13.1; the host counts SDL_EVENT_DISPLAY_* with its own SDL_AddEventWatch (Crackdown host links SDL3::SDL3-shared) |
| `0191-xam-content-replace-keeps-previous.patch` | shared | REQUIRES_ADAPTATION | `0191-xam-content-replace-keeps-previous.patch` | v0.13 VFS: MountEntry.write_failed flag set by HostProvider (write/SetLength/open-for-write/truncate/create/move); ContentManager ReplaceContent/ReleaseRootForReplace/AbandonReplace/ReleasePackage under RankedMutex with deferred warnings; CreateContentAt keeps the on-disk case; manifest-installed and disabled content keep delete+create |
| `0192-vulkan-occlusion-query-end-pairing.linux.patch` | linux | REQUIRES_ADAPTATION | `0192-vulkan-occlusion-query-end-pairing.linux.patch` | Ported in work/: AbandonActiveOcclusionQuery ends the query in the open submission; BEGIN writes zero sample counts; END pairs with any active query [linux] |
| `0193-vulkan-unchanged-constant-writes.linux.patch` | linux | STILL_REQUIRED | `0193-vulkan-unchanged-constant-writes.linux.patch` | Reused Crackdown v0.13 0139-vulkan-unchanged-constant-writes.linux.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [linux] |
| `0194-vulkan-float-constant-runs.linux.patch` | linux | STILL_REQUIRED | `0194-vulkan-float-constant-runs.linux.patch` | Reused Crackdown v0.13 0140-vulkan-float-constant-runs.linux.patch (IDENT): Still required without changes. No upstream change to the patched lines; rebased onto the new context [linux] |
| `0195-vulkan-index-buffer-binding-memo.linux.patch` | linux | STILL_REQUIRED | `0195-vulkan-index-buffer-binding-memo.linux.patch` | Same behavior as Crackdown 0141 (v0.10 diff differs only in comments/whitespace/order); reuses its v0.13 port |
| `0196-vulkan-pipeline-cache-validated-persistence.linux.patch` | linux | REQUIRES_ADAPTATION | `0196-vulkan-pipeline-cache-validated-persistence.linux.patch` | Ported in work/: VXPC blob (pipeline_cache_blob.h, CRC) and driver VkPipelineCache with pipelineCacheUUID; v0.13 has no driver pipeline cache persistence [linux] |
| `0197-vulkan-2-10-10-10-exact-render-target-format.linux.patch` | linux | REQUIRES_ADAPTATION | `0197-vulkan-2-10-10-10-exact-render-target-format.linux.patch` | Ported in work/: VulkanSettings exact_2_10_10_10 (gpu.vulkan, kInitOnly) selects A2B10G10R10_UNORM_PACK32; legacy name vulkan_2_10_10_10_exact aliased host-side [linux] |
| `0198-shader-storage-validation.patch` | shared | REQUIRES_ADAPTATION | `0198-shader-storage-validation.patch` | moved to src/gpu/xenos/shader_storage_validation.h, namespace rex::gpu::shader_storage, rex types; PipelineStorageEntryCount takes u64 (v0.13 GetStorageFileSize) |
| `0199-d3d12-shader-storage-integrity.windows.patch` | windows | REQUIRES_ADAPTATION | `0199-d3d12-shader-storage-integrity.windows.patch` | v0.13 platform::ReadStorageFile/GetStorageFileSize/ResetStorageFile storage API |
| `0200-vulkan-shader-storage-integrity.linux.patch` | linux | REQUIRES_ADAPTATION | `0200-vulkan-shader-storage-integrity.linux.patch` | Ported in work/: Vulkan counterpart of 0199 on src/gpu/xenos/vulkan/pipeline_cache.cpp using shader_storage_validation.h [linux] |
| `0201-presenter-spatial-upscalers.patch` | shared | REQUIRES_ADAPTATION | `0201-presenter-spatial-upscalers.patch` | Decided by the user: preserved. Reimplemented on the v0.13.1 single-effect presenter: five gpu.xenos present_* settings, GuestOutputPaintConfig effect and parameters, GetGuestOutputPaintFlow chain on top of ComputePresentRect (presenter.h, presenter.cpp, xenos_settings.h); FFX constants reused from v0.10 |
| `0202-d3d12-presenter-spatial-upscalers.windows.patch` | windows | REQUIRES_ADAPTATION | `0202-d3d12-presenter-spatial-upscalers.windows.patch` | Preserved: D3D12 intermediate-texture chain (d3d12_presenter.h/.cpp), FidelityFX d3d12_5_1 bytecode from v0.10 with v0.13.1 symbol names; builds as rexgpu-xenos-d3d12 |
| `0203-vulkan-presenter-spatial-upscalers.linux.patch` | linux | REQUIRES_ADAPTATION | `0203-vulkan-presenter-spatial-upscalers.patch` | Preserved: Vulkan intermediate image chain with its own render pass, framebuffer and descriptor sets (vulkan_presenter.h/.cpp), FidelityFX SPIR-V from v0.10; nis falls back to fsr |
| `0204-d3d12-presenter-nvidia-image-scaling.windows.patch` | windows | REQUIRES_ADAPTATION | `0204-d3d12-presenter-nvidia-image-scaling.windows.patch` | Preserved: NVIDIA Image Scaling compute passes with UAV intermediates and bilinear tail, NIS 1.0.3 sources and cs_5_1 bytecode from v0.10; falls back to fsr when the pipelines cannot be created |
