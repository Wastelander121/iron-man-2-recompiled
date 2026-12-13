<#
.SYNOPSIS
  Packages a finished Windows Release build as dist\IronMan2Recompiled-v<version>-windows-x64.zip and its .sha256 file.
  Local only: nothing is built, published, tagged or uploaded. The game's files are never packaged.

.DESCRIPTION
  The Release build comes first and is not done here. This script stages the files the program needs in a temporary
  folder, checks the Release runtime against the patched SDK, scans the staging folder for game, user, debug and local
  files, writes the ZIP with one top-level folder, extracts and checks it again, and replaces the previous ZIP and hash
  together. The released files are also left in dist\IronMan2Recompiled-v<version>-windows-x64-clean for inspection; the
  folder without that suffix is never touched.

.EXAMPLE
  .\tools\build-updater.ps1
  .\tools\package-release.ps1 -BuildDir out\build\win-amd64-release
  .\tools\package-release.ps1 -VerifyOnly dist\IronMan2Recompiled-v0.1.0-windows-x64.zip
#>
param(
    [string]$BuildDir = 'out\build\win-amd64-release',
    # trg-updater.exe comes from tools\build-updater.ps1, never from the CMake target in -BuildDir.
    [string]$UpdaterDir = 'out\build\trg-updater-clang64',
    [string]$SdkDir = '',
    [string]$OutDir = 'dist',
    [string]$VerifyOnly
)
$ErrorActionPreference = 'Stop'

$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'build-common.ps1')
. (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
. (Join-Path $PSScriptRoot 'release-check.ps1')

function Write-Problems($Problems) {
    Write-Host 'RELEASE CHECK FAILED' -ForegroundColor Red
    foreach ($problem in $Problems) { Write-Host "  $problem" -ForegroundColor Red }
}

$Version = Get-ReleaseVersion $Root
$Names = Get-ReleaseNames $Version 'windows'

if ($VerifyOnly) {
    $target = (Resolve-Path -LiteralPath $VerifyOnly).ProviderPath
    if (Test-Path -LiteralPath $target -PathType Leaf) {
        $problems = @(Get-ReleaseZipProblems $target (Split-Path -Leaf $target).Replace('.zip', ''))
        if (Test-Path -LiteralPath "$target.sha256") { $problems += @(Get-Sha256SidecarProblems $target "$target.sha256") }
    } else {
        $problems = @(Get-ReleaseFolderProblems $target)
    }
    if ($problems.Count) { Write-Problems $problems; exit 1 }
    Write-Host "Release content is clean: $VerifyOnly"
    return
}

if (-not $SdkDir) { $SdkDir = Join-Path $Root 'tools\rexglue\win-amd64' }
$Build = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $Root $BuildDir }
$Dist = if ([IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path $Root $OutDir }
$Dist = Get-NormalizedPath $Dist
$Clean = Join-Path $Dist "$($Names.Folder)-clean"
$Zip = Join-Path $Dist $Names.Asset
$ShaFile = Join-Path $Dist $Names.Sidecar
$Packaging = Join-Path $Root 'packaging'

Write-Host "Iron Man 2 Recompiled $Version - Windows release package (local only, nothing is built)"

$runtimeProblems = @(Test-PatchedRuntime $SdkDir) + @(Test-StagedRuntime $SdkDir $Build 'Release')
if ($runtimeProblems.Count) { Write-Problems $runtimeProblems; throw 'The Release build does not hold the current patched ReXGlue runtime' }

# The program, the update helper, the runtime stamp and every Release module of the active stack (release-check.ps1).
$RuntimeFiles = @($script:ReleaseRuntimeModules)
$BuildFiles = @('iron_man_2.exe', $RuntimeStampName) + $RuntimeFiles
foreach ($leaf in $BuildFiles) {
    if (-not (Test-Path -LiteralPath (Join-Path $Build $leaf) -PathType Leaf)) { throw "The Release build output is missing $leaf" }
}
$HelperBuild = Join-Path $(if ([IO.Path]::IsPathRooted($UpdaterDir)) { $UpdaterDir } else { Join-Path $Root $UpdaterDir }) 'trg-updater.exe'
if (-not (Test-Path -LiteralPath $HelperBuild -PathType Leaf)) { throw "Missing $HelperBuild (run tools\build-updater.ps1)" }
$helperTime = (Get-Item -LiteralPath $HelperBuild).LastWriteTimeUtc
$helperInputs = @(Get-ChildItem -LiteralPath (Join-Path $Root 'src\updater') -Recurse -File) + @(Get-Item -LiteralPath (Join-Path $Root 'CMakeLists.txt'),
    (Join-Path $Root 'cmake\Launcher.cmake'), (Join-Path $PSScriptRoot 'build-updater.ps1'), (Join-Path $Packaging 'windows\trg-updater.manifest'),
    (Join-Path $Packaging 'windows\iron_man_2_version.rc.in'))
$newer = @($helperInputs | Where-Object { $_.LastWriteTimeUtc -gt $helperTime })
if ($newer.Count) { throw "$HelperBuild is older than $($newer[0].FullName) (run tools\build-updater.ps1)" }

[IO.Directory]::CreateDirectory($Dist) | Out-Null
if (Test-Path -LiteralPath $Clean) { [void](Assert-RemovableReleaseFolder $Clean $Dist) }
$Scratch = New-BuildScratch
try {
    $Stage = Join-Path $Scratch $Names.Folder
    [IO.Directory]::CreateDirectory((Join-Path $Stage 'licenses')) | Out-Null

    foreach ($leaf in $BuildFiles) {
        Copy-Item -LiteralPath (Join-Path $Build $leaf) -Destination $Stage
    }
    Copy-Item -LiteralPath $HelperBuild -Destination $Stage
    $helperProblems = @(Get-UpdaterHelperProblems (Join-Path $Stage 'trg-updater.exe'))
    if ($helperProblems.Count) { Write-Problems $helperProblems; throw 'trg-updater.exe is not the self-contained release helper' }
    $assets = Join-Path $Build 'assets'
    if (Test-Path -LiteralPath $assets -PathType Container) {
        Copy-Item -LiteralPath $assets -Destination $Stage -Recurse
    }
    foreach ($leaf in $RuntimeFiles) {
        if ((Get-FileSha256 (Join-Path $Stage $leaf)) -ne (Get-FileSha256 (Join-Path $SdkDir "bin\$leaf"))) { throw "$leaf is not the installed patched file" }
    }
    if ((Get-FileSha256 (Join-Path $Stage $RuntimeStampName)) -ne (Get-FileSha256 (Join-Path $SdkDir $RuntimeStampName))) {
        throw "$RuntimeStampName is not the installed runtime stamp"
    }
    $licenseFile = Join-Path $Root 'LICENSE'
    if (Test-Path -LiteralPath $licenseFile -PathType Leaf) { Copy-Item -LiteralPath $licenseFile -Destination $Stage }
    foreach ($leaf in $script:ReleaseLicenseFiles) {
        $source = Join-Path $Packaging "licenses\$leaf"
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { throw "Missing license file: $source" }
        Copy-Item -LiteralPath $source -Destination (Join-Path $Stage 'licenses')
    }
    $readme = ([IO.File]::ReadAllText((Join-Path $Packaging 'windows\README.txt'))).Replace('@VERSION@', $Version) -replace "\r?\n", "`r`n"
    [IO.File]::WriteAllText((Join-Path $Stage 'README.txt'), $readme, (New-Object System.Text.UTF8Encoding $false))

    $helperText = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes((Join-Path $Stage 'trg-updater.exe')))
    $helper = @(foreach ($dependency in $RuntimeFiles + $script:ReleaseRetiredFiles) {
        if ($helperText.IndexOf($dependency, [StringComparison]::OrdinalIgnoreCase) -ge 0) { "trg-updater.exe refers to $dependency" }
    })
    if ($helper.Count) { Write-Problems $helper; throw 'trg-updater.exe must run without the runtime libraries of the installation' }

    $programs = @(foreach ($leaf in 'iron_man_2.exe', 'trg-updater.exe') {
        $program = Join-Path $Stage $leaf
        Get-ProgramHardeningProblems $program
        $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($program)
        if ($info.ProductName -ne 'Iron Man 2 Recompiled' -or $info.ProductVersion -ne $Version -or $info.FileVersion -ne $Version -or
            $info.OriginalFilename -ne $leaf -or -not $info.FileDescription) { "$leaf does not carry the version information of $Version" }
    })
    if ($programs.Count) { Write-Problems $programs; throw 'A program is not fit for release' }

    $problems = @(Get-ReleaseFolderProblems $Stage)
    if ($problems.Count) { Write-Problems $problems; throw 'The staging folder holds files that must not be released' }

    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $tag = [Guid]::NewGuid().ToString('N').Substring(0, 8)
    $TempZip = Join-Path $Dist "$($Names.Asset).$tag.tmp"
    $TempSha = Join-Path $Dist "$($Names.Sidecar).$tag.tmp"
    $files = @(Get-ChildItem -LiteralPath $Stage -Recurse -File)
    $entries = @($files | ForEach-Object { $_.FullName.Substring($Stage.Length + 1).Replace('\', '/') } | Sort-Object { $_ } )
    try {
        $stream = [IO.File]::Open($TempZip, [IO.FileMode]::CreateNew)
        try {
            $archive = New-Object IO.Compression.ZipArchive($stream, [IO.Compression.ZipArchiveMode]::Create)
            try {
                foreach ($entry in $entries) {
                    [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, (Join-Path $Stage ($entry -replace '/', '\')), "$($Names.Folder)/$entry", [IO.Compression.CompressionLevel]::Optimal)
                }
            } finally { $archive.Dispose() }
        } finally { $stream.Dispose() }

        $extracted = Expand-ReleaseZip $TempZip $Names.Folder
        try {
            $content = Join-Path $extracted $Names.Folder
            $listed = @(Get-ChildItem -LiteralPath $content -Recurse -File | ForEach-Object { $_.FullName.Substring($content.Length + 1).Replace('\', '/') } | Sort-Object { $_ })
            if (Compare-Object $entries $listed) { throw "The ZIP does not hold exactly the staged files inside $($Names.Folder)/" }
            foreach ($entry in $entries) {
                $relative = $entry -replace '/', '\'
                if ((Get-FileSha256 (Join-Path $Stage $relative)) -ne (Get-FileSha256 (Join-Path $content $relative))) { throw "$entry in the ZIP differs from the staged file" }
            }
            $problems = @(Get-ReleaseFolderProblems $content)
            if ($problems.Count) { Write-Problems $problems; throw 'The ZIP holds files that must not be released' }
        } finally { Remove-BuildScratch $extracted }

        $hash = Get-FileSha256 $TempZip
        [IO.File]::WriteAllText($TempSha, "$hash  $($Names.Asset)`n", (New-Object System.Text.UTF8Encoding $false))
        Publish-ReleaseFiles @(@{ Temp = $TempZip; Final = $Zip }, @{ Temp = $TempSha; Final = $ShaFile })
    } finally {
        foreach ($leftover in $TempZip, $TempSha) { if (Test-Path -LiteralPath $leftover) { [IO.File]::Delete($leftover) } }
    }
} finally {
    Remove-BuildScratch $Scratch
}

if (Test-Path -LiteralPath $Clean) { Remove-Item -LiteralPath (Assert-RemovableReleaseFolder $Clean $Dist) -Recurse -Force }
$extracted = Expand-ReleaseZip $Zip $Names.Folder
try { Copy-Item -LiteralPath (Join-Path $extracted $Names.Folder) -Destination $Clean -Recurse } finally { Remove-BuildScratch $extracted }

$problems = @(Get-Sha256SidecarProblems $Zip $ShaFile)
if ($problems.Count) { Write-Problems $problems; throw 'The published hash file does not match the ZIP' }
Write-Host ''
Write-Host 'RELEASE PACKAGE READY (nothing was published)'
Write-Host "  ZIP:     $Zip ($([math]::Round((Get-Item -LiteralPath $Zip).Length / 1MB, 1)) MB)"
Write-Host "  SHA-256: $hash"
Write-Host "  Files:   $Clean"
foreach ($entry in $entries) { Write-Host "    $($Names.Folder)/$entry" }
