# What keeps an incremental build incremental, on isolated fixtures with measured timings: unchanged files keep their
# timestamps, generated output is published only when it changed and rolls back on failure, stale configuration is
# detected, and the default build graph never runs code generation. No compiler runs here.
. (Join-Path $PSScriptRoot 'hardening_test_support.ps1')
. (Join-Path $script:Tools 'rexruntime-patch.ps1')
. (Join-Path $script:Tools 'codegen-inputs.ps1')

function Get-Stamp([string]$Path) { return (Get-Item -LiteralPath $Path).LastWriteTimeUtc.Ticks }

# ---- timestamps
Use-Scratch {
    param($scratch)
    $source = Join-Path $scratch 'source'
    $target = Join-Path $scratch 'target'
    $count = 300
    foreach ($i in 1..$count) { Write-TestFile (Join-Path $source ("part{0:000}.cpp" -f $i)) ("// part $i`n" * 40) }

    $full = [Diagnostics.Stopwatch]::StartNew()
    $copied = 0
    foreach ($file in Get-ChildItem -LiteralPath $source -File) { if (Copy-IfChanged $file.FullName (Join-Path $target $file.Name)) { $copied++ } }
    $fullMs = $full.Elapsed.TotalMilliseconds
    Assert-Check ($copied -eq $count) 'the first sync writes every file'
    $before = @{}
    foreach ($file in Get-ChildItem -LiteralPath $target -File) { $before[$file.Name] = $file.LastWriteTimeUtc.Ticks }

    Start-Sleep -Milliseconds 30
    $noop = [Diagnostics.Stopwatch]::StartNew()
    $touched = 0
    foreach ($file in Get-ChildItem -LiteralPath $source -File) { if (Copy-IfChanged $file.FullName (Join-Path $target $file.Name)) { $touched++ } }
    $noopMs = $noop.Elapsed.TotalMilliseconds
    $moved = @(Get-ChildItem -LiteralPath $target -File | Where-Object { $before[$_.Name] -ne $_.LastWriteTimeUtc.Ticks }).Count
    Assert-Check ($touched -eq 0 -and $moved -eq 0) "an unchanged sync of $count files writes nothing and keeps every timestamp, so nothing recompiles"
    Assert-Check ($noopMs -lt 20000) "an unchanged sync is quick ($([int]$noopMs) ms)"
    Write-Host ("measured: full sync of {0} files {1} ms, unchanged sync {2} ms" -f $count, [int]$fullMs, [int]$noopMs)

    $one = Join-Path $source 'part007.cpp'
    Write-TestFile $one "// edited`n"
    $old = Get-Stamp (Join-Path $target 'part007.cpp')
    Assert-Check (Copy-IfChanged $one (Join-Path $target 'part007.cpp')) 'a changed file is copied'
    Assert-Check ((Get-Stamp (Join-Path $target 'part007.cpp')) -gt $old) 'a changed file always gets a newer timestamp, so the build sees it'
    $others = @(Get-ChildItem -LiteralPath $target -File | Where-Object { $_.Name -ne 'part007.cpp' -and $before[$_.Name] -ne $_.LastWriteTimeUtc.Ticks }).Count
    Assert-Check ($others -eq 0) 'only the edited file changed'

    $chain = Join-Path $scratch 'chain.txt'
    Write-TestFile $chain 'v0'
    $last = Get-Stamp $chain
    $increasing = $true
    foreach ($i in 1..12) {
        Write-TestFile (Join-Path $scratch 'chain.src') "v$i"
        if (-not (Copy-IfChanged (Join-Path $scratch 'chain.src') $chain)) { $increasing = $false }
        $now = Get-Stamp $chain
        if ($now -le $last) { $increasing = $false }
        $last = $now
    }
    Assert-Check $increasing 'twelve changes within one second still give strictly newer timestamps'

    Assert-Throws { Copy-IfChanged $one (Join-Path $scratch '.git\config') } 'Protected path' 'a copy into .git is refused'
}

# ---- generated guest output
function New-GeneratedFixture([string]$Folder, [int]$Parts = 2, [string]$EntryPoint = '0x82000000') {
    $names = New-Object System.Collections.Generic.List[string]
    $sources = @('set(GENERATED_SOURCES', '    ${CMAKE_CURRENT_LIST_DIR}/iron_man_2_init.cpp', '    ${CMAKE_CURRENT_LIST_DIR}/iron_man_2_register.cpp')
    foreach ($i in 0..($Parts - 1)) { $sources += "    `${CMAKE_CURRENT_LIST_DIR}/iron_man_2_recomp.$i.cpp" }
    $sources += ')'
    Write-TestFile (Join-Path $Folder 'sources.cmake') ($sources -join "`n")
    Write-TestFile (Join-Path $Folder 'iron_man_2_pch.h') "#pragma once`n#define REX_IMAGE_BASE 0x82000000ull`n"
    Write-TestFile (Join-Path $Folder 'iron_man_2_init.h') '// init'
    Write-TestFile (Join-Path $Folder 'iron_man_2_funcs.h') '// funcs'
    Write-TestFile (Join-Path $Folder 'iron_man_2_init.cpp') "PPCFuncMapping kPPCFuncMappings[] = {`n    { $EntryPoint, sub_82000000 },`n    { 0, nullptr }`n};`n"
    $register = New-Object System.Collections.Generic.List[string]
    foreach ($i in 0..($Parts - 1)) {
        $address = '{0:X8}' -f (0x82000000 + 16 * $i)
        $register.Add("registrar->SetFunction(0x$address, sub_$address);")
        Write-TestFile (Join-Path $Folder "iron_man_2_recomp.$i.cpp") "DEFINE_REX_FUNC(sub_$address) { }`n"
        Write-TestFile (Join-Path $Folder "iron_man_2_funcs.$i.h") "// funcs $i"
    }
    Write-TestFile (Join-Path $Folder 'iron_man_2_register.cpp') ($register -join "`n")
}

$identity = @{ XexSha256 = ('0' * 64); ImageBase = '0x82000000'; EntryPoint = '0x82000000' }

Use-Scratch {
    param($scratch)
    $good = Join-Path $scratch 'good'
    New-GeneratedFixture $good
    $names = @(Get-CodegenOutputFiles $good $identity)
    Assert-Check ($names -contains 'sources.cmake' -and $names -contains 'iron_man_2_recomp.1.cpp' -and $names -contains 'iron_man_2_funcs.1.h') 'a complete output lists its sources and headers'

    $cases = [ordered]@{
        'a missing partition' = { param($f) Remove-Item -LiteralPath (Join-Path $f 'iron_man_2_recomp.1.cpp') }
        'an empty source' = { param($f) Write-TestBytes (Join-Path $f 'iron_man_2_recomp.0.cpp') ([byte[]]@()) }
        'a missing registration' = { param($f) Remove-Item -LiteralPath (Join-Path $f 'iron_man_2_register.cpp') }
        'an unexpected source in the list' = { param($f) Write-TestFile (Join-Path $f 'sources.cmake') "set(GENERATED_SOURCES`n    `${CMAKE_CURRENT_LIST_DIR}/evil.cpp`n    a`n    b`n    c`n)" }
        'a wrong image base' = { param($f) Write-TestFile (Join-Path $f 'iron_man_2_pch.h') "#define REX_IMAGE_BASE 0x90000000ull`n" }
        'no entry point mapping' = { param($f) Write-TestFile (Join-Path $f 'iron_man_2_init.cpp') "PPCFuncMapping kPPCFuncMappings[] = {`n    { 0x82000010, sub_x },`n};`n" }
        'a null entry point' = { param($f) Write-TestFile (Join-Path $f 'iron_man_2_init.cpp') "PPCFuncMapping kPPCFuncMappings[] = {`n    { 0x82000000, nullptr },`n};`n" }
    }
    foreach ($case in $cases.Keys) {
        $folder = Join-Path $scratch ("case-" + ($case -replace '\W', ''))
        New-GeneratedFixture $folder
        & $cases[$case] $folder
        Assert-Throws { Get-CodegenOutputFiles $folder $identity } '.' "a generated output with $case is refused"
    }

    # stamps: stale and altered output are caught
    $stampPath = Join-Path $scratch 'codegen-inputs.stamp'
    $inputStamp = "schema=2`nrexglue=$('a' * 64)"
    $names = @(Get-CodegenOutputFiles $good $identity)
    Write-TestFile $stampPath (Get-CodegenStampText $inputStamp $good $names)
    Assert-Check ($null -eq (Assert-CodegenOutputStamp $stampPath $inputStamp $good $identity '')) 'a stamped output is accepted'
    Assert-Throws { Assert-CodegenOutputStamp $stampPath "schema=2`nrexglue=$('b' * 64)" $good $identity '' } 'stale or altered' 'other inputs make the output stale'
    Add-Content -LiteralPath (Join-Path $good 'iron_man_2_recomp.0.cpp') -Value '// edited'
    Assert-Throws { Assert-CodegenOutputStamp $stampPath $inputStamp $good $identity '' } 'stale or altered' 'an edited generated file is detected'
    Assert-Throws { Assert-CodegenOutputStamp (Join-Path $scratch 'absent.stamp') $inputStamp $good $identity '' } 'No verified guest output' 'no stamp means no verified output'
}

# ---- publishing generated output
Use-Scratch {
    param($scratch)
    $staged = Join-Path $scratch 'staged'
    $output = Join-Path $scratch 'generated\default'
    $stamp = Join-Path $scratch 'generated\codegen-inputs.stamp'
    New-GeneratedFixture $staged -Parts 3
    $names = @(Get-CodegenOutputFiles $staged $identity)
    $stagedStamp = Join-Path $scratch 'staged.stamp'
    Write-TestFile $stagedStamp 'stamp one'
    $result = Publish-CodegenOutput $staged $output $names @{} $stagedStamp $stamp
    Assert-Check ($result.Written -eq $names.Count -and (Test-Path -LiteralPath $stamp)) 'the first publish writes every file and the stamp'
    $times = @{}
    foreach ($name in $names) { $times[$name] = Get-Stamp (Join-Path $output $name) }

    Start-Sleep -Milliseconds 30
    $result = Publish-CodegenOutput $staged $output $names @{} $stagedStamp $stamp
    $same = @($names | Where-Object { $times[$_] -ne (Get-Stamp (Join-Path $output $_)) }).Count
    Assert-Check ($result.Written -eq 0 -and $result.Unchanged -eq $names.Count -and $same -eq 0) 'republishing identical output writes nothing and keeps every timestamp, so no partition recompiles'

    Write-TestFile (Join-Path $staged 'iron_man_2_recomp.1.cpp') "DEFINE_REX_FUNC(sub_82000010) { /* changed */ }`n"
    $result = Publish-CodegenOutput $staged $output $names @{} $stagedStamp $stamp
    $moved = @($names | Where-Object { $times[$_] -ne (Get-Stamp (Join-Path $output $_)) })
    Assert-Check ($result.Written -eq 1 -and $moved.Count -eq 1 -and $moved[0] -eq 'iron_man_2_recomp.1.cpp') 'a change in one partition rewrites only that partition'
    Assert-Check (@(Get-ChildItem -LiteralPath $staged -Force -Directory | Where-Object Name -like '.previous-*').Count -ge 1 -and @(Get-ChildItem -LiteralPath $output -Force | Where-Object Name -like '.previous-*').Count -eq 0) 'the rollback copies stay in the staging folder, never in the output'

    # a partition that disappeared is deleted only while it is still the generated one
    $previous = @{ 'iron_man_2_recomp.9.cpp' = (Get-FileSha256 (Join-Path $output 'iron_man_2_recomp.1.cpp')) }
    Write-TestFile (Join-Path $output 'iron_man_2_recomp.9.cpp') 'obsolete'
    $previous['iron_man_2_recomp.9.cpp'] = Get-FileSha256 (Join-Path $output 'iron_man_2_recomp.9.cpp')
    $result = Publish-CodegenOutput $staged $output $names $previous $stagedStamp $stamp
    Assert-Check ($result.Deleted -eq 1 -and -not (Test-Path -LiteralPath (Join-Path $output 'iron_man_2_recomp.9.cpp'))) 'an obsolete generated partition is removed'
    Write-TestFile (Join-Path $output 'iron_man_2_recomp.8.cpp') 'edited by hand'
    $result = Publish-CodegenOutput $staged $output $names @{ 'iron_man_2_recomp.8.cpp' = ('0' * 64) } $stagedStamp $stamp
    Assert-Check ($result.Deleted -eq 0 -and (Test-Path -LiteralPath (Join-Path $output 'iron_man_2_recomp.8.cpp'))) 'a file that no longer matches the generated one is never deleted'
    Remove-Item -LiteralPath (Join-Path $output 'iron_man_2_recomp.8.cpp')

    Assert-Throws { Publish-CodegenOutput $staged $output @('..\..\evil.cpp') @{} $stagedStamp $stamp } 'Invalid generated filename' 'a name outside the generated set is refused'
    Assert-Throws { Publish-CodegenOutput $staged $output @('iron_man_2_recomp.0.cpp', '.git') @{} $stagedStamp $stamp } 'Invalid generated filename' 'a protected name is refused'
    New-Item -ItemType Directory -Path (Join-Path $output 'iron_man_2_recomp.5.cpp') | Out-Null
    Write-TestFile (Join-Path $staged 'iron_man_2_recomp.5.cpp') 'x'
    Assert-Throws { Publish-CodegenOutput $staged $output @('iron_man_2_recomp.5.cpp') @{} $stagedStamp $stamp } 'Expected a generated file' 'a folder where a generated file belongs is refused before anything is written'
    Remove-Item -LiteralPath (Join-Path $output 'iron_man_2_recomp.5.cpp')

    # a failure in the middle restores the files already replaced, with their timestamps
    Write-TestFile (Join-Path $staged 'iron_man_2_init.h') '// changed first'
    Write-TestFile (Join-Path $staged 'iron_man_2_recomp.2.cpp') "DEFINE_REX_FUNC(sub_82000020) { /* changed last */ }`n"
    $order = @('iron_man_2_init.h', 'iron_man_2_recomp.2.cpp')
    $firstBefore = [IO.File]::ReadAllText((Join-Path $output 'iron_man_2_init.h'))
    $firstStamp = Get-Stamp (Join-Path $output 'iron_man_2_init.h')
    $lockedFile = Join-Path $output 'iron_man_2_recomp.2.cpp'
    $lockedBefore = [IO.File]::ReadAllText($lockedFile)
    Set-ItemProperty -LiteralPath $lockedFile -Name IsReadOnly -Value $true
    try {
        Assert-Throws { Publish-CodegenOutput $staged $output $order @{} $stagedStamp $stamp } '.' 'a write that fails stops the publish'
    } finally { Set-ItemProperty -LiteralPath $lockedFile -Name IsReadOnly -Value $false }
    Assert-Check ([IO.File]::ReadAllText((Join-Path $output 'iron_man_2_init.h')) -eq $firstBefore) 'the file replaced before the failure is restored'
    Assert-Check ((Get-Stamp (Join-Path $output 'iron_man_2_init.h')) -eq $firstStamp) 'and keeps its old timestamp, so nothing recompiles because of the failed publish'
    Assert-Check ([IO.File]::ReadAllText($lockedFile) -eq $lockedBefore) 'the file that could not be written is unchanged'
}

# ---- sidecar recovery for the stable partitions
Use-Scratch {
    param($scratch)
    $previous = Join-Path $scratch 'previous'
    $staged = Join-Path $scratch 'staged'
    New-GeneratedFixture $previous -Parts 2
    $hashes = @{}
    foreach ($name in 'iron_man_2_register.cpp', 'iron_man_2_recomp.0.cpp', 'iron_man_2_recomp.1.cpp') { $hashes[$name] = Get-FileSha256 (Join-Path $previous $name) }
    Initialize-CodegenPartition $previous $staged $hashes
    $recovered = Join-Path $staged 'codegen.partition.json'
    Assert-Check (Test-Path -LiteralPath $recovered) 'the partition map is recovered from verified output'
    $json = [IO.File]::ReadAllText($recovered) | ConvertFrom-Json
    Assert-Check ($json.file_count -eq 2 -and $json.assignments.'82000000' -eq 0 -and $json.assignments.'82000010' -eq 1) 'every function keeps the partition it was defined in'

    $tampered = Join-Path $scratch 'staged2'
    Add-Content -LiteralPath (Join-Path $previous 'iron_man_2_recomp.1.cpp') -Value '// edited'
    Initialize-CodegenPartition $previous $tampered $hashes
    Assert-Check (-not (Test-Path -LiteralPath (Join-Path $tampered 'codegen.partition.json'))) 'nothing is recovered from output that does not match its stamp'

    $withSidecar = Join-Path $scratch 'previous3'
    New-GeneratedFixture $withSidecar -Parts 1
    Write-TestFile (Join-Path $withSidecar 'codegen.partition.json') '{"version":2}'
    $sidecarHashes = @{ 'codegen.partition.json' = (Get-FileSha256 (Join-Path $withSidecar 'codegen.partition.json')) }
    $staged3 = Join-Path $scratch 'staged3'
    Initialize-CodegenPartition $withSidecar $staged3 $sidecarHashes
    Assert-Check ([IO.File]::ReadAllText((Join-Path $staged3 'codegen.partition.json')) -eq '{"version":2}') 'a verified partition map is carried over unchanged'
}

# ---- inputs
Assert-Check (@(Get-TomlIncludes 'includes = ["a.toml", ''b.toml'']').Count -eq 2) 'includes are read from a manifest'
Assert-Check (@(Get-TomlIncludes "name = 'x'").Count -eq 0) 'a manifest without includes has none'
Use-Scratch {
    param($scratch)
    Write-TestFile (Join-Path $scratch 'iron_man_2_manifest.toml') 'includes = ["config/a.toml"]'
    Write-TestFile (Join-Path $scratch 'config\a.toml') 'includes = ["b.toml"]'
    Write-TestFile (Join-Path $scratch 'config\b.toml') 'includes = ["a.toml"]'
    $items = [ordered]@{}
    Add-CodegenIncludes $scratch (Join-Path $scratch 'iron_man_2_manifest.toml') $items
    Assert-Check ($items.Count -eq 2 -and $items.Contains('config/a.toml') -and $items.Contains('config/b.toml')) 'nested includes are followed once, even in a cycle'
    Write-TestFile (Join-Path $scratch 'config\b.toml') 'includes = ["../../outside.toml"]'
    $items = [ordered]@{}
    Assert-Throws { Add-CodegenIncludes $scratch (Join-Path $scratch 'iron_man_2_manifest.toml') $items } 'escapes' 'an include outside the repository is refused'
}

# ---- configuration and build graph
Use-Scratch {
    param($scratch)
    $src = Join-Path $scratch 'src'
    function New-Cache([string]$Folder, [string]$Generator = 'Ninja Multi-Config', [string]$Flags = '-O2', [string]$HomeDir = $src) {
        Write-TestFile (Join-Path $Folder 'CMakeCache.txt') (@(
            "CMAKE_GENERATOR:INTERNAL=$Generator", "CMAKE_HOME_DIRECTORY:INTERNAL=$HomeDir",
            "CMAKE_CXX_FLAGS_RELEASE:STRING=$Flags", "CMAKE_CXX_FLAGS_RELWITHDEBINFO:STRING=$Flags",
            "CMAKE_C_FLAGS_RELEASE:STRING=$Flags", "CMAKE_C_FLAGS_RELWITHDEBINFO:STRING=$Flags") -join "`n")
    }
    $a = Join-Path $scratch 'a'; New-Cache $a
    Assert-Check (-not (Test-ConfigureCacheStale $a $src)) 'a complete cache is current'
    $b = Join-Path $scratch 'b'; New-Cache $b -Generator 'Visual Studio 17 2022'
    Assert-Check (Test-ConfigureCacheStale $b $src) 'another generator makes the cache stale'
    $c = Join-Path $scratch 'c'; New-Cache $c -Flags ''
    Assert-Check (Test-ConfigureCacheStale $c $src) 'blank optimization flags make the cache stale'
    $d = Join-Path $scratch 'd'; New-Cache $d -HomeDir (Join-Path $scratch 'other')
    Assert-Check (Test-ConfigureCacheStale $d $src) 'a cache from another source folder is stale'
    Assert-Check (-not (Test-ConfigureCacheStale (Join-Path $scratch 'none') $src)) 'no cache means a fresh configure, not a stale one'

    $e = Join-Path $scratch 'e'
    Write-TestFile (Join-Path $e 'CMakeCache.txt') "CMAKE_CXX_COMPILER:FILEPATH=C:/msys64/mingw64/bin/g++.exe`n"
    Assert-Check ($null -ne (Find-ForeignTool $e)) 'a cache that points at a MinGW compiler is found'
    Assert-Check ($null -eq (Find-ForeignTool $a)) 'a clean cache has no foreign tool'

    Write-TestFile (Join-Path $a 'build.ninja') "build all: phony x`n"
    Assert-Check (-not (Test-BuildGraphRunsCodegen $a)) 'a build graph without codegen is recognized'
    Write-TestFile (Join-Path $a 'build.ninja') "command = tools/rexglue/win-amd64/bin/rexglue.exe codegen --config x`n"
    Assert-Check (Test-BuildGraphRunsCodegen $a) 'a build graph that runs codegen is recognized'
}

$realGraph = Join-Path $script:Root 'out\build\win-amd64-tests\build.ninja'
if (Test-Path -LiteralPath $realGraph -PathType Leaf) {
    Assert-Check (-not (Test-BuildGraphRunsCodegen (Split-Path -Parent $realGraph))) 'the real test build graph never runs code generation'
}

# ---- the project's own build files
$cmake = [IO.File]::ReadAllText((Join-Path $script:Root 'CMakeLists.txt'))
Assert-Check ($cmake -match 'iron_man_2_build_test_release_hardening_group') 'CMake defines the hardening group target'
Assert-Check ($cmake -match 'LABELS "build-test-release-hardening"') 'the hardening test carries its CTest label'
Assert-Check ($cmake -match 'iron_man_2_build_release_hardening_tests') 'the hardening test executable is built'
Assert-Check ($cmake -notmatch '--fresh') 'no build file forces a fresh configure'
$testScript = [IO.File]::ReadAllText((Join-Path $script:Tools 'test.ps1'))
Assert-Check ($testScript -match "Target = 'iron_man_2_build_test_release_hardening_group'; Label = '\^build-test-release-hardening\$'") 'test.ps1 builds and runs the hardening group by target and label'
Assert-Check ($testScript -notmatch '(?m)--target\s*$' -and $testScript -notmatch "'--build', \`$BuildDir'\s*\)") 'test.ps1 never builds without an explicit target'
$testBuild = [IO.File]::ReadAllText((Join-Path $script:Tools 'test-build.ps1'))
Assert-Check ($testBuild -match "'--build', \`$BuildDir, '--target'") 'the test build always names its targets'
Assert-Check ($testBuild -notmatch '--clean-first|--fresh') 'the test build never cleans or reconfigures from scratch'

Complete-Tests 'incremental_build_tests'
