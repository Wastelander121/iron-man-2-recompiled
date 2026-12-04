[CmdletBinding()]
param(
    [ValidateSet('All', 'Installer', 'XDVDFS', 'Icons', 'Media', 'Runtime', 'Worker', 'BringUp', 'Launcher', 'Sdk', 'Codegen', 'Environment', 'Incremental', 'OfflineSave', 'RuntimeMemory', 'GpuStability', 'AudioXma')]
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

if ($Group -in 'All', 'Installer', 'XDVDFS') {
    if ($BuildDir) {
        $BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
        $label = if ($Group -eq 'XDVDFS') { '^xdvdfs$' } else { '^installer$' }
        Invoke-Check 'Installer and XDVDFS' {
            & ctest --test-dir $BuildDir -L $label --output-on-failure --parallel 1 --no-tests=error
            if ($LASTEXITCODE) { throw "CTest exited with $LASTEXITCODE" }
        }
        Write-Host "CTest history is in $BuildDir/Testing/Temporary/LastTest.log"
    } else {
        $Results.Add([pscustomobject]@{ Check = 'Installer and XDVDFS'; Status = 'NOT RUN'; Seconds = 0 })
    }
}

if ($Group -in 'All', 'Icons') {
    if ($BuildDir) {
        $BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
        Invoke-Check 'Launcher icons and Play gate' {
            & ctest --test-dir $BuildDir -L '^(icons|gate)$' --output-on-failure --parallel 1 --no-tests=error
            if ($LASTEXITCODE) { throw "CTest exited with $LASTEXITCODE" }
        }
    } else {
        $Results.Add([pscustomobject]@{ Check = 'Launcher icons and Play gate'; Status = 'NOT RUN'; Seconds = 0 })
    }
}

if ($Group -eq 'Media' -or ($Iso -and $Group -in 'All', 'Installer', 'XDVDFS')) {
    Invoke-Check 'Original disc metadata and executable fingerprint' {
        if (-not $BuildDir -or -not $Iso) { throw 'Pass -BuildDir and -Iso for the read-only source check.' }
        $name = if ($env:OS -eq 'Windows_NT') { 'iron_man_2_installer_tests.exe' } else { 'iron_man_2_installer_tests' }
        & (Join-Path $BuildDir $name) --validate-source (Resolve-Path -LiteralPath $Iso).Path
        if ($LASTEXITCODE) { throw "ISO validation exited with $LASTEXITCODE" }
    }
}

if ($Group -in 'All', 'Runtime') {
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

if ($Group -in 'All', 'OfflineSave') {
    if ($BuildDir) {
        $BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
        Invoke-Check 'Offline save, profile and achievement persistence' {
            & ctest --test-dir $BuildDir -L '^(offline-save|profile|achievement)$' --output-on-failure --parallel 1 --no-tests=error
            if ($LASTEXITCODE) { throw "CTest exited with $LASTEXITCODE" }
        }
    } else {
        $Results.Add([pscustomobject]@{ Check = 'Offline save, profile and achievement persistence'; Status = 'NOT RUN'; Seconds = 0 })
    }
}

if ($Group -in 'All', 'RuntimeMemory') {
    if (-not $BuildDir) {
        $BuildDir = Join-Path $Root 'out/build/win-amd64-relwithdebinfo'
    }
    if (-not (Test-Path -LiteralPath $BuildDir)) {
        New-Item -ItemType Directory -Path $BuildDir -Force | Out-Null
    }
    $BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
    $exe = Join-Path $BuildDir 'iron_man_2_physical_heap_stress.exe'
    if (-not (Test-Path -LiteralPath $exe)) {
        Invoke-Check 'Build runtime memory tests' {
            & cmake --build $BuildDir --target iron_man_2_physical_heap_stress
            if ($LASTEXITCODE) { throw "Build exited with $LASTEXITCODE" }
        }
    }
    Invoke-Check 'Runtime memory and physical heap stress' {
        & ctest --test-dir $BuildDir -L 'runtime-memory' --output-on-failure --parallel 1 --no-tests=error
        if ($LASTEXITCODE) { throw "CTest exited with $LASTEXITCODE" }
    }
}
if ($Group -in 'All', 'GpuStability') {
    if (-not $BuildDir) {
        $BuildDir = Join-Path $Root 'out/build/win-amd64-relwithdebinfo'
    }
    if (-not (Test-Path -LiteralPath $BuildDir)) {
        New-Item -ItemType Directory -Path $BuildDir -Force | Out-Null
    }
    $BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
    $exe = Join-Path $BuildDir 'iron_man_2_gpu_stability_tests.exe'
    if (-not (Test-Path -LiteralPath $exe)) {
        Invoke-Check 'Build gpu stability tests' {
            & cmake --build $BuildDir --target iron_man_2_gpu_stability_tests
            if ($LASTEXITCODE) { throw "Build exited with $LASTEXITCODE" }
        }
    }
    Invoke-Check 'GPU stability tests' {
        & ctest --test-dir $BuildDir -L 'gpu-stability' --output-on-failure --parallel 1 --no-tests=error
        if ($LASTEXITCODE) { throw "CTest exited with $LASTEXITCODE" }
    }
}
if ($Group -in 'All', 'AudioXma') {
    if (-not $BuildDir) {
        $BuildDir = Join-Path $Root 'out/build/win-amd64-relwithdebinfo'
    }
    if (-not (Test-Path -LiteralPath $BuildDir)) {
        New-Item -ItemType Directory -Path $BuildDir -Force | Out-Null
    }
    $BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
    $exe = Join-Path $BuildDir 'iron_man_2_audio_xma_tests.exe'
    if (-not (Test-Path -LiteralPath $exe)) {
        Invoke-Check 'Build audio xma tests' {
            & cmake --build $BuildDir --target iron_man_2_audio_xma_tests
            if ($LASTEXITCODE) { throw "Build exited with $LASTEXITCODE" }
        }
    }
    Invoke-Check 'Audio XMA tests' {
        & ctest --test-dir $BuildDir -L 'audio-xma' --output-on-failure --parallel 1 --no-tests=error
        if ($LASTEXITCODE) { throw "CTest exited with $LASTEXITCODE" }
    }
}
$Results | Format-Table -AutoSize
if (@($Results | Where-Object Status -eq 'FAIL').Count) { exit 1 }
if (-not @($Results | Where-Object Status -eq 'PASS').Count) { exit 2 }
exit 0