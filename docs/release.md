# Release packages

The version is the `project(iron_man_2 VERSION x.y.z)` line in `CMakeLists.txt`. Nothing is built, published or uploaded by the scripts below.

## Windows

```powershell
.\tools\package-release.ps1 -BuildDir <Release build folder>
.\tools\release-check.ps1 -ReleasePath <folder or zip>
```

`tools\package-release.ps1` packages an existing Release build as `dist\IronMan2Recompiled-v<version>-windows-x64.zip` with its `.zip.sha256`. It:

- checks the Release runtime against the patch series;
- ships `iron_man_2.exe`, `trg-updater.exe`, the runtime stamp `rexruntime-patch.txt` and every Release module of the active ReXGlue stack, each the file installed in `tools\rexglue\win-amd64`;
- refuses game files, saves, logs, dumps, symbols, caches, development DLLs and local paths;
- verifies the extracted ZIP;
- swaps the ZIP and its hash in together.

`tools\release-check.ps1` runs only the verification.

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

`tools/package-linux.sh` builds `IronMan2Recompiled-v<version>-x86_64.AppImage` and `<name>.AppImage.sha256`, also swapped in together. `tools/check-appdir.sh` checks the AppDir, and `tools/check-glibc-baseline.sh` checks the glibc 2.31 baseline.

## Status

Packaging has not yet been run with a complete Release build, and Linux packaging has not been run. The modular package rules, the update from a v0.10 layout and its rollback are tested on synthetic packages and installs only (`-Group UpdaterHardening`, `-Group BuildTestReleaseHardening`).
