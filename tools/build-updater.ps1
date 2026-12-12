<#
.SYNOPSIS
  Builds the release update helper, trg-updater.exe, with MSYS2 CLANG64. Local only.
.DESCRIPTION
  Compiles IM2_UPDATER_HELPER_SOURCES (cmake\Launcher.cmake) with the MSYS2 CLANG64 clang++ and LLD into a static
  libc++ helper that loads only Windows' own DLLs, including the Windows UCRT, as the Odin Sphere Leifthrasir PC helper
  is built. It keeps the project's version resource, the asInvoker manifest, -fstack-protector-strong, ASLR and DEP.
  The debug information is split into trg-updater.debug; the executable keeps only a .gnu_debuglink to it.
  tools\package-release.ps1 ships this build; the CMake trg-updater target stays for development and the tests.
  Objects are built one at a time in a temporary folder; only the files this script writes are replaced in -OutDir.
.PARAMETER OutDir
  The output folder below out\ (default: out\build\trg-updater-clang64).
.EXAMPLE
  .\tools\build-updater.ps1
#>
param(
    [string]$OutDir = 'out\build\trg-updater-clang64'
)
$ErrorActionPreference = 'Stop'

$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'release-check.ps1')

# Runs a toolchain program; any warning fails the build.
function Invoke-Clang64Tool([string]$Tool, [string[]]$Arguments) {
    $saved = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $output = @(& $Tool @Arguments 2>&1 | ForEach-Object { "$_" }) } finally { $ErrorActionPreference = $saved }
    $code = $LASTEXITCODE
    foreach ($line in $output) { Write-Host $line }
    if ($code -ne 0) { throw "$(Split-Path -Leaf $Tool) failed with exit code $code" }
    if ($output -match '\bwarning\b') { throw "$(Split-Path -Leaf $Tool) reported warnings" }
}

$Out = Confirm-LocalPath (Join-Path $Root 'out') $(if ([IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path $Root $OutDir })
$bin = Get-Clang64Bin
$cxx = Join-Path $bin 'clang++.exe'
$windres = Join-Path $bin 'llvm-windres.exe'
$objcopy = Join-Path $bin 'llvm-objcopy.exe'
$objdump = Join-Path $bin 'llvm-objdump.exe'
$nm = Join-Path $bin 'llvm-nm.exe'
$lld = Join-Path $bin 'ld.lld.exe'
foreach ($tool in $cxx, $windres, $objcopy, $objdump, $nm, $lld) {
    if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) { throw "Missing $tool (pacman -S mingw-w64-clang-x86_64-toolchain)" }
}

$version = Get-ReleaseVersion $Root
$launcherCmake = [IO.File]::ReadAllText((Join-Path $Root 'cmake\Launcher.cmake'))
if ($launcherCmake -notmatch 'im2_add_version_resource\(trg-updater\s+"([^"]+)"\)') { throw 'The trg-updater file description was not found in cmake\Launcher.cmake' }
$description = $Matches[1]
$sources = @(Get-UpdaterHelperSources $Root)
$rootForward = $Root.Replace('\', '/')
$manifest = Join-Path $Root 'packaging\windows\trg-updater.manifest'
$compileFlags = @('-O2', '-g', '-DNDEBUG', '-std=c++23', '-fstack-protector-strong', '-Wall', '-Wextra',
    "-fmacro-prefix-map=$rootForward/=", "-fdebug-prefix-map=$rootForward/=", '-DIM2_UPDATER_HELPER_BUILD=1', '-I', "$rootForward/src")
$linkFlags = @('-O2', '-g', '-mwindows', '-static', '-fstack-protector-strong', '-fuse-ld=lld', '-Wl,--no-insert-timestamp')
$libraries = @('-lshell32')

$Scratch = New-BuildScratch
$savedPath = $env:PATH
Push-Location $Scratch
try {
    $env:PATH = "$bin;$env:PATH"
    $compiler = @(& $cxx --version)
    $linker = @(& $lld --version)[0]
    $libcxx = (& $cxx '-print-file-name=libc++.a').Replace('/', '\')
    Write-Host "Update helper: $($compiler[0]), $($compiler[1]); $linker"
    New-Item -ItemType Directory 'obj' | Out-Null

    $rc = [IO.File]::ReadAllText((Join-Path $Root 'packaging\windows\iron_man_2_version.rc.in'))
    $rc = $rc.Replace('@IM2_VERSION_COMMA@', ($version.Replace('.', ',') + ',0')).Replace('@PROJECT_VERSION@', $version).
        Replace('@IM2_FILE_DESCRIPTION@', $description).Replace('@IM2_INTERNAL_NAME@', 'trg-updater')
    $rc += "`n1 24 `"$($manifest.Replace('\', '/'))`"`n"
    [IO.File]::WriteAllText((Join-Path $Scratch 'trg-updater.rc'), $rc, (New-Object Text.UTF8Encoding $false))
    Invoke-Clang64Tool $windres @('--no-preprocess', '-O', 'coff', '-i', 'trg-updater.rc', '-o', 'obj/trg-updater.res.o')

    $objects = @('obj/trg-updater.res.o')
    foreach ($source in $sources) {
        $object = 'obj/' + [IO.Path]::GetFileName($source) + '.o'
        Invoke-Clang64Tool $cxx ($compileFlags + @('-c', "$rootForward/$source", '-o', $object))
        $objects += $object
    }
    Invoke-Clang64Tool $cxx ($linkFlags + $objects + @('-o', 'obj/trg-updater.exe') + $libraries)
    Invoke-Clang64Tool $objcopy @('--only-keep-debug', 'obj/trg-updater.exe', 'trg-updater.debug')
    Invoke-Clang64Tool $objcopy @('--strip-all', '--add-gnu-debuglink=trg-updater.debug', 'obj/trg-updater.exe', 'trg-updater.exe')

    $helper = Join-Path $Scratch 'trg-updater.exe'
    $problems = @(Get-UpdaterHelperProblems $helper $objdump) + @(Get-ProgramHardeningProblems $helper)
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($helper)
    if ($info.ProductName -ne 'Iron Man 2 Recompiled' -or $info.ProductVersion -ne $version -or $info.FileVersion -ne $version -or
        $info.OriginalFilename -ne 'trg-updater.exe' -or $info.FileDescription -ne $description) { $problems += "trg-updater.exe does not carry the version information of $version" }
    $guarded = @($objects | Where-Object { & $nm --undefined-only $_ | Select-String -SimpleMatch '__stack_chk_fail' -Quiet })
    if (-not $guarded.Count) { $problems += 'trg-updater.exe has no stack protector' }
    if ($problems.Count) { foreach ($problem in $problems) { Write-Host "  $problem" -ForegroundColor Red }; throw 'trg-updater.exe is not fit for release' }

    $imports = @(& $objdump -p $helper | ForEach-Object { if ($_ -match 'DLL Name:\s*(\S+)') { $Matches[1] } })
    $hash = Get-FileSha256 $helper
    $record = @(
        "trg-updater.exe $version"
        "sha256: $hash"
        "compiler: $cxx"
        "  $($compiler[0])"
        "  $($compiler[1])"
        "linker: $lld"
        "  $linker"
        "libc++: $libcxx (static)"
        "stack protector: $($guarded.Count) of $($objects.Count - 1) objects reference __stack_chk_fail"
        "compile: $($compileFlags -join ' ')"
        "link: $($linkFlags -join ' ') $($libraries -join ' ')"
        "imports: $($imports -join ', ')"
        'sources:'
    ) + @(foreach ($source in $sources) { "  $(Get-FileSha256 (Join-Path $Root $source))  $source" })

    [IO.Directory]::CreateDirectory($Out) | Out-Null
    foreach ($leaf in 'trg-updater.exe', 'trg-updater.debug') {
        $target = Join-Path $Out $leaf
        Assert-PlainPath $target
        [IO.File]::Copy((Join-Path $Scratch $leaf), $target, $true)
    }
    [IO.File]::WriteAllText((Join-Path $Out 'trg-updater.build.txt'), (($record -join "`n") + "`n"), (New-Object Text.UTF8Encoding $false))
} finally {
    $env:PATH = $savedPath
    Pop-Location
    Remove-BuildScratch $Scratch
}
foreach ($line in $record) { Write-Host $line }
Write-Host "Built $(Join-Path $Out 'trg-updater.exe') ($($imports.Count) Windows DLLs imported, no debug sections)"
Write-Host "Debug information: $(Join-Path $Out 'trg-updater.debug') (not packaged)"
