<#
.SYNOPSIS
  Installs the pinned ReXGlue SDK into tools\rexglue.

.DESCRIPTION
  In order: the SDK already installed, -SdkZip, a zip already in tools\rexglue, a verified SDK tree of another project
  next to this one, and as the last resort the official release download. Every zip must match the pinned SHA-256
  before anything is extracted. The download runs only with -AllowDownload or IM2_ALLOW_SDK_DOWNLOAD=1, because Defender
  has flagged that archive (rexglue-sdk issue 561). A download that security software blocks or quarantines is never retried: the failure
  is recorded in tools\rexglue\download-blocked.txt and the next run stops until that is resolved.
#>
param([string]$SdkZip, [switch]$AllowDownload)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent

. (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
. (Join-Path $PSScriptRoot 'sdk-source.ps1')
$baseline = Read-RuntimeBaseline
$sdkVersion = $baseline.SDK_VERSION
$sdkZipSha256 = $baseline.SDK_ZIP_SHA256

$sdkDir = Join-Path $root 'tools\rexglue'
$sdkTree = Join-Path $sdkDir 'win-amd64'
$rexglue = Join-Path $sdkTree 'bin\rexglue.exe'
$zip = Join-Path $sdkDir "rexglue-sdk-$sdkVersion-win-amd64.zip"
$marker = Join-Path $sdkDir $SdkBlockMarkerName

if (Test-Path -LiteralPath $rexglue) {
    $installed = "$(& $rexglue --version)".Trim()
    if ($installed -eq $sdkVersion) { Write-Host "ReXGlue SDK $sdkVersion is ready."; return }
    throw "tools\rexglue has ReXGlue $installed; expected $sdkVersion"
}

New-Item -ItemType Directory -Force $sdkDir | Out-Null
if ($SdkZip) {
    if ((Get-FileSha256 $SdkZip) -ne $sdkZipSha256) { throw "The supplied archive is not ReXGlue SDK $sdkVersion" }
    if ((Resolve-Path -LiteralPath $SdkZip).ProviderPath -ne [IO.Path]::GetFullPath($zip)) {
        Copy-Item -LiteralPath $SdkZip -Destination $zip -Force
    }
}

if (-not (Test-Path -LiteralPath $zip)) {
    $local = Find-SdkTree $root $baseline.SDK_TREE_SHA256 $baseline.OFFICIAL_WIN_REXGLUE_SHA256
    if ($local) {
        Write-Host "Reusing the verified SDK files of $local (the patched runtime is built here)."
        Copy-SdkTree $local $sdkTree $baseline.SDK_TREE_SHA256 $baseline.OFFICIAL_WIN_REXGLUE_SHA256
        Write-Host "ReXGlue SDK $("$(& $rexglue --version)".Trim()) installed in $sdkDir"
        return
    }
    Assert-SdkDownloadAllowed $AllowDownload.IsPresent
    $url = "https://github.com/rexglue/rexglue-sdk/releases/download/v$sdkVersion/rexglue-sdk-$sdkVersion-win-amd64.zip"
    Write-Host "Downloading ReXGlue SDK $sdkVersion from the official release..."
    Save-SdkDownload $url $zip $sdkZipSha256 $marker
}
if ((Get-FileSha256 $zip) -ne $sdkZipSha256) { throw "$zip is not the official ReXGlue $sdkVersion release" }
Expand-Archive -LiteralPath $zip -DestinationPath $sdkDir -Force
Write-Host "ReXGlue SDK $("$(& $rexglue --version)".Trim()) installed in $sdkDir"
