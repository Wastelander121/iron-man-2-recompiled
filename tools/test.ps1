[CmdletBinding()]
param(
    [ValidateSet('All', 'Installer', 'XDVDFS', 'InstallBuildDiagnostics', 'Icons', 'Media', 'Runtime', 'Worker', 'BringUp', 'Launcher', 'Sdk', 'Codegen', 'Environment', 'Incremental', 'OfflineSave', 'RuntimeMemory', 'GpuStability', 'AudioXma', 'CrashDiagnostics', 'CpuRuntime', 'GpuPerformance', 'DisplayTiming', 'InputController', 'LauncherParity', 'LauncherRobustness', 'SavesProfilesAchievements', 'UpdaterHardening', 'BugReportFeedback')]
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

$WorkerDir = Join-Path $Root 'server/iron-man-2-bug-reports'

# Runs a program with a real-time limit, output on the console; the exit code is returned. Only this process tree is stopped.
function Invoke-Bounded([string]$File, [string[]]$Arguments, [string]$WorkingDirectory, [int]$Seconds) {
    $arguments = @($Arguments | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } })
    $process = Start-Process -FilePath $File -ArgumentList $arguments -WorkingDirectory $WorkingDirectory -PassThru -NoNewWindow
    $null = $process.Handle
    if (-not $process.WaitForExit($Seconds * 1000)) {
        try { $process.Kill($true) } catch { }
        [void]$process.WaitForExit(5000)
        throw "$([IO.Path]::GetFileName($File)) did not finish within $Seconds s and was stopped"
    }
    $process.WaitForExit()
    return $process.ExitCode
}

function Remove-OwnScratch([string]$Path, [string]$Prefix) {
    if ($Path -and (Split-Path -Leaf $Path) -like "$Prefix*" -and
        [IO.Path]::GetFullPath((Split-Path -Parent $Path)).TrimEnd('\', '/') -eq [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\', '/') -and
        (Test-Path -LiteralPath $Path)) {
        Remove-Item -LiteralPath $Path -Recurse -Force -ErrorAction SilentlyContinue
    }
}

# The Worker's own protocol code behind a WebSocket on 127.0.0.1, with a free port and a finite life, owned by this run.
function Start-ReportService([int]$Seconds) {
    $node = Get-Command node -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $node) { throw 'node is not installed; the report service tests cannot run.' }
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ("im2-report-service-" + [Guid]::NewGuid().ToString('N'))
    [void](New-Item -ItemType Directory -Path $scratch)
    $stdout = Join-Path $scratch 'out.txt'
    $stderr = Join-Path $scratch 'err.txt'
    $server = Join-Path $WorkerDir 'local/server.js'
    $process = Start-Process -FilePath $node.Source -ArgumentList @("`"$server`"", '--max-seconds', "$Seconds") -WorkingDirectory $WorkerDir `
        -PassThru -NoNewWindow -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    $null = $process.Handle
    $service = @{ Process = $process; Scratch = $scratch; Url = $null }
    $until = [DateTime]::UtcNow.AddSeconds(20)
    while ([DateTime]::UtcNow -lt $until -and -not $process.HasExited) {
        $text = if (Test-Path -LiteralPath $stdout) { Get-Content -LiteralPath $stdout -Raw -ErrorAction SilentlyContinue } else { '' }
        if ($text -match 'LISTENING 127\.0\.0\.1:(\d+)') {
            $service.Url = "ws://127.0.0.1:$($Matches[1])/reports"
            return $service
        }
        Start-Sleep -Milliseconds 100
    }
    Stop-ReportService $service
    throw 'The loopback report service did not start.'
}

function Stop-ReportService($Service) {
    if (-not $Service) { return }
    $process = $Service.Process
    if ($process -and -not $process.HasExited) {
        try { $process.Kill($true) } catch { }
        [void]$process.WaitForExit(5000)
    }
    Remove-OwnScratch $Service.Scratch 'im2-report-service-'
}

function Invoke-WorkerSuite {
    $node = Get-Command node -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $node) { throw 'node is not installed.' }
    $code = Invoke-Bounded $node.Source @('--test', '--test-concurrency=1', 'test/') $WorkerDir 300
    if ($code) { throw "Node tests exited with $code" }
}

# tools/worker.ps1 against a stand-in wrangler: it must bundle without publishing, run in the Worker folder and pass the exit code on.
function Test-WorkerScript {
    $hostPath = (Get-Process -Id $PID).Path
    $script = Join-Path $PSScriptRoot 'worker.ps1'
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ("im2-worker-test-" + [Guid]::NewGuid().ToString('N'))
    [void](New-Item -ItemType Directory -Path $scratch)
    try {
        $code = Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script, '-Mode', 'Check') $Root 60
        if ($code) { throw "worker.ps1 -Mode Check exited with $code on the real configuration" }

        $broken = Join-Path $scratch 'broken'
        [void](New-Item -ItemType Directory -Path $broken)
        [IO.File]::WriteAllText((Join-Path $broken 'wrangler.toml'), "name = `"iron-man-2-bug-reports`"`nmain = `"src/worker.js`"`n")
        if ((Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script, '-Mode', 'Check', '-WorkerDir', $broken) $Root 60) -eq 0) {
            throw 'worker.ps1 accepted a Worker folder without its entry point'
        }
        $secret = Join-Path $scratch 'secret'
        Copy-Item -LiteralPath $WorkerDir -Destination $secret -Recurse -Exclude 'node_modules'
        Add-Content -LiteralPath (Join-Path $secret 'wrangler.toml') -Value "`nADMIN_TOKEN = `"placeholder`""
        if ((Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script, '-Mode', 'Check', '-WorkerDir', $secret) $Root 60) -eq 0) {
            throw 'worker.ps1 accepted a wrangler.toml that holds a secret'
        }

        $windows = $env:OS -eq 'Windows_NT'
        $record = Join-Path $scratch 'record.txt'
        foreach ($exit in 0, 7) {
            $fake = Join-Path $scratch $(if ($windows) { "wrangler$exit.cmd" } else { "wrangler$exit.sh" })
            if ($windows) {
                [IO.File]::WriteAllText($fake, "@echo off`r`n(echo %CD%& echo %*& echo token=%CLOUDFLARE_API_TOKEN%) > `"$record`"`r`nexit /b $exit`r`n")
            } else {
                [IO.File]::WriteAllText($fake, "#!/bin/sh`n{ pwd; echo `"`$*`"; echo token=`$CLOUDFLARE_API_TOKEN; } > `"$record`"`nexit $exit`n")
                & chmod +x $fake
            }
            if (Test-Path -LiteralPath $record) { Remove-Item -LiteralPath $record -Force }
            $env:CLOUDFLARE_API_TOKEN = 'must-not-reach-wrangler'
            try {
                $code = Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script, '-Mode', 'DryRun', '-WranglerPath', $fake) $Root 120
            } finally {
                Remove-Item Env:\CLOUDFLARE_API_TOKEN -ErrorAction SilentlyContinue
            }
            if ($code -ne $exit) { throw "worker.ps1 -Mode DryRun returned $code for a wrangler that exited with $exit" }
            $lines = @(Get-Content -LiteralPath $record)
            if ($lines.Count -lt 3) { throw 'The stand-in wrangler recorded nothing.' }
            if ($lines[1] -notmatch '(^|\s)deploy --dry-run --outdir ') { throw "Unexpected wrangler arguments: $($lines[1])" }
            if ($lines[1] -match 'publish|secret|migrations|--no-dry-run') { throw "Unexpected wrangler arguments: $($lines[1])" }
            if ([IO.Path]::GetFullPath($lines[0].Trim()).TrimEnd('\', '/') -ne [IO.Path]::GetFullPath($WorkerDir).TrimEnd('\', '/')) { throw "wrangler ran in $($lines[0]), not in the Worker folder" }
            if ($lines[2] -notmatch '^token=\s*$' -and $lines[2] -ne 'token=%CLOUDFLARE_API_TOKEN%') { throw 'A Cloudflare credential reached wrangler.' }
        }
        if ((Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script, '-Mode', 'DryRun', '-WranglerPath', (Join-Path $scratch 'missing.cmd')) $Root 60) -eq 0) {
            throw 'worker.ps1 -Mode DryRun succeeded without a wrangler'
        }
    } finally {
        Remove-OwnScratch $scratch 'im2-worker-test-'
    }
}

# The real Worker bundled by an installed wrangler, through tools/worker.ps1: nothing is published, no login, nothing downloaded.
function Test-WorkerRealDryRun {
    $suffix = if ($env:OS -eq 'Windows_NT') { '.cmd' } else { '' }
    $local = Join-Path $WorkerDir ('node_modules/.bin/wrangler' + $suffix)
    $installed = (Test-Path -LiteralPath $local -PathType Leaf) -or
        [bool](Get-Command ('wrangler' + $suffix) -CommandType Application -ErrorAction SilentlyContinue)
    if (-not $installed) {
        Write-Host 'Real wrangler DryRun: not run. wrangler is not installed in the Worker folder or globally; nothing is downloaded. The stand-in checks above still ran.'
        return
    }
    $hostPath = (Get-Process -Id $PID).Path
    $code = Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot 'worker.ps1'), '-Mode', 'DryRun', '-TimeoutSeconds', '120') $Root 180
    if ($code) { throw "worker.ps1 -Mode DryRun exited with $code against the installed wrangler" }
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
    @{ Groups = @('BugReportFeedback'); Check = 'Bug Report client, receipts, messages, player feedback and crash dumps against the Worker protocol on loopback'; Target = 'iron_man_2_bug_report_feedback_group'; Label = '^bug-report-feedback$'; Runtime = $true; Service = $true }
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
        $service = $null
        try {
            if ($entry.Service) {
                $service = Start-ReportService 420
                $env:IM2_TEST_REPORT_SERVICE = $service.Url
                Write-Host "Loopback report service on $($service.Url)"
            }
            & $CTest --test-dir $BuildDir -L $entry.Label --output-on-failure --parallel 1 --no-tests=error --timeout 240
            if ($LASTEXITCODE) { throw "CTest exited with $LASTEXITCODE" }
        } finally {
            Remove-Item Env:\IM2_TEST_REPORT_SERVICE -ErrorAction SilentlyContinue
            Stop-ReportService $service
        }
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

if ($Group -in 'All', 'Runtime', 'CpuRuntime', 'GpuPerformance', 'DisplayTiming', 'InputController', 'LauncherParity', 'LauncherRobustness', 'SavesProfilesAchievements', 'UpdaterHardening', 'BugReportFeedback') {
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

if ($Group -in 'All', 'Worker', 'BugReportFeedback') {
    Invoke-Check 'Bug Report Worker: protocol, receipts, messages, feedback, crash dumps, dashboard and retention' { Invoke-WorkerSuite }
    Invoke-Check 'Worker script: configuration checks, bundle-only DryRun, exit codes and no credentials' { Test-WorkerScript }
    Invoke-Check 'Worker bundle: real wrangler DryRun when one is installed' { Test-WorkerRealDryRun }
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