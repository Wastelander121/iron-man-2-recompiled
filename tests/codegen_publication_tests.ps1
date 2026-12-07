# tools\codegen.ps1 end to end on an isolated fixture tree: a stand-in generator writes the ReXGlue 0.13.1 layout, and the
# real publication, stamp and freshness code decide what is current. No SDK, game data or compiler is used.
. (Join-Path $PSScriptRoot 'hardening_test_support.ps1')
. (Join-Path $script:Tools 'rexruntime-patch.ps1')
. (Join-Path $script:Tools 'codegen-inputs.ps1')

$shell = (Get-Process -Id $PID).Path
$windows = $env:OS -eq 'Windows_NT'

function New-GeneratorLayout([string]$Folder) {
    $sources = @('set(GENERATED_SOURCES') +
        @('init.cpp', 'register.cpp', 'recomp.0.cpp', 'recomp.1.cpp' | ForEach-Object { "    `${CMAKE_CURRENT_LIST_DIR}/iron_man_2_$_" }) +
        @(')', 'set(GENERATED_PREFIX "iron_man_2")')
    $files = [ordered]@{
        'sources.cmake'           = $sources -join "`n"
        'iron_man_2_pch.h'        = "#pragma once`n#define REX_IMAGE_BASE 0x82000000ull`n"
        'iron_man_2_funcs.h'      = "#pragma once`n#include `"iron_man_2_pch.h`"`n"
        'iron_man_2_init.h'       = "#pragma once`n#include `"iron_man_2_pch.h`"`n#include `"iron_man_2_funcs.h`"`n"
        'iron_man_2_init.cpp'     = "#include `"iron_man_2_init.h`"`nPPCFuncMapping kPPCFuncMappings[] = {`n    { 0x82000000, sub_82000000 },`n};`n"
        'iron_man_2_register.cpp' = "#include `"iron_man_2_init.h`"`n"
        'codegen.partition.json'  = '{"version":2}'
        'codegen.mmio.json'       = '{}'
        'codegen.stamp'           = 'generator stamp'
        'codegen.build.stamp'     = 'generator build stamp'
    }
    foreach ($i in 0, 1) {
        $files["iron_man_2_funcs.$i.h"] = "#pragma once`n#include `"iron_man_2_pch.h`"`n"
        $files["iron_man_2_recomp.$i.cpp"] = "#include `"iron_man_2_funcs.$i.h`"`nDEFINE_REX_FUNC(sub_820000${i}0) { }`n"
    }
    foreach ($name in $files.Keys) { Write-TestFile (Join-Path $Folder $name) $files[$name] }
}

function New-CodegenTree([string]$Scratch) {
    $fixture = Join-Path $Scratch 'fixture'
    $template = Join-Path $Scratch 'generator-output'
    New-GeneratorLayout $template
    $sdk = Join-Path $fixture 'tools/rexglue/win-amd64'
    foreach ($name in 'codegen.ps1', 'codegen-inputs.ps1', 'build-common.ps1', 'rexruntime-patch.ps1') {
        Write-TestFile (Join-Path $fixture "tools/$name") ([IO.File]::ReadAllText((Join-Path $script:Tools $name)))
    }
    Add-Content -LiteralPath (Join-Path $fixture 'tools/rexruntime-patch.ps1') -Value "`nfunction Test-PatchedRuntime { return @() }`nfunction Get-RuntimeCodegenPatchSha256 { return 'fixture' }"

    $fake = Join-Path $sdk $(if ($windows) { 'bin/rexglue.cmd' } else { 'bin/rexglue.sh' })
    if ($windows) {
        Write-TestFile $fake "@echo off`r`nif not exist generated\default mkdir generated\default`r`ncopy /Y `"$template\*`" generated\default\ >nul`r`n"
    } else {
        Write-TestFile $fake "#!/bin/sh`nmkdir -p generated/default && cp `"$template`"/* generated/default/`n"
        & chmod +x $fake
    }
    $codegen = Join-Path $fixture 'tools/codegen.ps1'
    $original = [IO.File]::ReadAllText($codegen)
    $patched = $original.Replace("Join-Path `$SdkDir 'bin/rexglue.exe'", "Join-Path `$SdkDir 'bin/$([IO.Path]::GetFileName($fake))'")
    if ($patched -ceq $original) { throw 'tools\codegen.ps1 no longer names its generator as this fixture expects.' }
    Write-TestFile $codegen $patched

    Write-TestFile (Join-Path $sdk $RuntimeStampName) "$('a' * 64)  bin/rexglue.exe`n"
    $xex = Join-Path $fixture $CodegenXex
    Write-TestFile $xex 'synthetic executable input'
    $digest = (Get-FileSha256 $xex) -replace '([a-f0-9]{2})', '0x$1, '
    Write-TestFile (Join-Path $fixture 'src/game_manifest.h') "kXexSha256 = { $digest }; kImageBase = 0x82000000; kEntryPoint = 0x82000000;"
    Write-TestFile (Join-Path $fixture $CodegenManifest) '# synthetic manifest'
    return @{ Codegen = $codegen; Template = $template; Output = (Join-Path $fixture $CodegenOutput); Stamp = (Join-Path $fixture $CodegenStamp) }
}

function Invoke-FixtureCodegen($Tree, [string[]]$Switches = @()) {
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $lines = & $shell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $Tree.Codegen @Switches 2>&1 | ForEach-Object { "$_" } }
    finally { $ErrorActionPreference = $previous }
    # The error view wraps long messages, so compare without line breaks.
    return @{ Code = $LASTEXITCODE; Text = (($lines -join '') -replace '\x1b\[[0-9;]*m', '' -replace '\s*\|\s*', ' ' -replace '\s+', ' ') }
}

function Get-OutputTimes($Tree) {
    $times = @{}
    foreach ($file in Get-ChildItem -LiteralPath $Tree.Output -File) { $times[$file.Name] = $file.LastWriteTimeUtc.Ticks }
    return $times
}

function Get-RewrittenNames($Tree, $Before) {
    $after = Get-OutputTimes $Tree
    return @($after.Keys | Where-Object { $Before[$_] -ne $after[$_] } | Sort-Object)
}

Use-Scratch {
    param($scratch)
    $tree = New-CodegenTree $scratch
    $count = @(Get-ChildItem -LiteralPath $tree.Template -File).Count

    $run = Invoke-FixtureCodegen $tree @('-IfNeeded')
    Assert-Check ($run.Code -eq 0 -and $run.Text.Contains("$count written, 0 unchanged")) "a first run publishes every generated file: $($run.Text)"
    Assert-Check (@(Get-ChildItem -LiteralPath $tree.Output -File).Count -eq $count) 'the output holds exactly what the generator wrote'
    Assert-Check (Test-Path -LiteralPath (Join-Path $tree.Output 'iron_man_2_funcs.h') -PathType Leaf) 'the aggregate declaration header is published'
    Assert-Check ([IO.File]::ReadAllText($tree.Stamp) -cmatch '(?m)^[0-9a-f]{64}  iron_man_2_funcs\.h$') 'the stamp records the aggregate header'

    $times = Get-OutputTimes $tree
    $stampTime = (Get-Item -LiteralPath $tree.Stamp).LastWriteTimeUtc.Ticks
    Start-Sleep -Milliseconds 30
    $run = Invoke-FixtureCodegen $tree @('-IfNeeded')
    Assert-Check ($run.Code -eq 0 -and $run.Text.Contains('Codegen current')) "a second run is current: $($run.Text)"
    $run = Invoke-FixtureCodegen $tree
    Assert-Check ($run.Code -eq 0 -and $run.Text.Contains("0 written, $count unchanged, 0 deleted")) "a forced regeneration writes nothing: $($run.Text)"
    Assert-Check (@(Get-RewrittenNames $tree $times).Count -eq 0 -and (Get-Item -LiteralPath $tree.Stamp).LastWriteTimeUtc.Ticks -eq $stampTime) 'neither run touches a file, so nothing recompiles'

    foreach ($name in 'iron_man_2_funcs.h', 'iron_man_2_init.h', 'iron_man_2_funcs.1.h', 'iron_man_2_recomp.0.cpp') {
        $times = Get-OutputTimes $tree
        Remove-Item -LiteralPath (Join-Path $tree.Output $name)
        $run = Invoke-FixtureCodegen $tree @('-Check')
        Assert-Check ($run.Code -ne 0 -and -not $run.Text.Contains('Codegen current') -and $run.Text.Contains($name)) "the check refuses a stamped output without ${name}: $($run.Text)"
        $run = Invoke-FixtureCodegen $tree @('-IfNeeded')
        Assert-Check ($run.Code -eq 0 -and $run.Text.Contains('1 written')) "losing $name regenerates it: $($run.Text)"
        $rewritten = @(Get-RewrittenNames $tree $times)
        Assert-Check ($rewritten.Count -eq 1 -and $rewritten[0] -eq $name) "only $name is rewritten, got: $($rewritten -join ', ')"
    }

    # A stamp that is consistent with an output the publisher left incomplete.
    Remove-Item -LiteralPath (Join-Path $tree.Output 'iron_man_2_funcs.h')
    $stamp = [IO.File]::ReadAllText($tree.Stamp) -creplace '(?m)^[0-9a-f]{64}  iron_man_2_funcs\.h\n', ''
    [IO.File]::WriteAllText($tree.Stamp, $stamp)
    $run = Invoke-FixtureCodegen $tree @('-Check')
    Assert-Check ($run.Code -ne 0 -and $run.Text.Contains('iron_man_2_funcs.h')) "a stamp that never listed the aggregate header is not current: $($run.Text)"
    $run = Invoke-FixtureCodegen $tree @('-IfNeeded')
    Assert-Check ($run.Code -eq 0 -and (Test-Path -LiteralPath (Join-Path $tree.Output 'iron_man_2_funcs.h'))) "and -IfNeeded repairs it: $($run.Text)"
    $run = Invoke-FixtureCodegen $tree @('-Check')
    Assert-Check ($run.Code -eq 0 -and $run.Text.Contains('Codegen current')) "the repaired output is current: $($run.Text)"

    $times = Get-OutputTimes $tree
    $stamp = [IO.File]::ReadAllText($tree.Stamp)
    $aggregate = Join-Path $tree.Template 'iron_man_2_funcs.h'
    Move-Item -LiteralPath $aggregate -Destination (Join-Path $scratch 'held.h')
    $run = Invoke-FixtureCodegen $tree
    Assert-Check ($run.Code -ne 0 -and $run.Text.Contains('iron_man_2_funcs.h')) "a generator that omits a required header fails: $($run.Text)"
    Move-Item -LiteralPath (Join-Path $scratch 'held.h') -Destination $aggregate

    Write-TestFile (Join-Path $tree.Template 'iron_man_2_extra.h') '#pragma once'
    $run = Invoke-FixtureCodegen $tree
    Assert-Check ($run.Code -ne 0 -and $run.Text.Contains('Unpublished generator output') -and $run.Text.Contains('iron_man_2_extra.h')) "a new file in the generator's layout is reported, not dropped: $($run.Text)"
    Assert-Check (@(Get-RewrittenNames $tree $times).Count -eq 0 -and [IO.File]::ReadAllText($tree.Stamp) -ceq $stamp) 'a refused generation leaves the published output and stamp as they were'
}

Use-Scratch {
    param($scratch)
    New-GeneratorLayout $scratch
    $identity = @{ ImageBase = '0x82000000'; EntryPoint = '0x82000000' }
    Add-Content -LiteralPath (Join-Path $scratch 'iron_man_2_register.cpp') -Value '#include "iron_man_2_absent.h"'
    Assert-Throws { Get-CodegenOutputFiles $scratch $identity } 'iron_man_2_register\.cpp includes iron_man_2_absent\.h' 'an include that is not published is refused'
}

Complete-Tests 'codegen_publication_tests'
