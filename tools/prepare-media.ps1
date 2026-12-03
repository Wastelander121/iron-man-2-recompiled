param(
    [string]$Iso,
    [ValidateRange(0, 128)][int]$Jobs = 0
)
$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path -LiteralPath (Split-Path $PSScriptRoot -Parent)).ProviderPath
. (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
. (Join-Path $PSScriptRoot 'build-common.ps1')
. (Join-Path $PSScriptRoot 'codegen-inputs.ps1')
. (Join-Path $PSScriptRoot 'dev-media.ps1')

$source = if ($Iso) { (Get-Item -LiteralPath $Iso -ErrorAction Stop).FullName } else { Resolve-DevMedia $Root }
$destination = Confirm-LocalPath $Root (Join-Path $Root $CodegenXex)
$expected = (Get-GameIdentity $Root).XexSha256
if (Test-Path -LiteralPath $destination) {
    if ((Get-FileSha256 $destination) -eq $expected) {
        Write-Host "$CodegenXex is already verified."
        return
    }
    throw "$destination already exists and its SHA-256 differs. Choose a clean local destination."
}

$toolchain = Get-BuildToolchain
$savedEnv = Save-BuildEnvironment
$scratch = New-BuildScratch
try {
    Import-BuildEnvironment $toolchain
    $build = Join-Path $scratch 'build'
    $media = Join-Path $scratch 'xex'
    $toolJobs = (Get-BuildJobLimit -RequestedJobs $Jobs -AvailableMemoryMB (Get-AvailableMemoryMB) -EnvOverride "$($env:IM2_BUILD_JOBS)").Jobs
    Invoke-Native 'Media tool configure' {
        & $toolchain.CMake -S $Root -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_C_COMPILER=$($toolchain.Clang)" `
            "-DCMAKE_CXX_COMPILER=$($toolchain.ClangXX)" -DBUILD_TESTING=OFF
    }
    Invoke-Native 'Media tool build' { & $toolchain.CMake --build $build --target iron_man_2_prepare_xex --parallel $toolJobs }
    Invoke-Native 'Game media read' { & (Join-Path $build 'iron_man_2_prepare_xex.exe') $source $media }
    $xex = Join-Path $media 'default.xex'
    if ((Get-FileSha256 $xex) -ne $expected) { throw 'The XEX read from the media differs from the supported SHA-256.' }
    [IO.Directory]::CreateDirectory((Split-Path -Parent $destination)) | Out-Null
    [IO.File]::Copy($xex, $destination, $false)
    Write-Host "Prepared $CodegenXex from the local game media."
} finally {
    Restore-BuildEnvironment $savedEnv
    Remove-BuildScratch $scratch
}
