$DevMediaPointer = 'tools/local/dev-media.txt'
$DevMediaVariable = 'IM2_DEV_ISO'

function Get-DevMediaCandidate(
    [string]$Root,
    [string]$Pointer = $DevMediaPointer,
    [string]$EnvValue = [Environment]::GetEnvironmentVariable($DevMediaVariable)
) {
    if ($EnvValue) { return $EnvValue.Trim().Trim('"') }
    $file = Confirm-LocalPath $Root (Join-Path $Root $Pointer)
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { return $null }
    foreach ($line in [IO.File]::ReadAllLines($file)) {
        $text = $line.Trim().Trim('"')
        if ($text -and -not $text.StartsWith('#')) { return $text }
    }
    return $null
}

function Resolve-DevMedia(
    [string]$Root,
    [string]$Pointer = $DevMediaPointer,
    [string]$EnvValue = [Environment]::GetEnvironmentVariable($DevMediaVariable)
) {
    $candidate = Get-DevMediaCandidate $Root $Pointer $EnvValue
    if (-not $candidate) {
        throw "No local game media for codegen. Put the path of your original disc image in $Pointer (it is not tracked) or set $DevMediaVariable."
    }
    if (-not [IO.Path]::IsPathRooted($candidate)) { throw "The local game media path must be absolute: $candidate" }
    $item = Get-Item -LiteralPath $candidate -ErrorAction SilentlyContinue
    if (-not $item -or $item.PSIsContainer) { throw "The local game media was not found: $candidate" }
    return $item.FullName
}
