# Building

This flow is for maintainers only. It is independent of the installation a player makes from the launcher.

## Windows

In a Windows terminal with Visual Studio 2022 (C++ x64 and Clang):

```powershell
.\tools\build.ps1
```

The command runs whatever is pending, in order:

1. The ReXGlue SDK
2. The runtime and the GPU plugin, with the project's patch series
3. The codegen input
4. The recompiled game code
5. The incremental build
6. The runtime verification

Nothing is redone while its stamp is current. The number of jobs follows the CPU and free RAM; `IM2_BUILD_JOBS` or `-Jobs` overrides it.

| Exit code | Meaning |
| ---: | --- |
| 0 | Success |
| 1 | Configuration, build or verification failure |
| 2 | Missing or unsupported prerequisite |

### Codegen input

The codegen input is `default.xex` from the original disc. Set the path to your ISO once in `tools\local\dev-media.txt`, or in the `IM2_DEV_ISO` variable. The local file is not versioned. `build.ps1` extracts and verifies the XEX into `game\xex` when it is missing.

## ReXGlue SDK stacks

The ReXGlue patch stack is selected by `ACTIVE_SDK_STACK` in `patches/rexglue-sdk-stack.env`, the only place that selects it. It is read by `tools/rexruntime-patch.ps1` and `tools/rexglue-stack.sh`.

| Stack | SDK | Folder |
| --- | --- | --- |
| `rexglue-sdk` | ReXGlue 0.10.0 | `patches/rexglue-sdk` |
| `rexglue-sdk-v0.13` | ReXGlue 0.13.1 | `patches/rexglue-sdk-v0.13` |

CMake can report the 0.13.1 SDK as `0.13.0`, depending on the tags of the source checkout it was built from; the pinned commit identifies it (see the ledger).

`ACTIVE_SDK_STACK` currently names `rexglue-sdk-v0.13`, and the patched 0.13.1 SDK is installed in `tools/rexglue/win-amd64`. The host, the launcher, the Windows and Linux Release builds and the packages of v0.1.0 are built on 0.13.1. The 0.10.0 installation is kept in `tools/rexglue/win-amd64-0.10.0`; returning to it also means restoring the sources, selector, runtime, GPU plugin, settings, generated code, stamps and ABI together (see the ledger's Rollback section). The state, the decision for every patch and the open work are in [rexglue-v0.13-migration-ledger.md](rexglue-v0.13-migration-ledger.md).

## Application icon

`packaging/icons/app-icon.svg` is the source of the Windows `.ico` and the Linux PNG files, which are checked in. After changing it, regenerate them with `python tools/make-app-icon.py`, which rasterizes the SVG with a headless Microsoft Edge.

## CPU requirements

The minimum CPU is x86-64 with SSE4.2 and POPCNT (x86-64-v2, Nehalem and Bulldozer or newer). AVX2 is not required:

- The runtime and the GPU plugin are built for x86-64-v2.
- The host code and the recompiled game code are built for SSE4.1.
- The FMA3 path of `vmaddfp` is used only when both the CPU and the operating system report it.
- The MSVC standard library linked into the runtime selects AVX paths at run time through CPUID. This was checked by static analysis of the debug runtime, not by running it.

The diagnostic report lists the CPU features (`Runtime CPU features`). A CPU without these features has not been tested, and there is no check before the runtime loads: the Windows loader opens the runtime DLLs before any game code runs.

`tools\check-cpu-baseline.ps1 -Binary <dll> -Strict` and `tools\check-guest-symbols.ps1` run the CPU baseline and guest symbol checks manually.

## Linux

The Linux build runs on Linux x86_64 in the Ubuntu 20.04 (glibc 2.31) environment that `sudo bash tools/setup-linux-build-env.sh` prepares (LLVM 20, CMake, Ninja, the SDL backends, PipeWire and libdecor). Before the first build:

1. Extract the official `rexglue-sdk-0.13.1-linux-amd64.zip` into `tools/rexglue/linux-amd64`. Its SHA-256 is listed in the [migration ledger](rexglue-v0.13-migration-ledger.md).
2. Copy `generated/` from a Windows checkout where `tools\codegen.ps1` ran. Codegen runs on Windows only. `tools/check-guest-code.sh` compares the copy with the record that codegen wrote (`generated/codegen-inputs.stamp`), so stale or edited sources are refused. The XEX is not needed on Linux.

Then:

```bash
bash tools/build.sh            # out/build/linux-amd64-relwithdebinfo
bash tools/build.sh release    # out/build/linux-amd64-release, the build tools/package-linux.sh packages
```

`tools/build.sh` is the counterpart of `tools\build.ps1`, and nothing is started:

- it builds the patched runtime and the Vulkan GPU plugin with `tools/build-patched-rexruntime.sh` when they are not current (this needs git and network the first time);
- it checks the generated code;
- it finds the TRG Launcher checkout (`IM2_TRG_DIR`, `third_party/trg-launcher`, the sibling checkout, or a clone of the pinned revision);
- it configures the preset and builds `iron_man_2_ready`.

`IM2_BUILD_JOBS` limits the compile jobs. Exit codes: 0 success, 1 a configure, build or runtime check failed, 2 a missing prerequisite.

Notes from building on Ubuntu 20.04 (glibc 2.31) under WSL 2:

- Work on the distro's own file system (for example a copy of the repository under `~`), not on `/mnt/<drive>`: the Windows drive is slow for a build and its CRLF checkout makes Git report the TRG Launcher checkout as modified. Point `IM2_TRG_DIR` at a clean clone of the pinned revision when that happens.
- `tools/build-patched-rexruntime.sh` replaces the SDK zip's `libSDL3.so*` and `libSDL3rd.so*` copies with the rebuilt SDL3 libraries (the stock files need glibc 2.38) and `--check` refuses a stale copy. The `TracyClient` module is built for development configurations and omitted from `Release` (`SDK_RELEASE_OMITS`).
- The SDK's PowerPC assembler and `rexglue` need glibc 2.34 and 2.38 or newer, so the PowerPC instruction tests are configured only where they start. They are development tools: the game's requirement stays glibc 2.31.

The package is assembled with `tools/package-linux.sh` and checked with `tools/check-appdir.sh` before publication. Both Linux configurations were compiled and linked on Ubuntu 20.04; neither has been started, so nothing here claims that the game runs on Linux. See [release.md](release.md).

## Tests

See [testing.md](testing.md).
