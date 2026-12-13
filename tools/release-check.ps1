<#
.SYNOPSIS
  Release naming, content scanner, ZIP and SHA-256 checks and the transactional publish of release files.
  Dot-source it for the functions; run it with -Path to check a staged folder or a release ZIP. Local only.
.EXAMPLE
  .\tools\release-check.ps1 -ReleasePath dist\IronMan2Recompiled-v0.1.0-windows-x64.zip
#>
param([string]$ReleasePath)
$ErrorActionPreference = 'Stop'

if (-not (Get-Command New-BuildScratch -ErrorAction SilentlyContinue)) { . (Join-Path $PSScriptRoot 'build-common.ps1') }
if (-not (Get-Command Get-RuntimeDllNames -ErrorAction SilentlyContinue)) { . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1') }

$script:ReleaseRoot = Split-Path -Parent $PSScriptRoot
$script:ReleaseProduct = 'IronMan2Recompiled'
# The Release runtime of the active stack (patches\<stack>\baseline.env), the list src/runtime_package.cpp is built with.
$script:ReleaseRuntimeModules = @(Get-RuntimeDllNames 'Release')
# The v0.10 monolithic runtime, which src/runtime_package.cpp (RetiredRuntimeFiles) removes from an install on update.
$script:ReleaseRetiredFiles = @('rexruntime.dll', 'rexgpu-xenos.dll')
$script:ReleaseRootFiles = @('iron_man_2.exe', 'trg-updater.exe') + $script:ReleaseRuntimeModules + @($RuntimeStampName, 'README.txt')
$script:ReleaseOptionalRootFiles = @('LICENSE')
$script:ReleaseLicenseFiles = @('ReXGlue-LICENSE.txt', 'THIRD-PARTY-LICENSES.txt')
$script:ReleaseAssetExtensions = @('.png', '.svg', '.ttf', '.otf', '.toml', '.json', '.txt', '.dds')
$script:ReleasePeFiles = @('iron_man_2.exe', 'trg-updater.exe') + $script:ReleaseRuntimeModules
# Every configuration of the old runtime and every development build of a module (rd, d) is refused by name.
$script:ReleaseRuntimeForbiddenNames = @(foreach ($base in @('rexruntime', 'rexgpu-xenos', 'TracyClient')) { foreach ($suffix in '', 'd', 'rd') { "$base$suffix.dll" } }) +
    @(foreach ($module in @(Get-RuntimeBaselineList 'SDK_WINDOWS_MODULES')) { foreach ($suffix in 'd', 'rd') { "$module$suffix.dll" } }) |
    Where-Object { $script:ReleaseRuntimeModules -notcontains $_ }
$script:ReleaseForbiddenNames = @('save-versions', 'default.xex', 'Default.xexp', 'game', 'game-install-temp', 'game-install-backup', 'user_data',
    'title_update', 'cache', 'logs', 'settings.toml', '$SystemUpdate', 'vulkan-1.dll', 'test-history', 'timings.json', '.env', '.git', '.claude',
    'rexglue.exe') + $script:ReleaseRuntimeForbiddenNames
$script:ReleaseForbiddenPatterns = @('*.xex', '*.xexp', '*.str', '*.header', '*.iso', '*.dvd', '*.xwb', '*.xzp', '*.bik', '*.log', '*.dmp', '*.pdb',
    '*.debug', '*.dSYM', '*.xsh', '*.xpso', '*.vkpc', '*.vkcache', '*.dxilcache', '*.foz', '*.bak', '*.tmp', '*.sav', '*.invalid', 'settings.toml.*',
    'trg-update-*', 'VkLayer_*', 'renderdoc*', 'bug_reports*', '*receipt*', '*debug_saulo*', '*pipeline_cache*', '*shader_cache*', '.env.*',
    '*.profraw', '*.profdata', '*.obj', '*.ilk', '*.exp')
$script:ReleaseForbiddenMagic = @('LIVE', 'PIRS', 'CON ', 'XEX2')
$script:ReleaseMaxZipEntries = 4000
$script:ReleaseMaxZipBytes = 2GB
$Latin1 = [Text.Encoding]::GetEncoding(28591)

function Get-ReleaseVersion([string]$Root = $script:ReleaseRoot) {
    $cmake = [IO.File]::ReadAllText((Join-Path $Root 'CMakeLists.txt'))
    if ($cmake -notmatch '(?m)^\s*project\(\s*iron_man_2\s+VERSION\s+(\d+\.\d+\.\d+)') { throw 'Project VERSION not found in CMakeLists.txt' }
    return $Matches[1]
}

# The names the self-updater looks for (src/update_config.cpp).
function Get-ReleaseNames([string]$Version, [string]$Platform) {
    if ($Version -notmatch '^\d+\.\d+\.\d+$') { throw "Not a release version: $Version" }
    $stem = "$($script:ReleaseProduct)-v$Version"
    switch ($Platform) {
        'windows' { $asset = "$stem-windows-x64.zip"; $folder = "$stem-windows-x64" }
        'linux' { $asset = "$stem-x86_64.AppImage"; $folder = $null }
        default { throw "Unsupported release platform: $Platform" }
    }
    return [pscustomobject]@{ Asset = $asset; Sidecar = "$asset.sha256"; Folder = $folder; Platform = $Platform; Version = $Version }
}

function Test-ReleaseAssetName([string]$Name) {
    return $Name -cmatch "^$($script:ReleaseProduct)-v\d+\.\d+\.\d+-(windows-x64\.zip|x86_64\.AppImage)(\.sha256)?$"
}

function Get-LeakPaths([string[]]$Extra = @()) {
    $paths = @($script:ReleaseRoot, $env:USERPROFILE, 'S:\VisualStudio\repos\', 'E:\ClaudeTemp\', 'C:\Logs\', '/mnt/s/VisualStudio/repos/') + $Extra
    foreach ($path in ($paths | Where-Object { $_ -and $_.Length -ge 4 } | Select-Object -Unique)) {
        foreach ($style in @($path, $path.Replace('\', '/')) | Select-Object -Unique) {
            $style
            $Latin1.GetString([Text.Encoding]::Unicode.GetBytes($style))
        }
    }
}

# Statically linked code whose license requires its notice in the Windows package: miniz (iron_man_2.exe) and the
# MinGW-w64 runtime (trg-updater.exe).
function Get-ReleaseNoticeProblems([string]$Notices) {
    $text = [IO.File]::ReadAllText($Notices).Replace("`r`n", "`n")
    $miniz = [IO.File]::ReadAllText((Join-Path $script:ReleaseRoot 'src\updater\third_party\miniz\LICENSE')).Replace("`r`n", "`n").Trim()
    if (-not $text.Contains($miniz)) { 'licenses\THIRD-PARTY-LICENSES.txt lacks the miniz license' }
    if (-not $text.Contains('Copyright (c) 2009, 2010, 2011, 2012, 2013 by the mingw-w64 project') -or -not $text.Contains('The author of this software is David M. Gay.')) {
        'licenses\THIRD-PARTY-LICENSES.txt lacks the MinGW-w64 runtime notices'
    }
}

function Get-ReleaseFolderProblems([string]$Dir,[string[]]$LeakPaths = @(Get-LeakPaths), [string[]]$RequiredRootFiles = $script:ReleaseRootFiles) {
    $problems = New-Object System.Collections.Generic.List[string]
    if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { throw "Not a folder: $Dir" }
    $base = (Resolve-Path -LiteralPath $Dir).ProviderPath.TrimEnd('\')
    $allowedRoot = $RequiredRootFiles + $script:ReleaseOptionalRootFiles
    foreach ($item in Get-ChildItem -LiteralPath $base -Recurse -Force) {
        $relative = $item.FullName.Substring($base.Length + 1)
        $parts = $relative -split '\\'
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { $problems.Add("link: $relative"); continue }
        if ($script:ReleaseForbiddenNames -contains $item.Name) { $problems.Add("forbidden name: $relative") }
        foreach ($pattern in $script:ReleaseForbiddenPatterns) {
            if ($item.Name -like $pattern) { $problems.Add("forbidden file type: $relative"); break }
        }
        if (-not $item.PSIsContainer) {
            $bytes = [IO.File]::ReadAllBytes($item.FullName)
            $text = $Latin1.GetString($bytes)
            foreach ($leak in $LeakPaths) {
                if ($text.IndexOf($leak, [StringComparison]::OrdinalIgnoreCase) -ge 0) { $problems.Add("local path in file: $relative"); break }
            }
            if ($text.IndexOf('DEBUG_SAULO', [StringComparison]::Ordinal) -ge 0) { $problems.Add("DEBUG_SAULO marker in file: $relative") }
            if ($text.IndexOf('Updater test mode', [StringComparison]::Ordinal) -ge 0) { $problems.Add("updater test overrides in file: $relative") }
            if ($bytes.Length -ge 4 -and ($script:ReleaseForbiddenMagic -contains $text.Substring(0, 4))) { $problems.Add("Xbox 360 package or executable: $relative") }
            if ($parts.Count -eq 1 -and $script:ReleasePeFiles -contains $item.Name -and ($bytes.Length -lt 64 -or $bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A)) {
                $problems.Add("not a Windows executable: $relative")
            }
        }
        if ($parts.Count -eq 1) {
            if ($item.PSIsContainer) { if (@('licenses', 'assets') -notcontains $item.Name) { $problems.Add("unexpected folder: $relative") } }
            elseif ($allowedRoot -notcontains $item.Name) { $problems.Add("unexpected file: $relative") }
        } elseif ($parts[0] -eq 'licenses') {
            if ($parts.Count -ne 2 -or $item.PSIsContainer -or $script:ReleaseLicenseFiles -notcontains $item.Name) { $problems.Add("unexpected item: $relative") }
        } elseif ($parts[0] -eq 'assets') {
            if (-not $item.PSIsContainer -and $script:ReleaseAssetExtensions -notcontains $item.Extension.ToLowerInvariant()) { $problems.Add("unexpected asset type: $relative") }
        } else {
            $problems.Add("unexpected item: $relative")
        }
    }
    foreach ($leaf in $RequiredRootFiles) {
        $file = Join-Path $base $leaf
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { $problems.Add("missing: $leaf") }
        elseif ((Get-Item -LiteralPath $file).Length -eq 0) { $problems.Add("empty: $leaf") }
    }
    foreach ($leaf in $script:ReleaseLicenseFiles) {
        if (-not (Test-Path -LiteralPath (Join-Path $base "licenses\$leaf") -PathType Leaf)) { $problems.Add("missing: licenses\$leaf") }
    }
    $notices = Join-Path $base 'licenses\THIRD-PARTY-LICENSES.txt'
    if (Test-Path -LiteralPath $notices -PathType Leaf) {
        foreach ($problem in @(Get-ReleaseNoticeProblems $notices)) { $problems.Add($problem) }
    }
    if ($RequiredRootFiles -contains $RuntimeStampName) {
        foreach ($problem in @(Get-ReleaseRuntimeProblems $base)) { $problems.Add($problem) }
    }
    return $problems
}

# The same binding the updater checks (src/runtime_package.cpp): each module is the file the runtime stamp records, and
# iron_man_2.exe was built against that stamp's fingerprint, so no stock, stale or foreign library ships.
function Get-ReleaseRuntimeProblems([string]$Dir) {
    $stamp = Join-Path $Dir $RuntimeStampName
    if (-not (Test-Path -LiteralPath $stamp -PathType Leaf)) { return }
    $values = @{}
    $hashes = @{}
    foreach ($line in [IO.File]::ReadAllLines($stamp)) {
        if ($line -cmatch '^([0-9a-f]{64})  (\S.*)$') { $hashes[$Matches[2]] = $Matches[1] }
        elseif ($line -match '^([^=]+)=(.*)$') { $values[$Matches[1]] = $Matches[2] }
    }
    $fingerprint = "$($values['inputs_sha256'])"
    if ($fingerprint -cnotmatch '^[0-9a-f]{64}$' -or "$($values['sdk_commit'])" -cnotmatch '^[0-9a-f]{40}$' -or -not $values['sdk_version']) {
        "$($RuntimeStampName) is damaged"
        return
    }
    foreach ($module in $script:ReleaseRuntimeModules) {
        $file = Join-Path $Dir $module
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { continue }
        if (-not $hashes.ContainsKey("bin/$module")) { "$($RuntimeStampName) does not record $module"; continue }
        if ((Get-FileSha256 $file) -ne $hashes["bin/$module"]) { "$module is not the library $($RuntimeStampName) records (stock, stale or foreign)" }
    }
    $exe = Join-Path $Dir 'iron_man_2.exe'
    if ((Test-Path -LiteralPath $exe -PathType Leaf) -and
        $Latin1.GetString([IO.File]::ReadAllBytes($exe)).IndexOf($fingerprint, [StringComparison]::Ordinal) -lt 0) {
        "iron_man_2.exe was not built against the runtime in $($RuntimeStampName)"
    }
}

# Extracts into a new scratch folder (the caller removes it with Remove-BuildScratch) after checking every entry name.
function Expand-ReleaseZip([string]$Zip, [string]$ExpectedFolder = '') {
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $target = New-BuildScratch
    $archive = $null
    try {
        $archive = [IO.Compression.ZipFile]::OpenRead($Zip)
        if ($archive.Entries.Count -gt $script:ReleaseMaxZipEntries) { throw "The ZIP holds more than $($script:ReleaseMaxZipEntries) entries" }
        $total = [long]0
        $seen = @{}
        foreach ($entry in $archive.Entries) {
            $name = $entry.FullName
            if ($name -match '^[\\/]|(^|/)\.\.?(/|$)|:|\\|[\x00-\x1f]') { throw "The ZIP holds an unsafe entry name: $name" }
            if (-not $entry.Name) { throw "The ZIP holds a folder entry: $name" }
            if ($ExpectedFolder -and -not $name.StartsWith("$ExpectedFolder/", [StringComparison]::Ordinal)) { throw "The ZIP entry is outside $ExpectedFolder/: $name" }
            if ($seen.ContainsKey($name.ToLowerInvariant())) { throw "The ZIP holds a duplicate entry: $name" }
            $seen[$name.ToLowerInvariant()] = $true
            $total += $entry.Length
            if ($total -gt $script:ReleaseMaxZipBytes) { throw 'The ZIP expands to more than the release size limit' }
            $path = Confirm-LocalPath $target (Join-Path $target ($name -replace '/', '\'))
            [IO.Directory]::CreateDirectory((Split-Path -Parent $path)) | Out-Null
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $path)
        }
    } catch {
        if ($archive) { $archive.Dispose(); $archive = $null }
        Remove-BuildScratch $target
        throw
    }
    if ($archive) { $archive.Dispose() }
    return $target
}

function Get-ZipContentRoot([string]$Folder) {
    $items = @(Get-ChildItem -LiteralPath $Folder -Force)
    if ($items.Count -eq 1 -and $items[0].PSIsContainer) { return $items[0].FullName }
    return $Folder
}

function Get-ReleaseZipProblems([string]$Zip, [string]$ExpectedFolder = '', [string[]]$LeakPaths = @(Get-LeakPaths), [string[]]$RequiredRootFiles = $script:ReleaseRootFiles) {
    $folder = Expand-ReleaseZip $Zip $ExpectedFolder
    try { return @(Get-ReleaseFolderProblems (Get-ZipContentRoot $folder) $LeakPaths $RequiredRootFiles) }
    finally { Remove-BuildScratch $folder }
}

function Write-Sha256Sidecar([string]$File, [string]$SidecarPath) {
    $hash = Get-FileSha256 $File
    [IO.File]::WriteAllText($SidecarPath, "$hash  $(Split-Path -Leaf $File)`n", (New-Object System.Text.UTF8Encoding $false))
    return $hash
}

# Problems with a SHA-256 sidecar of $File; an empty list means the file matches the sidecar and its name.
function Get-Sha256SidecarProblems([string]$File, [string]$SidecarPath) {
    if (-not (Test-Path -LiteralPath $SidecarPath -PathType Leaf)) { return @("missing: $SidecarPath") }
    $lines = @([IO.File]::ReadAllLines($SidecarPath) | Where-Object { $_.Trim() })
    if ($lines.Count -ne 1) { return @("$(Split-Path -Leaf $SidecarPath) must hold exactly one line") }
    if ($lines[0] -cnotmatch '^([0-9a-f]{64})  ([^\\/]+)$') { return @("$(Split-Path -Leaf $SidecarPath) is not '<sha256>  <file name>'") }
    $problems = @()
    if ($Matches[2] -cne (Split-Path -Leaf $File)) { $problems += "$(Split-Path -Leaf $SidecarPath) names $($Matches[2]) instead of $(Split-Path -Leaf $File)" }
    if ($Matches[1] -cne (Get-FileSha256 $File)) { $problems += "$(Split-Path -Leaf $SidecarPath) does not match $(Split-Path -Leaf $File)" }
    return $problems
}

# Replaces release files together: each pair is { Temp; Final } in one folder. When any step fails, the files already
# replaced are restored from their backups and the new ones removed. $OnStep runs after each replacement (tests inject failures).
function Publish-ReleaseFiles($Pairs, [scriptblock]$OnStep = $null) {
    $done = New-Object System.Collections.Generic.List[object]
    $tag = [Guid]::NewGuid().ToString('N').Substring(0, 8)
    try {
        foreach ($pair in $Pairs) {
            if ((Split-Path -Parent $pair.Temp) -ne (Split-Path -Parent $pair.Final)) { throw "The temporary and final file are in different folders: $($pair.Final)" }
            if (-not (Test-ReleaseAssetName (Split-Path -Leaf $pair.Final))) { throw "Not a release asset name: $($pair.Final)" }
            $backup = "$($pair.Final).$tag.bak"
            $had = Test-Path -LiteralPath $pair.Final -PathType Leaf
            if ($had) { [IO.File]::Replace($pair.Temp, $pair.Final, $backup) } else { [IO.File]::Move($pair.Temp, $pair.Final) }
            $done.Add(@{ Final = $pair.Final; Backup = $backup; Had = $had })
            if ($OnStep) { & $OnStep $pair.Final }
        }
    } catch {
        $failure = $_
        for ($i = $done.Count - 1; $i -ge 0; $i--) {
            $item = $done[$i]
            try {
                if ($item.Had) { [IO.File]::Replace($item.Backup, $item.Final, [NullString]::Value) }
                elseif (Test-Path -LiteralPath $item.Final) { [IO.File]::Delete($item.Final) }
            } catch { $null = $_ }
        }
        throw $failure
    } finally {
        foreach ($pair in $Pairs) {
            foreach ($leftover in $pair.Temp, "$($pair.Final).$tag.bak") {
                if (Test-Path -LiteralPath $leftover -PathType Leaf) { [IO.File]::Delete($leftover) }
            }
        }
    }
}

# The sources of the CMake trg-updater target, so the released helper is built from the same files.
function Get-UpdaterHelperSources([string]$Root = $script:ReleaseRoot) {
    $cmake = [IO.File]::ReadAllText((Join-Path $Root 'cmake\Launcher.cmake'))
    if ($cmake -notmatch '(?s)set\(IM2_UPDATER_HELPER_SOURCES\s+([^)]*)\)') { throw 'IM2_UPDATER_HELPER_SOURCES not found in cmake\Launcher.cmake' }
    return @($Matches[1] -split '\s+' | Where-Object { $_ })
}

# The MSYS2 CLANG64 tools that build and check the released helper (tools\build-updater.ps1).
function Get-Clang64Bin {
    foreach ($msys in @($env:MSYS2_ROOT, 'C:\msys64', 'D:\msys64') | Where-Object { $_ }) {
        $bin = Join-Path $msys 'clang64\bin'
        if (Test-Path -LiteralPath (Join-Path $bin 'clang++.exe') -PathType Leaf) { return $bin }
    }
    throw 'MSYS2 CLANG64 not found (pacman -S mingw-w64-clang-x86_64-toolchain)'
}

# trg-updater.exe is copied to a temporary folder and run from there, so it may load nothing but Windows itself.
$script:UpdaterHelperSystemDlls = @('kernel32.dll', 'shell32.dll', 'user32.dll', 'advapi32.dll', 'ntdll.dll', 'shlwapi.dll', 'ole32.dll', 'bcrypt.dll')

# Why $Path is not the tools\build-updater.ps1 helper; empty when it is.
function Get-UpdaterHelperProblems([string]$Path, [string]$Objdump = (Join-Path (Get-Clang64Bin) 'llvm-objdump.exe')) {
    $leaf = Split-Path -Leaf $Path
    $imports = @(& $Objdump -p $Path | ForEach-Object { if ($_ -match 'DLL Name:\s*(\S+)') { $Matches[1] } })
    if ($LASTEXITCODE -ne 0 -or -not $imports.Count) { "$leaf`: no imports could be read"; return }
    foreach ($name in $imports) {
        if ($script:UpdaterHelperSystemDlls -notcontains $name.ToLowerInvariant() -and $name -notmatch '^api-ms-win-') { "$leaf imports $name, which is not part of Windows" }
    }
    $sections = @(& $Objdump -h $Path | ForEach-Object { if ($_ -match '^\s*\d+\s+(\S+)') { $Matches[1] } })
    if ($sections -match '^\.z?debug_') { "$leaf holds debug sections" }
    if ($sections -notcontains '.gnu_debuglink') { "$leaf is not the tools\build-updater.ps1 build (no .gnu_debuglink)" }
}

# Problems of a program that ships: an x64 executable with ASLR and DEP. An empty list means it may be packaged.
function Get-ProgramHardeningProblems([string]$Path) {
    $leaf = Split-Path -Leaf $Path
    $bytes = [IO.File]::ReadAllBytes($Path)
    $header = if ($bytes.Length -ge 64 -and $bytes[0] -eq 0x4D -and $bytes[1] -eq 0x5A) { [BitConverter]::ToInt32($bytes, 0x3C) } else { -1 }
    if ($header -lt 64 -or $header -gt $bytes.Length - 96 -or [BitConverter]::ToUInt32($bytes, $header) -ne 0x4550 -or
        [BitConverter]::ToUInt16($bytes, $header + 4) -ne 0x8664 -or [BitConverter]::ToUInt16($bytes, $header + 24) -ne 0x20B) {
        "$leaf is not an x64 Windows executable"
        return
    }
    # DYNAMIC_BASE, HIGH_ENTROPY_VA and NX_COMPAT in the optional header's DllCharacteristics.
    if (([BitConverter]::ToUInt16($bytes, $header + 94) -band 0x160) -ne 0x160) { "$leaf lacks ASLR or DEP" }
}

# True only for a folder this tooling may delete: below $AllowedParent, a release name and a plain folder.
function Assert-RemovableReleaseFolder([string]$Folder, [string]$AllowedParent) {
    if (-not $Folder -or -not $AllowedParent) { throw 'Refusing to delete an empty path.' }
    $full = Confirm-LocalPath $AllowedParent $Folder
    $parent = Get-NormalizedPath $AllowedParent
    $repo = Get-NormalizedPath $script:ReleaseRoot
    if ($full -eq $parent -or $full -eq $repo -or (Test-PathUnder $repo $full)) { throw "Refusing to delete $full." }
    if ((Split-Path -Leaf $full) -notmatch "^$($script:ReleaseProduct)-v\d+\.\d+\.\d+-windows-x64(-clean|-symbols)?$") { throw "Not a release staging folder name: $full" }
    foreach ($leaf in 'user_data', 'game', 'logs', 'settings.toml') {
        if (Test-Path -LiteralPath (Join-Path $full $leaf)) { throw "Refusing to delete $full, which holds $leaf. The program was run there; move its files out first." }
    }
    return $full
}

if ($ReleasePath) {
    $target = (Resolve-Path -LiteralPath $ReleasePath).ProviderPath
    if (Test-Path -LiteralPath $target -PathType Leaf) {
        $folder = Split-Path -Leaf $target
        $expected = if ($folder -match '^(.+)\.zip$') { $Matches[1] } else { '' }
        $problems = @(Get-ReleaseZipProblems $target $expected)
        $sidecar = "$target.sha256"
        if (Test-Path -LiteralPath $sidecar) { $problems += @(Get-Sha256SidecarProblems $target $sidecar) }
    } else {
        $problems = @(Get-ReleaseFolderProblems $target)
    }
    if ($problems.Count) {
        Write-Host 'RELEASE CHECK FAILED' -ForegroundColor Red
        foreach ($problem in $problems) { Write-Host "  $problem" -ForegroundColor Red }
        exit 1
    }
    Write-Host "Release content is clean: $ReleasePath"
}
