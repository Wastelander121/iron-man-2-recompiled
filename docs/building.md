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

`ACTIVE_SDK_STACK` currently names `rexglue-sdk-v0.13`, and the patched 0.13.1 SDK is installed in `tools/rexglue/win-amd64`. The migration is still in progress: the host is being ported to the 0.13.1 API, the Linux scripts build the modular stack but have only been checked on fixtures, and the game has not been built or validated on 0.13.1. The 0.10.0 installation is kept in `tools/rexglue/win-amd64-0.10.0`; returning to it also means restoring the sources, selector, runtime, GPU plugin, settings, generated code, stamps and ABI together (see the ledger's Rollback section). The state, the decision for every patch and the open work are in [rexglue-v0.13-migration-ledger.md](rexglue-v0.13-migration-ledger.md).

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

The Linux package is assembled with `tools/package-linux.sh` and checked with `tools/check-appdir.sh` before publication. The Linux build has not been compiled or run yet. See [release.md](release.md).

## Tests

See [testing.md](testing.md).
