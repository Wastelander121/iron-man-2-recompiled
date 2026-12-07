<#
.SYNOPSIS
  Cross-checks the generated guest sources: every declared function is defined once, every registration names a defined
  function at a matching address, and nothing is registered twice. Reads files only; nothing is compiled or run.
.EXAMPLE
  .\tools\check-guest-symbols.ps1                        # generated\default
  .\tools\check-guest-symbols.ps1 -Dir some\generated    # another folder
#>
param([string]$Dir)
$ErrorActionPreference = 'Stop'

function Get-GuestSymbolInventory([string]$Dir) {
    if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { throw "Not a folder: $Dir" }
    $declare = [regex]'(?m)^DECLARE_REX_FUNC\((\w+)\);'
    $define = [regex]'(?m)^DEFINE_REX_FUNC\((\w+)\)'
    $register = [regex]'registrar->SetFunction\(0x([0-9A-Fa-f]{1,8}),\s*(\w+)\)'
    $declared = @{}
    $defined = @{}
    $registered = New-Object System.Collections.Generic.List[object]
    $files = @{ Headers = 0; Sources = 0; Registers = 0; Aggregate = $false }
    foreach ($file in Get-ChildItem -LiteralPath $Dir -File) {
        if ($file.Name -like '*_funcs*.h') {
            $files.Headers++
            if ($file.Name -like '*_funcs.h') { $files.Aggregate = $true }
            foreach ($m in $declare.Matches([IO.File]::ReadAllText($file.FullName))) { $declared[$m.Groups[1].Value] = $true }
        } elseif ($file.Name -like '*_recomp.*.cpp') {
            $files.Sources++
            foreach ($m in $define.Matches([IO.File]::ReadAllText($file.FullName))) {
                $name = $m.Groups[1].Value
                if (-not $defined.ContainsKey($name)) { $defined[$name] = New-Object System.Collections.Generic.List[string] }
                $defined[$name].Add($file.Name)
            }
        } elseif ($file.Name -like '*_register.cpp') {
            $files.Registers++
            foreach ($m in $register.Matches([IO.File]::ReadAllText($file.FullName))) {
                $registered.Add([pscustomobject]@{ Address = $m.Groups[1].Value.ToUpperInvariant().PadLeft(8, '0'); Name = $m.Groups[2].Value })
            }
        }
    }
    return [pscustomobject]@{ Declared = $declared; Defined = $defined; Registered = $registered; Files = $files }
}

# Kernel import thunks are declared and registered here but implemented by the runtime.
function Test-RuntimeImport([string]$Name) { return $Name.StartsWith('__imp__', [StringComparison]::Ordinal) }

# Each problem is one line; $Limit caps how many of one kind are listed (the count is always exact).
function Get-GuestSymbolProblems($Inventory, [int]$Limit = 10) {
    $problems = New-Object System.Collections.Generic.List[string]
    $add = {
        param([string]$Kind, $Items)
        $items = @($Items)
        if (-not $items.Count) { return }
        $shown = @($items | Select-Object -First $Limit) -join ', '
        $problems.Add("$Kind ($($items.Count)): $shown$(if ($items.Count -gt $Limit) { ', ...' })")
    }
    if ($Inventory.Files.Headers -eq 0 -or $Inventory.Files.Sources -eq 0 -or $Inventory.Files.Registers -eq 0) {
        $problems.Add("incomplete output: $($Inventory.Files.Headers) declaration files, $($Inventory.Files.Sources) source files, $($Inventory.Files.Registers) registration files")
        return $problems
    }
    $byName = @{}
    $byAddress = @{}
    $duplicateNames = New-Object System.Collections.Generic.List[string]
    $duplicateAddresses = New-Object System.Collections.Generic.List[string]
    $mismatch = New-Object System.Collections.Generic.List[string]
    foreach ($entry in $Inventory.Registered) {
        if ($byName.ContainsKey($entry.Name)) { $duplicateNames.Add($entry.Name) } else { $byName[$entry.Name] = $entry.Address }
        if ($byAddress.ContainsKey($entry.Address)) { $duplicateAddresses.Add("0x$($entry.Address)") } else { $byAddress[$entry.Address] = $entry.Name }
        if ($entry.Name -match '^sub_([0-9A-Fa-f]{8})$' -and $Matches[1].ToUpperInvariant() -ne $entry.Address) { $mismatch.Add("$($entry.Name) at 0x$($entry.Address)") }
    }
    & $add 'defined more than once' @($Inventory.Defined.Keys | Where-Object { $Inventory.Defined[$_].Count -gt 1 } | Sort-Object)
    & $add 'declared but never defined' @($Inventory.Declared.Keys | Where-Object { -not $Inventory.Defined.ContainsKey($_) -and -not (Test-RuntimeImport $_) } | Sort-Object)
    # *_init.h includes the aggregate header, beside the per-partition ones.
    if (-not $Inventory.Files.Aggregate) { $problems.Add('missing the aggregate declaration header *_funcs.h') }
    else { & $add 'defined but never declared' @($Inventory.Defined.Keys | Where-Object { -not $Inventory.Declared.ContainsKey($_) } | Sort-Object) }
    & $add 'registered but never defined' @($byName.Keys | Where-Object { -not $Inventory.Defined.ContainsKey($_) -and -not (Test-RuntimeImport $_) } | Sort-Object)
    & $add 'defined but never registered' @($Inventory.Defined.Keys | Where-Object { -not $byName.ContainsKey($_) } | Sort-Object)
    & $add 'registered more than once' $duplicateNames
    & $add 'address registered more than once' $duplicateAddresses
    & $add 'registered at an address that does not match its name' $mismatch
    return $problems
}

if ($MyInvocation.InvocationName -ne '.') {
    if (-not $Dir) { $Dir = Join-Path (Split-Path -Parent $PSScriptRoot) 'generated\default' }
    $inventory = Get-GuestSymbolInventory $Dir
    $problems = @(Get-GuestSymbolProblems $inventory)
    Write-Host ("Guest symbols: {0} declared, {1} defined, {2} registered in {3} sources" -f $inventory.Declared.Count, $inventory.Defined.Count, $inventory.Registered.Count, $inventory.Files.Sources)
    if ($problems.Count) {
        Write-Host 'GUEST SYMBOL CHECK FAILED' -ForegroundColor Red
        foreach ($problem in $problems) { Write-Host "  $problem" -ForegroundColor Red }
        exit 1
    }
    Write-Host 'Guest symbol check passed.'
}
