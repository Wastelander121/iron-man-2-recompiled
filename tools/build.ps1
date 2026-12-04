<#
.SYNOPSIS
  Builds out\build\win-amd64-<config>\iron_man_2.exe with Visual Studio's clang++, CMake and Ninja. Only -Run starts it.

.DESCRIPTION
  Prepares whatever is pending, in order: the pinned ReXGlue SDK, the patched runtime and GPU plugin, the codegen input
  read from the local game media, and the recompiled guest sources. Nothing is redone when its stamp is current.
  The game media for codegen comes from tools\local\dev-media.txt or IM2_DEV_ISO. It is a development input only:
  players install from the launcher and never need any of this.

.EXAMPLE
  .\tools\build.ps1          # incremental build only
  .\tools\build.ps1 -Run     # build, then start the launcher

Exit codes: 0 success, 1 configure, build or runtime check failed, 2 a prerequisite is missing or unsupported.
#>
param(
    [ValidateSet('RelWithDebInfo', 'Release')][string]$Config = 'RelWithDebInfo',
    [ValidateRange(0, 128)][int]$Jobs = 0,
    [string]$SdkZip,
    [string]$TrgDir,
    [switch]$Run
)
$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path -LiteralPath (Split-Path $PSScriptRoot -Parent)).ProviderPath
. (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
. (Join-Path $PSScriptRoot 'build-common.ps1')
. (Join-Path $PSScriptRoot 'codegen-inputs.ps1')

$TrgRevision = 'b384a28c712c9320eea8f9d50639dec49981b6c1'
$TrgUrl = 'https://github.com/TekRantGaming/trg-launcher.git'

function Stop-Build([int]$Code, [string]$Message) {
    Write-Host ''
    Write-Host "ERROR: $Message" -ForegroundColor Red
    exit $Code
}

function Find-TrgLauncher {
    $own = Join-Path $Root 'third_party/trg-launcher'
    $sibling = Join-Path (Split-Path -Parent $Root) 'tmnt-turtles-in-time-reshelled-recompiled/third_party/trg-launcher'
    $candidates = @($TrgDir, $own, $sibling) | Where-Object { $_ }
    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath (Join-Path $candidate 'CMakeLists.txt') -PathType Leaf) {
            return (Resolve-Path -LiteralPath $candidate).ProviderPath
        }
    }
    if ($TrgDir) { throw "TRG Launcher not found at $TrgDir" }
    Write-Host "Fetching TRG Launcher $($TrgRevision.Substring(0, 7)) into third_party\trg-launcher..."
    $target = Confirm-LocalPath $Root $own
    Invoke-Native 'TRG Launcher clone' { git clone --quiet $TrgUrl $target }
    Invoke-Native 'TRG Launcher checkout' { git -C $target checkout --quiet $TrgRevision }
    return $target
}

function Get-Xex {
    $xex = Confirm-LocalPath $Root (Join-Path $Root $CodegenXex)
    if (-not (Test-Path -LiteralPath $xex -PathType Leaf)) {
        Write-Host 'Preparing the codegen input from the local game media...'
        & (Join-Path $PSScriptRoot 'prepare-media.ps1') -Jobs $Jobs
    }
    if (-not (Test-Path -LiteralPath $xex -PathType Leaf)) { throw "Missing $CodegenXex after media preparation." }
    if ((Get-FileSha256 $xex) -ne (Get-GameIdentity $Root).XexSha256) { throw "Unsupported XEX SHA-256: $xex" }
}

function Test-GameConfiguration($Toolchain) {
    $cache = Read-CMakeCache $build
    $graph = Join-Path $build 'build.ninja'
    if (-not (Test-Path -LiteralPath $graph -PathType Leaf) -or (Test-BuildGraphRunsCodegen $build)) { return $false }
    if ([IO.File]::GetLastWriteTimeUtc((Join-Path $Root 'CMakePresets.json')) -gt [IO.File]::GetLastWriteTimeUtc($graph)) {
        return $false
    }
    if ((Find-ForeignTool $build) -or "$($cache['CMAKE_MAKE_PROGRAM'])".Replace('/', '\') -ne $Toolchain.Ninja) { return $false }
    $expected = @{
        CMAKE_GENERATOR = 'Ninja'
        CMAKE_BUILD_TYPE = $Config
        CMAKE_HOME_DIRECTORY = $Root
        IM2_BUILD_LAUNCHER = 'ON'
        IM2_REQUIRE_GUEST = 'ON'
        IM2_TRG_LAUNCHER_DIR = $trg
        IM2_REXGLUE_SDK_DIR = $sdk
        rexglue_DIR = Join-Path $sdk 'lib/cmake/rexglue'
        BUILD_TESTING = 'OFF'
    }
    foreach ($key in $expected.Keys) {
        if ("$($cache[$key])".Replace('/', '\') -ne "$($expected[$key])".Replace('/', '\')) { return $false }
    }
    return "$($cache['CMAKE_LINKER'])".Replace('/', '\') -eq $Toolchain.LldLink -and
        (Test-CMakeCacheTool $cache $build 'C' $Toolchain.Clang) -and
        (Test-CMakeCacheTool $cache $build 'CXX' $Toolchain.ClangXX)
}

function Assert-TrgRevision([string]$Path) {
    $safe = $Path.Replace('\', '/')
    $head = & git.exe -c "safe.directory=$safe" -C $Path --no-optional-locks rev-parse HEAD
    if ($LASTEXITCODE -or $head -ne $TrgRevision) { throw "TRG Launcher at $Path must match $TrgRevision." }
    $changes = & git.exe -c "safe.directory=$safe" -c core.excludesFile= -C $Path --no-optional-locks diff --no-ext-diff --no-textconv --name-only HEAD --
    if ($LASTEXITCODE -or $changes) { throw "TRG Launcher at $Path could not be verified as unmodified." }
}

try {
    $trg = Find-TrgLauncher
} catch {
    Stop-Build 2 $_.Exception.Message
}

$preset = 'win-amd64-' + $Config.ToLowerInvariant()
$sdk = Join-Path $Root 'tools/rexglue/win-amd64'
$build = Confirm-LocalPath $Root (Join-Path $Root "out/build/$preset")
$exe = Join-Path $build 'iron_man_2.exe'
$jobPlan = Get-BuildJobLimit -RequestedJobs $Jobs -AvailableMemoryMB (Get-AvailableMemoryMB) -EnvOverride "$($env:IM2_BUILD_JOBS)"

try {
    $setup = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot 'setup-sdk.ps1'))
    if ($SdkZip) { $setup += @('-SdkZip', (Resolve-Path -LiteralPath $SdkZip).ProviderPath) }
    if (-not (Test-Path -LiteralPath (Join-Path $sdk 'lib/cmake/rexglue/rexglueConfig.cmake') -PathType Leaf)) {
        $shell = (Get-Process -Id $PID).Path
        Invoke-Native 'SDK setup' { & $shell @setup }
    } else {
        Write-Host "ReXGlue SDK $((Read-RuntimeBaseline).SDK_VERSION): current"
    }
    Update-PatchedRuntime $sdk $jobPlan.Jobs
    Get-Xex
    & (Join-Path $PSScriptRoot 'codegen.ps1') -IfNeeded
} catch {
    Stop-Build 1 $_.Exception.Message
}

try { $toolchain = Get-BuildToolchain } catch { Stop-Build 2 $_.Exception.Message }
$savedEnv = Save-BuildEnvironment
$failure = $null
try {
    Import-BuildEnvironment $toolchain
    Push-Location -LiteralPath $Root
    try {
        if (Test-GameConfiguration $toolchain) {
            Assert-TrgRevision $trg
            Write-Host 'Game CMake configuration: current'
        } else {
            $configure = @('--preset', $preset, '-DIM2_BUILD_LAUNCHER=ON', '-DIM2_REQUIRE_GUEST=ON', "-DIM2_TRG_LAUNCHER_DIR=$trg",
                "-DIM2_REXGLUE_SDK_DIR=$sdk", '-DBUILD_TESTING=OFF', "-DCMAKE_MAKE_PROGRAM=$($toolchain.Ninja)")
            # Tools found at the first configure stay cached, so a MinGW/MSYS cache is configured afresh; build outputs stay.
            $foreign = Find-ForeignTool $build
            if ($foreign) {
                Write-Host "Game CMake cache uses MinGW/MSYS tools; configuring it afresh with Visual Studio Clang:`n  $foreign"
                $configure = @('--fresh') + $configure
            }
            Invoke-Native 'Game configure' { & $toolchain.CMake @configure }
        }
        Write-Host "Building Iron Man 2 $Config ($($jobPlan.Jobs) compile job(s), $($jobPlan.Source))..."
        Invoke-Native 'Game build and runtime staging' {
            & $toolchain.CMake --build $build --target iron_man_2_ready --parallel $jobPlan.Jobs
        }
    } finally {
        Pop-Location
    }
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Build output is missing $exe" }
    $stagingIssues = @(Test-StagedRuntime $sdk $build $Config)
    if ($stagingIssues.Count) {
        Sync-StagedRuntime $sdk $build $Config
        $stagingIssues = @(Test-StagedRuntime $sdk $build $Config)
        if ($stagingIssues.Count) { throw ($stagingIssues -join "`n") }
    }
} catch {
    $failure = $_.Exception.Message
} finally {
    Restore-BuildEnvironment $savedEnv
}
if ($failure) { Stop-Build 1 $failure }

Write-Host ''
Write-Host '===================================================='
Write-Host ' BUILD SUCCESSFUL'
Write-Host '===================================================='
Write-Host "  $exe"
Write-Host ''
if (-not $Run) { exit 0 }

$running = Get-Process -Name 'iron_man_2' -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe }
if ($running) {
    Write-Warning "iron_man_2.exe is already running (PID $($running.Id -join ', ')); not starting another copy."
    exit 0
}
Write-Host 'Starting the launcher:'
Write-Host "  $exe"
Write-Host "  working directory: $build"
Write-Host "  logs: $(Join-Path $build 'logs')"
Start-Process -FilePath $exe -WorkingDirectory $build -WindowStyle Normal
exit 0
