function Assert-Rejected([scriptblock]$Command, [string]$Pattern) {
    try { & $Command | Out-Null }
    catch {
        if ($_.Exception.Message -like $Pattern) { return }
        throw
    }
    throw "Unexpected success. Expected $Pattern"
}

function Test-ScratchCleanup {
    $outer = New-BuildScratch
    $originalTemp = $env:TEMP
    $originalTmp = $env:TMP
    $scratch = $null
    try {
        $parent = [IO.Directory]::CreateDirectory((Join-Path $outer 'custom temp')).FullName
        $env:TEMP = "$parent\"
        $env:TMP = "$parent\"
        $scratch = New-BuildScratch
        try {
            $nested = [IO.Directory]::CreateDirectory((Join-Path $scratch 'nested')).FullName
            [IO.File]::WriteAllText((Join-Path $nested 'file.txt'), 'synthetic')
            foreach ($bad in @('', '.', '..', $parent, $Root, (Split-Path -Parent $Root),
                    (Join-Path $Root '.git'), (Join-Path $Root '.claude'))) {
                Assert-Rejected { Confirm-BuildScratch $bad } '*path*'
            }
            Assert-Rejected { Confirm-BuildScratch "$scratch\..\$(Split-Path -Leaf $scratch)" } '*unowned*'
            Assert-Rejected { Confirm-BuildScratch $nested } '*unowned*'
            $unowned = Join-Path $parent ('im2-build-' + [Guid]::NewGuid().ToString('N'))
            Assert-Rejected { Confirm-BuildScratch $unowned } '*unowned*'
            $neighbor = Join-Path "$parent-larger" 'child'
            Assert-Rejected { Confirm-LocalPath $parent $neighbor } '*escapes*'
            $junction = Join-Path $scratch 'linked'
            New-Item -ItemType Junction -Path $junction -Target $nested | Out-Null
            try {
                Assert-Rejected { Confirm-LocalPath $scratch (Join-Path $junction 'file.txt') } '*Linked path*'
                Assert-Rejected { Confirm-BuildScratch $scratch } '*Unexpected scratch contents*'
            } finally {
                $link = Get-Item -LiteralPath $junction -Force
                if ($link.LinkType -ne 'Junction' -or $link.FullName -ne $junction -or (Split-Path -Parent $junction) -ne $scratch) {
                    throw "Unexpected junction fixture: $junction"
                }
                [IO.Directory]::Delete($junction, $false)
            }
        } finally { Remove-BuildScratch ($scratch.ToUpperInvariant() + '\') }
    } finally {
        $env:TEMP = $originalTemp
        $env:TMP = $originalTmp
        if ($scratch -and (Test-Path -LiteralPath $scratch)) { throw "Preserved scratch directory: $outer (contains $scratch)" }
        Remove-BuildScratch $outer
    }
    Write-Host "Scratch removed under $(Get-BuildTempRoot) with PowerShell $($PSVersionTable.PSVersion)"
}

function Test-GuestHost([string]$Sdk, [string]$Trg) {
    if (-not $Sdk -or -not $Trg) { throw 'Pass -SdkDir and -TrgDir to the BringUp group.' }
    $Sdk = (Resolve-Path -LiteralPath $Sdk).ProviderPath
    $Trg = (Resolve-Path -LiteralPath $Trg).ProviderPath
    $toolchain = Get-BuildToolchain
    $savedEnv = Save-BuildEnvironment
    $scratch = New-BuildScratch
    try {
        Import-BuildEnvironment $toolchain
        $options = @('-S', $Root, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=RelWithDebInfo',
            '-DCMAKE_C_COMPILER=clang', '-DCMAKE_CXX_COMPILER=clang++', '-DIM2_BUILD_LAUNCHER=ON', '-DBUILD_TESTING=OFF',
            "-DIM2_REXGLUE_SDK_DIR=$Sdk", "-DIM2_TRG_LAUNCHER_DIR=$Trg")
        $missing = Join-Path $scratch 'missing'
        $hasGuest = Test-Path -LiteralPath (Join-Path $Root 'generated/codegen-inputs.stamp')
        if (-not $hasGuest) {
            $ErrorActionPreference = 'Continue'
            $output = & cmake @options -B $missing -DIM2_REQUIRE_GUEST=ON 2>&1
            $code = $LASTEXITCODE
            $ErrorActionPreference = 'Stop'
            if ($code -eq 0 -or ($output -join ' ') -notmatch 'Verified guest sources are missing') { throw ($output -join "`n") }
            Write-Host 'CMake rejected the missing guest.'
        }
        # A generated guest already defines the host object; a second definition would redefine the fingerprint.
        $guest = @()
        if ($hasGuest) {
            $stamp = [IO.File]::ReadAllText((Join-Path $Sdk 'rexruntime-patch.txt'))
            $fingerprint = [regex]::Match($stamp, '(?m)^inputs_sha256=([0-9a-f]+)').Groups[1].Value
            if (-not $fingerprint) { throw 'The SDK stamp has no runtime fingerprint.' }
        } else {
            $fingerprint = 'a' * 64
            $hook = Join-Path $scratch 'host-syntax.cmake'
            [IO.File]::WriteAllText($hook, "cmake_language(DEFER CALL im2_configure_guest_host iron_man_2_host_source $fingerprint)`n")
            $guest = @("-DCMAKE_PROJECT_iron_man_2_INCLUDE=$hook")
        }
        $build = Join-Path $scratch 'host'
        Invoke-Native 'Configure host syntax check' { cmake @options -B $build @guest }
        Invoke-Native 'Compile guest-enabled host object' {
            cmake --build $build --target iron_man_2_host_source --parallel 2
        }
        Invoke-Native 'Compile launcher unit' {
            cmake --build $build --target CMakeFiles/iron_man_2_launcher.dir/src/launcher.cpp.obj
        }
        $ninja = [IO.File]::ReadAllText((Join-Path $build 'build.ninja'))
        if ($ninja -notmatch 'IM2_HAS_GUEST=1' -or $ninja -notmatch "IM2_RUNTIME_FINGERPRINT=.*$fingerprint") {
            throw 'The isolated host object was compiled without the guest definitions.'
        }
        if (-not (Select-String -LiteralPath (Join-Path $build 'CMakeFiles/VerifyGlobs.cmake') -SimpleMatch 'generated/codegen-inputs.stamp' -Quiet)) {
            throw 'CMake did not watch for the guest stamp.'
        }
    } finally {
        Restore-BuildEnvironment $savedEnv
        Remove-BuildScratch $scratch
    }
}

function Test-BringUpFailures {
    $scratch = New-BuildScratch
    try {
        $identity = Get-GameIdentity $Root
        $metadata = [IO.Directory]::CreateDirectory((Join-Path $scratch 'metadata')).FullName
        $stamp = Join-Path $scratch 'codegen-inputs.stamp'
        $sources = @'
set(GENERATED_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/iron_man_2_init.cpp
    ${CMAKE_CURRENT_LIST_DIR}/iron_man_2_register.cpp
    ${CMAKE_CURRENT_LIST_DIR}/iron_man_2_recomp.0.cpp
)
'@
        [IO.File]::WriteAllText((Join-Path $metadata 'sources.cmake'), $sources)
        foreach ($name in 'init.h', 'register.cpp', 'recomp.0.cpp', 'funcs.h', 'funcs.0.h') {
            [IO.File]::WriteAllText((Join-Path $metadata "iron_man_2_$name"), 'Metadata validator fixture only')
        }
        [IO.File]::WriteAllText((Join-Path $metadata 'iron_man_2_pch.h'), "#define REX_IMAGE_BASE $($identity.ImageBase)ull")
        $init = Join-Path $metadata 'iron_man_2_init.cpp'
        $table = "PPCFuncMapping kPPCFuncMappings[] = {
    { $($identity.EntryPoint), entry_from_metadata },
};"
        [IO.File]::WriteAllText($init, $table)
        $names = @(Get-CodegenOutputFiles $metadata $identity)
        [IO.File]::WriteAllText($stamp, (Get-CodegenStampText 'test input' $metadata $names))
        Assert-CodegenOutputStamp $stamp 'test input' $metadata $identity
        $legacy = "schema=1`nruntime=$('a' * 64)`nrexglue=$('b' * 64)"
        $current = "schema=2`nrexglue=$('b' * 64)"
        [IO.File]::WriteAllText($stamp, (Get-CodegenStampText $legacy $metadata $names))
        Assert-CodegenOutputStamp $stamp $current $metadata $identity ('a' * 64)
        Assert-Rejected { Assert-CodegenOutputStamp $stamp $current $metadata $identity ('e' * 64) } '*stale*'
        Assert-Rejected { Assert-CodegenOutputStamp $stamp ($current.Replace('b', 'c')) $metadata $identity ('a' * 64) } '*stale*'
        Assert-Rejected { Assert-CodegenOutputStamp $stamp 'changed input' $metadata $identity } '*stale*'
        $unrelated = Join-Path $metadata 'keep.txt'
        $obsolete = 'iron_man_2_recomp.12.cpp'
        [IO.File]::WriteAllText($unrelated, 'not a generated file')
        [IO.File]::WriteAllText((Join-Path $metadata $obsolete), 'obsolete')
        $previous = Get-StampedCodegenOutputs $stamp
        $previous[$obsolete] = Get-FileSha256 (Join-Path $metadata $obsolete)
        $next = (New-Item -ItemType Directory -Path (Join-Path $scratch 'next')).FullName
        foreach ($name in $names) { [IO.File]::Copy((Join-Path $metadata $name), (Join-Path $next $name)) }
        $part = 'iron_man_2_recomp.0.cpp'
        $oldPart = Join-Path $metadata $part
        $partTime = [IO.File]::GetLastWriteTimeUtc($oldPart)
        [IO.File]::AppendAllText((Join-Path $next $part), ' changed')
        $nextStamp = Join-Path $scratch 'next.stamp'
        [IO.File]::WriteAllText($nextStamp, 'new stamp')
        $heldStamp = [IO.File]::Open($stamp, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
        try {
            Assert-Rejected { Publish-CodegenOutput $next $metadata $names $previous $nextStamp $stamp } '*codegen-inputs.stamp*'
        } finally { $heldStamp.Dispose() }
        if ((Get-FileSha256 $oldPart) -ne $previous[$part] -or [IO.File]::GetLastWriteTimeUtc($oldPart) -ne $partTime -or
            -not (Test-Path -LiteralPath (Join-Path $metadata $obsolete))) { throw 'Publication did not roll back.' }
        $pch = Join-Path $metadata 'iron_man_2_pch.h'
        $mtime = [IO.File]::GetLastWriteTimeUtc($pch)
        $published = Publish-CodegenOutput $next $metadata $names $previous
        if ($published.Written -ne 1 -or $published.Deleted -ne 1 -or [IO.File]::GetLastWriteTimeUtc($pch) -ne $mtime -or
            (Test-Path -LiteralPath (Join-Path $metadata $obsolete)) -or -not (Test-Path -LiteralPath $unrelated)) {
            throw 'Publication changed an unchanged file or failed to remove a stamped obsolete output.'
        }
        [IO.File]::WriteAllText($stamp, (Get-CodegenStampText 'test input' $metadata $names))
        [IO.File]::AppendAllText((Join-Path $metadata 'iron_man_2_funcs.0.h'), ' changed')
        Assert-Rejected { Assert-CodegenOutputStamp $stamp 'test input' $metadata $identity } '*stale*'
        [IO.File]::WriteAllText($init, $table.Replace($identity.EntryPoint, '0x00000001'))
        Assert-Rejected { Assert-CodegenOutputStamp $stamp 'test input' $metadata $identity } '*No mapping for guest entry point*'

        $sdk = [IO.Directory]::CreateDirectory((Join-Path $scratch 'sdk/bin')).Parent.FullName
        $stage = [IO.Directory]::CreateDirectory((Join-Path $scratch 'stage')).FullName
        [IO.File]::WriteAllText((Join-Path $stage 'iron_man_2.exe'), 'test fixture')
        foreach ($file in Get-RuntimeDllNames 'Release') {
            [IO.File]::WriteAllText((Join-Path $sdk "bin/$file"), 'test fixture')
            [IO.File]::WriteAllText((Join-Path $stage $file), 'test fixture')
        }
        [IO.File]::WriteAllText((Join-Path $sdk $RuntimeStampName), 'expected fingerprint')
        [IO.File]::WriteAllText((Join-Path $stage $RuntimeStampName), 'stale fingerprint')
        if (-not (@(Test-StagedRuntime $sdk $stage 'Release') -match 'rexruntime-patch.txt')) { throw 'Stale staged fingerprint was accepted.' }
        $plugin = Join-Path $stage (@(Get-RuntimeDllNames 'Release') | Where-Object { $_ -like 'rexgpu-xenos-*' } | Select-Object -First 1)
        if (-not (Test-Path -LiteralPath $plugin -PathType Leaf)) { throw 'The staging fixture has no GPU plugin.' }
        $pluginTime = [IO.File]::GetLastWriteTimeUtc($plugin)
        Sync-StagedRuntime $sdk $stage 'Release'
        if (@(Test-StagedRuntime $sdk $stage 'Release').Count) { throw 'Matching staged fingerprint was rejected.' }
        if ([IO.File]::GetLastWriteTimeUtc($plugin) -ne $pluginTime) { throw 'Runtime staging touched an unchanged plugin.' }

        $RuntimePatchDir = (New-Item -ItemType Directory -Path (Join-Path $scratch 'patches')).FullName
        $gpu = Join-Path $RuntimePatchDir '0001-gpu.patch'
        $loader = Join-Path $RuntimePatchDir '0002-loader.patch'
        [IO.File]::WriteAllText($gpu, 'diff --git a/src/graphics/gpu.cpp b/src/graphics/gpu.cpp')
        [IO.File]::WriteAllText($loader, 'diff --git a/src/system/xex_module.cpp b/src/system/xex_module.cpp')
        $allPatches = Get-RuntimePatchSetSha256
        $loaderPatches = Get-RuntimeCodegenPatchSha256
        [IO.File]::AppendAllText($gpu, "`nGPU-only edit")
        if ((Get-RuntimeCodegenPatchSha256) -ne $loaderPatches -or (Get-RuntimePatchSetSha256) -eq $allPatches) {
            throw 'A GPU-only edit did not stay out of the codegen fingerprint.'
        }
        [IO.File]::AppendAllText($loader, "`nXEX loader edit")
        if ((Get-RuntimeCodegenPatchSha256) -eq $loaderPatches) { throw 'An XEX loader edit was ignored.' }
    } finally { Remove-BuildScratch $scratch }
}

function Test-CodegenProcessFailure {
    $scratch = New-BuildScratch
    try {
        $fixture = Join-Path $scratch 'fixture'
        $temp = (New-Item -ItemType Directory -Path (Join-Path $scratch 'temp')).FullName
        foreach ($name in 'tools/rexglue/win-amd64/bin', 'src', 'game/xex', $CodegenOutput) {
            [IO.Directory]::CreateDirectory((Join-Path $fixture $name)) | Out-Null
        }
        foreach ($name in 'codegen.ps1', 'codegen-inputs.ps1', 'build-common.ps1', 'rexruntime-patch.ps1') {
            [IO.File]::Copy((Join-Path $PSScriptRoot $name), (Join-Path $fixture "tools/$name"))
        }
        $sdk = Join-Path $fixture 'tools/rexglue/win-amd64'
        $exe = Join-Path $sdk 'bin/rexglue.exe'
        [IO.File]::Copy((Join-Path $env:SystemRoot 'System32/findstr.exe'), $exe)
        [IO.File]::WriteAllText((Join-Path $sdk $RuntimeStampName), "$(Get-FileSha256 $exe)  bin/rexglue.exe`n")
        [IO.File]::AppendAllText((Join-Path $fixture 'tools/rexruntime-patch.ps1'),
            "`nfunction Test-PatchedRuntime { return @() }`nfunction Get-RuntimeCodegenPatchSha256 { return 'fixture' }`n")
        $xex = Join-Path $fixture $CodegenXex
        [IO.File]::WriteAllText($xex, 'synthetic executable input')
        $digest = (Get-FileSha256 $xex) -replace '([a-f0-9]{2})', '0x$1, '
        [IO.File]::WriteAllText((Join-Path $fixture 'src/game_manifest.h'),
            "kXexSha256 = { $digest }; kImageBase = 0x82000000; kEntryPoint = 0x82000004;")
        [IO.File]::WriteAllText((Join-Path $fixture $CodegenManifest), '# synthetic manifest')
        $stamp = Join-Path $fixture $CodegenStamp
        $outputFile = Join-Path $fixture "$CodegenOutput/iron_man_2_recomp.0.cpp"
        [IO.File]::WriteAllText($stamp, 'previous stamp')
        [IO.File]::WriteAllText($outputFile, 'previous guest source')
        $mtime = [IO.File]::GetLastWriteTimeUtc($outputFile)
        $oldTemp, $oldTmp = $env:TEMP, $env:TMP
        try {
            $env:TEMP = $env:TMP = $temp
            Assert-Rejected { & (Join-Path $fixture 'tools/codegen.ps1') } '*ReXGlue codegen failed*'
        } finally {
            $env:TEMP = $oldTemp
            $env:TMP = $oldTmp
        }
        if (([IO.File]::ReadAllText($stamp)) -cne 'previous stamp' -or
            ([IO.File]::ReadAllText($outputFile)) -cne 'previous guest source' -or
            [IO.File]::GetLastWriteTimeUtc($outputFile) -ne $mtime) { throw 'Failed codegen changed the previous output.' }
        if (@(Get-ChildItem -LiteralPath $temp -Force).Count) { throw "Codegen left residual files under $temp" }
    } finally {
        if ($temp -and @(Get-ChildItem -LiteralPath $temp -Force).Count) { throw "Preserved scratch directory: $scratch" }
        Remove-BuildScratch $scratch
    }
}

function Test-DevFlow {
    $ast = [Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot 'build.ps1'), [ref]$null, [ref]$null)
    $parameters = @($ast.ParamBlock.Parameters)
    $names = @($parameters | ForEach-Object { $_.Name.VariablePath.UserPath })
    if ($names -contains 'Iso') { throw 'build.ps1 must not take a media path.' }
    $required = @($parameters | Where-Object {
        $_.Attributes | Where-Object { $_.TypeName.Name -eq 'Parameter' -and "$($_.NamedArguments.Argument)" -match 'true' }
    })
    if ($required.Count) { throw 'build.ps1 must run with no mandatory parameter.' }
    foreach ($name in 'Run', 'Config', 'Jobs') { if ($names -notcontains $name) { throw "build.ps1 lost -$name." } }

    $scratch = New-BuildScratch
    try {
        $none = ''
        Assert-Rejected { Resolve-DevMedia $scratch $DevMediaPointer $none } '*No local game media*'
        $pointer = Join-Path $scratch $DevMediaPointer
        [IO.Directory]::CreateDirectory((Split-Path -Parent $pointer)) | Out-Null
        [IO.File]::WriteAllText($pointer, "# comment`n")
        Assert-Rejected { Resolve-DevMedia $scratch $DevMediaPointer $none } '*No local game media*'
        $media = Join-Path $scratch 'disc.iso'
        [IO.File]::WriteAllText($media, 'synthetic')
        [IO.File]::WriteAllText($pointer, "# comment`n`"$media`"`n")
        if ((Resolve-DevMedia $scratch $DevMediaPointer $none) -ne $media) { throw 'Pointer file was not resolved.' }
        $other = Join-Path $scratch 'other.iso'
        [IO.File]::WriteAllText($other, 'synthetic')
        if ((Resolve-DevMedia $scratch $DevMediaPointer $other) -ne $other) { throw 'The environment value must win.' }
        [IO.File]::WriteAllText($pointer, "relative.iso`n")
        Assert-Rejected { Resolve-DevMedia $scratch $DevMediaPointer $none } '*must be absolute*'
        [IO.File]::WriteAllText($pointer, (Join-Path $scratch 'absent.iso'))
        Assert-Rejected { Resolve-DevMedia $scratch $DevMediaPointer $none } '*was not found*'
        [IO.File]::WriteAllText($pointer, $scratch)
        Assert-Rejected { Resolve-DevMedia $scratch $DevMediaPointer $none } '*was not found*'
        Assert-Rejected { Resolve-DevMedia $scratch '..\outside.txt' $none } '*escapes*'
    } finally { Remove-BuildScratch $scratch }

    $jobs = Get-BuildJobLimit -RequestedJobs 3 -AvailableMemoryMB 1000 -CpuCount 32
    if ($jobs.Jobs -ne 3 -or $jobs.Source -ne 'cli') { throw 'An explicit job count must win.' }
    $jobs = Get-BuildJobLimit -AvailableMemoryMB 1000 -CpuCount 32 -EnvOverride '5'
    if ($jobs.Jobs -ne 5 -or $jobs.Source -ne 'env') { throw 'The environment job count must win over memory.' }
    $jobs = Get-BuildJobLimit -AvailableMemoryMB 2048 -CpuCount 32
    if ($jobs.Jobs -ne 1 -or $jobs.Source -ne 'low-memory') { throw 'Low memory must build with one job.' }
    $jobs = Get-BuildJobLimit -AvailableMemoryMB 12288 -CpuCount 32
    if ($jobs.Jobs -ne 6 -or $jobs.Source -ne 'memory-aware') { throw "Memory limit gave $($jobs.Jobs) jobs." }
    $jobs = Get-BuildJobLimit -AvailableMemoryMB 262144 -CpuCount 64
    if ($jobs.Jobs -ne 8) { throw 'The automatic job cap is 8.' }
    $jobs = Get-BuildJobLimit -AvailableMemoryMB $null -CpuCount 16
    if ($jobs.Jobs -ne 2 -or $jobs.Source -ne 'fallback') { throw 'Unknown memory must fall back to two jobs.' }
}

function Test-LauncherSeries([string]$Trg) {
    if (-not $Trg) { throw 'Pass -TrgDir to the Launcher group.' }
    $Trg = (Resolve-Path -LiteralPath $Trg).ProviderPath
    $patches = @(Get-ChildItem -LiteralPath (Join-Path $Root 'patches/trg-launcher') -Filter '*.patch' | Sort-Object Name)
    if ($patches.Count -lt 19) { throw "Expected the sidebar, footer, render scale, backdrop, open handler, navigation and UTF-8 path patches. Found $($patches.Count)." }
    for ($i = 0; $i -lt $patches.Count; ++$i) {
        if ($patches[$i].Name -notmatch ('^{0:D4}-' -f ($i + 1))) { throw "Patch numbering has a gap at $($patches[$i].Name)" }
    }
    $scratch = New-BuildScratch
    try {
        foreach ($name in 'CMakeLists.txt', 'include', 'src') {
            Copy-Item -LiteralPath (Join-Path $Trg $name) -Destination (Join-Path $scratch $name) -Recurse
        }
        $env:GIT_CEILING_DIRECTORIES = Split-Path -Parent $scratch
        try {
            foreach ($patch in $patches) {
                & git -C $scratch apply --ignore-whitespace $patch.FullName
                if ($LASTEXITCODE) { throw "$($patch.Name) does not apply." }
            }
        } finally { Remove-Item Env:GIT_CEILING_DIRECTORIES }
        $header = [IO.File]::ReadAllText((Join-Path $scratch 'include/trg/launcher.h'))
        foreach ($needed in 'SetRenderScale', 'sidebar_scroll_', 'backdrop') {
            if ($header -notmatch $needed) { throw "Patched launcher.h lacks $needed." }
        }
        $platform = [IO.File]::ReadAllText((Join-Path $scratch 'include/trg/platform.h'))
        if ($platform -notmatch 'SetOpenHandler') { throw 'Patched platform.h lacks SetOpenHandler.' }
        $source = [IO.File]::ReadAllText((Join-Path $scratch 'src/launcher.cpp'))
        foreach ($needed in 'CancelPressed', 'ImGuiChildFlags_NavFlattened') {
            if ($source -notmatch $needed) { throw "Patched launcher.cpp lacks $needed." }
        }
        # utf8_path.h keeps it in its C++17 branch only.
        $deprecated = @(Get-ChildItem -LiteralPath (Join-Path $scratch 'src'), (Join-Path $scratch 'include') -Recurse -File |
            Where-Object { $_.Name -ne 'utf8_path.h' } | Select-String -SimpleMatch 'std::filesystem::u8path')
        if ($deprecated.Count) { throw "std::filesystem::u8path is deprecated in C++20: $($deprecated[0].Path):$($deprecated[0].LineNumber)" }
    } finally { Remove-BuildScratch $scratch }
}

function Test-BuildEnvironment {
    $saved = Save-BuildEnvironment
    $path = $env:PATH
    $toolchain = Get-BuildToolchain
    $lengths = @()
    try {
        foreach ($pass in 1, 2) {
            Import-BuildEnvironment $toolchain
            if (-not $env:VCToolsVersion) { throw 'The x64 environment was not imported.' }
            foreach ($tool in 'clang++', 'cmake', 'ninja') {
                if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool is not on PATH after the import." }
            }
            if ($env:PATH -match 'msys64') { throw 'MSYS2 is still on PATH after the import.' }
            $lengths += $env:PATH.Length
            Restore-BuildEnvironment $saved
            if ($env:PATH -cne $path -or $env:VCToolsVersion -cne $saved['VCToolsVersion']) { throw 'The environment was not restored.' }
        }
        $env:PATH += ';' + ('C:\im2-environment-' + ('x' * 240) + ';') * 35
        $env:VCToolsVersion = 'stale'
        $cold = $toolchain.Clone()
        $cold.Remove('Environment')
        Import-BuildEnvironment $cold
        if ($env:PATH.Length -ge 8000 -or $env:VCToolsVersion -eq 'stale') { throw 'Unsafe inherited build environment.' }
        $importedPath = $env:PATH
        Import-BuildEnvironment $toolchain
        if ($env:PATH -cne $importedPath) { throw 'Reimporting the build environment changed PATH.' }
    } finally { Restore-BuildEnvironment $saved }
    if ($lengths[0] -ne $lengths[1]) { throw "PATH grows between imports: $($lengths -join ' -> ')" }
    Write-Host "PATH is $($lengths[0]) characters after each import."
}
