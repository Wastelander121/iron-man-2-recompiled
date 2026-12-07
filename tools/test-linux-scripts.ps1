# Fixture checks of the modular Linux runtime scripts (tools/rexglue-stack.sh, tools/build-patched-rexruntime.sh) with a
# stand-in compiler and a synthetic SDK folder. This is not a Linux build: nothing is compiled and no real library is read.
# Dot-sourced by tools/test.ps1, which provides Get-ProjectBash, ConvertTo-PosixArgument, Invoke-Captured and Remove-OwnScratch.

function Write-FixtureFile([string]$Path, [string]$Text) {
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $Path))
    [IO.File]::WriteAllText($Path, $Text)
}

function Get-LinuxRuntimeFixtureFiles([string]$Root) {
    $stack = ([IO.File]::ReadAllText((Join-Path $Root 'patches\rexglue-sdk-stack.env')) -split "`r?`n" | Where-Object { $_ -like 'ACTIVE_SDK_STACK=*' }) -replace '^ACTIVE_SDK_STACK=', ''
    $baselineText = [IO.File]::ReadAllText((Join-Path $Root "patches\$stack\baseline.env"))
    $value = { param($key) ($baselineText -split "`r?`n" | Where-Object { $_ -like "$key=*" } | Select-Object -First 1) -replace "^$key=", '' }
    $libs = New-Object System.Collections.Generic.List[string]
    foreach ($module in (& $value 'SDK_LINUX_MODULES') -split ',') {
        foreach ($suffix in '', 'rd') {
            $libs.Add($(if ($module -eq 'SDL3') { "lib/libSDL3$suffix.so.0" } else { "lib/lib$module$suffix.so" }))
        }
    }
    foreach ($static in (& $value 'SDK_LINUX_STATIC_LIBS') -split ',') { $libs.Add("lib/lib$static.a"); $libs.Add("lib/lib${static}rd.a") }
    $leaves = New-Object System.Collections.Generic.SortedSet[string] ([StringComparer]::Ordinal)
    foreach ($patch in Get-ChildItem -LiteralPath (Join-Path $Root "patches\$stack") -Filter '*.patch' | Where-Object { $_.Name -notlike '*.windows.patch' }) {
        foreach ($line in [IO.File]::ReadAllLines($patch.FullName)) {
            if ($line -match '^diff --git a/(include/rex/\S+) b/') { [void]$leaves.Add($Matches[1]) }
        }
    }
    return [pscustomobject]@{ Libs = @($libs); Headers = @($leaves); Stack = $stack }
}

function Test-LinuxRuntimeScripts {
    $bash = Get-ProjectBash
    if (-not $bash) { throw 'BLOCKED_BY_ENVIRONMENT: no POSIX shell (Git for Windows bash) was found; the WSL launcher is never used.' }
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ("im2-linuxrt-" + [Guid]::NewGuid().ToString('N'))
    [void](New-Item -ItemType Directory -Path $scratch)
    $savedPath = $env:PATH
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    $checks = 0
    $expect = {
        param([bool]$Condition, [string]$What)
        $script:linuxChecks++
        if (-not $Condition) { throw "Linux runtime script fixture failed: $What" }
    }
    $script:linuxChecks = 0
    try {
        $fixture = Get-LinuxRuntimeFixtureFiles $Root
        $fakeBin = Join-Path $scratch 'bin'
        [void](New-Item -ItemType Directory -Path $fakeBin)
        [IO.File]::WriteAllText((Join-Path $fakeBin 'clang++-20'), "#!/bin/sh`necho 'stand-in clang version 20.0.0'`n", $utf8)
        $env:PATH = "$fakeBin;$savedPath"
        $script = ConvertTo-PosixArgument (Join-Path $Root 'tools\build-patched-rexruntime.sh')
        $sh = { param([string[]]$Arguments) Invoke-Captured $bash (@($script) + $Arguments) $Root 60 }

        # The selector and the staged names.
        $selector = ConvertTo-PosixArgument (Join-Path $Root 'tools\rexglue-stack.sh')
        $root = ConvertTo-PosixArgument $Root
        $names = Invoke-Captured $bash @('-c', ". '$selector' && rexglue_stack_name '$root'") $Root 30
        & $expect ($names.ExitCode -eq 0 -and $names.Output.Trim() -ceq $fixture.Stack) 'the selector names the active stack'
        $baselinePath = ConvertTo-PosixArgument (Join-Path $Root "patches\$($fixture.Stack)\baseline.env")
        $release = Invoke-Captured $bash @('-c', ". '$selector' && rexglue_staged_names '$baselinePath' Release") $Root 30
        $releaseNames = @($release.Output -split "`r?`n" | Where-Object { $_ })
        & $expect ($releaseNames -contains 'libSDL3.so.0' -and $releaseNames -contains 'librexgpu-xenos-vulkan.so' -and $releaseNames -contains 'librexbase.so') 'the Release layout holds the modules, the Vulkan plugin and SDL3 under its soname'
        & $expect (-not ($releaseNames | Where-Object { $_ -like '*rd.so*' -or $_ -eq 'librexruntime.so' -or $_ -eq 'librexgpu-xenos.so' })) 'the Release layout has no debug or monolithic names'
        $rd = Invoke-Captured $bash @('-c', ". '$selector' && rexglue_staged_names '$baselinePath' RelWithDebInfo") $Root 30
        & $expect (@($rd.Output -split "`r?`n" | Where-Object { $_ -like '*rd.so*' }).Count -eq $releaseNames.Count) 'RelWithDebInfo stages the rd variant of every module'

        # --list: the Linux patches in order, the fingerprint last.
        $list = & $sh @('--list')
        & $expect ($list.ExitCode -eq 0) "--list succeeds ($($list.Output))"
        $lines = @($list.Output -split "`r?`n" | Where-Object { $_ })
        $fingerprint = ($lines | Where-Object { $_ -like 'fingerprint *' }) -replace '^fingerprint ', ''
        $patchLines = @($lines | Where-Object { $_ -match '^\d{4}-' })
        & $expect ($fingerprint -match '^[0-9a-f]{64}$') 'the fingerprint is a SHA-256'
        & $expect ($patchLines.Count -gt 0 -and -not ($patchLines | Where-Object { $_ -like '*.windows.patch' })) 'no Windows-only patch is applied on Linux'
        & $expect ($patchLines -contains '0205-ui-achievement-toast-switch-and-heading.patch') 'the toast patch is part of the Linux series'
        & $expect ((($patchLines | Sort-Object { $_ } -CaseSensitive) -join '|') -ceq ($patchLines -join '|')) 'the patches are listed in order'

        # A synthetic installed SDK and its stamp.
        $sdk = Join-Path $scratch 'sdk'
        foreach ($lib in $fixture.Libs) { Write-FixtureFile (Join-Path $sdk $lib) "patched $lib" }
        foreach ($leaf in $fixture.Headers) { Write-FixtureFile (Join-Path $sdk $leaf) "header $leaf" }
        Write-FixtureFile (Join-Path $sdk 'lib\cmake\rexglue\rexglueConfigVersion.cmake') "set(PACKAGE_VERSION `"0.13.0`")`n"
        Write-FixtureFile (Join-Path $sdk 'lib\cmake\rexglue\rexglueConfig.cmake') "set(REXGLUE_VERSION_STRING `"0.13.0`")`n"
        Write-FixtureFile (Join-Path $sdk 'include\rex\version.h') "#define REXGLUE_VERSION_STRING `"0.13.0`"`n"
        $baseline = [IO.File]::ReadAllText((Join-Path $Root "patches\$($fixture.Stack)\baseline.env"))
        $commit = [regex]::Match($baseline, '(?m)^SDK_COMMIT=(.+?)\r?$').Groups[1].Value
        $sdkPosix = ConvertTo-PosixArgument $sdk
        $writeStamp = {
            param([string]$Inputs, [string[]]$Extra = @())
            $stamp = New-Object System.Collections.Generic.List[string]
            $stamp.AddRange([string[]]@('sdk_version=0.13.1', "sdk_commit=$commit", "inputs_sha256=$Inputs", 'compiler=stand-in', "patch_sha256=$('0' * 64)", 'patches=x', 'layout=modular'))
            foreach ($leaf in $fixture.Libs + $fixture.Headers) {
                $hash = (Get-FileHash -LiteralPath (Join-Path $sdk $leaf) -Algorithm SHA256).Hash.ToLowerInvariant()
                $stamp.Add("$hash  $leaf")
            }
            foreach ($line in $Extra) { $stamp.Add($line) }
            [IO.File]::WriteAllText((Join-Path $sdk 'rexruntime-patch.txt'), (($stamp -join "`n") + "`n"), $utf8)
        }
        $problem = { param($result, $text) $result.ExitCode -ne 0 -and $result.Output.Contains($text) }

        $missing = & $sh @('--check', $sdkPosix)
        & $expect (& $problem $missing 'is not built yet') 'an SDK without a stamp is reported as not built'
        & $writeStamp $fingerprint
        $good = & $sh @('--check', $sdkPosix)
        & $expect ($good.ExitCode -eq 0 -and $good.Output.Contains('ReXGlue patches: current')) "a matching stamp is current ($($good.Output))"

        & $writeStamp ('1' * 64)
        & $expect (& $problem (& $sh @('--check', $sdkPosix)) 'other inputs than the current ones') 'a stamp from other inputs is stale'
        & $writeStamp $fingerprint ("$('2' * 64)  lib/librexruntime.so")
        & $expect (& $problem (& $sh @('--check', $sdkPosix)) 'which is not part of this runtime') 'a foreign monolithic runtime in the stamp is refused'
        & $writeStamp $fingerprint

        $victim = Join-Path $sdk 'lib\librexkernel.so'
        [IO.File]::WriteAllText($victim, 'a stock or edited library', $utf8)
        & $expect (& $problem (& $sh @('--check', $sdkPosix)) 'librexkernel.so does not match the patched build') 'an edited library does not match the stamp'
        [IO.File]::WriteAllText($victim, 'patched lib/librexkernel.so', $utf8)
        $vulkan = Join-Path $sdk 'lib\librexgpu-xenos-vulkan.so'
        Remove-Item -LiteralPath $vulkan
        & $expect (& $problem (& $sh @('--check', $sdkPosix)) 'missing: lib/librexgpu-xenos-vulkan.so') 'a missing Vulkan plugin is refused'
        Write-FixtureFile $vulkan 'patched lib/librexgpu-xenos-vulkan.so'
        $header = Join-Path $sdk $fixture.Headers[0]
        [IO.File]::WriteAllText($header, 'a stock header', $utf8)
        & $expect (& $problem (& $sh @('--check', $sdkPosix)) 'does not match the patched build') 'a stock header does not match the stamp'
        Write-FixtureFile $header "header $($fixture.Headers[0])"
        & $expect ((& $sh @('--check', $sdkPosix)).ExitCode -eq 0) 'the repaired SDK is current again'

        $versionHeader = Join-Path $sdk 'include\rex\version.h'
        [IO.File]::WriteAllText($versionHeader, "#define REXGLUE_VERSION_STRING `"0.10.0`"`n", $utf8)
        & $expect (& $problem (& $sh @('--check', $sdkPosix)) 'mixed ReXGlue versions') 'an SDK whose headers disagree with its package is refused'
        $versionFiles = 'lib\cmake\rexglue\rexglueConfigVersion.cmake', 'lib\cmake\rexglue\rexglueConfig.cmake', 'include\rex\version.h'
        foreach ($case in @{ Version = '0.13.1'; Accepted = $true }, @{ Version = '0.10.0'; Accepted = $false }, @{ Version = '0.13.0'; Accepted = $true }) {
            foreach ($file in $versionFiles) {
                $path = Join-Path $sdk $file
                [IO.File]::WriteAllText($path, ([IO.File]::ReadAllText($path) -replace '0\.\d+\.\d+', $case.Version), $utf8)
            }
            $result = & $sh @('--check', $sdkPosix)
            if ($case.Accepted) { & $expect ($result.ExitCode -eq 0) "an SDK that consistently states $($case.Version) is current ($($result.Output))" }
            else { & $expect (& $problem $result 'wrong ReXGlue baseline') "an SDK that states $($case.Version) is refused" }
        }

        # Staged copies: the Release layout next to the program, and nothing of another configuration.
        $staged = Join-Path $scratch 'staged'
        foreach ($name in $releaseNames) { Copy-Item -LiteralPath (Join-Path $sdk "lib\$name") -Destination (Join-Path (New-Item -ItemType Directory -Force -Path $staged).FullName $name) }
        $stagedPosix = ConvertTo-PosixArgument $staged
        & $expect ((& $sh @('--check', $sdkPosix, '--staged', $stagedPosix)).ExitCode -eq 0) 'the staged Release layout matches the SDK'
        Remove-Item -LiteralPath (Join-Path $staged 'librexgpu-xenos-vulkan.so')
        & $expect (& $problem (& $sh @('--check', $sdkPosix, '--staged', $stagedPosix)) 'librexgpu-xenos-vulkan.so is not next to the program') 'a staged layout without the Vulkan plugin is refused'
        Copy-Item -LiteralPath (Join-Path $sdk 'lib\librexgpu-xenos-vulkan.so') -Destination $staged
        Write-FixtureFile (Join-Path $staged 'librexbase.so') 'a stale copy'
        & $expect (& $problem (& $sh @('--check', $sdkPosix, '--staged', $stagedPosix)) 'librexbase.so next to the program is not the one in') 'a stale staged library is refused'
        Copy-Item -LiteralPath (Join-Path $sdk 'lib\librexbase.so') -Destination $staged -Force
        Write-FixtureFile (Join-Path $staged 'librexbaserd.so') 'debug copy'
        & $expect (& $problem (& $sh @('--check', $sdkPosix, '--staged', $stagedPosix)) 'mixed configuration artifact') 'a debug-configuration library in a Release layout is refused'

        Write-Host "Modular Linux runtime scripts on fixtures (stand-in compiler, not a Linux build): $script:linuxChecks checks as expected."
        $script:StepChecks = $script:linuxChecks
    } finally {
        $env:PATH = $savedPath
        Remove-OwnScratch $scratch 'im2-linuxrt-'
    }
}
