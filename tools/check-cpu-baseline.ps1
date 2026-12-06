<#
.SYNOPSIS
  Finds instructions above the x86-64-v2 baseline (AVX, AVX2, FMA, BMI, LZCNT, MOVBE) in a Windows binary and says
  which of them sit in code that chooses its path from CPUID at run time. Read-only; runs llvm-objdump with a time limit.
.DESCRIPTION
  Code that is guarded by the C++ standard library's own CPU dispatch is expected in the runtime. Any other hit is
  reported as unexplained, and -Strict makes it fail. Symbols come from the PDB the binary points to, when llvm-symbolizer can read it;
  without symbols every hit is unexplained.
.EXAMPLE
  .\tools\check-cpu-baseline.ps1 -Binary tools\rexglue\win-amd64\bin\rexruntimerd.dll -Strict
#>
param([string]$Binary, [switch]$Strict, [int]$TimeoutSeconds = 240)
$ErrorActionPreference = 'Stop'

$script:BaselineBmi = @('andn', 'bextr', 'blsi', 'blsmsk', 'blsr', 'bzhi', 'mulx', 'pdep', 'pext', 'rorx', 'sarx', 'shlx', 'shrx', 'lzcnt', 'tzcnt', 'movbe')
$script:DispatchedSource = '[\\/]stl[\\/]src[\\/]vector_algorithms\.cpp:'

# The mnemonic of an AVX-class instruction in one line of "llvm-objdump -d --no-show-raw-insn", else $null.
function Get-AboveBaselineInstruction([string]$Line) {
    if ($Line -notmatch '^\s*([0-9a-f]+):\s+([a-z][a-z0-9]*)(?:\s+(.*))?$') { return $null }
    $address = $Matches[1]
    $mnemonic = $Matches[2]
    $operands = "$($Matches[3])"
    $above = ($mnemonic -match '^v[a-z]' -and $mnemonic -notin 'verr', 'verw') -or ($operands -match '%[yz]mm\d') -or ($script:BaselineBmi -contains $mnemonic)
    if (-not $above) { return $null }
    return [pscustomobject]@{ Address = $address; Mnemonic = $mnemonic }
}

# The standard library's vector algorithms pick their AVX or SSE path from the CPU at run time (__isa_available).
function Test-DispatchedLocation([string]$Location) { return $Location -match $script:DispatchedSource }

function Get-LlvmTool([string]$Name) {
    $found = Get-Command "$Name.exe" -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) { return $found.Source }
    $installer = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $installer) {
        $root = "$(& $installer -latest -products * -property installationPath)".Trim()
        $path = Join-Path $root "VC\Tools\Llvm\x64\bin\$Name.exe"
        if ($root -and (Test-Path -LiteralPath $path -PathType Leaf)) { return $path }
    }
    return $null
}

# Runs the scan in a small batch file so that only the matching lines come back through the pipe.
function Invoke-BaselineScan([string]$Binary, [int]$Seconds) {
    $objdump = Get-LlvmTool 'llvm-objdump'
    if (-not $objdump) { throw 'NOT RUN: llvm-objdump is not installed.' }
    $tab = "`t"
    $bmi = ($script:BaselineBmi | ForEach-Object { "/C:`"$tab$_$tab`"" }) -join ' '
    $scratch = New-BuildScratch
    try {
        $batch = Join-Path $scratch 'scan.cmd'
        $text = "@echo off`r`n`"$objdump`" -d --no-show-raw-insn `"$Binary`" | findstr /R /C:`"ymm`" /C:`"zmm`" /C:`"[$tab ]v[a-z][a-z0-9]*[$tab ]`" $bmi`r`nexit /b 0`r`n"
        [IO.File]::WriteAllText($batch, $text, [Text.Encoding]::ASCII)
        $run = Invoke-Streamed "$env:SystemRoot\System32\cmd.exe" @('/c', $batch) $scratch $Seconds
        if ($run.TimedOut) { throw "The scan of $Binary did not finish within $Seconds s and was stopped." }
        return @($run.Lines | ForEach-Object { Get-AboveBaselineInstruction $_ } | Where-Object { $_ })
    } finally { Remove-BuildScratch $scratch }
}

function Get-HitFunctions($Hits, [string]$Binary, [int]$Seconds) {
    $symbolizer = Get-LlvmTool 'llvm-symbolizer'
    if (-not $symbolizer) { return $null }
    $scratch = New-BuildScratch
    try {
        $addressFile = Join-Path $scratch 'addresses.txt'
        [IO.File]::WriteAllLines($addressFile, [string[]]@($Hits | ForEach-Object { "CODE `"$Binary`" 0x$($_.Address)" }), [Text.Encoding]::ASCII)
        $batch = Join-Path $scratch 'symbolize.cmd'
        [IO.File]::WriteAllText($batch, "@echo off`r`n`"$symbolizer`" --no-inlines --demangle --functions=short < `"$addressFile`"`r`nexit /b 0`r`n", [Text.Encoding]::ASCII)
        $run = Invoke-Streamed "$env:SystemRoot\System32\cmd.exe" @('/c', $batch) $scratch $Seconds
        if ($run.TimedOut) { throw "Symbolizing $Binary did not finish within $Seconds s and was stopped." }
        $found = New-Object System.Collections.Generic.List[object]
        for ($i = 0; $i + 1 -lt $run.Lines.Count; $i += 3) {
            if ($run.Lines[$i] -ne '??') { $found.Add([pscustomobject]@{ Name = $run.Lines[$i]; Location = $run.Lines[$i + 1] }) }
        }
        if (-not $found.Count) { return $null }
        return $found
    } finally { Remove-BuildScratch $scratch }
}

if ($Binary) {
    . (Join-Path $PSScriptRoot 'build-common.ps1')
    . (Join-Path $PSScriptRoot '_test_runner.ps1')
    $path = (Resolve-Path -LiteralPath $Binary).ProviderPath
    $hits = @(Invoke-BaselineScan $path $TimeoutSeconds)
    Write-Host "$(Split-Path -Leaf $path): $($hits.Count) instruction(s) above x86-64-v2"
    $unexplained = $hits.Count
    if ($hits.Count) {
        $found = Get-HitFunctions $hits $path $TimeoutSeconds
        if ($null -eq $found) {
            Write-Host 'No symbols (a PDB that llvm-symbolizer can read): the hits cannot be attributed to functions.' -ForegroundColor Yellow
        } else {
            $dispatched = @($found | Where-Object { Test-DispatchedLocation $_.Location })
            $other = @($found | Where-Object { -not (Test-DispatchedLocation $_.Location) })
            $unexplained = $other.Count + ($hits.Count - $found.Count)
            Write-Host "Functions with such instructions: $(@($found | Select-Object -ExpandProperty Name -Unique).Count); in CPU-dispatched standard library code: $($dispatched.Count) instruction(s)"
            foreach ($group in ($other | Group-Object Name | Sort-Object Count -Descending | Select-Object -First 10)) { Write-Host "  unexplained: $($group.Name) ($($group.Count)) $($group.Group[0].Location)" -ForegroundColor Red }
        }
    }
    if ($Strict -and $unexplained) { Write-Host "CPU BASELINE CHECK FAILED: $unexplained instruction(s) above x86-64-v2 outside CPU-dispatched code" -ForegroundColor Red; exit 1 }
    Write-Host 'CPU baseline check finished.'
}
