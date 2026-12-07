# The patched runtime workflow on synthetic SDK trees: patch selection, fingerprint, stamp, stock and stale files, staging.
. (Join-Path $PSScriptRoot 'hardening_test_support.ps1')
. (Join-Path $script:Tools 'rexruntime-patch.ps1')

# The real series: names and numbers valid on both platforms, nothing fewer than before.
$minimum = if ((Get-RexglueStackName $script:Root) -ceq 'rexglue-sdk') { @(128, 115) } else { @(100, 87) }
$windows = @(Get-RuntimePatchFiles 'windows')
$linux = @(Get-RuntimePatchFiles 'linux')
Assert-Check ($windows.Count -ge $minimum[0]) "Windows patch inventory did not shrink (now $($windows.Count))"
Assert-Check ($linux.Count -ge $minimum[1]) "Linux patch inventory did not shrink (now $($linux.Count))"
Assert-Check (@($windows | Where-Object { $_.Name -like '*.linux.patch' }).Count -eq 0) 'no Linux-only patch is selected on Windows'
Assert-Check (@($linux | Where-Object { $_.Name -like '*.windows.patch' }).Count -eq 0) 'no Windows-only patch is selected on Linux'
$real = Read-RuntimeBaseline
Assert-Check ($real.SDK_COMMIT -match '^[0-9a-f]{40}$') 'the baseline pins a full SDK commit'
Assert-Check (@((Get-OfficialRuntimeHashes $real).Values | Where-Object { $_ -notmatch '^[0-9a-f]{64}$' }).Count -eq 0) 'every official stock hash is a SHA-256'

$realPatchDir = $RuntimePatchDir
$script:RuntimeCompiler = 'fixture-compiler 1'

function New-FixtureSdk([string]$Folder) {
    $patches = Join-Path $Folder 'patches'
    $sdk = Join-Path $Folder 'sdk'
    Write-TestFile (Join-Path $patches '0001-first.patch') "one`n"
    Write-TestFile (Join-Path $patches '0002-second.windows.patch') "two`n"
    Write-TestFile (Join-Path $patches '0003-third.linux.patch') "three`n"
    $hashLines = foreach ($name in 'WIN_RUNTIME', 'WIN_RUNTIME_RD', 'WIN_RUNTIME_LIB', 'WIN_RUNTIME_RD_LIB', 'WIN_GPU', 'WIN_GPU_RD', 'WIN_REXGLUE') {
        "OFFICIAL_${name}_SHA256=$(Get-TextSha256 "stock $name")"
    }
    Write-TestFile (Join-Path $patches 'baseline.env') ((@('SDK_VERSION=0.10.0', 'SDK_TAG=v0.10.0', "SDK_COMMIT=$('a' * 40)") + $hashLines) -join "`n")
    foreach ($leaf in $RuntimeFiles) { Write-TestFile (Join-Path $sdk $leaf) "patched $leaf" }
    return @{ Patches = $patches; Sdk = $sdk }
}

function Set-StampFor($Fixture) {
    $hashes = @{}
    foreach ($leaf in $RuntimeFiles) { $hashes[$leaf] = Get-FileSha256 (Join-Path $Fixture.Sdk $leaf) }
    [void](Write-RuntimeStamp $Fixture.Sdk (Get-RuntimeInputsSha256) $hashes)
}

Use-Scratch {
    param($scratch)
    $f = New-FixtureSdk $scratch
    $script:RuntimePatchDir = $f.Patches

    $names = @(Get-RuntimePatchFiles 'windows' | ForEach-Object Name)
    Assert-Check (($names -join ',') -eq '0001-first.patch,0002-second.windows.patch') 'Windows applies the shared and the Windows patch, in order'
    Assert-Check ((@(Get-RuntimePatchFiles 'linux' | ForEach-Object Name) -join ',') -eq '0001-first.patch,0003-third.linux.patch') 'Linux applies the shared and the Linux patch, in order'

    Write-TestFile (Join-Path $f.Patches '0010-late.patch') 'late'
    Write-TestFile (Join-Path $f.Patches '0009-early.patch') 'early'
    Assert-Check ((@(Get-RuntimePatchFiles 'windows' | ForEach-Object { $_.Name.Substring(0, 4) }) -join ',') -eq '0001,0002,0009,0010') 'patches apply in number order, not in text order of the whole name'
    Remove-Item -LiteralPath (Join-Path $f.Patches '0010-late.patch'), (Join-Path $f.Patches '0009-early.patch')

    Write-TestFile (Join-Path $f.Patches '0004-Bad_Name.patch') 'bad'
    Assert-Throws { Get-RuntimePatchFiles 'windows' } 'is not named' 'a badly named patch stops the workflow'
    Remove-Item -LiteralPath (Join-Path $f.Patches '0004-Bad_Name.patch')
    Write-TestFile (Join-Path $f.Patches '0001-again.patch') 'dup'
    Assert-Throws { Get-RuntimePatchFiles 'windows' } 'share the number' 'two patches with one number stop the workflow'
    Remove-Item -LiteralPath (Join-Path $f.Patches '0001-again.patch')

    $base = Get-RuntimeInputsSha256
    Assert-Check ($base -eq (Get-RuntimeInputsSha256)) 'the fingerprint is deterministic'
    Write-TestFile (Join-Path $f.Patches '0003-third.linux.patch') "changed linux`n"
    Assert-Check ($base -eq (Get-RuntimeInputsSha256)) 'a Linux-only patch does not change the Windows fingerprint'
    Write-TestFile (Join-Path $f.Patches '0005-extra.linux.patch') 'new linux'
    Assert-Check ($base -eq (Get-RuntimeInputsSha256)) 'a new Linux-only patch does not change the Windows fingerprint'
    Remove-Item -LiteralPath (Join-Path $f.Patches '0005-extra.linux.patch')
    Write-TestFile (Join-Path $f.Patches '0002-second.windows.patch') "changed windows`n"
    $afterWindows = Get-RuntimeInputsSha256
    Assert-Check ($base -ne $afterWindows) 'a Windows patch changes the fingerprint'
    Write-TestFile (Join-Path $f.Patches '0002-second.windows.patch') "two`n"
    Assert-Check ($base -eq (Get-RuntimeInputsSha256)) 'restoring a patch restores the fingerprint'

    $savedFlags = $RuntimeBuildFlags
    $script:RuntimeBuildFlags = '-march=x86-64-v3'
    Assert-Check ($base -ne (Get-RuntimeInputsSha256)) 'the CPU baseline flag is part of the fingerprint'
    $script:RuntimeBuildFlags = $savedFlags
    Assert-Check ($RuntimeBuildFlags -eq '-march=x86-64-v2') 'the runtime is built for x86-64-v2, never for AVX2'
    Assert-Check ($RuntimeBuildFlags -notmatch 'avx|v3|v4|native') 'no AVX, v3, v4 or native flag in the runtime build'
    $script:RuntimeCompiler = 'fixture-compiler 2'
    Assert-Check ($base -ne (Get-RuntimeInputsSha256)) 'the compiler is part of the fingerprint'
    $script:RuntimeCompiler = 'fixture-compiler 1'
    $savedPlatform = $RuntimePlatform
    $script:RuntimePlatform = 'linux'
    Assert-Check ($base -ne (Get-RuntimeInputsSha256)) 'the platform is part of the fingerprint'
    $script:RuntimePlatform = $savedPlatform
    Write-TestFile (Join-Path $f.Patches 'baseline.env') ([IO.File]::ReadAllText((Join-Path $f.Patches 'baseline.env')).Replace('a' * 40, 'b' * 40))
    Assert-Check ($base -ne (Get-RuntimeInputsSha256)) 'the SDK commit is part of the fingerprint'
    Write-TestFile (Join-Path $f.Patches 'baseline.env') ([IO.File]::ReadAllText((Join-Path $f.Patches 'baseline.env')).Replace('b' * 40, 'a' * 40))

    $missingStamp = @(Test-PatchedRuntime $f.Sdk)
    Assert-Check ($missingStamp.Count -eq 1 -and $missingStamp[0] -match 'is missing') 'a missing stamp is reported once'

    Set-StampFor $f
    Assert-Check (@(Test-PatchedRuntime $f.Sdk).Count -eq 0) 'a stamped, current runtime has no problems'
    $stampPath = Join-Path $f.Sdk $RuntimeStampName
    $stampTime = (Get-Item -LiteralPath $stampPath).LastWriteTimeUtc
    Start-Sleep -Milliseconds 40
    Set-StampFor $f
    Assert-Check ((Get-Item -LiteralPath $stampPath).LastWriteTimeUtc -eq $stampTime) 'rewriting an identical stamp keeps its timestamp'

    $dll = Join-Path $f.Sdk 'bin/rexruntime.dll'
    Write-TestFile $dll 'tampered'
    Assert-Check ((@(Test-PatchedRuntime $f.Sdk) -join '|') -match 'rexruntime.dll does not match the patched build') 'an altered DLL is detected'
    Write-TestFile $dll 'patched bin/rexruntime.dll'
    Assert-Check (@(Test-PatchedRuntime $f.Sdk).Count -eq 0) 'restoring the DLL clears the problem'
    Remove-Item -LiteralPath $dll
    Assert-Check ((@(Test-PatchedRuntime $f.Sdk) -join '|') -match 'missing: bin/rexruntime.dll') 'a missing DLL is detected'
    Write-TestFile $dll 'patched bin/rexruntime.dll'

    $stockText = 'stock WIN_GPU'
    Write-TestFile (Join-Path $f.Sdk 'bin/rexgpu-xenos.dll') $stockText
    Set-StampFor $f
    Assert-Check ((@(Test-PatchedRuntime $f.Sdk) -join '|') -match 'rexgpu-xenos.dll is the stock ReXGlue release file') 'a stock release file is refused even when stamped'
    Write-TestFile (Join-Path $f.Sdk 'bin/rexgpu-xenos.dll') 'patched bin/rexgpu-xenos.dll'
    Set-StampFor $f

    Write-TestFile (Join-Path $f.Patches '0002-second.windows.patch') "edited`n"
    $stale = (@(Test-PatchedRuntime $f.Sdk) -join '|')
    Assert-Check ($stale -match 'other inputs' -and $stale -match 'a patch changed') 'an edited patch makes the runtime stale and says why'
    Write-TestFile (Join-Path $f.Patches '0002-second.windows.patch') "two`n"
    Write-TestFile (Join-Path $f.Patches '0008-added.windows.patch') 'added'
    Assert-Check ((@(Test-PatchedRuntime $f.Sdk) -join '|') -match 'patches added: 0008-added.windows.patch') 'a new patch is named as added'
    Remove-Item -LiteralPath (Join-Path $f.Patches '0008-added.windows.patch')
    Remove-Item -LiteralPath (Join-Path $f.Patches '0002-second.windows.patch')
    Assert-Check ((@(Test-PatchedRuntime $f.Sdk) -join '|') -match 'patches removed or renamed: 0002-second.windows.patch') 'a removed patch is named as removed'
    Write-TestFile (Join-Path $f.Patches '0002-second.windows.patch') "two`n"
    $script:RuntimeCompiler = 'fixture-compiler 3'
    Assert-Check ((@(Test-PatchedRuntime $f.Sdk) -join '|') -match 'compiler changed') 'a compiler change is named'
    $script:RuntimeCompiler = 'fixture-compiler 1'
    Assert-Check (@(Test-PatchedRuntime $f.Sdk).Count -eq 0) 'the fixture is current again'

    $outside = Join-Path $scratch 'outside'
    Assert-Throws { Confirm-LocalPath $f.Sdk (Join-Path $f.Sdk '..\outside\x.dll') } 'escapes' 'staging refuses a path outside the SDK folder'
    Assert-Throws { Confirm-LocalPath $f.Sdk (Join-Path $f.Sdk '.git\config') } 'Protected path' 'staging refuses .git'
    Assert-Throws { Get-NormalizedPath 'relative\path' } 'absolute' 'a relative path is refused'

    foreach ($config in 'RelWithDebInfo', 'Release') {
        $build = Join-Path $scratch "build-$config"
        Write-TestFile (Join-Path $build 'iron_man_2.exe') 'exe'
        $dlls = @(Get-RuntimeDllNames $config)
        foreach ($name in $dlls) { Write-TestFile (Join-Path $f.Sdk "bin/$name") "patched $name" }
        Set-StampFor $f
        Assert-Check (@(Test-StagedRuntime $f.Sdk $build $config).Count -gt 0) "${config}: an empty build folder is reported"
        Sync-StagedRuntime $f.Sdk $build $config
        Assert-Check (@(Test-StagedRuntime $f.Sdk $build $config).Count -eq 0) "${config}: syncing stages exactly the DLLs and the stamp"
        $times = @($dlls | ForEach-Object { (Get-Item -LiteralPath (Join-Path $build $_)).LastWriteTimeUtc })
        Start-Sleep -Milliseconds 40
        Sync-StagedRuntime $f.Sdk $build $config
        $after = @($dlls | ForEach-Object { (Get-Item -LiteralPath (Join-Path $build $_)).LastWriteTimeUtc })
        Assert-Check (-not (Compare-Object $times $after)) "${config}: an identical staged DLL keeps its timestamp, so nothing relinks"

        $partial = Join-Path $build $dlls[0]
        Write-TestBytes $partial ([byte[]](1, 2, 3))
        Assert-Check ((@(Test-StagedRuntime $f.Sdk $build $config) -join '|') -match 'is not the installed one') "${config}: an interrupted copy is detected"
        Sync-StagedRuntime $f.Sdk $build $config
        Assert-Check (@(Test-StagedRuntime $f.Sdk $build $config).Count -eq 0) "${config}: staging repairs an interrupted copy"

        $foreign = if ($config -eq 'Release') { 'rexruntimerd.dll' } else { 'rexruntime.dll' }
        Write-TestFile (Join-Path $build $foreign) 'foreign'
        Assert-Check ((@(Test-StagedRuntime $f.Sdk $build $config) -join '|') -match 'mixed configuration') "${config}: a DLL of the other configuration is a mixed configuration"
        Assert-Check (@(Get-MixedRuntimeProblems $build $config).Count -eq 1) "${config}: exactly the foreign DLL is named"
        Remove-Item -LiteralPath (Join-Path $build $foreign)
        Assert-Check (@(Test-StagedRuntime $f.Sdk $build $config).Count -eq 0) "${config}: removing the foreign DLL clears it"

        Write-TestFile (Join-Path $f.Sdk "bin/$($dlls[1])") 'changed in the sdk'
        Assert-Check ((@(Test-StagedRuntime $f.Sdk $build $config) -join '|') -match 'is not the installed one') "${config}: a newer SDK file is reported as not staged"
        Sync-StagedRuntime $f.Sdk $build $config
        Assert-Check ((Get-FileSha256 (Join-Path $build $dlls[1])) -eq (Get-FileSha256 (Join-Path $f.Sdk "bin/$($dlls[1])"))) "${config}: syncing copies the changed SDK file"
        Write-TestFile (Join-Path $f.Sdk "bin/$($dlls[1])") "patched $($dlls[1])"
    }
    Assert-Throws { Get-RuntimeDllNames 'Debug' } 'Unsupported' 'Debug is not a staged runtime configuration'

    $script:RuntimePatchDir = $realPatchDir
}

# PGO stays off for the modular stack until its own profile exists, and the v0.10 profile is never picked up.
Use-Scratch {
    param($scratch)
    $stack = Get-RexglueStackName $script:Root
    if ($stack -ceq 'rexglue-sdk') { return }
    $fixtureRoot = Join-Path $scratch 'pgo-root'
    foreach ($leaf in 'build-common.ps1', 'rexruntime-patch.ps1') { Write-TestFile (Join-Path $fixtureRoot "tools\$leaf") ([IO.File]::ReadAllText((Join-Path $script:Tools $leaf))) }
    Write-TestFile (Join-Path $fixtureRoot 'patches\rexglue-sdk-stack.env') "ACTIVE_SDK_STACK=$stack`n"
    Write-TestFile (Join-Path $fixtureRoot "patches\$stack\baseline.env") ([IO.File]::ReadAllText((Join-Path $script:Root "patches\$stack\baseline.env")))
    $profileDir = Join-Path $fixtureRoot 'patches\rexglue-sdk-pgo'
    Write-TestFile (Join-Path $profileDir 'rexgpu-xenos.profdata') 'a profile collected from the v0.10.0 plugin'
    $probe = ". '$(Join-Path $fixtureRoot 'tools\build-common.ps1')'; . '$(Join-Path $fixtureRoot 'tools\rexruntime-patch.ps1')'; `$p = Get-RuntimePgo; Write-Output ('MODE=' + `$p.Mode); Write-Output ('PROFILE=' + `$p.Profile)"
    $hostPath = (Get-Process -Id $PID).Path
    $old = (& $hostPath -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command $probe) -join '|'
    Assert-Check ($old -match 'MODE=off\|PROFILE=$') "the v0.10 profile is not used by the modular stack ($old)"
    $version = (Read-RuntimeBaseline).SDK_VERSION
    Write-TestFile (Join-Path $profileDir "rexgpu-xenos-$version.profdata") 'a profile collected from this SDK'
    $own = (& $hostPath -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command $probe) -join '|'
    Assert-Check ($own -match 'MODE=use [0-9a-f]{64}' -and $own -match "rexgpu-xenos-$([regex]::Escape($version))\.profdata") "the plugin's own profile is used once it exists ($own)"
}

Complete-Tests 'runtime_workflow_tests'
