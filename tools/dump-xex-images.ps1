[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$BuildDir,
    [Parameter(Mandatory = $true)][string]$Xex
)

$ErrorActionPreference = 'Stop'
$build = (Resolve-Path -LiteralPath $BuildDir).Path
$inputXex = (Resolve-Path -LiteralPath $Xex).Path
$toolName = if ($env:OS -eq 'Windows_NT') { 'dump_xex_image.exe' } else { 'dump_xex_image' }
$tool = Join-Path $build $toolName
if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) {
    throw "Build dump_xex_image in the selected CMake directory first."
}
$temp = (Resolve-Path -LiteralPath ([IO.Path]::GetTempPath())).Path
$work = Join-Path $temp ('iron-man-2-xex-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
$image = Join-Path $work 'default.image.bin'
& $tool $inputXex $image
if ($LASTEXITCODE) { throw "XEX metadata-image tool exited with $LASTEXITCODE in $work" }
Write-Output $image
