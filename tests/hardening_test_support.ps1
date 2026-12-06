# Shared by the build, test and release hardening scripts under tests\. Not a test by itself.
$ErrorActionPreference = 'Stop'
$script:Root = Split-Path -Parent $PSScriptRoot
$script:Tools = Join-Path $script:Root 'tools'
$script:CheckCount = 0
$script:Failed = New-Object System.Collections.Generic.List[string]

. (Join-Path $script:Tools 'build-common.ps1')

function Assert-Check([bool]$Condition, [string]$What) {
    $script:CheckCount++
    if (-not $Condition) { $script:Failed.Add($What); Write-Host "FAIL $What" }
}

function Assert-Throws([scriptblock]$Block, [string]$Pattern, [string]$What) {
    $message = $null
    try { & $Block | Out-Null } catch { $message = $_.Exception.Message }
    Assert-Check ($null -ne $message -and $message -match $Pattern) "$What (message: $message)"
}

function Write-TestFile([string]$Path, [string]$Text = 'x') {
    [IO.Directory]::CreateDirectory((Split-Path -Parent $Path)) | Out-Null
    [IO.File]::WriteAllText($Path, $Text)
}

function Write-TestBytes([string]$Path, [byte[]]$Bytes) {
    [IO.Directory]::CreateDirectory((Split-Path -Parent $Path)) | Out-Null
    [IO.File]::WriteAllBytes($Path, $Bytes)
}

# Runs $Body with a scratch folder that is removed afterwards, even when $Body fails.
function Use-Scratch([scriptblock]$Body) {
    $scratch = New-BuildScratch
    try { & $Body $scratch } finally { Remove-BuildScratch $scratch }
}

function Complete-Tests([string]$Name) {
    if ($script:Failed.Count) {
        Write-Host "${Name}: FAILED ($($script:CheckCount) checks, $($script:Failed.Count) failed)"
        exit 1
    }
    Write-Host "${Name}: passed ($($script:CheckCount) checks)"
    exit 0
}
