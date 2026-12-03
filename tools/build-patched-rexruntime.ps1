# Builds and installs the ReXGlue runtime, Xenos plugin and generator from the pinned SDK source.
param(
    [string]$WorkDir,
    [switch]$Check,
    [ValidateSet('RelWithDebInfo', 'Release')]
    [string]$Config = 'Release',
    [string]$Staged,
    [string]$SdkDir,
    [switch]$Restore,
    [int]$Jobs = 0
)
$ErrorActionPreference = 'Stop'

$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
. (Join-Path $PSScriptRoot 'build-common.ps1')
$Baseline = Read-RuntimeBaseline
$Sdk = Join-Path $Root 'tools\rexglue\win-amd64'
if ($SdkDir) {
    if (-not $Check) { throw '-SdkDir is only supported with -Check.' }
    $Sdk = [IO.Path]::GetFullPath($SdkDir)
}
$SdkZip = Join-Path $Root "tools\rexglue\rexglue-sdk-$($Baseline.SDK_VERSION)-win-amd64.zip"
$Official = Get-OfficialRuntimeHashes $Baseline
$WorkDir = if (-not $WorkDir) { Join-Path $Root 'out\rexglue-sdk-src' } elseif ([IO.Path]::IsPathRooted($WorkDir)) { $WorkDir } else { Join-Path $Root $WorkDir }
$StampPath = Join-Path $Sdk $RuntimeStampName

if (-not (Test-Path (Join-Path $Sdk 'lib\cmake\rexglue'))) { throw 'Missing tools\rexglue (run tools\setup-sdk.ps1 first)' }

if ($Check) {
    $problems = @(Test-PatchedRuntime $Sdk)
    if ($Staged) {
        $stagedDir = if ([IO.Path]::IsPathRooted($Staged)) { $Staged } else { Join-Path $Root $Staged }
        $problems += @(Test-StagedRuntime $Sdk $stagedDir $Config)
    }
    if (-not $problems.Count) { exit 0 }
    Write-Host "ReXGlue: tools\rexglue or the build folder does not match this branch ($Config):"
    foreach ($problem in $problems) { Write-Host "  $problem" }
    Write-Host 'Run .\tools\build-patched-rexruntime.ps1 before staging the runtime and GPU plugin.'
    exit 1
}

if ($Restore) {
    if (-not (Test-Path $SdkZip)) { throw "Missing $SdkZip (run tools\setup-sdk.ps1)" }
    if ((Get-FileSha256 $SdkZip) -ne $Baseline.SDK_ZIP_SHA256) { throw "Unexpected SHA-256 for $SdkZip" }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::OpenRead($SdkZip)
    try {
        foreach ($leaf in $RuntimeFiles) {
            $entry = $archive.GetEntry("win-amd64/$leaf")
            if (-not $entry) { throw "$leaf is not in the SDK download" }
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, (Join-Path $Sdk $leaf), $true)
            if ((Get-FileSha256 (Join-Path $Sdk $leaf)) -ne $Official[$leaf]) { throw "$leaf does not match the stock ReXGlue release" }
        }
    } finally { $archive.Dispose() }
    Remove-Item -LiteralPath $StampPath -ErrorAction SilentlyContinue
    Write-Host 'Stock ReXGlue runtime and GPU plugin restored.'
    return
}

function Install-PatchedRuntime {
    $src = [IO.Path]::GetFullPath($WorkDir)
    for ($folder = $src; $folder; $folder = Split-Path -LiteralPath $folder) {
        if ([IO.Path]::GetFileName($folder) -in '.git', '.claude') {
            throw "Invalid ReXGlue work directory: $src"
        }
        $item = Get-Item -LiteralPath $folder -Force -ErrorAction SilentlyContinue
        if ($item -and ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "ReXGlue source path crosses a link: $folder"
        }
    }
    $marker = Join-Path $src '.iron-man-2-rexglue-source'
    $new = -not (Test-Path -LiteralPath $src)
    if (-not $new) {
        $markerItem = Get-Item -LiteralPath $marker -Force -ErrorAction SilentlyContinue
        if (-not $markerItem -or $markerItem.PSIsContainer -or
            ($markerItem.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Choose a new ReXGlue work directory managed by this script: $src"
        }
    }
    $srcCmake = $src.Replace('\', '/')
    if ($new) {
        Write-Host "Fetching ReXGlue $($Baseline.SDK_TAG) from $($Baseline.SDK_REPO) (network) into $src..."
        [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($src)) | Out-Null
        Invoke-Native 'git clone' { git clone --branch $Baseline.SDK_TAG --depth 1 --recurse-submodules --shallow-submodules --jobs 8 $Baseline.SDK_REPO $src }
    }
    $inputsSha256 = Get-RuntimeInputsSha256
    $gitDirectory = Get-Item -LiteralPath (Join-Path $src '.git') -Force -ErrorAction SilentlyContinue
    if (-not $gitDirectory -or -not $gitDirectory.PSIsContainer -or
        ($gitDirectory.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "ReXGlue work directory is not a managed SDK clone: $src"
    }
    $safe = $src.Replace('\', '/')
    $commit = "$(git -c "safe.directory=$safe" -C $src rev-parse HEAD)".Trim()
    if ($commit -ne $Baseline.SDK_COMMIT) { throw "$src is at $commit; expected $($Baseline.SDK_TAG) $($Baseline.SDK_COMMIT)" }
    $top = "$(git -c "safe.directory=$safe" -C $src rev-parse --show-toplevel)".Trim()
    if (-not $top -or [IO.Path]::GetFullPath($top) -ne $src) {
        throw "ReXGlue work directory is not the root of the managed SDK clone: $src"
    }
    if ($new) { [IO.File]::WriteAllText($marker, $Baseline.SDK_COMMIT) }
    if ((Get-Content -LiteralPath $marker -Raw) -ne $Baseline.SDK_COMMIT) {
        throw "Invalid ReXGlue work directory marker: $src"
    }
    $source = Update-SdkSource $src
    if ($source.Current) {
        Write-Host 'ReXGlue source: current'
    } else {
        Write-Host "ReXGlue source: $($source.Written) changed, $($source.Removed) removed"
    }

    $mspack = Join-Path $src 'thirdparty\libmspack'
    foreach ($line in (git -c "safe.directory=$($mspack.Replace('\', '/'))" -C $mspack ls-files -s)) {
        if ($line -notmatch '^120000 \S+ \d\t(.+)$') { continue }
        $file = Join-Path $mspack $Matches[1]
        $item = Get-Item -LiteralPath $file
        if ($item.LinkType -or $item.Length -gt 260) { continue }
        $target = Join-Path (Split-Path $file) (Get-Content -LiteralPath $file -Raw).Trim()
        if (Test-Path -LiteralPath $target -PathType Leaf) { [void](Copy-IfChanged $target $file) }
    }

    $flags = "$RuntimeBuildFlags -ffile-prefix-map=$srcCmake=."
    $presetName = 'win-amd64'
    $binDir = Join-Path $src "out\build\$presetName"
    $pgo = (Get-RuntimePgo).Profile.Replace('\', '/')
    $settings = [ordered]@{
        CMAKE_C_FLAGS = $flags
        CMAKE_CXX_FLAGS = $flags
        CMAKE_EXE_LINKER_FLAGS = $RuntimeLinkerFlags
        CMAKE_SHARED_LINKER_FLAGS = $RuntimeLinkerFlags
        REXGPU_PGO_USE = $pgo
        REXGLUE_ENABLE_TRACY = 'OFF'
    }
    $toolchain = Get-BuildToolchain
    $savedEnv = Save-BuildEnvironment
    Push-Location $src
    try {
        Import-BuildEnvironment $toolchain
        $cache = Read-CMakeCache $binDir
        $configure = -not (Test-Path -LiteralPath (Join-Path $binDir 'build.ninja') -PathType Leaf) -or
            (Test-ConfigureCacheStale $binDir $srcCmake) -or
            -not (Test-CMakeCacheTool $cache $binDir 'C' $toolchain.Clang) -or
            -not (Test-CMakeCacheTool $cache $binDir 'CXX' $toolchain.ClangXX)
        foreach ($key in $settings.Keys) {
            if ($cache[$key] -cne $settings[$key]) { $configure = $true }
        }
        if ($configure) {
            $args = @($settings.Keys | ForEach-Object { "-D$_=$($settings[$_])" })
            if (Test-ConfigureCacheStale $binDir $srcCmake) {
                $args += '-DCMAKE_C_FLAGS_RELEASE=-O3 -DNDEBUG', '-DCMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG',
                    '-DCMAKE_C_FLAGS_RELWITHDEBINFO=-O2 -g -DNDEBUG', '-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=-O2 -g -DNDEBUG'
            }
            Invoke-Native 'ReXGlue configure' {
                & $toolchain.CMake --preset $presetName @args "-DCMAKE_C_COMPILER=$($toolchain.Clang)" "-DCMAKE_CXX_COMPILER=$($toolchain.ClangXX)"
            }
            if (Test-ConfigureCacheStale $binDir $srcCmake) { throw "ReXGlue configure: incomplete CMake cache in $binDir" }
        } else {
            Write-Host 'ReXGlue CMake configuration: current'
        }
        $jobPlan = Get-BuildJobLimit -RequestedJobs $Jobs -AvailableMemoryMB (Get-AvailableMemoryMB) -EnvOverride "$($env:IM2_BUILD_JOBS)"
        foreach ($config in $RuntimeBuildConfigs) {
            $targets = if ($config -eq 'Release') { $RuntimeBuildTargets + $RuntimeReleaseOnlyTargets } else { $RuntimeBuildTargets }
            Invoke-Native "ReXGlue build ($config)" { & $toolchain.CMake --build $binDir --config $config --target $targets --parallel $jobPlan.Jobs }
        }
    } finally {
        Pop-Location
        Restore-BuildEnvironment $savedEnv
    }

    $built = @{}
    $hashes = @{}
    foreach ($leaf in $RuntimeFiles) {
        $config = if ($leaf -match 'rd\.') { 'RelWithDebInfo' } else { 'Release' }
        $path = Join-Path $src "out\win-amd64\$config\$(Split-Path $leaf -Leaf)"
        if (-not (Test-Path $path)) { throw "ReXGlue build output is missing $path" }
        $hashes[$leaf] = Get-FileSha256 $path
        if ($hashes[$leaf] -eq $Official[$leaf]) { throw "$leaf came out identical to the stock release; the patch was not built in" }
        $built[$leaf] = $path
    }
    foreach ($dll in 'bin/rexruntime.dll', 'bin/rexgpu-xenos.dll') {
        $text = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($built[$dll]))
        foreach ($needle in @($src, $srcCmake)) {
            if ($text.IndexOf($needle, [StringComparison]::OrdinalIgnoreCase) -ge 0) { throw "$(Split-Path $dll -Leaf) embeds the build folder" }
        }
    }

    if ((Get-RuntimeInputsSha256) -ne $inputsSha256) { throw 'Runtime inputs changed during the build. Retry.' }
    $copied = 0
    foreach ($leaf in $RuntimeFiles) {
        if (Copy-IfChanged $built[$leaf] (Confirm-LocalPath $Sdk (Join-Path $Sdk $leaf))) { $copied++ }
        if ((Get-FileSha256 (Join-Path $Sdk $leaf)) -ne $hashes[$leaf]) { throw "The installed $leaf differs from the build output." }
    }
    $lines = Write-RuntimeStamp $Sdk $inputsSha256 $hashes
    $problems = Test-PatchedRuntime $Sdk
    if ($problems.Count) { throw "The installed runtime and GPU plugin do not match the patches: $($problems -join '; ')" }
    Write-Host "Patched ReXGlue runtime and GPU plugin installed ($copied of $($RuntimeFiles.Count) files changed):"
    $lines | ForEach-Object { Write-Host "  $_" }
}

$lock = [Threading.Mutex]::new($false, ('im2-runtime-' + (Get-TextSha256 $Sdk.ToUpperInvariant())))
try {
    try { [void]$lock.WaitOne() } catch [Threading.AbandonedMutexException] {}
    try {
        if (@(Test-PatchedRuntime $Sdk).Count) { Install-PatchedRuntime }
        else { Write-Host 'ReXGlue patches: current' }
    } finally { $lock.ReleaseMutex() }
} finally { $lock.Dispose() }
