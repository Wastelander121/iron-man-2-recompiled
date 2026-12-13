# Release packages

The version is the `project(iron_man_2 VERSION x.y.z)` line in `CMakeLists.txt`. Nothing is built, published or uploaded by the scripts below.

## Windows

```powershell
.\tools\package-release.ps1 -BuildDir <Release build folder>
.\tools\release-check.ps1 -ReleasePath <folder or zip>
```

`tools\package-release.ps1` packages an existing Release build as `dist\IronMan2Recompiled-v<version>-windows-x64.zip` with its `.zip.sha256`. It:

- stages in a temporary folder of its own, never in `dist`;
- ships `iron_man_2.exe`, `trg-updater.exe`, the runtime stamp `rexruntime-patch.txt` and every Release module of the active ReXGlue stack, each the file installed in `tools\rexglue\win-amd64`;
- refuses game files, saves, logs, dumps, symbols, caches, development DLLs, local paths, a program built with updater test overrides and notices that lack the miniz license or the MinGW-w64 runtime notices;
- requires `iron_man_2.exe` and `trg-updater.exe` to have ASLR and DEP and to carry the product name, file description, original file name and the project version in their version information. Neither program is code-signed;
- verifies the extracted ZIP;
- swaps the ZIP and its hash in together;
- leaves the released files in `dist\IronMan2Recompiled-v<version>-windows-x64-clean` for inspection. A folder that holds `user_data`, `game`, `logs` or `settings.toml` is never deleted, and `dist\IronMan2Recompiled-v<version>-windows-x64` is never touched.

`tools\release-check.ps1` runs only the verification.

### Build hardening

The programs are built by Clang targeting the Microsoft ABI and linked with `lld-link`. Host code on Windows and Linux is compiled with `-fstack-protector-strong`; the recompiled guest code and the ReXGlue runtime libraries are not. The `IM2_UPDATE_TEST*` variables that redirect the updater for manual testing are compiled only into non-Release configurations, and both release checks refuse a program that contains them.

### Runtime modules

The ReXGlue v0.13.1 runtime is modular. The module list comes from one place, `SDK_WINDOWS_MODULES` (minus `SDK_RELEASE_OMITS`) in `patches/<active stack>/baseline.env`. CMake compiles it into the updater (`cmake/Sdk.cmake`, `src/runtime_package.cpp`), and `tools\rexruntime-patch.ps1` (`Get-RuntimeDllNames`) gives it to staging, packaging and the content scanner. Today it is `rexbase`, `rexppc`, `rexkernel`, `rexxam`, `rexxbdm`, `rexapp`, `rexfilesystem`, `rexapu`, `rexhid`, `rexui`, `rexgpu`, `rexgpu-xenos-null`, `rexgpu-xenos-vulkan`, `rexgpu-xenos-d3d12`, `rexapu-sdl3`, `rexhid-sdl3`, `rexui-sdl3`, `rexhid-xinput` and `SDL3`, each as a `.dll`.

A package is refused when:

- a module or the stamp is missing;
- a module is not the file whose SHA-256 the stamp records (a stock, stale or foreign build);
- `iron_man_2.exe` was not built against the stamp's fingerprint (`inputs_sha256`);
- it carries a development module (`rd`, `d`), any other DLL, or a file of the v0.10 runtime (`rexruntime.dll`, `rexgpu-xenos.dll`).

The scanner and the updater apply the same rules.

The modules also need the Microsoft Visual C++ 2015-2022 runtime (x64), which Windows usually already has. The package does not include it.

## Updates and the v0.10 runtime

The updater of a modular build installs only a package that passes the rules above. In the same transaction it removes `rexruntime.dll` and `rexgpu-xenos.dll` when an older install still has them. That transaction keeps a backup, writes a journal line and can roll back or recover after an interruption. A rollback or recovery puts the whole previous install back, the removed files included.

The updater never removes any other DLL, and never touches `user_data`, saves, profiles, achievements, settings, logs, Bug Report history, receipts or the game files.

A launcher built on the v0.10 runtime cannot install a modular package. It looks for `rexruntime.dll` and `rexgpu-xenos.dll` in the package and stops with "The update does not contain rexruntime.dll." before it changes anything. Its checks are not relaxed for this, and the package does not carry stand-in copies of those files. Moving from such a build is manual:

1. Close the game and the launcher.
2. Download the ZIP and its `.zip.sha256` from the release page. Check that `Get-FileHash -Algorithm SHA256 <zip>` prints the hash in the `.sha256` file.
3. Extract the ZIP. Copy the contents of its `IronMan2Recompiled-v<version>-windows-x64` folder over the installation, replacing the files with the same names.
4. Optionally delete `rexruntime.dll` and `rexgpu-xenos.dll` from the installation. The modular runtime never loads them, and the next automatic update removes them with a backup.

`user_data`, `logs`, `settings.toml` and the installed game are not in the package, so they stay as they are.

## Linux

Build first with `bash tools/build.sh release` (see [building.md](building.md)). `tools/package-linux.sh` then builds `IronMan2Recompiled-v<version>-x86_64.AppImage` and `<name>.AppImage.sha256`, also swapped in together. `tools/check-appdir.sh` checks the AppDir, and `tools/check-glibc-baseline.sh` checks the glibc 2.31 baseline.

The AppImage carries the licenses and `README.txt` (from `packaging/linux/README.txt`, with the version filled in) under `usr/share/doc/iron_man_2`; the AppDir check requires them.

The AppDir policy refuses any temporary development marker and has no exception; the Release configuration carries no
development-only diagnostics.

### AppImage runtime

The runtime at the front of the AppImage is built by `tools/build-appimage-runtime.sh` from `AppImage/type2-runtime` tag `20251108` (commit `dd6cebedcbddde9c82f89b011e8e1d40b6e43868`), this project's `0001-extract-and-run-when-fuse-fails.patch`, the Alpine 3.21.0 mini root file system (SHA-256 in `baseline.env`) and the Alpine packages listed in `patches/appimage-runtime/alpine-packages.lock`. The lock names every installed package with its version and apk checksum (150 packages: `clang19` 19.1.4-r0, `gcc` 14.2.0-r4, `musl` 1.2.5-r12, `zlib` 1.4-r0, `zstd` 1.6.0-r1, `mimalloc2` 2.1.7-r0, `binutils` 2.43.1-r3 and their dependencies). The build installs exactly those versions before upstream's script runs and stops when the installed set differs from the lock. libfuse 3.15.0 and squashfuse 0.5.2 are downloaded by upstream's script against pinned SHA-256 values.

The runtime's SHA-256 is pinned in `baseline.env` (`RUNTIME_SHA256`) and is checked again on the finished AppImage: every byte of the runtime in front of the SquashFS, except the `.digest_md5` section appimagetool writes, must be the pinned one.

The pin is `f6a411db17a61755fac2a3048e3a429e499f640796241ff753ac8ec56b862cad` (reproduced by four builds). It replaces `9e458da0e30e2dd06a206af0f345d98a872bf7c1ce69eba31d44e139488e4ab8`, which the AppImages of the other projects still carry. Both runtimes come from the same upstream commit and patch with clang 19.1.4 and gcc 14.2.0; they differ only in the static libraries Alpine 3.21 supplied at the time (zlib 1.3.2 and zstd 1.5.6 in the old one, zlib 1.4 and zstd 1.6.0 now), and the mirror no longer serves the old package versions, so the old runtime cannot be rebuilt. Both start the payload the same way with gzip and zstd SquashFS images: mounted read-only through FUSE, with `APPIMAGE_EXTRACT_AND_RUN`, with the FUSE mount refused (the extract fallback), and through the `$APPIMAGE` relaunch. If Alpine removes a locked package version, the build stops at the lock until the new set is reviewed and the lock and the pin are updated on purpose.

## Status

The v0.1.0 packages are built from complete Release builds through the scripts above. The AppImage is built on Ubuntu 20.04 (glibc 2.31) from the 100-patch Linux series, passes `tools/check-appdir.sh` and carries the pinned runtime; its programs and libraries need at most `GLIBC_2.30`, `GLIBCXX_3.4.32` and `CXXABI_1.3.13`, and the bundled libstdc++ is used only on systems with an older one.

The SHA-256 of each current package is listed in `.github/release-notes-v0.1.0.md`. Both packages are checked headlessly only: the game has not been played from the AppImage, and nothing has been run on a Steam Deck. The modular package rules, the update from a v0.10 layout and its rollback are tested on synthetic packages and installs only (`-Group UpdaterHardening`, `-Group BuildTestReleaseHardening`).
