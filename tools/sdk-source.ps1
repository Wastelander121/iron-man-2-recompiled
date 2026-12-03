$SdkBlockMarkerName = 'download-blocked.txt'
$SdkThreatPattern = 'virus|malware|potentially unwanted|0x800700E1'

function Get-SdkTreeDigest([string]$Tree) {
    $root = [IO.Path]::GetFullPath($Tree).TrimEnd('\')
    $skip = @($RuntimeFiles) + $RuntimeStampName
    $lines = foreach ($file in Get-ChildItem -LiteralPath $root -Recurse -File -Force) {
        if ($file.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Linked file in SDK tree: $($file.FullName)" }
        $relative = $file.FullName.Substring($root.Length + 1).Replace('\', '/')
        if ($skip -notcontains $relative) { [pscustomobject]@{ Path = $relative; Hash = (Get-FileSha256 $file.FullName) } }
    }
    $sorted = @($lines | Sort-Object -Property Path -CaseSensitive | ForEach-Object { "$($_.Hash)  $($_.Path)" })
    return Get-TextSha256 ($sorted -join "`n")
}

function Test-SdkTree([string]$Tree, [string]$TreeSha256, [string]$RexglueSha256) {
    $generator = Join-Path $Tree 'bin/rexglue.exe'
    if (-not (Test-Path -LiteralPath $generator -PathType Leaf)) { return 'bin/rexglue.exe is missing' }
    if ((Get-FileSha256 $generator) -ne $RexglueSha256) { return 'bin/rexglue.exe is not the official 0.10.0 generator' }
    if ((Get-SdkTreeDigest $Tree) -ne $TreeSha256) { return 'the files differ from the pinned SDK tree' }
    return $null
}

# Copies a validated tree without its runtime files; the patched runtime is built from the pinned source.
function Copy-SdkTree([string]$Tree, [string]$Destination, [string]$TreeSha256, [string]$RexglueSha256) {
    $problem = Test-SdkTree $Tree $TreeSha256 $RexglueSha256
    if ($problem) { throw "Rejected SDK tree $Tree`: $problem" }
    $staging = "$Destination.partial"
    if (Test-Path -LiteralPath $staging) { throw "Remove the unfinished copy first: $staging" }
    $source = [IO.Path]::GetFullPath($Tree).TrimEnd('\')
    try {
        foreach ($file in Get-ChildItem -LiteralPath $source -Recurse -File -Force) {
            $relative = $file.FullName.Substring($source.Length + 1)
            $leaf = $relative.Replace('\', '/')
            if ($leaf -eq $RuntimeStampName -or ($RuntimeFiles -contains $leaf -and $leaf -ne 'bin/rexglue.exe')) { continue }
            $target = Join-Path $staging $relative
            [IO.Directory]::CreateDirectory((Split-Path -Parent $target)) | Out-Null
            [IO.File]::Copy($file.FullName, $target)
        }
        $problem = Test-SdkTree $staging $TreeSha256 $RexglueSha256
        if ($problem) { throw "The copied SDK failed verification: $problem" }
        Move-Item -LiteralPath $staging -Destination $Destination
    } catch {
        if (Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Recurse -Force }
        throw
    }
}

function Find-SdkTree([string]$Root, [string]$TreeSha256, [string]$RexglueSha256) {
    $self = [IO.Path]::GetFullPath($Root).TrimEnd('\')
    foreach ($project in Get-ChildItem -LiteralPath (Split-Path -Parent $self) -Directory -ErrorAction SilentlyContinue) {
        if ($project.FullName -eq $self) { continue }
        $tree = Join-Path $project.FullName 'tools/rexglue/win-amd64'
        if (-not (Test-Path -LiteralPath (Join-Path $tree 'bin/rexglue.exe') -PathType Leaf)) { continue }
        if (-not (Test-SdkTree $tree $TreeSha256 $RexglueSha256)) { return $tree }
    }
    return $null
}

function Assert-SdkDownloadAllowed([bool]$Allowed, [string]$EnvValue = $env:IM2_ALLOW_SDK_DOWNLOAD) {
    if ($Allowed -or $EnvValue -eq '1') { return }
    throw 'No verified local ReXGlue SDK was found and the official archive is not downloaded automatically: Windows Defender flags it as Trojan:Win32/Suschil!rfn (rexglue-sdk issue 561). Supply the official zip with -SdkZip, or run tools\setup-sdk.ps1 -AllowDownload yourself after reviewing that.'
}

function Save-SdkDownload([string]$Url, [string]$Zip, [string]$ZipSha256, [string]$BlockMarker) {
    if (Test-Path -LiteralPath $BlockMarker -PathType Leaf) {
        throw "A previous SDK download was blocked (see $BlockMarker). It will not be retried. Check Windows Security protection history without restoring the file, supply the official zip with -SdkZip, or delete the marker once the cause is resolved."
    }
    $partial = "$Zip.partial"
    if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial -Force }
    try {
        Invoke-WebRequest -UseBasicParsing -Uri $Url -OutFile $partial
    } catch {
        $message = $_.Exception.Message
        if ($message -match $SdkThreatPattern) {
            [IO.File]::WriteAllText($BlockMarker, "Blocked by security software: $message`n")
            throw "The SDK download was blocked by security software: $message. Not retrying."
        }
        if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial -Force }
        throw "The SDK download was interrupted and the partial file was removed: $message"
    }
    if (-not (Test-Path -LiteralPath $partial -PathType Leaf)) {
        [IO.File]::WriteAllText($BlockMarker, "The partial download disappeared; security software likely quarantined it.`n")
        throw 'The downloaded SDK file disappeared, most likely quarantined by security software. Not retrying. Do not restore it; supply the official zip with -SdkZip instead.'
    }
    if ((Get-Item -LiteralPath $partial).Length -eq 0 -or (Get-FileSha256 $partial) -ne $ZipSha256.ToLowerInvariant()) {
        Remove-Item -LiteralPath $partial -Force
        throw "The downloaded file is incomplete or is not the official ReXGlue release (SHA-256 mismatch). It was removed and nothing was extracted."
    }
    Move-Item -LiteralPath $partial -Destination $Zip
}
