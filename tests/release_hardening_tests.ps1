# Release naming, version, content scanner, ZIP safety, SHA-256 sidecars and transactional publishing on synthetic packages in
# temporary folders. Nothing is built, packaged from the real tree, published or uploaded.
. (Join-Path $PSScriptRoot 'hardening_test_support.ps1')
. (Join-Path $script:Tools 'rexruntime-patch.ps1')
. (Join-Path $script:Tools 'release-check.ps1')
. (Join-Path $script:Tools '_test_runner.ps1')
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

$shell = (Get-Process -Id $PID).Path
$utf8 = New-Object System.Text.UTF8Encoding $false

# ---- version and names
$version = Get-ReleaseVersion $script:Root
Assert-Check ($version -match '^\d+\.\d+\.\d+$') "the project version comes from CMakeLists.txt ($version)"
$cmakeText = [IO.File]::ReadAllText((Join-Path $script:Root 'CMakeLists.txt'))
Assert-Check (([regex]::Matches($cmakeText, '(?m)^\s*project\(')).Count -eq 1) 'CMakeLists.txt declares the project once'
Assert-Check ($cmakeText -match 'IM2_PORT_VERSION_TEXT=\\"\$\{PROJECT_VERSION\}\\"') 'the program takes its version text from the project version'
$literals = @(Get-ChildItem -LiteralPath (Join-Path $script:Root 'src') -Recurse -File -Include *.cpp, *.h |
    Select-String -Pattern ([regex]::Escape($version) -replace '^', '(?<![\d.])' -replace '$', '(?![\d.])') | Select-Object -First 3)
Assert-Check ($literals.Count -eq 0) "no source file repeats the version $version"

$win = Get-ReleaseNames $version 'windows'
$lin = Get-ReleaseNames $version 'linux'
Assert-Check ($win.Asset -ceq "IronMan2Recompiled-v$version-windows-x64.zip" -and $win.Sidecar -ceq "$($win.Asset).sha256") 'Windows asset and sidecar names'
Assert-Check ($lin.Asset -ceq "IronMan2Recompiled-v$version-x86_64.AppImage" -and $lin.Sidecar -ceq "$($lin.Asset).sha256") 'Linux asset and sidecar names'
$config = [IO.File]::ReadAllText((Join-Path $script:Root 'src\update_config.cpp'))
foreach ($suffix in '-windows-x64.zip', '-windows-x64.zip.sha256', '-x86_64.AppImage', '-x86_64.AppImage.sha256') {
    Assert-Check ($config.Contains("`"IronMan2Recompiled-v`" + version.CoreString() + `"$suffix`"")) "the updater looks for the name ending $suffix"
}
Assert-Check ($config -match 'required_staged_files = \{"iron_man_2.exe",\s*"rexruntime.dll", "rexgpu-xenos.dll"\}') 'the updater requires the executable and the Release runtime'
foreach ($leaf in 'iron_man_2.exe', 'rexruntime.dll', 'rexgpu-xenos.dll', 'trg-updater.exe') {
    Assert-Check ($script:ReleaseRootFiles -contains $leaf) "the package carries $leaf"
}
foreach ($good in $win.Asset, $win.Sidecar, $lin.Asset, $lin.Sidecar) { Assert-Check (Test-ReleaseAssetName $good) "a release name is accepted: $good" }
foreach ($bad in '', 'x.zip', '..\IronMan2Recompiled-v0.0.1-windows-x64.zip', 'IronMan2Recompiled-v1.2-windows-x64.zip', 'IronMan2Recompiled-v1.2.3-windows-x64.zip.exe', 'Other-v1.2.3-windows-x64.zip', 'IronMan2Recompiled-v1.2.3-windows-x64.zip.sha256.bak', 'IronMan2Recompiled-v1.2.3-WINDOWS-x64.zip') {
    Assert-Check (-not (Test-ReleaseAssetName $bad)) "a foreign name is refused: '$bad'"
}
Assert-Throws { Get-ReleaseNames '1.2' 'windows' } 'Not a release version' 'a malformed version is refused'
Assert-Throws { Get-ReleaseNames $version 'macos' } 'Unsupported' 'an unknown platform is refused'

# ---- the Linux packaging script, by inspection (it is not run here)
$linuxScript = [IO.File]::ReadAllText((Join-Path $script:Tools 'package-linux.sh'))
Assert-Check ($linuxScript.Contains('SHA_OUT="$OUT.sha256"') -and -not $linuxScript.Contains('$NAME.sha256')) 'the Linux sidecar is named after the AppImage, as the updater expects'
Assert-Check ($linuxScript.Contains('TMP_OUT=') -and $linuxScript.Contains('mv -f "$TMP_OUT" "$OUT"') -and $linuxScript.Contains('trap ')) 'the Linux package is written aside and swapped in with its hash'

# ---- documents carry no local paths
foreach ($doc in 'README.md', 'packaging\windows\README.txt') {
    $text = [IO.File]::ReadAllText((Join-Path $script:Root $doc))
    $leaks = @(Get-LeakPaths | Where-Object { $text.IndexOf($_, [StringComparison]::OrdinalIgnoreCase) -ge 0 })
    Assert-Check ($leaks.Count -eq 0) "$doc holds no local path"
}
Assert-Check (([IO.File]::ReadAllText((Join-Path $script:Root 'packaging\windows\README.txt'))).Contains('@VERSION@')) 'the packaged README carries the version placeholder'
foreach ($ignoredPath in 'dist/x.zip', 'out/test-history/timings.json') {
    & git -C $script:Root check-ignore -q $ignoredPath
    Assert-Check ($LASTEXITCODE -eq 0) "$ignoredPath is ignored by Git"
}

# ---- fixtures
function New-Pe([string]$Path) { Write-TestBytes $Path ([byte[]](0x4D, 0x5A, 0x90, 0x00) + [byte[]](1..80)) }

function New-GoodFolder([string]$Folder) {
    foreach ($leaf in 'iron_man_2.exe', 'trg-updater.exe', 'rexruntime.dll', 'rexgpu-xenos.dll') { New-Pe (Join-Path $Folder $leaf) }
    Write-TestFile (Join-Path $Folder 'README.txt') "Readme`r`n"
    Write-TestFile (Join-Path $Folder 'LICENSE') 'license'
    foreach ($leaf in $script:ReleaseLicenseFiles) { Write-TestFile (Join-Path $Folder "licenses\$leaf") 'notice' }
    Write-TestFile (Join-Path $Folder 'assets\launcher\header.png') 'png'
}

function Get-Problems([string]$Folder) { return @(Get-ReleaseFolderProblems $Folder @(Get-LeakPaths 'C:\Fixture\Secret\')) }

function New-ReleaseZip([string]$Folder, [string]$Zip, [string]$Name) {
    $stream = [IO.File]::Open($Zip, [IO.FileMode]::CreateNew)
    try {
        $archive = New-Object IO.Compression.ZipArchive($stream, [IO.Compression.ZipArchiveMode]::Create)
        try {
            foreach ($item in Get-ChildItem -LiteralPath $Folder -Recurse -File) {
                [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $item.FullName, "$Name/" + $item.FullName.Substring($Folder.Length + 1).Replace('\', '/'))
            }
        } finally { $archive.Dispose() }
    } finally { $stream.Dispose() }
}

function Test-Rejected([string]$Name, [scriptblock]$Mutate, [string]$Expect) {
    Use-Scratch {
        param($scratch)
        $folder = Join-Path $scratch 'pkg'
        New-GoodFolder $folder
        & $Mutate $folder
        $found = (Get-Problems $folder) -join '|'
        Assert-Check ($found -match $Expect) "${Name}: expected /$Expect/, got: $found"
    }
}

Use-Scratch {
    param($scratch)
    $folder = Join-Path $scratch 'pkg'
    New-GoodFolder $folder
    Assert-Check ((Get-Problems $folder).Count -eq 0) "a clean package has no problems: $((Get-Problems $folder) -join '|')"
}

Test-Rejected 'a game folder' { param($f) Write-TestFile (Join-Path $f 'game\xex\default.xex') 'x' } 'forbidden name: game|forbidden file type: game\\xex\\default.xex'
Test-Rejected 'user data' { param($f) Write-TestFile (Join-Path $f 'user_data\saves\a.sav') 'x' } 'forbidden name: user_data'
Test-Rejected 'logs' { param($f) Write-TestFile (Join-Path $f 'logs\session.log') 'x' } 'forbidden name: logs'
Test-Rejected 'settings' { param($f) Write-TestFile (Join-Path $f 'settings.toml') 'x' } 'forbidden name: settings.toml'
Test-Rejected 'a crash dump' { param($f) Write-TestFile (Join-Path $f 'iron_man_2_001.dmp') 'x' } 'forbidden file type: iron_man_2_001.dmp'
Test-Rejected 'debug symbols' { param($f) Write-TestFile (Join-Path $f 'iron_man_2.pdb') 'x' } 'forbidden file type: iron_man_2.pdb'
Test-Rejected 'a shader cache' { param($f) Write-TestFile (Join-Path $f 'cache\a.xsh') 'x' } 'forbidden name: cache|forbidden file type: cache\\a.xsh'
Test-Rejected 'a Vulkan pipeline cache' { param($f) Write-TestFile (Join-Path $f 'assets\pipelines.vkpc') 'x' } 'forbidden file type: assets\\pipelines.vkpc'
Test-Rejected 'the development runtime' { param($f) New-Pe (Join-Path $f 'rexruntimerd.dll') } 'forbidden name: rexruntimerd.dll'
Test-Rejected 'the code generator' { param($f) New-Pe (Join-Path $f 'rexglue.exe') } 'forbidden name: rexglue.exe'
Test-Rejected 'a bug report' { param($f) Write-TestFile (Join-Path $f 'bug_reports\r.json') 'x' } 'forbidden file type: bug_reports'
Test-Rejected 'a stray file' { param($f) Write-TestFile (Join-Path $f 'notes.md') 'x' } 'unexpected file: notes.md'
Test-Rejected 'a stray folder' { param($f) Write-TestFile (Join-Path $f 'extra\a.txt') 'x' } 'unexpected folder: extra'
Test-Rejected 'a stray license' { param($f) Write-TestFile (Join-Path $f 'licenses\other.txt') 'x' } 'unexpected item: licenses\\other.txt'
Test-Rejected 'an odd asset type' { param($f) Write-TestFile (Join-Path $f 'assets\tool.bat') 'x' } 'unexpected asset type'
Test-Rejected 'a missing executable' { param($f) Remove-Item -LiteralPath (Join-Path $f 'iron_man_2.exe') } 'missing: iron_man_2.exe'
Test-Rejected 'a missing runtime' { param($f) Remove-Item -LiteralPath (Join-Path $f 'rexruntime.dll') } 'missing: rexruntime.dll'
Test-Rejected 'a missing license' { param($f) Remove-Item -LiteralPath (Join-Path $f 'licenses\ReXGlue-LICENSE.txt') } 'missing: licenses\\ReXGlue-LICENSE.txt'
Test-Rejected 'an empty runtime' { param($f) Write-TestBytes (Join-Path $f 'rexgpu-xenos.dll') ([byte[]]@()) } 'empty: rexgpu-xenos.dll'
Test-Rejected 'a runtime that is not a Windows executable' { param($f) Write-TestFile (Join-Path $f 'rexruntime.dll') ('text ' * 30) } 'not a Windows executable: rexruntime.dll'
Test-Rejected 'a local path in ASCII' { param($f) Write-TestFile (Join-Path $f 'README.txt') 'built at C:\Fixture\Secret\build' } 'local path in file: README.txt'
Test-Rejected 'a local path in UTF-16' { param($f) [IO.File]::WriteAllBytes((Join-Path $f 'iron_man_2.exe'), [byte[]](0x4D, 0x5A, 0, 0) + [Text.Encoding]::Unicode.GetBytes('x C:\Fixture\Secret\ y')) } 'local path in file: iron_man_2.exe'
Test-Rejected 'a local path with forward slashes' { param($f) Write-TestFile (Join-Path $f 'README.txt') 'C:/fixture/secret/x' } 'local path in file: README.txt'
Test-Rejected 'a temporary debug marker' { param($f) Write-TestFile (Join-Path $f 'README.txt') 'x DEBUG_SAULO y' } 'DEBUG_SAULO marker in file: README.txt'
foreach ($magic in 'XEX2', 'LIVE', 'PIRS', 'CON ') {
    Test-Rejected "an Xbox 360 file ($magic)" { param($f) Write-TestFile (Join-Path $f 'assets\launcher\x.txt') "${magic}0000" } 'Xbox 360 package or executable'
}
Test-Rejected 'the real user profile' { param($f) Write-TestFile (Join-Path $f 'README.txt') $env:USERPROFILE } 'local path in file: README.txt'
Test-Rejected 'the repository path' { param($f) Write-TestFile (Join-Path $f 'README.txt') $script:Root } 'local path in file: README.txt'

Use-Scratch {
    param($scratch)
    $folder = Join-Path $scratch 'pkg'
    New-GoodFolder $folder
    $target = (New-Item -ItemType Directory -Path (Join-Path $scratch 'elsewhere')).FullName
    $link = Join-Path $folder 'assets\jump'
    $made = $true
    try { New-Item -ItemType Junction -Path $link -Target $target | Out-Null } catch { $made = $false }
    if ($made) {
        try { Assert-Check (((Get-Problems $folder) -join '|') -match 'link: assets\\jump') 'a link inside the package is refused' }
        finally { [IO.Directory]::Delete($link) }
    } else { Assert-Check $true 'links cannot be created here; the link check is not exercised' }
}

# ---- ZIP
function New-TestZip([string]$Path, $Entries) {
    $stream = [IO.File]::Open($Path, [IO.FileMode]::CreateNew)
    try {
        $archive = New-Object IO.Compression.ZipArchive($stream, [IO.Compression.ZipArchiveMode]::Create)
        try {
            foreach ($pair in $Entries) {
                $entry = $archive.CreateEntry($pair[0])
                $writer = $entry.Open()
                try { $bytes = $utf8.GetBytes([string]$pair[1]); $writer.Write($bytes, 0, $bytes.Length) } finally { $writer.Dispose() }
            }
        } finally { $archive.Dispose() }
    } finally { $stream.Dispose() }
}

function Get-ScratchCount { return @(Get-ChildItem -LiteralPath (Get-BuildTempRoot) -Directory -Filter 'im2-build-*' -ErrorAction SilentlyContinue).Count }

Use-Scratch {
    param($scratch)
    $good = Join-Path $scratch 'pkg'
    New-GoodFolder $good
    $name = $win.Folder
    $zip = Join-Path $scratch $win.Asset
    $leaks = @(Get-LeakPaths 'C:\Fixture\Secret\')
    $before = Get-ScratchCount

    $wrongRoot = Join-Path $scratch 'wrong-root.zip'
    New-ReleaseZip $good $wrongRoot 'pkg'
    Assert-Throws { Get-ReleaseZipProblems $wrongRoot $name $leaks } 'outside' 'a ZIP whose entries sit outside the release folder is refused'
    Assert-Check ((Get-ScratchCount) -eq $before) 'a refused ZIP leaves no extraction folder behind'
    Assert-Check (@(Get-ReleaseZipProblems $wrongRoot '' $leaks).Count -eq 0) 'a ZIP with one top-level folder is accepted when no folder name is required'

    New-ReleaseZip $good $zip $name
    $zipWithFolder = $zip
    Assert-Check (@(Get-ReleaseZipProblems $zip $name $leaks).Count -eq 0) 'a ZIP with the release folder is accepted'
    Assert-Check ((Get-ScratchCount) -eq $before) 'a checked ZIP leaves no extraction folder behind'

    $sentinel = Join-Path (Split-Path -Parent $scratch) 'im2-escape-sentinel.txt'
    $cases = [ordered]@{
        'parent traversal' = @(@("$name/a.txt", 'x'), @("$name/../../im2-escape-sentinel.txt", 'evil'))
        'a leading slash' = @(, @("/$name/a.txt", 'x'))
        'a backslash' = @(, @("$name\a.txt", 'x'))
        'a drive letter' = @(, @("C:/$name/a.txt", 'x'))
        'an alternate data stream' = @(, @("$name/a.txt:evil", 'x'))
        'a folder entry' = @(, @("$name/sub/", ''))
        'a duplicate name' = @(@("$name/a.txt", 'x'), @("$name/A.TXT", 'y'))
        'a foreign root' = @(, @('other/a.txt', 'x'))
    }
    foreach ($case in $cases.Keys) {
        $path = Join-Path $scratch ("case-$($case -replace '\W', '').zip")
        New-TestZip $path $cases[$case]
        Assert-Throws { Get-ReleaseZipProblems $path $name } 'ZIP' "a ZIP with $case is refused"
    }
    Assert-Check (-not (Test-Path -LiteralPath $sentinel)) 'no entry was written outside the extraction folder'
    Assert-Check ((Get-ScratchCount) -eq $before) 'refused ZIPs leave no extraction folder behind'

    $savedEntries = $script:ReleaseMaxZipEntries
    $script:ReleaseMaxZipEntries = 3
    Assert-Throws { Get-ReleaseZipProblems $zipWithFolder $name } 'more than 3 entries' 'too many entries are refused'
    $script:ReleaseMaxZipEntries = $savedEntries
    $savedBytes = $script:ReleaseMaxZipBytes
    $script:ReleaseMaxZipBytes = 10
    Assert-Throws { Get-ReleaseZipProblems $zipWithFolder $name } 'size limit' 'an oversized expansion is refused'
    $script:ReleaseMaxZipBytes = $savedBytes
    Assert-Check ((Get-ScratchCount) -eq $before) 'size and count refusals leave no extraction folder behind'

    $notZip = Join-Path $scratch 'broken.zip'
    Write-TestFile $notZip 'this is not a zip'
    Assert-Throws { Get-ReleaseZipProblems $notZip $name } '.' 'a file that is not a ZIP is refused'
    Assert-Check ((Get-ScratchCount) -eq $before) 'an unreadable ZIP leaves no extraction folder behind'

    # ---- SHA-256 sidecars
    $sidecar = "$zip.sha256"
    $hash = Write-Sha256Sidecar $zip $sidecar
    $independent = ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([IO.File]::ReadAllBytes($zip))) -replace '-', '').ToLowerInvariant()
    Assert-Check ($hash -ceq $independent) 'the sidecar hash equals an independent SHA-256'
    Assert-Check (([IO.File]::ReadAllText($sidecar)) -ceq "$hash  $($win.Asset)`n") 'the sidecar is "<sha256>  <asset name>" with one line feed'
    Assert-Check (@(Get-Sha256SidecarProblems $zip $sidecar).Count -eq 0) 'a matching sidecar has no problems'
    $variants = [ordered]@{
        'a changed ZIP' = $null
        'another file name' = "$hash  other.zip`n"
        'an upper-case hash' = "$($hash.ToUpperInvariant())  $($win.Asset)`n"
        'a short hash' = "$($hash.Substring(1))  $($win.Asset)`n"
        'two lines' = "$hash  $($win.Asset)`n$hash  $($win.Asset)`n"
        'an empty file' = ''
        'a path in the name' = "$hash  ..\$($win.Asset)`n"
        'one space' = "$hash $($win.Asset)`n"
    }
    foreach ($variant in $variants.Keys) {
        if ($null -eq $variants[$variant]) {
            $changed = Join-Path $scratch 'changed.zip'
            Copy-Item -LiteralPath $zip -Destination $changed
            [IO.File]::AppendAllText($changed, 'x')
            $count = @(Get-Sha256SidecarProblems $changed $sidecar).Count
        } else {
            $other = Join-Path $scratch 'other.sha256'
            [IO.File]::WriteAllText($other, $variants[$variant])
            $count = @(Get-Sha256SidecarProblems $zip $other).Count
        }
        Assert-Check ($count -ge 1) "a sidecar with $variant is refused"
    }
    Assert-Check (@(Get-Sha256SidecarProblems $zip (Join-Path $scratch 'absent.sha256')).Count -eq 1) 'a missing sidecar is reported'

    # ---- transactional publish
    $dist = Join-Path $scratch 'dist'
    [IO.Directory]::CreateDirectory($dist) | Out-Null
    $finalZip = Join-Path $dist $win.Asset
    $finalSha = Join-Path $dist $win.Sidecar
    function New-Pair([string]$ZipText, [string]$ShaText) {
        $tz = Join-Path $dist 'new.zip.tmp'; $ts = Join-Path $dist 'new.sha.tmp'
        Write-TestFile $tz $ZipText; Write-TestFile $ts $ShaText
        return @(@{ Temp = $tz; Final = $finalZip }, @{ Temp = $ts; Final = $finalSha })
    }
    function Get-DistNames { return (@(Get-ChildItem -LiteralPath $dist -Force | ForEach-Object Name | Sort-Object) -join ',') }

    Publish-ReleaseFiles (New-Pair 'zip 1' 'sha 1')
    Assert-Check ([IO.File]::ReadAllText($finalZip) -eq 'zip 1' -and [IO.File]::ReadAllText($finalSha) -eq 'sha 1') 'a first publish creates the pair'
    Assert-Check ((Get-DistNames) -eq "$($win.Asset),$($win.Sidecar)") 'a publish leaves no temporary or backup file'
    Publish-ReleaseFiles (New-Pair 'zip 2' 'sha 2')
    Assert-Check ([IO.File]::ReadAllText($finalZip) -eq 'zip 2' -and [IO.File]::ReadAllText($finalSha) -eq 'sha 2') 'a second publish replaces both files'
    Assert-Check ((Get-DistNames) -eq "$($win.Asset),$($win.Sidecar)") 'a replacing publish leaves no backup file'

    Assert-Throws { Publish-ReleaseFiles (New-Pair 'zip 3' 'sha 3') { param($final) if ($final -eq $finalSha) { throw 'injected failure after the hash file' } } } 'injected failure' 'a failure after the last step is reported'
    Assert-Check ([IO.File]::ReadAllText($finalZip) -eq 'zip 2' -and [IO.File]::ReadAllText($finalSha) -eq 'sha 2') 'a failure after both files rolls both back to the previous pair'
    Assert-Check ((Get-DistNames) -eq "$($win.Asset),$($win.Sidecar)") 'a rolled-back publish leaves no temporary or backup file'

    Assert-Throws { Publish-ReleaseFiles (New-Pair 'zip 4' 'sha 4') { param($final) if ($final -eq $finalZip) { throw 'injected failure after the ZIP' } } } 'injected failure' 'a failure after the ZIP is reported'
    Assert-Check ([IO.File]::ReadAllText($finalZip) -eq 'zip 2' -and [IO.File]::ReadAllText($finalSha) -eq 'sha 2') 'a failure after the ZIP restores the ZIP and keeps the old hash file'
    Assert-Check ((Get-DistNames) -eq "$($win.Asset),$($win.Sidecar)") 'that rollback also leaves nothing behind'

    $pair = New-Pair 'zip 5' 'sha 5'
    Remove-Item -LiteralPath $pair[1].Temp
    Assert-Throws { Publish-ReleaseFiles $pair } '.' 'a missing hash file stops the publish'
    Assert-Check ([IO.File]::ReadAllText($finalZip) -eq 'zip 2' -and [IO.File]::ReadAllText($finalSha) -eq 'sha 2') 'a missing second file restores the first'
    Assert-Check ((Get-DistNames) -eq "$($win.Asset),$($win.Sidecar)") 'a stopped publish removes its temporary file'

    Remove-Item -LiteralPath $finalZip, $finalSha
    Assert-Throws { Publish-ReleaseFiles (New-Pair 'zip 6' 'sha 6') { param($final) if ($final -eq $finalSha) { throw 'injected failure on a first publish' } } } 'injected failure' 'a failed first publish is reported'
    Assert-Check ((Get-DistNames) -eq '') 'a failed first publish leaves neither a ZIP nor a hash file'

    $stray = @{ Temp = (Join-Path $dist 'a.tmp'); Final = (Join-Path $scratch $win.Asset) }
    Write-TestFile $stray.Temp 'x'
    Assert-Throws { Publish-ReleaseFiles @($stray) } 'different folders' 'files from different folders are refused'
    $foreign = @{ Temp = (Join-Path $dist 'b.tmp'); Final = (Join-Path $dist 'notes.txt') }
    Write-TestFile $foreign.Temp 'x'
    Assert-Throws { Publish-ReleaseFiles @($foreign) } 'Not a release asset name' 'only release asset names are replaced'
    Assert-Check (-not (Test-Path -LiteralPath (Join-Path $dist 'notes.txt'))) 'a refused name is never created'
    Assert-Check (-not (Test-Path -LiteralPath $stray.Temp) -and -not (Test-Path -LiteralPath $foreign.Temp)) 'a refused publish removes its temporary files'

    # ---- deletion safety
    $staging = Join-Path $dist $win.Folder
    [IO.Directory]::CreateDirectory($staging) | Out-Null
    Assert-Check ((Assert-RemovableReleaseFolder $staging $dist) -eq (Get-NormalizedPath $staging)) 'a release staging folder under dist may be removed'
    foreach ($unsafe in @($null, '', $dist, $scratch, (Split-Path -Parent $scratch), $script:Root, (Split-Path -Parent $script:Root), (Join-Path $script:Root '.git'),
            (Join-Path $dist '..'), (Join-Path $dist 'other'), (Join-Path $script:Root "dist\$($win.Folder)"), "$([IO.Path]::GetPathRoot($scratch))")) {
        $shown = if ($unsafe) { $unsafe } else { '(empty)' }
        Assert-Throws { Assert-RemovableReleaseFolder $unsafe $dist } '.' "deleting is refused for $shown"
    }
    Assert-Throws { Assert-RemovableReleaseFolder $staging '' } 'empty path' 'an empty allowed parent refuses deletion'
}

# ---- the scripts as a user runs them
Use-Scratch {
    param($scratch)
    $good = Join-Path $scratch 'pkg'
    New-GoodFolder $good
    $zip = Join-Path $scratch $win.Asset
    New-ReleaseZip $good $zip $win.Folder
    $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File')
    $check = Invoke-Streamed $shell ($arguments + @((Join-Path $script:Tools 'release-check.ps1'), '-ReleasePath', $good)) $script:Root 120
    Assert-Check ($check.ExitCode -eq 0 -and $check.Output -match 'Release content is clean') "release-check.ps1 accepts a clean folder: $($check.Output)"
    Write-TestFile (Join-Path $good 'settings.toml') 'x'
    $check = Invoke-Streamed $shell ($arguments + @((Join-Path $script:Tools 'release-check.ps1'), '-ReleasePath', $good)) $script:Root 120
    Assert-Check ($check.ExitCode -eq 1 -and $check.Output -match 'RELEASE CHECK FAILED' -and $check.Output -match 'settings.toml') 'release-check.ps1 exits 1 and names the file'
    Remove-Item -LiteralPath (Join-Path $good 'settings.toml')

    $package = Invoke-Streamed $shell ($arguments + @((Join-Path $script:Tools 'package-release.ps1'), '-VerifyOnly', $zip)) $script:Root 120
    Assert-Check ($package.ExitCode -eq 0 -and $package.Output -match 'Release content is clean') "package-release.ps1 -VerifyOnly accepts a clean ZIP: $($package.Output)"
    $outDir = Join-Path $scratch 'out'
    $emptySdk = Join-Path $scratch 'sdk'
    [IO.Directory]::CreateDirectory($emptySdk) | Out-Null
    $refused = Invoke-Streamed $shell ($arguments + @((Join-Path $script:Tools 'package-release.ps1'), '-BuildDir', $good, '-SdkDir', $emptySdk, '-OutDir', $outDir)) $script:Root 120
    Assert-Check ($refused.ExitCode -ne 0 -and $refused.Output -match 'rexruntime-patch.txt is missing') 'packaging refuses a build without the current patched runtime'
    Assert-Check (-not (Test-Path -LiteralPath $outDir) -or @(Get-ChildItem -LiteralPath $outDir -Force).Count -eq 0) 'a refused packaging run writes no release file'
}

Complete-Tests 'release_hardening_tests'
