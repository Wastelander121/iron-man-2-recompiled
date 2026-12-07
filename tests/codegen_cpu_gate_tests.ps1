# Gates over the generated guest sources and over the CPU baseline: declared, defined and registered symbols agree, the build
# files never ask for AVX, and the installed runtime holds no AVX-class instruction outside CPU-dispatched library code.
# Synthetic fixtures run everywhere; the checks on the installed files say NOT RUN when those files or LLVM are absent.
. (Join-Path $PSScriptRoot 'hardening_test_support.ps1')
. (Join-Path $script:Tools '_test_runner.ps1')
. (Join-Path $script:Tools 'check-guest-symbols.ps1')
. (Join-Path $script:Tools 'check-cpu-baseline.ps1')
. (Join-Path $script:Tools 'rexruntime-patch.ps1')

$shell = (Get-Process -Id $PID).Path

# ---- instruction classifier
$line = { param($mnemonic, $operands = '') "  18066a540: `t$mnemonic`t$operands" }
foreach ($above in @(@('vmovdqu', '(%r8), %ymm0'), @('vpxor', '%xmm0, %xmm0, %xmm0'), @('vzeroupper', ''), @('vmovq', '%r8, %xmm3'), @('vfmadd231ps', '%xmm1, %xmm2, %xmm3'),
        @('movaps', '%ymm1, %ymm2'), @('vpmaskmovd', '(%rcx), %ymm2, %ymm0'), @('lzcnt', '%rax, %rax'), @('tzcnt', '%rax, %rax'), @('andn', '%rax, %rbx, %rcx'),
        @('shlx', '%rax, %rbx, %rcx'), @('movbe', '(%rax), %rbx'), @('pdep', '%rax, %rbx, %rcx'), @('vpbroadcastb', '%xmm0, %zmm1'))) {
    $found = Get-AboveBaselineInstruction (& $line $above[0] $above[1])
    Assert-Check ($null -ne $found -and $found.Mnemonic -eq $above[0] -and $found.Address -eq '18066a540') "above the baseline: $($above[0])"
}
foreach ($within in @(@('movaps', '%xmm0, %xmm1'), @('popcntq', '%rax, %rax'), @('pshufb', '%xmm1, %xmm0'), @('pcmpestri', '$0x0, %xmm1, %xmm0'), @('crc32l', '%eax, %ebx'), @('pblendvb', '%xmm0, %xmm1, %xmm2'),
        @('bsf', '%rax, %rax'), @('bsr', '%rax, %rax'), @('cmpxchg16b', '(%rax)'), @('verr', '%ax'), @('verw', '%ax'), @('call', '0x180001000'), @('xgetbv', ''), @('ret', ''))) {
    Assert-Check ($null -eq (Get-AboveBaselineInstruction (& $line $within[0] $within[1]))) "within the baseline: $($within[0])"
}
Assert-Check ($null -eq (Get-AboveBaselineInstruction '0000000180001000 <?foo@@YAXXZ>:') -and $null -eq (Get-AboveBaselineInstruction '') -and $null -eq (Get-AboveBaselineInstruction 'file format coff-x86-64')) 'labels and headers are not instructions'
Assert-Check (Test-DispatchedLocation 'D:\a\_work\1\s\src\vctools\crt\github\stl\src\vector_algorithms.cpp:1336:0') 'standard library vector algorithms are the dispatched code'
Assert-Check (-not (Test-DispatchedLocation 'S:\repo\src\fast_copy.cpp:12:0') -and -not (Test-DispatchedLocation 'D:\x\vector_algorithms.cpp:3:0')) 'other code is not'

# ---- build files never ask for AVX
$flagFiles = @(Get-ChildItem -LiteralPath $script:Root -Filter 'CMakeLists.txt' -File) + @(Get-ChildItem -LiteralPath (Join-Path $script:Root 'cmake') -File) +
    @(Get-ChildItem -LiteralPath $script:Tools -File | Where-Object { $_.Extension -in '.ps1', '.sh' -and $_.Name -notin 'check-cpu-baseline.ps1', 'test.ps1' }) + @(Get-Item -LiteralPath (Join-Path $script:Root 'CMakePresets.json'))
$avxFlags = @($flagFiles | Select-String -Pattern '-mavx|-mfma|-mbmi|-mf16c|-march=native|-march=haswell|-march=x86-64-v[34]|/arch:AVX|-mcpu=native' | ForEach-Object { "$($_.Path | Split-Path -Leaf):$($_.LineNumber)" })
Assert-Check ($avxFlags.Count -eq 0) "no build file asks for AVX or a newer baseline: $($avxFlags -join ', ')"
$march = @($flagFiles | Select-String -Pattern '-march=([a-z0-9._-]+)' | ForEach-Object { $_.Matches[0].Groups[1].Value } | Select-Object -Unique)
Assert-Check ($march.Count -eq 1 -and $march[0] -eq 'x86-64-v2') "the only -march value is x86-64-v2: $($march -join ', ')"
$addedFlags = @(Get-ChildItem -LiteralPath (Join-Path $script:Root 'patches\rexglue-sdk') -Filter '*.patch' -File |
    Select-String -Pattern '^\+.*(-mavx|-mfma|-march=native|-march=haswell|/arch:AVX|-mavx2)' | Where-Object { $_.Line -notmatch '^\+\s*(//|/\*|\*|#)' } | ForEach-Object { $_.Filename })
Assert-Check ($addedFlags.Count -eq 0) "no SDK patch adds an AVX compiler flag: $($addedFlags -join ', ')"
$helper = Join-Path $script:Root 'out\rexglue-sdk-src\cmake\rexglue_helpers.cmake'
if (Test-Path -LiteralPath $helper -PathType Leaf) {
    $helperText = [IO.File]::ReadAllText($helper)
    Assert-Check ($helperText.Contains('-msse4.1') -and $helperText -notmatch '-mavx|/arch:AVX') 'host and guest code are built for SSE4.1, not AVX'
}
$patchPs1 = [IO.File]::ReadAllText((Join-Path $script:Tools 'rexruntime-patch.ps1'))
$patchSh = [IO.File]::ReadAllText((Join-Path $script:Tools 'build-patched-rexruntime.sh'))
Assert-Check ($patchPs1.Contains("`$RuntimeBuildFlags = '-march=x86-64-v2'") -and $patchSh.Contains('BUILD_FLAGS=-march=x86-64-v2')) 'Windows and Linux build the runtime for the same baseline'

# ---- the host check
Assert-Check ((Get-ChildItem -LiteralPath (Join-Path $script:Root 'src') -Filter 'cpu_requirements.*' -File).Count -eq 2) 'the CPU requirement check is part of the program sources'
$settings = [IO.File]::ReadAllText((Join-Path $script:Root 'src\settings.cpp'))
Assert-Check ($settings.Contains('CpuFeatureDescription()')) 'the diagnostics report names the CPU features'

# ---- guest symbols on fixtures
function New-SymbolFixture([string]$Folder, [int]$Parts = 2) {
    $declarations = @('#pragma once')
    $registrations = @('void RegisterFunctions(rex::runtime::IModuleRegistrar* registrar) {')
    foreach ($i in 0..($Parts - 1)) {
        $address = '{0:X8}' -f (0x82000000 + 16 * $i)
        $declarations += "DECLARE_REX_FUNC(sub_$address);"
        $registrations += "  registrar->SetFunction(0x$address, sub_$address);"
        Write-TestFile (Join-Path $Folder "game_recomp.$i.cpp") "DEFINE_REX_FUNC(sub_$address) {`n}`n"
    }
    $declarations += 'DECLARE_REX_FUNC(__imp__KeBugCheck);'
    $registrations += '  registrar->SetFunction(0x82F00000, __imp__KeBugCheck);'
    Write-TestFile (Join-Path $Folder 'game_funcs.h') (($declarations -join "`n") + "`n")
    Write-TestFile (Join-Path $Folder 'game_register.cpp') ((($registrations + '}') -join "`n") + "`n")
}

function Test-SymbolCase([string]$Name, [scriptblock]$Mutate, [string]$Expect) {
    Use-Scratch {
        param($scratch)
        New-SymbolFixture $scratch
        & $Mutate $scratch
        $problems = @(Get-GuestSymbolProblems (Get-GuestSymbolInventory $scratch)) -join '|'
        Assert-Check ($problems -match $Expect) "${Name}: expected /$Expect/, got: $problems"
    }
}

Use-Scratch {
    param($scratch)
    New-SymbolFixture $scratch
    $inventory = Get-GuestSymbolInventory $scratch
    Assert-Check ($inventory.Declared.Count -eq 3 -and $inventory.Defined.Count -eq 2 -and $inventory.Registered.Count -eq 3) 'the inventory counts declarations, definitions and registrations'
    Assert-Check (@(Get-GuestSymbolProblems $inventory).Count -eq 0) 'consistent output has no problems; a runtime import needs no definition'
}
Test-SymbolCase 'a declaration without a definition' { param($f) Add-Content -LiteralPath (Join-Path $f 'game_funcs.h') -Value 'DECLARE_REX_FUNC(sub_82000100);' } 'declared but never defined \(1\): sub_82000100'
Test-SymbolCase 'a definition without a declaration' { param($f) Write-TestFile (Join-Path $f 'game_recomp.2.cpp') "DEFINE_REX_FUNC(sub_82000200) {`n}" } 'defined but never declared \(1\): sub_82000200'
Test-SymbolCase 'a definition in two partitions' { param($f) Write-TestFile (Join-Path $f 'game_recomp.2.cpp') "DEFINE_REX_FUNC(sub_82000000) {`n}" } 'defined more than once \(1\): sub_82000000'
Test-SymbolCase 'a registration without a definition' { param($f) Add-Content -LiteralPath (Join-Path $f 'game_register.cpp') -Value '  registrar->SetFunction(0x82000300, sub_82000300);' } 'registered but never defined \(1\): sub_82000300'
Test-SymbolCase 'a definition that is never registered' { param($f) Write-TestFile (Join-Path $f 'game_recomp.2.cpp') "DEFINE_REX_FUNC(sub_82000400) {`n}"; Add-Content -LiteralPath (Join-Path $f 'game_funcs.h') -Value 'DECLARE_REX_FUNC(sub_82000400);' } 'defined but never registered \(1\): sub_82000400'
Test-SymbolCase 'a name registered twice' { param($f) Add-Content -LiteralPath (Join-Path $f 'game_register.cpp') -Value '  registrar->SetFunction(0x82000500, sub_82000000);' } 'registered more than once \(1\): sub_82000000'
Test-SymbolCase 'an address registered twice' { param($f) Write-TestFile (Join-Path $f 'game_recomp.2.cpp') "DEFINE_REX_FUNC(sub_82000600) {`n}"; Add-Content -LiteralPath (Join-Path $f 'game_funcs.h') -Value 'DECLARE_REX_FUNC(sub_82000600);'; Add-Content -LiteralPath (Join-Path $f 'game_register.cpp') -Value '  registrar->SetFunction(0x82000000, sub_82000600);' } 'address registered more than once \(1\): 0x82000000'
Test-SymbolCase 'a name registered at another address' { param($f) Write-TestFile (Join-Path $f 'game_register.cpp') ([IO.File]::ReadAllText((Join-Path $f 'game_register.cpp')).Replace('SetFunction(0x82000010, sub_82000010)', 'SetFunction(0x82000099, sub_82000010)')) } 'does not match its name \(1\): sub_82000010 at 0x82000099'
Test-SymbolCase 'partition headers without the aggregate header' { param($f) Rename-Item -LiteralPath (Join-Path $f 'game_funcs.h') -NewName 'game_funcs.0.h' } 'missing the aggregate declaration header'
Test-SymbolCase 'no registration file'{ param($f) Remove-Item -LiteralPath (Join-Path $f 'game_register.cpp') } 'incomplete output: 1 declaration files, 2 source files, 0 registration files'
Test-SymbolCase 'a bare import is not exempt when it is defined twice' { param($f) Write-TestFile (Join-Path $f 'game_recomp.2.cpp') "DEFINE_REX_FUNC(__imp__KeBugCheck) {`n}"; Write-TestFile (Join-Path $f 'game_recomp.3.cpp') "DEFINE_REX_FUNC(__imp__KeBugCheck) {`n}" } 'defined more than once'
Assert-Throws { Get-GuestSymbolInventory (Join-Path $script:Root 'out\nonexistent-folder') } 'Not a folder' 'a missing folder is refused'

$many = Use-Scratch {
    param($scratch)
    New-SymbolFixture $scratch -Parts 30
    foreach ($i in 100..130) { Add-Content -LiteralPath (Join-Path $scratch 'game_funcs.h') -Value ("DECLARE_REX_FUNC(sub_83{0:000000});" -f $i) }
    $problems = @(Get-GuestSymbolProblems (Get-GuestSymbolInventory $scratch))
    Assert-Check ($problems.Count -eq 1 -and $problems[0] -match 'declared but never defined \(31\):' -and $problems[0].EndsWith(', ...')) 'a long list is counted exactly and shortened'
}

$generated = Join-Path $script:Root 'generated\default'
if (Test-Path -LiteralPath (Join-Path $generated 'sources.cmake') -PathType Leaf) {
    $inventory = Get-GuestSymbolInventory $generated
    $problems = @(Get-GuestSymbolProblems $inventory)
    Assert-Check ($problems.Count -eq 0) "the generated guest sources are consistent: $($problems -join ' | ')"
    Assert-Check ($inventory.Registered.Count -ge 26403 -and $inventory.Defined.Count -ge 26217) "the generated guest keeps its $($inventory.Registered.Count) registered functions (never fewer than before)"
} else {
    Write-Host 'NOT RUN: generated\default is absent, so the real guest sources were not cross-checked.'
}

# ---- the installed runtime, read-only
$objdump = Get-LlvmTool 'llvm-objdump'
$bin = Join-Path $script:Root 'tools\rexglue\win-amd64\bin'
# SDL3 picks its own SIMD paths from CPUID, which the scan cannot attribute; every ReXGlue module is scanned.
$scanned = @(Get-RuntimeDllNames 'RelWithDebInfo' | Where-Object { $_ -like 'rex*' })
Assert-Check ($scanned.Count -gt 0 -and $scanned -notcontains 'rexruntimerd.dll') "the scan covers the modules of the active runtime: $($scanned -join ', ')"
$queue = [System.Collections.Generic.Queue[string]]::new()
foreach ($name in $scanned) {
    if (-not $objdump -or -not (Test-Path -LiteralPath (Join-Path $bin $name) -PathType Leaf)) {
        Write-Host "NOT RUN: $name or llvm-objdump is not available, so the instruction baseline of the installed runtime was not scanned."
    } else { $queue.Enqueue($name) }
}
$workers = if ($env:IM2_BUILD_JOBS -match '^\d+$') { [Math]::Max(1, [Math]::Min(4, [int]$env:IM2_BUILD_JOBS)) } else { 2 }
$running = [System.Collections.Generic.List[object]]::new()
try {
    while ($queue.Count -or $running.Count) {
        while ($queue.Count -and $running.Count -lt $workers) {
            $name = $queue.Dequeue()
            $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $script:Tools 'check-cpu-baseline.ps1'), '-Binary', (Join-Path $bin $name), '-Strict', '-TimeoutSeconds', '120')
            $running.Add([pscustomobject]@{ Name = $name; Stream = (Start-Streamed $shell $arguments $script:Root); Clock = [Diagnostics.Stopwatch]::StartNew() })
        }
        foreach ($scan in @($running)) {
            $stream = $scan.Stream
            $timedOut = $scan.Clock.Elapsed.TotalSeconds -ge 150
            $done = -not $stream.Process -or -not (Read-Streamed $stream $null) -or $timedOut
            if (-not $done) { continue }
            $code = -1
            if ($stream.Process) {
                if ($timedOut -or -not $stream.Process.WaitForExit(5000)) { $timedOut = $true; Stop-ProcessTree $stream.Process }
                else { $stream.Process.WaitForExit(); $code = $stream.Process.ExitCode }
                [void]$script:LiveStreams.Remove($stream)
                $stream.Process.Dispose()
            }
            [void]$running.Remove($scan)
            $output = $stream.Lines -join "`n"
            Assert-Check ($code -eq 0 -and -not $timedOut) "$($scan.Name) holds no AVX-class instruction outside CPU-dispatched library code: $(($stream.Lines | Select-Object -Last 4) -join ' | ')"
            Assert-Check ($output -match ': 0 instruction\(s\) above' -or $output -match 'in CPU-dispatched standard library code') "$($scan.Name): any hits were attributed to functions through its symbols"
        }
        $pending = @($running | ForEach-Object { $_.Stream.Pending } | Where-Object { $_ })
        if ($pending.Count) { $null = [System.Threading.Tasks.Task]::WaitAny([System.Threading.Tasks.Task[]]$pending, 250) }
    }
} finally {
    Stop-LiveStreams
}

Complete-Tests 'codegen_cpu_gate_tests'
