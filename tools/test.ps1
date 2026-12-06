[CmdletBinding()]
param(
    [ValidateSet('All', 'Installer', 'XDVDFS', 'InstallBuildDiagnostics', 'Icons', 'Media', 'Runtime', 'Worker', 'BringUp', 'Launcher', 'Sdk', 'Codegen', 'Environment', 'Incremental', 'OfflineSave', 'RuntimeMemory', 'GpuStability', 'AudioXma', 'CrashDiagnostics', 'CpuRuntime', 'GpuPerformance', 'DisplayTiming', 'InputController', 'LauncherParity', 'LauncherRobustness', 'SavesProfilesAchievements', 'UpdaterHardening')]
    [string]$Group = 'All',
    [string]$BuildDir,
    [string]$Iso,
    [string]$SdkDir,
    [string]$TrgDir
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$Results = [System.Collections.Generic.List[object]]::new()

function Invoke-Check([string]$Name, [scriptblock]$Body) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    Write-Host "== $Name"
    $status = 'PASS'
    try {
        & $Body
    } catch {
        Write-Host $_.Exception.Message -ForegroundColor Red
        $status = 'FAIL'
    }
    $clock.Stop()
    $Results.Add([pscustomobject]@{ Check = $Name; Status = $status; Seconds = [Math]::Round($clock.Elapsed.TotalSeconds, 2) })
}

$InstallerLabel = if ($Group -eq 'XDVDFS') { '^xdvdfs$' } else { '^installer$' }
$CompiledGroups = @(
    @{ Groups = 'Installer', 'XDVDFS'; Check = 'Installer and XDVDFS'; Target = 'iron_man_2_installer_group'; Label = $InstallerLabel; Runtime = $false }
    @{ Groups = @('InstallBuildDiagnostics'); Check = 'Install source formats, build and content diagnostics, locators, import gate and Bug Report section'; Target = 'iron_man_2_install_build_diagnostics_group'; Label = '^install-build-diagnostics$'; Runtime = $false }
    @{ Groups = @('Icons'); Check = 'Launcher icons and Play gate'; Target = 'iron_man_2_icons_group'; Label = '^(icons|gate)$'; Runtime = $false }
    @{ Groups = @('OfflineSave'); Check = 'Offline save, profile and achievement persistence'; Target = 'iron_man_2_offline_save_group'; Label = '^(offline-save|profile|achievement)$'; Runtime = $true }
    @{ Groups = @('RuntimeMemory'); Check = 'Runtime memory and physical heap stress'; Target = 'iron_man_2_runtime_memory_group'; Label = '^runtime-memory$'; Runtime = $true }
    @{ Groups = @('GpuStability'); Check = 'GPU stability tests'; Target = 'iron_man_2_gpu_stability_group'; Label = '^gpu-stability$'; Runtime = $true }
    @{ Groups = @('AudioXma'); Check = 'Audio XMA tests'; Target = 'iron_man_2_audio_xma_group'; Label = '^audio-xma$'; Runtime = $true }
    @{ Groups = @('CrashDiagnostics'); Check = 'Crash diagnostics tests'; Target = 'iron_man_2_crash_diagnostics_group'; Label = '^crash-diagnostics$'; Runtime = $true }
    @{ Groups = @('CpuRuntime'); Check = 'CPU runtime, synchronization and PowerPC instruction tests'; Target = 'iron_man_2_cpu_runtime_group'; Label = '^cpu-runtime$'; Runtime = $true }
    @{ Groups = @('GpuPerformance'); Check = 'GPU performance, register, EDRAM and submission tests'; Target = 'iron_man_2_gpu_performance_group'; Label = '^gpu-performance$'; Runtime = $true }
    @{ Groups = @('DisplayTiming'); Check = 'Frame pacing, presentation and display settings tests'; Target = 'iron_man_2_display_timing_group'; Label = '^display-timing$'; Runtime = $true }
    @{ Groups = @('InputController'); Check = 'Controls, keyboard remapping, controller database and cursor tests'; Target = 'iron_man_2_input_controller_group'; Label = '^input-controller$'; Runtime = $true }
    @{ Groups = @('LauncherParity'); Check = 'Launcher pages, settings, graphics card, Skip intro and in-game readouts'; Target = 'iron_man_2_launcher_parity_group'; Label = '^launcher-parity$'; Runtime = $true }
    @{ Groups = @('LauncherRobustness'); Check = 'Launcher pacing, first frame, graphics detection and recovery, displays, placement, F11 and lifecycle'; Target = 'iron_man_2_launcher_robustness_group'; Label = '^launcher-robustness$'; Runtime = $true }
    @{ Groups = @('SavesProfilesAchievements'); Check = 'Saves, sign-in, profile settings, achievements, user_data migration and offline services'; Target = 'iron_man_2_saves_profiles_achievements_group'; Label = '^saves-profiles-achievements$'; Runtime = $true }
    @{ Groups = @('UpdaterHardening'); Check = 'Updater releases, checksums, downloads, ZIP safety, install transaction, recovery and helper'; Target = 'iron_man_2_updater_hardening_group'; Label = '^updater-hardening$'; Runtime = $true }
)
$Selected = @($CompiledGroups | Where-Object { $Group -eq 'All' -or $_.Groups -contains $Group })
$ReadMedia = $Group -eq 'Media' -or ($Iso -and $Group -in 'All', 'Installer', 'XDVDFS')
$CTest = $null

if ($Selected.Count -or $ReadMedia) {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    . (Join-Path $PSScriptRoot 'build-common.ps1')
    . (Join-Path $PSScriptRoot 'test-build.ps1')
    Invoke-Check 'Test configuration, runtime staging and incremental build' {
        $script:BuildDir = Resolve-TestBuildDir $Root $BuildDir
        $targets = @($Selected | ForEach-Object { $_.Target })
        if ($ReadMedia) { $targets += 'iron_man_2_installer_tests' }
        $script:CTest = Invoke-TestBuild $Root $script:BuildDir ($targets | Select-Object -Unique) (@($Selected | Where-Object { $_.Runtime }).Count -gt 0)
    }
}

foreach ($entry in $Selected) {
    Invoke-Check $entry.Check {
        if (-not $CTest) { throw 'Not run: the test build did not succeed.' }
        & $CTest --test-dir $BuildDir -L $entry.Label --output-on-failure --parallel 1 --no-tests=error
        if ($LASTEXITCODE) { throw "CTest exited with $LASTEXITCODE" }
    }
}

if ($ReadMedia) {
    Invoke-Check 'Original disc metadata and executable fingerprint' {
        if (-not $CTest) { throw 'Not run: the test build did not succeed.' }
        if (-not $Iso) { throw 'Pass -Iso for the read-only source check.' }
        $name = if ($env:OS -eq 'Windows_NT') { 'iron_man_2_installer_tests.exe' } else { 'iron_man_2_installer_tests' }
        & (Join-Path $BuildDir $name) --validate-source (Resolve-Path -LiteralPath $Iso).Path
        if ($LASTEXITCODE) { throw "ISO validation exited with $LASTEXITCODE" }
    }
}

if ($Group -in 'All', 'Runtime', 'CpuRuntime', 'GpuPerformance', 'DisplayTiming', 'InputController', 'LauncherParity', 'LauncherRobustness', 'SavesProfilesAchievements', 'UpdaterHardening') {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    Invoke-Check 'ReXGlue patch inventory' {
        $baseline = Read-RuntimeBaseline
        if ($baseline.SDK_COMMIT -cnotmatch '^[0-9a-f]{40}$') { throw 'Invalid SDK commit' }
        $inventory = @(Get-Content -LiteralPath (Join-Path $RuntimePatchDir 'patches.txt') |
            Where-Object { $_ -notmatch '^\s*(#|$)' } | ForEach-Object {
                $fields = $_.Trim() -split '\s+'
                if ($fields.Count -lt 2) { throw "Invalid patch row: $_" }
                [pscustomobject]@{ Name = $fields[0]; Platforms = $fields[1] -split ',' }
            })
        foreach ($platform in 'windows', 'linux') {
            $actual = @((Get-RuntimePatchFiles $platform) | ForEach-Object Name)
            $listed = @($inventory | Where-Object { $_.Platforms -contains $platform } | ForEach-Object Name)
            if (($actual -join ',') -cne ($listed -join ',')) { throw "Patch order or platform differs for $platform" }
            Write-Host "$platform series: $($actual.Count) patches"
        }
    }

    $sdkPlatform = if ($env:OS -eq 'Windows_NT') { 'win-amd64' } else { 'linux-amd64' }
    $sdkDir = Join-Path $Root "tools/rexglue/$sdkPlatform"
    if (Test-Path -LiteralPath $sdkDir -PathType Container) {
        Invoke-Check 'Installed runtime, GPU plugin and fingerprint' {
            if ($env:OS -eq 'Windows_NT') {
                $hostPath = (Get-Process -Id $PID).Path
                & $hostPath -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build-patched-rexruntime.ps1') -Check
            } else {
                & bash (Join-Path $PSScriptRoot 'build-patched-rexruntime.sh') --check $sdkDir
            }
            if ($LASTEXITCODE) { throw "Runtime verification exited with $LASTEXITCODE" }
        }
    } else {
        Write-Host 'The project SDK is absent. Installed artifacts could not be checked.'
        $Results.Add([pscustomobject]@{ Check = 'Installed runtime, GPU plugin and fingerprint'; Status = 'NOT RUN'; Seconds = 0 })
    }
}

if ($Group -eq 'CpuRuntime') {
    Invoke-Check 'Build directories with MinGW/MSYS tools and game build directories are refused' {
        foreach ($config in 'relwithdebinfo', 'release') {
            $refused = $false
            try { [void](Resolve-TestBuildDir $Root (Join-Path $Root "out/build/$(Get-TestPlatform)-$config")) } catch { $refused = $true }
            if (-not $refused) { throw "The test wrapper accepted the $config game build directory." }
        }
        $scratch = New-BuildScratch
        try {
            $cache = Join-Path $scratch 'CMakeCache.txt'
            [IO.File]::WriteAllText($cache, "CMAKE_GENERATOR:INTERNAL=Ninja`nCMAKE_MAKE_PROGRAM:FILEPATH=C:/Tools/ninja.exe`n")
            if (Find-ForeignTool $scratch) { throw 'A Visual Studio cache was reported as MinGW/MSYS.' }
            [IO.File]::AppendAllText($cache, "CMAKE_AR:FILEPATH=C:/msys64/mingw64/bin/ar.exe`n")
            if (-not (Find-ForeignTool $scratch)) { throw 'A MinGW/MSYS cache entry was not detected.' }
            [IO.File]::WriteAllText($cache, "CMAKE_GENERATOR:INTERNAL=Ninja`n")
            $detected = Join-Path $scratch 'CMakeFiles/4.0.0'
            [void](New-Item -ItemType Directory -Path $detected)
            [IO.File]::WriteAllText((Join-Path $detected 'CMakeCXXCompiler.cmake'), "set(CMAKE_RANLIB `"C:/msys64/mingw64/bin/ranlib.exe`")`n")
            if (-not (Find-ForeignTool $scratch)) { throw 'MinGW/MSYS tools in the compiler detection files were not detected.' }
        } finally {
            Remove-BuildScratch $scratch
        }
    }

    Invoke-Check 'Guest sources match the installed code generator' {
        $hostPath = (Get-Process -Id $PID).Path
        & $hostPath -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'codegen.ps1') -Check
        if ($LASTEXITCODE) { throw "Codegen verification exited with $LASTEXITCODE" }
    }
}

if ($Group -eq 'GpuPerformance') {
    Invoke-Check 'GPU plugin ThinLTO and PGO without a foreign profile' {
        $windows = @((Get-RuntimePatchFiles 'windows') | ForEach-Object Name)
        foreach ($name in '0052-gpu-plugin-thinlto.windows.patch', '0056-gpu-plugin-pgo.windows.patch') {
            if ($windows -notcontains $name) { throw "$name is missing from the Windows series" }
        }
        $pgoDir = Join-Path $Root 'patches/rexglue-sdk-pgo'
        $mode = (Get-RuntimePgo).Mode
        if (Test-Path -LiteralPath $pgoDir) {
            Write-Host "GPU plugin PGO: $mode (profile in patches/rexglue-sdk-pgo)"
        } elseif ($mode -ne 'off') {
            throw "PGO is $mode without a project profile"
        } else {
            Write-Host 'GPU plugin PGO: off (no Iron Man 2 profile)'
        }
    }
}

if ($Group -in 'All', 'Worker') {
    Invoke-Check 'Bug Report Worker' {
        $reportTests = Join-Path $Root 'server/iron-man-2-bug-reports/test/reports.test.js'
        & node --test --test-concurrency=1 $reportTests
        if ($LASTEXITCODE) { throw "Node tests exited with $LASTEXITCODE" }
    }
}

if ($Group -eq 'BringUp') {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    . (Join-Path $PSScriptRoot 'build-common.ps1')
    . (Join-Path $PSScriptRoot 'codegen-inputs.ps1')
    . (Join-Path $PSScriptRoot 'dev-media.ps1')
    . (Join-Path $PSScriptRoot 'test-bringup.ps1')
    Invoke-Check 'Scratch path safety and cleanup' { Test-ScratchCleanup }
    if (@($Results | Where-Object Status -eq 'FAIL').Count) { exit 1 }
    Invoke-Check 'Host syntax and missing guest gate' { Test-GuestHost $SdkDir $TrgDir }
    if (@($Results | Where-Object Status -eq 'FAIL').Count) { exit 1 }
    Invoke-Check 'Guest metadata and staged fingerprint' { Test-BringUpFailures }
    Invoke-Check 'Development flow without a media argument' { Test-DevFlow }
}

if ($Group -eq 'Sdk') {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    . (Join-Path $PSScriptRoot 'build-common.ps1')
    . (Join-Path $PSScriptRoot 'sdk-source.ps1')
    . (Join-Path $PSScriptRoot 'test-bringup.ps1')
    . (Join-Path $PSScriptRoot 'test-sdk.ps1')
    Invoke-Check 'SDK tree verification and reuse' { Test-SdkSetup }
    Invoke-Check 'SDK download gate' { Test-SdkDownloadGate }
    Invoke-Check 'SDK download failures' { Test-SdkDownload }
}

if ($Group -in 'All', 'Codegen') {
    Invoke-Check 'Function overrides and discovered functions' {
        & python (Join-Path $PSScriptRoot 'check-function-config.py')
        if ($LASTEXITCODE) { throw "Function configuration check exited with $LASTEXITCODE" }
    }
    if (Test-Path -LiteralPath (Join-Path $Root 'generated/default/iron_man_2_register.cpp')) {
        Invoke-Check 'Discovered functions in the generated sources' {
            & python (Join-Path $PSScriptRoot 'find-missing-functions.py') --verify
            if ($LASTEXITCODE) { throw "Discovered function verification exited with $LASTEXITCODE" }
        }
        Invoke-Check 'Missing-function scanner regression checks' {
            & python -I (Join-Path $PSScriptRoot 'find-missing-functions.py') --self-check
            if ($LASTEXITCODE) { throw "Scanner self-check exited with $LASTEXITCODE" }
        }
    } else {
        $Results.Add([pscustomobject]@{ Check = 'Discovered functions in the generated sources'; Status = 'NOT RUN'; Seconds = 0 })
    }
}

if ($Group -eq 'Environment') {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    . (Join-Path $PSScriptRoot 'build-common.ps1')
    . (Join-Path $PSScriptRoot 'test-bringup.ps1')
    Invoke-Check 'Visual Studio environment import and restore' { Test-BuildEnvironment }
}

if ($Group -eq 'Incremental') {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    . (Join-Path $PSScriptRoot 'build-common.ps1')
    . (Join-Path $PSScriptRoot 'codegen-inputs.ps1')
    . (Join-Path $PSScriptRoot 'test-bringup.ps1')
    Invoke-Check 'Incremental publication, runtime staging and failure handling' { Test-BringUpFailures }
    if (@($Results | Where-Object Status -eq 'FAIL').Count) { exit 1 }
    Invoke-Check 'Codegen process failure' { Test-CodegenProcessFailure }
    if (@($Results | Where-Object Status -eq 'FAIL').Count) { exit 1 }
    Invoke-Check 'Memory-aware job selection' {
        if ((Get-BuildJobLimit -AvailableMemoryMB 3500 -CpuCount 16).Jobs -ne 1 -or
            (Get-BuildJobLimit -AvailableMemoryMB 9000 -CpuCount 16).Jobs -ne 4 -or
            (Get-BuildJobLimit -AvailableMemoryMB 16384 -CpuCount 16).Jobs -ne 8 -or
            (Get-BuildJobLimit -CpuCount 16 -EnvOverride '5').Jobs -ne 5 -or
            (Get-BuildJobLimit -RequestedJobs 3 -EnvOverride '5').Jobs -ne 3) {
            throw 'Unexpected job limit.'
        }
    }
}

if ($Group -eq 'Launcher') {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    . (Join-Path $PSScriptRoot 'build-common.ps1')
    . (Join-Path $PSScriptRoot 'test-bringup.ps1')
    Invoke-Check 'TRG Launcher patch series' { Test-LauncherSeries $TrgDir }
}

$Results | Format-Table -AutoSize
if (@($Results | Where-Object Status -eq 'FAIL').Count) { exit 1 }
if (-not @($Results | Where-Object Status -eq 'PASS').Count) { exit 2 }
exit 0