# patches\rexglue-sdk-stack.env selects the active patch stack and its baseline.env; a tree without it uses rexglue-sdk.
function Get-RexglueStackName([string]$Root) {
    $selector = Join-Path $Root 'patches\rexglue-sdk-stack.env'
    if (-not (Test-Path -LiteralPath $selector -PathType Leaf)) { return 'rexglue-sdk' }
    $name = $null
    foreach ($line in [IO.File]::ReadAllLines($selector)) {
        if ($line -match '^\s*ACTIVE_SDK_STACK\s*=\s*(.*?)\s*$') { $name = $Matches[1] }
    }
    if ($name -notmatch '^rexglue-sdk(-v[0-9]+(\.[0-9]+)*)?$') {
        throw 'patches\rexglue-sdk-stack.env must set ACTIVE_SDK_STACK to rexglue-sdk or rexglue-sdk-vX.Y'
    }
    if (-not (Test-Path -LiteralPath (Join-Path $Root "patches\$name\baseline.env") -PathType Leaf)) {
        throw "patches\$name\baseline.env (selected by patches\rexglue-sdk-stack.env) does not exist"
    }
    return $name
}

$RuntimePatchDir = Join-Path (Split-Path $PSScriptRoot -Parent) "patches\$(Get-RexglueStackName (Split-Path $PSScriptRoot -Parent))"
$RuntimeStampName = 'rexruntime-patch.txt'
$RuntimeFiles = @('bin/rexruntime.dll', 'bin/rexruntimerd.dll', 'lib/rexruntime.lib', 'lib/rexruntimerd.lib',
                  'bin/rexgpu-xenos.dll', 'bin/rexgpu-xenosrd.dll', 'bin/rexglue.exe')
# How the patched files are built; part of the fingerprint, so changing them invalidates the installed files.
$RuntimePlatform = 'windows'
$RuntimeBuildFlags = '-march=x86-64-v2'
$RuntimeLinkerFlags = '-Xlinker /defaultlib:oldnames.lib -Xlinker /defaultlib:legacy_stdio_definitions.lib'
$RuntimeBuildTargets = @('rexruntime', 'rexgpu-xenos')
# The code generator runs beside the Release runtime, so it is built for Release only.
$RuntimeReleaseOnlyTargets = @('rexglue')
$RuntimeBuildConfigs = @('RelWithDebInfo', 'Release')
$SdkSourceRoots = @('src', 'include', 'tests', 'cmake', 'resources', 'CMakeLists.txt')
$SdkSourceStampName = '.im2-source-stamp'

function Invoke-Native([string]$What, [scriptblock]$Command) {
    & $Command
    if ($LASTEXITCODE) { throw "$What failed ($LASTEXITCODE)" }
}

# Release profile-guided optimization of the GPU plugin (patch 0056): used when the project's profile exists.
# A profile belongs to the SDK it was collected from: the modular stack reads its own file, never the v0.10 one.
function Get-RuntimePgo {
    $name = if (Test-RuntimeModular) { "rexgpu-xenos-$((Read-RuntimeBaseline).SDK_VERSION).profdata" } else { 'rexgpu-xenos.profdata' }
    $profileFile = Join-Path (Split-Path $PSScriptRoot -Parent) "patches\rexglue-sdk-pgo\$name"
    if (Test-Path -LiteralPath $profileFile -PathType Leaf) {
        return @{ Mode = "use $(Get-FileSha256 $profileFile)"; Profile = $profileFile }
    }
    return @{ Mode = 'off'; Profile = '' }
}

function Get-VisualStudioRoot {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { throw 'Visual Studio Installer (vswhere.exe) not found' }
    $vsRoot = "$(& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.Llvm.Clang -property installationPath)".Trim()
    if (-not $vsRoot) { throw 'Visual Studio with the C++ x64 tools and C++ Clang tools is required' }
    return $vsRoot
}

# The clang and MSVC toolset versions ReXGlue is built with.
$script:RuntimeCompiler = $null
function Get-RuntimeCompiler {
    if (-not $script:RuntimeCompiler) {
        $vsRoot = Get-VisualStudioRoot
        $clang = "$(& (Join-Path $vsRoot 'VC\Tools\Llvm\x64\bin\clang++.exe') --version | Select-Object -First 1)".Trim()
        $msvc = "$(Get-Content -LiteralPath (Join-Path $vsRoot 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt') -TotalCount 1)".Trim()
        $script:RuntimeCompiler = "$clang; MSVC $msvc"
    }
    return $script:RuntimeCompiler
}

function Read-RuntimeBaseline {
    $values = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $RuntimePatchDir 'baseline.env')) {
        if ($line -match '^\s*([A-Z0-9_]+)=(.*)$') { $values[$Matches[1]] = $Matches[2].Trim() }
    }
    return $values
}

function Test-RuntimeModular { return (Read-RuntimeBaseline)['SDK_RUNTIME_LAYOUT'] -eq 'modular' }

function Get-RuntimeBaselineList([string]$Key) {
    $value = (Read-RuntimeBaseline)[$Key]
    if (-not $value) { return @() }
    return @($value -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ })
}

function Get-RuntimeConfigSuffix([string]$Config) {
    $suffix = @{ Debug = 'd'; RelWithDebInfo = 'rd'; Release = '' }[$Config]
    if ($null -eq $suffix) { throw "Unsupported runtime configuration: $Config" }
    return $suffix
}

# The modular runtime of one configuration: Leaf is the path in the SDK folder; IsRuntime is set for modules a patched
# install must not take from the stock release.
function Get-RuntimeModularFiles([string]$Config) {
    $suffix = Get-RuntimeConfigSuffix $Config
    $omits = @(if ($Config -eq 'Release') { Get-RuntimeBaselineList 'SDK_RELEASE_OMITS' })
    $patched = @(Get-RuntimeBaselineList 'SDK_WINDOWS_PATCHED_MODULES')
    foreach ($module in @(Get-RuntimeBaselineList 'SDK_WINDOWS_MODULES')) {
        if ($omits -contains $module) { continue }
        [pscustomobject]@{ Config = $Config; Leaf = "bin/$module$suffix.dll"; IsRuntime = ($patched -contains $module) }
    }
    foreach ($module in @(Get-RuntimeBaselineList 'SDK_WINDOWS_IMPORT_LIBS') + @(Get-RuntimeBaselineList 'SDK_WINDOWS_PATCHED_IMPORT_LIBS')) {
        if ($omits -contains $module) { continue }
        [pscustomobject]@{ Config = $Config; Leaf = "lib/$module$suffix.lib"; IsRuntime = $false }
    }
    foreach ($static in @(Get-RuntimeBaselineList 'SDK_WINDOWS_STATIC_LIBS')) {
        [pscustomobject]@{ Config = $Config; Leaf = "lib/$static$suffix.lib"; IsRuntime = $false }
    }
}

# The SDK headers the patches add or change: a patched install carries them so the project compiles against what the
# runtime was built with.
function Get-RuntimeHeaderLeaves {
    if (-not (Test-RuntimeModular)) { return @() }
    $leaves = @{}
    foreach ($patch in Get-RuntimePatchFiles) {
        foreach ($match in (Select-String -LiteralPath $patch.FullName -Pattern '^diff --git a/(include/rex/\S+) b/')) {
            $leaves[$match.Matches[0].Groups[1].Value] = $true
        }
    }
    $names = [string[]]@($leaves.Keys)
    [Array]::Sort($names, [StringComparer]::Ordinal)
    return $names
}

# Every file of the patched runtime, for all build configurations, with the code generator that runs beside Release.
function Get-RuntimeFileLeaves {
    if (-not (Test-RuntimeModular)) { return $RuntimeFiles }
    $leaves = @()
    foreach ($config in $RuntimeBuildConfigs) { $leaves += @(Get-RuntimeModularFiles $config | ForEach-Object { $_.Leaf }) }
    return $leaves + @('bin/rexglue.exe')
}

# Files and patched headers, in the order the stamp lists them.
function Get-RuntimeStampLeaves { return @(Get-RuntimeFileLeaves) + @(Get-RuntimeHeaderLeaves) }

function Get-RuntimeTargets([string]$Config) {
    if (-not (Test-RuntimeModular)) {
        if ($Config -eq 'Release') { return $RuntimeBuildTargets + $RuntimeReleaseOnlyTargets }
        return $RuntimeBuildTargets
    }
    $omits = @(if ($Config -eq 'Release') { Get-RuntimeBaselineList 'SDK_RELEASE_OMITS' })
    $targets = @(Get-RuntimeBaselineList 'SDK_WINDOWS_MODULES' | Where-Object { $omits -notcontains $_ } |
        ForEach-Object { if ($_ -eq 'SDL3') { 'SDL3-shared' } else { $_ } })
    $targets += @(Get-RuntimeBaselineList 'SDK_WINDOWS_STATIC_LIBS')
    if ($Config -eq 'Release') { $targets += $RuntimeReleaseOnlyTargets }
    return $targets
}

# Hashes through .NET directly: the Get-FileHash cmdlet costs several milliseconds a call, and this runs for every patch and staged file.
function Get-FileSha256([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path)
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $stream = [IO.File]::OpenRead($full)
        try { return ([BitConverter]::ToString($sha.ComputeHash($stream)) -replace '-', '').ToLowerInvariant() }
        finally { $stream.Dispose() }
    } finally { $sha.Dispose() }
}

function Get-TextSha256([string]$Text) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return ([BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($Text))) -replace '-', '').ToLowerInvariant() }
    finally { $sha.Dispose() }
}

# NNNN-name.patch applies on every platform, NNNN-name.windows.patch only here and NNNN-name.linux.patch only on
# Linux (tools/build-patched-rexruntime.sh). The numbers are unique, so the order is unambiguous.
$RuntimePatchNamePattern = '^(?<number>[0-9]{4})-[a-z0-9]+(-[a-z0-9]+)*(\.(?<platform>windows|linux))?\.patch$'

# The patches this platform applies, in the order they are applied (by ordinal name).
function Get-RuntimePatchFiles([string]$Platform = $RuntimePlatform) {
    $files = @{}
    $numbers = @{}
    foreach ($file in Get-ChildItem -LiteralPath $RuntimePatchDir -Filter '*.patch' -File) {
        if ($file.Name -notmatch $RuntimePatchNamePattern) { throw "$RuntimePatchDir\$($file.Name) is not named NNNN-name[.windows|.linux].patch" }
        $number = $Matches['number']
        if ($numbers.ContainsKey($number)) { throw "$RuntimePatchDir\$($file.Name) and $($numbers[$number]) share the number $number" }
        $numbers[$number] = $file.Name
        if ($Matches['platform'] -and $Matches['platform'] -ne $Platform) { continue }
        $files[$file.Name] = $file
    }
    if (-not $files.Count) { throw "No patches in $RuntimePatchDir" }
    $names = [string[]]@($files.Keys)
    [Array]::Sort($names, [StringComparer]::Ordinal)
    return @($names | ForEach-Object { $files[$_] })
}

# One hash for the whole set: every patch's name and hash, in order.
function Get-RuntimePatchSetSha256 {
    return Get-TextSha256 ((Get-RuntimePatchFiles | ForEach-Object { "$($_.Name) $(Get-FileSha256 $_.FullName)" }) -join "`n")
}

function Get-RuntimeCodegenPatchSha256 {
    # rexglue.exe also uses the runtime's XEX loader and kernel export resolver.
    $inputs = '^diff --git a/(src/(codegen|rexglue|system|kernel|filesystem|core)/|include/rex/(codegen|system|kernel|filesystem|memory|platform|ppc)/|resources/templates/|cmake/|CMakeLists[.]txt)'
    $lines = foreach ($patch in Get-RuntimePatchFiles) {
        if (Select-String -LiteralPath $patch.FullName -Pattern $inputs -Quiet) {
            "$($patch.Name) $(Get-FileSha256 $patch.FullName)"
        }
    }
    return Get-TextSha256 ($lines -join "`n")
}

# The fingerprint of everything the patched files are built from: the ReXGlue baseline, the platform, the compiler,
# the build settings and the ordered patch set.
function Get-RuntimeInputsSha256 {
    $baseline = Read-RuntimeBaseline
    $lines = @("sdk_version=$($baseline.SDK_VERSION)", "sdk_tag=$($baseline.SDK_TAG)", "sdk_commit=$($baseline.SDK_COMMIT)",
               "platform=$RuntimePlatform", "compiler=$(Get-RuntimeCompiler)",
               "build_flags=$RuntimeBuildFlags", "linker_flags=$RuntimeLinkerFlags", "tracy=off", "build_pgo=$((Get-RuntimePgo).Mode)", "build_targets=$($RuntimeBuildTargets -join ',')",
               "release_only_targets=$($RuntimeReleaseOnlyTargets -join ',')", "build_configs=$($RuntimeBuildConfigs -join ',')")
    if (Test-RuntimeModular) {
        $targets = ($RuntimeBuildConfigs | ForEach-Object { "${_}:$((Get-RuntimeTargets $_) -join '+')" }) -join ';'
        $lines += @("layout=modular", "sdk_tree=$($baseline.SDK_GIT_TREE)", "cmake_options=REXGLUE_BUILD_TESTS=OFF",
                    "layout_files=$((Get-RuntimeFileLeaves) -join ',')", "layout_headers=$((Get-RuntimeHeaderLeaves) -join ',')",
                    "modular_targets=$targets")
    }
    $lines += @(Get-RuntimePatchFiles | ForEach-Object { "patch $($_.Name) $(Get-FileSha256 $_.FullName)" })
    return Get-TextSha256 ($lines -join "`n")
}

function Get-OfficialRuntimeHashes($Baseline) {
    if ($Baseline['SDK_RUNTIME_LAYOUT'] -eq 'modular') {
        $hashes = @{}
        foreach ($leaf in Get-RuntimeFileLeaves) {
            $value = $Baseline["SHA256_$leaf"]
            if ($value) { $hashes[$leaf] = $value.ToLowerInvariant() }
        }
        return $hashes
    }
    return @{
        'bin/rexruntime.dll'     = $Baseline.OFFICIAL_WIN_RUNTIME_SHA256
        'bin/rexruntimerd.dll'   = $Baseline.OFFICIAL_WIN_RUNTIME_RD_SHA256
        'lib/rexruntime.lib'     = $Baseline.OFFICIAL_WIN_RUNTIME_LIB_SHA256
        'lib/rexruntimerd.lib'   = $Baseline.OFFICIAL_WIN_RUNTIME_RD_LIB_SHA256
        'bin/rexgpu-xenos.dll'   = $Baseline.OFFICIAL_WIN_GPU_SHA256
        'bin/rexgpu-xenosrd.dll' = $Baseline.OFFICIAL_WIN_GPU_RD_SHA256
        'bin/rexglue.exe'        = $Baseline.OFFICIAL_WIN_REXGLUE_SHA256
    }
}

# Records the installed patched files with the fingerprint they were built from.
function Write-RuntimeStamp([string]$SdkDir, [string]$InputsSha256, $Hashes) {
    $baseline = Read-RuntimeBaseline
    $lines = @("sdk_version=$($baseline.SDK_VERSION)", "sdk_commit=$($baseline.SDK_COMMIT)", "inputs_sha256=$InputsSha256",
               "compiler=$(Get-RuntimeCompiler)", "patch_sha256=$(Get-RuntimePatchSetSha256)",
               "patches=$((Get-RuntimePatchFiles | ForEach-Object { $_.Name }) -join ',')")
    foreach ($leaf in Get-RuntimeStampLeaves) { $lines += "$($Hashes[$leaf])  $leaf" }
    $path = Confirm-LocalPath $SdkDir (Join-Path $SdkDir $RuntimeStampName)
    $text = ($lines -join "`n") + "`n"
    if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or [IO.File]::ReadAllText($path) -cne $text) {
        [IO.File]::WriteAllText($path, $text)
    }
    return $lines
}

function Read-RuntimeStamp([string]$SdkDir) {
    $path = Join-Path $SdkDir $RuntimeStampName
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return $null }
    $stamp = @{ Values = @{}; Hashes = @{} }
    foreach ($line in Get-Content -LiteralPath $path) {
        if ($line -match '^([a-z_0-9]+)=(.*)$') { $stamp.Values[$Matches[1]] = $Matches[2] }
        elseif ($line -match '^([0-9a-f]{64})  (.+)$') { $stamp.Hashes[$Matches[2]] = $Matches[1] }
    }
    return $stamp
}

# Which inputs differ from the ones the stamp was written for.
function Get-RuntimeInputsChange($StampValues) {
    $old = @(if ($StampValues['patches']) { $StampValues['patches'] -split ',' })
    $current = @(Get-RuntimePatchFiles | ForEach-Object { $_.Name })
    $changes = @()
    $added = @($current | Where-Object { $old -notcontains $_ })
    $removed = @($old | Where-Object { $current -notcontains $_ })
    if ($added.Count) { $changes += "patches added: $($added -join ', ')" }
    if ($removed.Count) { $changes += "patches removed or renamed: $($removed -join ', ')" }
    if ($StampValues['compiler'] -ne (Get-RuntimeCompiler)) { $changes += "compiler changed: $(Get-RuntimeCompiler)" }
    if (-not $changes.Count) {
        $changes += $(if ($StampValues['patch_sha256'] -ne (Get-RuntimePatchSetSha256)) { 'a patch changed' } else { 'ReXGlue baseline or build settings changed' })
    }
    return $changes -join '; '
}

# The tree the patches apply to: the pinned tree when the baseline records one (a local checkout may lack the commit
# object), otherwise HEAD.
function Get-SdkSourceBase {
    $tree = (Read-RuntimeBaseline)['SDK_GIT_TREE']
    if ($tree) { return $tree }
    return 'HEAD'
}

function Get-SdkSourceChanges([string]$Src) {
    $safe = $Src.Replace('\', '/')
    $names = @(& git -c "safe.directory=$safe" -C $Src --no-optional-locks diff --no-renames --name-only (Get-SdkSourceBase) -- @SdkSourceRoots)
    if ($LASTEXITCODE) { throw 'Could not inspect ReXGlue source changes.' }
    return $names
}

function Update-SdkSource([string]$Src, $Patches = (Get-RuntimePatchFiles)) {
    $safe = $Src.Replace('\', '/')
    $sourceStamp = Confirm-LocalPath $Src (Join-Path $Src $SdkSourceStampName)
    $identity = "$((Read-RuntimeBaseline).SDK_COMMIT) $(Get-RuntimePatchSetSha256)"
    $trackedChanges = @(Get-SdkSourceChanges $Src)
    $previous = @{}
    $lines = @()
    if (Test-Path -LiteralPath $sourceStamp -PathType Leaf) {
        $lines = [IO.File]::ReadAllLines($sourceStamp)
        foreach ($line in $lines | Select-Object -Skip 1) {
            if ($line -cnotmatch '^([0-9a-f]{64}|missing)  (.+)$') { throw "Invalid ReXGlue source stamp: $sourceStamp" }
            $hash, $name = $Matches[1], $Matches[2]
            if (($name -split '/')[0] -cnotin $SdkSourceRoots -or $name -notmatch '^[A-Za-z0-9_.+/-]+$' -or
                $name -match '(?:^|/)\.{1,2}(?:/|$)') { throw "Invalid ReXGlue source path: $name" }
            $previous[$name] = $hash
        }
        if ($lines[0] -ceq $identity) {
            $changed = @($trackedChanges | Where-Object { -not $previous.ContainsKey($_) })
            foreach ($name in $previous.Keys) {
                $path = Confirm-LocalPath $Src (Join-Path $Src $name)
                if ((Get-SdkSourceFileHash $path) -cne $previous[$name]) { $changed += $name }
            }
            if (-not $changed.Count) { return @{ Current = $true; Written = 0; Removed = 0 } }
        }
    }
    $scratch = New-BuildScratch
    try {
        $archive = Join-Path $scratch 'sdk.tar'
        $tree = (New-Item -ItemType Directory -Path (Join-Path $scratch 'source')).FullName
        Invoke-Native 'Archive the pinned SDK source' { git -c "safe.directory=$safe" -C $Src archive --format=tar -o $archive (Get-SdkSourceBase) @SdkSourceRoots }
        Invoke-Native 'Extract the pinned SDK source' { & "$env:SystemRoot\System32\tar.exe" -xf $archive -C $tree }
        $touched = @{}
        foreach ($patch in $Patches) {
            $paths = @(& git -C $tree -c core.autocrlf=false apply --numstat --apply --whitespace=nowarn $patch.FullName)
            if ($LASTEXITCODE) { throw "Could not apply $($patch.Name) to the pinned SDK source." }
            foreach ($row in $paths) {
                $name = ($row -split '\t', 3)[-1]
                if (($name -split '/')[0] -cnotin $SdkSourceRoots -or $name -notmatch '^[A-Za-z0-9_.+/-]+$' -or
                    $name -match '(?:^|/)\.{1,2}(?:/|$)') { throw "Unsupported SDK patch path: $name" }
                $touched[$name] = $true
            }
        }
        if ("$((Read-RuntimeBaseline).SDK_COMMIT) $(Get-RuntimePatchSetSha256)" -cne $identity) {
            throw 'ReXGlue patches changed while preparing the source. Retry.'
        }
        Assert-PlainScratchTree $scratch
        $names = @($trackedChanges + @($touched.Keys) + @($previous.Keys) | Sort-Object -Unique)
        $stamp = @($identity)
        $written = $removed = 0
        foreach ($name in $names) {
            $source = Confirm-LocalPath $tree (Join-Path $tree $name)
            $target = Confirm-LocalPath $Src (Join-Path $Src $name)
            if (Test-Path -LiteralPath $source -PathType Leaf) {
                if (Copy-IfChanged $source $target) { $written++ }
            } elseif (Test-Path -LiteralPath $target -PathType Leaf) {
                [IO.File]::Delete($target)
                $removed++
            }
            if ($touched.ContainsKey($name)) { $stamp += "$(Get-SdkSourceFileHash $source)  $name" }
        }
        [IO.File]::WriteAllText($sourceStamp, (($stamp -join "`n") + "`n"))
        return @{ Current = $false; Written = $written; Removed = $removed }
    } finally { Remove-BuildScratch $scratch }
}

function Get-SdkSourceFileHash([string]$Path) {
    if (Test-Path -LiteralPath $Path -PathType Leaf) { return Get-FileSha256 $Path }
    return 'missing'
}

# The SDK folder must hold the baseline's package, not an older install. Upstream takes the version from the tags of the
# source checkout (SDK_VERSION on the release tag, otherwise possibly the SDK_PACKAGE_VERSION floor); every file that
# names a version states the same one. The source itself is identified by sdk_commit in the stamp.
function Get-RuntimeSdkIdentityProblems([string]$SdkDir, $Baseline) {
    $accepted = @(@($Baseline['SDK_VERSION'], $Baseline['SDK_PACKAGE_VERSION']) | Where-Object { $_ } | Select-Object -Unique)
    $expected = $accepted -join ' or '
    $stated = $null
    $sources = [ordered]@{
        'lib\cmake\rexglue\rexglueConfigVersion.cmake' = 'set\(PACKAGE_VERSION "([^"]+)"\)'
        'lib\cmake\rexglue\rexglueConfig.cmake'        = 'set\(REXGLUE_VERSION_STRING "([^"]+)"\)'
        'include\rex\version.h'                        = '#define REXGLUE_VERSION_STRING "([^"]+)"'
    }
    foreach ($name in $sources.Keys) {
        $path = Join-Path $SdkDir $name
        $match = if (Test-Path -LiteralPath $path -PathType Leaf) { Select-String -LiteralPath $path -Pattern $sources[$name] | Select-Object -First 1 }
        if (-not $match) { "$name does not state a ReXGlue version (missing or not an SDK $expected file)"; continue }
        $found = $match.Matches[0].Groups[1].Value
        if ($accepted -notcontains $found) { "wrong ReXGlue install: $name states $found; patches\$(Split-Path $RuntimePatchDir -Leaf) needs $expected" }
        elseif ($stated -and $found -ne $stated) { "mixed ReXGlue versions: $name states $found, another file states $stated" }
        else { $stated = $found }
    }
}

# Returns the problems found; an empty list means $SdkDir holds the project's patched runtime and GPU plugin,
# built from the current baseline and patches.
function Test-PatchedRuntime([string]$SdkDir) {
    $problems = New-Object System.Collections.Generic.List[string]
    $baseline = Read-RuntimeBaseline
    if (Test-RuntimeModular) { foreach ($problem in @(Get-RuntimeSdkIdentityProblems $SdkDir $baseline)) { $problems.Add($problem) } }
    $stamp = Read-RuntimeStamp $SdkDir
    if (-not $stamp) {
        $problems.Add("$RuntimeStampName is missing in $SdkDir")
        return $problems
    }
    if ($stamp.Values['sdk_version'] -ne $baseline.SDK_VERSION) { $problems.Add("runtime SDK version must be $($baseline.SDK_VERSION)") }
    if ($stamp.Values['sdk_commit'] -ne $baseline.SDK_COMMIT) { $problems.Add("runtime was not built from ReXGlue $($baseline.SDK_TAG) ($($baseline.SDK_COMMIT))") }
    if ($stamp.Values['inputs_sha256'] -ne (Get-RuntimeInputsSha256)) { $problems.Add("runtime was built from other inputs than the current ones ($(Get-RuntimeInputsChange $stamp.Values))") }
    $official = Get-OfficialRuntimeHashes $baseline
    $leaves = @(Get-RuntimeStampLeaves)
    if (Test-RuntimeModular) {
        foreach ($leaf in @($stamp.Hashes.Keys | Sort-Object)) {
            if ($leaves -notcontains $leaf) { $problems.Add("$RuntimeStampName lists $leaf, which is not part of this runtime") }
        }
    }
    foreach ($leaf in $leaves) {
        $path = Join-Path $SdkDir $leaf
        if (-not $stamp.Hashes.ContainsKey($leaf)) { $problems.Add("$leaf is not in $RuntimeStampName"); continue }
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { $problems.Add("missing: $leaf"); continue }
        $hash = Get-FileSha256 $path
        if ($hash -ne $stamp.Hashes[$leaf]) { $problems.Add("$leaf does not match the patched build") }
        if ($hash -eq $official[$leaf]) { $problems.Add("$leaf is the stock ReXGlue release file") }
    }
    return $problems
}

# Rebuilds and installs the patched runtime and GPU plugin if the installed ones are not current, and stops
# if they still are not afterwards. Only the Release and RelWithDebInfo files are patched.
function Update-PatchedRuntime([string]$SdkDir, [int]$Jobs = 0, [string]$Builder = (Join-Path $PSScriptRoot 'build-patched-rexruntime.ps1')) {
    $problems = Test-PatchedRuntime $SdkDir
    if ($problems.Count) {
        Write-Host 'ReXGlue patches: the installed runtime and GPU plugin are out of date, rebuilding them:'
        foreach ($problem in $problems) { Write-Host "  $problem" }
        $builderArgs = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $Builder)
        if ($Jobs -gt 0) { $builderArgs += @('-Jobs', $Jobs) }
        & (Get-Process -Id $PID).Path @builderArgs
        if ($LASTEXITCODE) { throw "Building the patched ReXGlue runtime failed ($LASTEXITCODE)" }
        $problems = Test-PatchedRuntime $SdkDir
        if ($problems.Count) {
            foreach ($problem in $problems) { Write-Host "  $problem" -ForegroundColor Red }
            throw 'The rebuilt ReXGlue runtime and GPU plugin still do not match patches\rexglue-sdk'
        }
    }
    $stamp = Read-RuntimeStamp $SdkDir
    $patchCount = @($stamp.Values['patches'] -split ',').Count
    Write-Host "ReXGlue patches: current ($patchCount patches, fingerprint $($stamp.Values['inputs_sha256'].Substring(0, 12)))"
}

# The runtime and GPU plugin DLLs a configuration loads.
function Get-RuntimeDllNames([string]$Config) {
    $suffix = @{ RelWithDebInfo = 'rd'; Release = '' }[$Config]
    if ($null -eq $suffix) { throw "Unsupported runtime configuration: $Config" }
    if (Test-RuntimeModular) {
        return @(Get-RuntimeModularFiles $Config | Where-Object { $_.Leaf -like 'bin/*.dll' } | ForEach-Object { Split-Path $_.Leaf -Leaf })
    }
    return @("rexruntime$suffix.dll", "rexgpu-xenos$suffix.dll")
}

# Runtime and GPU plugin DLLs of a configuration other than $Config next to the executable: a Release package or test
# folder must never carry the development DLLs, nor the reverse.
function Get-MixedRuntimeProblems([string]$BuildDir, [string]$Config) {
    $own = @(Get-RuntimeDllNames $Config)
    $modular = Test-RuntimeModular
    foreach ($other in 'Debug', 'RelWithDebInfo', 'Release') {
        $suffix = @{ Debug = 'd'; RelWithDebInfo = 'rd'; Release = '' }[$other]
        $bases = if ($modular) { @(Get-RuntimeBaselineList 'SDK_WINDOWS_MODULES') } else { @('rexruntime', 'rexgpu-xenos') }
        foreach ($base in $bases) {
            $name = "$base$suffix.dll"
            if ($own -contains $name) { continue }
            if (Test-Path -LiteralPath (Join-Path $BuildDir $name) -PathType Leaf) {
                "$name ($other) is next to the $Config build: mixed configuration"
            }
        }
    }
}

# Returns the problems found; an empty list means $BuildDir holds the executable and exactly the SDK's DLLs.
function Test-StagedRuntime([string]$SdkDir, [string]$BuildDir, [string]$Config) {
    $problems = New-Object System.Collections.Generic.List[string]
    $expectedStamp = Join-Path $SdkDir $RuntimeStampName
    $stagedStamp = Join-Path $BuildDir $RuntimeStampName
    if (-not (Test-Path -LiteralPath $expectedStamp -PathType Leaf) -or
        -not (Test-Path -LiteralPath $stagedStamp -PathType Leaf) -or
        (Get-FileSha256 $expectedStamp) -ne (Get-FileSha256 $stagedStamp)) {
        $problems.Add("$RuntimeStampName next to the executable does not match the installed SDK")
    }
    $exe = Join-Path $BuildDir 'iron_man_2.exe'
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { $problems.Add("missing executable: $exe") }
    foreach ($name in Get-RuntimeDllNames $Config) {
        $expected = Join-Path $SdkDir "bin\$name"
        $actual = Join-Path $BuildDir $name
        if (-not (Test-Path -LiteralPath $expected -PathType Leaf)) { $problems.Add("missing in the SDK: $expected"); continue }
        if (-not (Test-Path -LiteralPath $actual -PathType Leaf)) { $problems.Add("$name is not next to the executable`n    expected: $expected`n    actual:   (missing) $actual"); continue }
        $expectedHash = Get-FileSha256 $expected
        $actualHash = Get-FileSha256 $actual
        if ($expectedHash -ne $actualHash) {
            $problems.Add("$name next to the executable is not the installed one`n    expected: $expected ($($expectedHash.Substring(0, 12)))`n    actual:   $actual ($($actualHash.Substring(0, 12)))")
        }
    }
    foreach ($mixed in @(Get-MixedRuntimeProblems $BuildDir $Config)) { $problems.Add($mixed) }
    return $problems
}

# CMake keeps blank optimization flags in the cache even when a preset sets defaults.
function Test-ConfigureCacheStale([string]$BinDir, [string]$SrcDir) {
    $cachePath = Join-Path $BinDir 'CMakeCache.txt'
    if (-not (Test-Path -LiteralPath $cachePath -PathType Leaf)) { return $false }
    $cache = @{}
    foreach ($line in Get-Content -LiteralPath $cachePath) {
        if ($line -cmatch '^([A-Za-z0-9_]+):([A-Z]+)=(.*)$') { $cache[$Matches[1]] = @{ Type = $Matches[2]; Value = $Matches[3] } }
    }
    if ("$($cache['CMAKE_GENERATOR'].Value)" -ne 'Ninja Multi-Config') { return $true }
    $cacheHomeDir = "$($cache['CMAKE_HOME_DIRECTORY'].Value)".Replace('\', '/').TrimEnd('/')
    if ($cacheHomeDir -and $cacheHomeDir -ne $SrcDir.Replace('\', '/').TrimEnd('/')) { return $true }
    foreach ($var in 'CMAKE_CXX_FLAGS_RELEASE', 'CMAKE_CXX_FLAGS_RELWITHDEBINFO', 'CMAKE_C_FLAGS_RELEASE', 'CMAKE_C_FLAGS_RELWITHDEBINFO') {
        if (-not "$($cache[$var].Value)".Trim()) { return $true }
    }
    return $false
}

# Copies the SDK's DLLs over the ones in $BuildDir that differ.
function Sync-StagedRuntime([string]$SdkDir, [string]$BuildDir, [string]$Config) {
    foreach ($leaf in @((Get-RuntimeDllNames $Config) | ForEach-Object { "bin/$_" }) + @($RuntimeStampName)) {
        $expected = Confirm-LocalPath $SdkDir (Join-Path $SdkDir $leaf)
        $actual = Confirm-LocalPath $BuildDir (Join-Path $BuildDir (Split-Path $leaf -Leaf))
        try { $copied = Copy-IfChanged $expected $actual }
        catch { throw "Could not replace $actual with $expected (is the game still running?): $($_.Exception.Message)" }
        if ($copied) { Write-Host "Restaged $leaf from tools\rexglue" }
    }
}
