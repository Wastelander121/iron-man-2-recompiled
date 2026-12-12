# The test runner pieces of tools\test.ps1: progress and ETA on a synthetic clock, timing history, job planning with synthetic
# CPU and memory, bounded process execution, and the script's own exit codes. Nothing here starts the game or a window.
. (Join-Path $PSScriptRoot 'hardening_test_support.ps1')
foreach ($name in '_progress', '_test_history', '_test_runner') { . (Join-Path $script:Tools "$name.ps1") }

$shell = (Get-Process -Id $PID).Path
$invariant = [cultureinfo]::InvariantCulture

# ---- formatting
Assert-Check ((Format-Elapsed 0) -eq '0s') 'zero seconds'
Assert-Check ((Format-Elapsed 65) -eq '1m 05s') 'one minute and five seconds'
Assert-Check ((Format-Elapsed 3725) -eq '1h 02m 05s') 'one hour'
Assert-Check ((Format-Elapsed -4) -eq '0s' -and (Format-Elapsed ([double]::NaN)) -eq '0s' -and (Format-Elapsed $null) -eq '0s') 'negative, NaN and null time show as zero'
Assert-Check ((Format-Elapsed 1e12) -eq (Format-Elapsed (99 * 3600))) 'absurd durations are clamped'
Assert-Check ((Format-Rounded 56) -eq '56s' -and (Format-Rounded 1) -eq '2s') 'short estimates round to 2 seconds, never to zero'
Assert-Check ((Format-Rounded 100) -eq '1m 30s' -and (Format-Rounded 1500) -eq '25m' -and (Format-Rounded 7300) -eq '2h 02m') 'long estimates round to 30 s, minutes and hours'
Assert-Check ((Format-Count 1234567) -eq '1,234,567' -and (Format-Count -3) -eq '0') 'counts use invariant grouping'
Assert-Check ((Get-ProgressPercent 3 3) -eq 100 -and (Get-ProgressPercent 1 3) -eq 33 -and (Get-ProgressPercent 5 3) -eq 100 -and (Get-ProgressPercent 0 0) -eq 0) 'percent is bounded'
Assert-Check ((Format-Eta $null) -eq 'calculating' -and (Format-Eta ([pscustomobject]@{ Seconds = $null; Confident = $false })) -eq 'calculating') 'no samples shows calculating'
Assert-Check ((Format-Eta ([pscustomobject]@{ Seconds = 30; Confident = $false })) -eq '~30s (low confidence)') 'a weak estimate says so'
Assert-Check ((Format-Finish ([datetime]'2026-01-01T23:50:00') ([pscustomobject]@{ Seconds = 1200; Confident = $true })) -eq '00:10 (+1d)') 'finish past midnight shows the day'
Assert-Check ((Format-ChecksText 5 10 $true) -eq '5 / ~10' -and (Format-ChecksText 12 10 $false) -eq '12' -and (Format-ChecksText $null 3 $false) -eq '') 'checks text'

# ---- progress on a synthetic clock
$lines = New-Object System.Collections.Generic.List[string]
$write = { param([string]$Text, [bool]$NoNewline) $lines.Add($(if ($NoNewline) { "<nonl>$Text" } else { $Text })) }
$groups = @((New-ProgressGroup 'Build' 'windows' 10 $true 9), (New-ProgressGroup 'Tests' 'windows' 20 $true 18), (New-ProgressGroup 'Release' 'windows' 30 $true 28))
$r = New-ProgressReporter $groups 0 $false $write 0 ([datetime]'2026-03-01T10:00:00')
Start-ProgressGroup $r 'Build' 0
Assert-Check ($lines[0] -match '^\[0/3\] 0% \| Build \| Step 0s of 10s \| Total 0s \| ETA 1m \| Finish 10:01') "the first line: $($lines[0])"
$eta = Get-ProgressEta $r 4
Assert-Check ([Math]::Abs($eta.Seconds - 56) -lt 0.001 -and $eta.Confident) 'ETA is the remaining estimates of every step'
Assert-Check ((Format-ProgressLine $r 4) -match '^\[0/3\] 0% \| Build \| Step 4s of 10s \| Total 4s \| ETA 56s \| Finish 10:01') 'a running line'
Complete-ProgressGroup $r 'PASS' 9
Start-ProgressGroup $r 'Tests' 9
Assert-Check ((Format-ProgressLine $r 15) -match '^\[1/3\] 33% \| Tests \| Step 6s of 20s') 'one step done: 33%'
Assert-Check ([Math]::Abs((Get-ProgressEta $r 15).Seconds - 44) -lt 0.001) 'ETA shrinks as steps finish'
$overrun = Get-ProgressEta $r 69
Assert-Check ($overrun.Seconds -gt 30 -and $overrun.Seconds -lt 45) 'a step past its estimate still has time left, so the ETA never hits zero early'
Complete-ProgressGroup $r 'PASS' 70
Start-ProgressGroup $r 'Release' 70
Assert-Check ((Format-ProgressLine $r 71) -match '^\[2/3\] 66%') 'two of three: 66%'
Complete-ProgressGroup $r 'PASS' 99
Assert-Check ((Format-ProgressLine $r 100) -match '^\[3/3\] 100% \| complete') 'the last step finished: 100% and complete'
Assert-Check ((Format-ProgressLine $r 100) -match 'ETA 2s') 'nothing left: the ETA is the 2 s minimum'

$narrow = Format-ProgressLine $r 100 50
Assert-Check ($narrow.Length -le 70 -and $narrow -match 'Total' -and $narrow -match 'ETA') 'a narrow console keeps the step, Total and ETA'

$noHistory = New-ProgressReporter @('One', 'Two') 0 $false $write 0
Start-ProgressGroup $noHistory 'One' 0
Assert-Check ($null -eq (Get-ProgressEta $noHistory 5).Seconds -and (Format-ProgressLine $noHistory 5) -match 'ETA calculating') 'without history the ETA says calculating'
Complete-ProgressGroup $noHistory 'PASS' 10
Start-ProgressGroup $noHistory 'Two' 10
$weak = Get-ProgressEta $noHistory 12
Assert-Check ($null -ne $weak.Seconds -and -not $weak.Confident) 'a step estimated from other steps has a low-confidence ETA'
Assert-Check ((Format-ProgressLine $noHistory 12) -match 'ETA ~.*\(low confidence\)') 'the line says low confidence'

$lines.Clear()
$plain = New-ProgressReporter @('A') 0 $false $write 0
Start-ProgressGroup $plain 'A' 0
$lines.Clear()
Assert-Check (-not (Update-Progress $plain 10)) 'plain mode stays quiet before its 30 s interval'
Assert-Check ((Update-Progress $plain 31) -and $lines[0] -match '^RUNNING \[0/1\]') 'plain mode prints RUNNING lines every 30 s'
$lines.Clear()
$live = New-ProgressReporter @('A') 0 $true $write 0
Start-ProgressGroup $live 'A' 0
$lines.Clear()
Assert-Check ((Update-Progress $live 0.6) -and $lines[0].StartsWith("<nonl>`r") -and $live.LineDirty) 'interactive mode redraws one line'
Clear-ProgressLine $live
Assert-Check (-not $live.LineDirty -and $lines[$lines.Count - 1].StartsWith("<nonl>`r")) 'the line is cleared before other output'

$report = New-ProgressReporter @('Build', 'Tests', 'Skipped', 'Missing', 'Blocked', 'Failed', 'Later') 0 $false $write 0
$state = @{ Build = 'PASS'; Tests = 'PASS'; Skipped = 'SKIP'; Missing = 'NOT RUN'; Blocked = 'BLOCKED_BY_ENVIRONMENT'; Failed = 'FAIL' }
$at = 0
foreach ($name in $state.Keys) { Start-ProgressGroup $report $name $at; $at += 12; Complete-ProgressGroup $report $state[$name] $at }
$text = (Format-TimingReport $report 80 ([pscustomobject]@{ seconds = 100; at = '2026-02-01T10:00:00' })) -join "`n"
Assert-Check ($text -match 'Steps: 2 PASS, 1 FAIL, 1 SKIP, 1 NOT RUN, 1 BLOCKED_BY_ENVIRONMENT') 'every state is counted on its own'
Assert-Check ($text -match 'Incomplete: 6/7 steps finished') 'an unfinished run says so'
Assert-Check ($text -match 'Previous comparable run: 1m 40s' -and $text -match 'Change: -') 'the previous comparable run is compared'
Assert-Check ((Format-Change 50 100) -eq '-50s, -50.0%') 'change text'

$regress = New-ProgressReporter @((New-ProgressGroup 'Slow' 'windows' 10 $true 10)) 0 $false $write 0
Start-ProgressGroup $regress 'Slow' 0
Complete-ProgressGroup $regress 'PASS' 40
Assert-Check (((Format-TimingReport $regress 40) -join "`n") -match 'WARNING: Slow took 40s, usually 10s .*not a failure') 'a clearly slower step is a warning, not a failure'

$child = ConvertFrom-ChildProgress '@@im2-progress checks=41 total=60 estimate=1 detail=case 3'
Assert-Check ($child.Checks -eq 41 -and $child.Expected -eq 60 -and $child.Estimate -and $child.Detail -eq 'case 3') 'child progress is parsed'
Assert-Check ($null -eq (ConvertFrom-ChildProgress 'checks=3') -and $null -eq (ConvertFrom-ChildProgress '@@im2-progress garbage')) 'other lines are not progress'
Assert-Check ((Get-FinalCheckCount @('a', 'runtime: passed (58 checks)', 'done')) -eq 58 -and $null -eq (Get-FinalCheckCount @('nothing'))) 'the final check count is taken from the output'

Assert-Check ((Get-FinalCheckCount @('100% tests passed, 0 tests failed out of 2')) -eq 2 -and (Get-FinalCheckCount @('100% tests passed, 0 tests failed out of 2', 'x: passed (58 checks)')) -eq 58) 'a CTest summary counts its tests, and a later check count wins'
$sourceOfTestScript = [IO.File]::ReadAllText((Join-Path $script:Tools 'test.ps1'))
$groupAssignments = @([regex]::Matches($sourceOfTestScript, '(?im)^\s*\$group\s*=\s*(.*)$') | ForEach-Object { $_.Groups[1].Value.Trim() })
Assert-Check ($groupAssignments.Count -eq 1 -and $groupAssignments[0] -eq '$matched[0]') 'test.ps1 assigns $group (the -Group parameter) only to normalise its case'

$saved = $env:IM2_TEST_ANIMATE
try {
    $env:IM2_TEST_ANIMATE = '1'; $forcedOn = Test-InteractiveConsole
    $env:IM2_TEST_ANIMATE = '0'; $forcedOff = Test-InteractiveConsole
    Remove-Item Env:\IM2_TEST_ANIMATE -ErrorAction SilentlyContinue
    $savedCi = $env:CI; $env:CI = '1'; $ci = Test-InteractiveConsole; if ($null -eq $savedCi) { Remove-Item Env:\CI } else { $env:CI = $savedCi }
} finally { if ($null -eq $saved) { Remove-Item Env:\IM2_TEST_ANIMATE -ErrorAction SilentlyContinue } else { $env:IM2_TEST_ANIMATE = $saved } }
Assert-Check ($forcedOn -and -not $forcedOff -and -not $ci) 'animation can be forced, and a CI marker or redirected output keeps plain lines'

# ---- history
Use-Scratch {
    param($scratch)
    $file = Join-Path $scratch 'history\timings.json'
    $h = New-TestHistory $file
    Assert-Check ($h.Problem -eq '' -and $h.Writable) 'a missing history file is not a problem'
    Assert-Check (-not (Save-TestHistory $h)) 'nothing to save writes nothing'
    foreach ($i in 1..10) { [void](Add-TimingSample $h 'windows|G|Step' 'PASS' (10 + $i) 5 ([datetime]'2026-01-01')) }
    Assert-Check (-not (Add-TimingSample $h 'windows|G|Failed' 'FAIL' 5) -and -not (Add-TimingSample $h 'k' 'PASS' 0) -and -not (Add-TimingSample $h 'k' 'PASS' ([double]::NaN)) -and -not (Add-TimingSample $h 'k' 'PASS' 'abc')) 'failed, zero, NaN and text durations are not remembered'
    Assert-Check (Add-RunSample $h 'windows|G' $true 99 3) 'a complete run is remembered'
    Assert-Check (-not (Add-RunSample $h 'windows|G2' $false 99 3)) 'an incomplete run is not'
    Assert-Check (Save-TestHistory $h) 'the history is saved'
    $again = New-TestHistory $file
    Assert-Check ($again.Groups['windows|G|Step'].Count -eq 8) 'only the 8 newest samples of a key are kept'
    Assert-Check ((Get-DurationEstimate $again 'windows' 'G' 'Step').Seconds -eq 16.5 -and (Get-DurationEstimate $again 'windows' 'G' 'Step').Known) 'the estimate is the median of the kept samples'
    Assert-Check ((Get-DurationEstimate $again 'windows' 'G' 'Step').Previous -eq 20) 'the previous duration is the newest'
    $other = Get-DurationEstimate $again 'windows' 'Other' 'Step'
    Assert-Check ($null -ne $other.Seconds -and -not $other.Known) 'another mode of the same step gives an estimate that is not trusted'
    Assert-Check ($null -eq (Get-DurationEstimate $again 'linux' 'G' 'Step').Seconds) 'another platform gives no estimate'
    Assert-Check ((Get-ExpectedStepCount $again 'windows|G') -eq 3 -and $null -eq (Get-ExpectedStepCount $again 'windows|Z')) 'the expected step count comes from the last complete run'
    $json = [IO.File]::ReadAllText($file)
    $private = @($scratch, $env:USERPROFILE, $env:COMPUTERNAME, $env:USERNAME) | Where-Object { $_ }
    Assert-Check (@($private | Where-Object { $json.IndexOf($_, [StringComparison]::OrdinalIgnoreCase) -ge 0 }).Count -eq 0) 'the history holds no paths, user or machine names'
    Assert-Check (@(Get-ChildItem -LiteralPath (Split-Path -Parent $file) -Filter '*.tmp').Count -eq 0) 'the atomic write leaves no partial file'

    $first = New-TestHistory $file
    $second = New-TestHistory $file
    [void](Add-TimingSample $first 'windows|G|A' 'PASS' 3)
    [void](Add-TimingSample $second 'windows|G|B' 'PASS' 4)
    [void](Save-TestHistory $first); [void](Save-TestHistory $second)
    $merged = New-TestHistory $file
    Assert-Check ($merged.Groups.ContainsKey('windows|G|A') -and $merged.Groups.ContainsKey('windows|G|B')) 'two runs saving in turn do not erase each other'

    foreach ($content in '{{{ not json', '', '[]', '{"schema":0,"groups":{}}', '{"schema":1,"groups":{"k":[{"seconds":"x"},{"seconds":-1},{"seconds":7}]}}') {
        [IO.File]::WriteAllText($file, $content)
        $h = New-TestHistory $file
        Assert-Check ($null -ne $h -and ($h.Problem -or $h.Groups.Count)) "a damaged history degrades instead of failing: '$content'"
    }
    Assert-Check ((New-TestHistory $file).Groups['k'].Count -eq 1) 'invalid samples are dropped, valid ones kept'
    [IO.File]::WriteAllText($file, '{{{ not json')
    $h = New-TestHistory $file
    [void](Add-TimingSample $h 'windows|G|N' 'PASS' 5)
    Assert-Check ((Save-TestHistory $h) -and (New-TestHistory $file).Problem -eq '') 'a damaged history is replaced by a good one on the next save'
    $future = '{"schema":99,"groups":{}}'
    [IO.File]::WriteAllText($file, $future)
    $h = New-TestHistory $file
    [void](Add-TimingSample $h 'windows|G|N' 'PASS' 5)
    Assert-Check (-not $h.Writable -and -not (Save-TestHistory $h) -and [IO.File]::ReadAllText($file) -eq $future) 'a newer schema is read-only and left untouched'

    $big = New-TestHistory (Join-Path $scratch 'big.json')
    foreach ($i in 1..430) { [void](Add-TimingSample $big ("windows|G|S{0:000}" -f $i) 'PASS' 5 $null ([datetime]'2026-01-01').AddMinutes($i)) }
    [void](Save-TestHistory $big)
    $kept = New-TestHistory (Join-Path $scratch 'big.json')
    Assert-Check ($kept.Groups.Count -eq 400 -and $kept.Groups.ContainsKey('windows|G|S430') -and -not $kept.Groups.ContainsKey('windows|G|S001')) 'retention drops the oldest keys'

    $locked = Join-Path $scratch 'locked.json'
    $stream = [IO.File]::Open($locked, [IO.FileMode]::Create, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    try {
        $h = New-TestHistory $locked
        Assert-Check ($null -ne $h -and -not $h.Writable) 'a locked history file does not stop the run'
    } finally { $stream.Dispose() }
}

# ---- job plan
$plan = Get-JobPlan -AvailableMemoryMB 512 -CpuCount 32
Assert-Check ($plan.Jobs -eq 1) 'low memory shrinks the plan to one job'
Assert-Check ((Get-JobPlan -AvailableMemoryMB 65536 -CpuCount 32).Jobs -eq 4) 'plenty of memory and CPU is capped at 4 workers'
Assert-Check ((Get-JobPlan -AvailableMemoryMB 8192 -CpuCount 32).Jobs -eq 4 -and (Get-JobPlan -AvailableMemoryMB 6000 -CpuCount 32).Jobs -eq 2 -and (Get-JobPlan -AvailableMemoryMB 4096 -CpuCount 32).Jobs -eq 1) 'memory sets the plan between 1 and 4'
Assert-Check ((Get-JobPlan -AvailableMemoryMB 65536 -CpuCount 4).Jobs -eq 2 -and (Get-JobPlan -AvailableMemoryMB 65536 -CpuCount 1).Jobs -eq 1) 'a small CPU shrinks the plan'
Assert-Check ((Get-JobPlan -AvailableMemoryMB $null -CpuCount 32).Jobs -eq 2 -and (Get-JobPlan -AvailableMemoryMB $null -CpuCount 1).Jobs -eq 1) 'unknown memory falls back to 2 jobs, never blocks'
Assert-Check ((Get-JobPlan -RequestedJobs 3 -AvailableMemoryMB 100 -CpuCount 32).Jobs -eq 3) 'an explicit job count is honoured even with little memory'
Assert-Check ((Get-JobPlan -RequestedJobs 16 -AvailableMemoryMB 65536 -CpuCount 32).Jobs -eq 4 -and (Get-JobPlan -RequestedJobs 16 -AllowAboveCap).Jobs -eq 16) 'the agent cap holds unless it is lifted explicitly'
Assert-Check ((Get-JobPlan -EnvOverride '2' -AvailableMemoryMB 100 -CpuCount 32).Jobs -eq 2 -and (Get-JobPlan -EnvOverride 'abc' -AvailableMemoryMB 65536 -CpuCount 32).Jobs -eq 4) 'the environment override counts and a bad one is ignored'
foreach ($kind in 'ctest', 'codegen', 'script', 'worker') { Assert-Check ((Get-JobPlan -Kind $kind -AvailableMemoryMB 65536 -CpuCount 32).Jobs -eq 1) "$kind steps run one at a time" }
Assert-Check ((Get-JobPlan -Sequential -AvailableMemoryMB 65536 -CpuCount 32).Jobs -eq 1) '-Sequential means one job'
Assert-Check ((Get-JobPlan -ConcurrentSteps 4 -AvailableMemoryMB 65536 -CpuCount 32).Jobs -eq 2) 'concurrent steps share the workers'
Assert-Check ((Get-JobPlan -Kind pch -AvailableMemoryMB 8192 -CpuCount 32).Jobs -eq 2 -and (Get-JobPlan -Kind pch -AvailableMemoryMB 65536 -CpuCount 32).Jobs -eq 4) 'precompiled header jobs need more memory each'
$minimum = foreach ($memory in 0, 1, -5, $null) { foreach ($cpu in 0, 1, -3) { (Get-JobPlan -AvailableMemoryMB $memory -CpuCount $cpu).Jobs } }
Assert-Check (@($minimum | Where-Object { $_ -lt 1 -or $_ -gt 4 }).Count -eq 0) 'the plan is always between 1 and 4 jobs'
$clock = [Diagnostics.Stopwatch]::StartNew()
1..200 | ForEach-Object { [void](Get-JobPlan -AvailableMemoryMB 100 -CpuCount 32) }
Assert-Check ($clock.Elapsed.TotalSeconds -lt 5) 'planning never waits for memory'
$jobEnvironment = Get-JobEnvironment (Get-JobPlan -RequestedJobs 3)
Assert-Check ($jobEnvironment.IM2_BUILD_JOBS -eq '3' -and $jobEnvironment.CMAKE_BUILD_PARALLEL_LEVEL -eq '3' -and $jobEnvironment.CTEST_PARALLEL_LEVEL -eq '1') 'nested tools receive the plan through the environment'
$memory = Get-AvailableMemoryMB
Assert-Check ($null -eq $memory -or $memory -gt 0) 'the real memory query returns a value or null'

# ---- bounded execution
$r = Invoke-Streamed $shell @('-NoProfile', '-NonInteractive', '-Command', "Write-Output 'hello'; [Console]::Error.WriteLine('oops'); exit 3") '' 60
Assert-Check ($r.ExitCode -eq 3 -and -not $r.TimedOut -and $r.Output -match 'hello' -and $r.Output -match 'oops') 'exit code, stdout and stderr are captured'
$r = Invoke-Streamed $shell @('-NoProfile', '-NonInteractive', '-Command', 'exit 0') '' 60
Assert-Check ($r.ExitCode -eq 0 -and -not $r.TimedOut) 'exit code 0'
$r = Invoke-Streamed $shell @('-NoProfile', '-NonInteractive', '-Command', '[void][Console]::In.ReadToEnd(); "eof"') '' 60
Assert-Check ($r.Output -match 'eof' -and -not $r.TimedOut) 'standard input is closed, so a program that reads it to the end cannot hang'
$r = Invoke-Streamed (Join-Path $script:Root 'out\nonexistent\missing.exe') @() '' 5 2>$null
Assert-Check ($r.ExitCode -eq -1 -and $r.Output -match 'could not start') 'a program that cannot start reports it'
Assert-Throws { Invoke-Streamed $shell @() '' 0 } 'positive time limit' 'a zero limit is refused'

$script:Seen = 0; $script:Ticks = 0
$r = Invoke-Streamed $shell @('-NoProfile', '-NonInteractive', '-Command', '1..5000 | ForEach-Object { "line $_" }; Start-Sleep -Milliseconds 1200') '' 60 { param($l) $script:Seen++ } { $script:Ticks++ }
Assert-Check ($r.Lines.Count -eq 5000 -and $script:Seen -eq 5000 -and $r.Lines[4999] -eq 'line 5000') 'every line arrives, in order, through the callback'
Assert-Check ($script:Ticks -ge 1) 'the tick callback runs while the program is alive'

$started = [Diagnostics.Stopwatch]::StartNew()
$command = '$p = Start-Process -PassThru -WindowStyle Hidden -FilePath "' + $shell + '" -ArgumentList ''-NoProfile'',''-Command'',''Start-Sleep 90''; "grandchild=$($p.Id)"; Start-Sleep 90'
$r = Invoke-Streamed $shell @('-NoProfile', '-NonInteractive', '-Command', $command) '' 8
$grandchild = if ($r.Output -match 'grandchild=(\d+)') { [int]$Matches[1] } else { 0 }
Assert-Check ($r.TimedOut -and $r.ExitCode -eq -1 -and $started.Elapsed.TotalSeconds -lt 30) 'a program past its limit is stopped and reported as timed out'
Assert-Check ($grandchild -gt 0) 'the timed-out program had started a child'
Start-Sleep -Milliseconds 500
$alive = if ($grandchild) { [bool](Get-Process -Id $grandchild -ErrorAction SilentlyContinue) } else { $false }
if ($alive) { Stop-Process -Id $grandchild -Force -ErrorAction SilentlyContinue }
Assert-Check (-not $alive) 'the whole process tree of a timed-out program is stopped'

# ---- owned processes: a descendant whose parent already ended is stopped with it, and the files are released
Use-Scratch {
    param($scratch)
    $folder = Join-Path $scratch ('owned espa' + [char]0x00E7 + 'o ' + [char]0x00E9)
    $owner = Join-Path $folder 'owner script.ps1'
    Write-TestFile $owner ('param([string]$Text)' + "`n" +
        '$p = Start-Process -PassThru -WindowStyle Hidden -FilePath (Get-Process -Id $PID).Path -ArgumentList ''-NoProfile'',''-Command'',''Start-Sleep 90''' + "`n" +
        '"orphan=$($p.Id) length=$($Text.Length) last=$([int]$Text[-1])"')
    $out = Join-Path $folder 'out log.txt'
    $err = Join-Path $folder 'err log.txt'
    $orphan = 0
    try {
        $owned = Start-OwnedProcess $shell @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $owner, ('a b ' + [char]0x00FC)) $folder $out $err
        $clock = [Diagnostics.Stopwatch]::StartNew()
        while (-not (Test-OwnedProcessExited $owned) -and $clock.Elapsed.TotalSeconds -lt 60) { Start-Sleep -Milliseconds 100 }
        Assert-Check ((Test-OwnedProcessExited $owned) -and (Get-OwnedProcessExitCode $owned) -eq 0) 'the owned program ran and exited 0'
        $text = [IO.File]::ReadAllText($out)
        if ($text -match 'orphan=(\d+)') { $orphan = [int]$Matches[1] }
        Assert-Check ($text -match 'length=5 last=252') "arguments with spaces and accents reach the owned program intact: $text"
        if ($env:OS -eq 'Windows_NT') {
            Assert-Check ($orphan -gt 0 -and [bool](Get-Process -Id $orphan -ErrorAction SilentlyContinue)) 'the descendant outlives its parent, the case taskkill /T cannot follow'
            Assert-Check ($owned.Job.ActiveProcesses -ge 1) 'the descendant is in the job'
        }
        $stopClock = [Diagnostics.Stopwatch]::StartNew()
        $left = @(Stop-OwnedProcess $owned 10)
        Assert-Check ($left.Count -eq 0 -and $stopClock.Elapsed.TotalSeconds -lt 15) 'stopping the owned program ends every descendant within the limit'
        Start-Sleep -Milliseconds 300
        if ($env:OS -eq 'Windows_NT') { Assert-Check (-not (Get-Process -Id $orphan -ErrorAction SilentlyContinue)) 'the orphaned descendant is gone' }
        Remove-Item -LiteralPath $out, $err -Force -ErrorAction SilentlyContinue
        Assert-Check (-not (Test-Path -LiteralPath $out) -and -not (Test-Path -LiteralPath $err)) 'the output files are released'

        $sleeper = Start-OwnedProcess $shell @('-NoProfile', '-NonInteractive', '-Command', 'Start-Sleep 90') $folder $out $err
        Start-Sleep -Milliseconds 500
        Assert-Check (-not (Test-OwnedProcessExited $sleeper)) 'a running owned program is still running'
        $stopClock = [Diagnostics.Stopwatch]::StartNew()
        $left = @(Stop-OwnedProcess $sleeper 10)
        Assert-Check ($left.Count -eq 0 -and $stopClock.Elapsed.TotalSeconds -lt 15) 'a running owned program is stopped within the limit'

        # The folder is the current directory of the whole job: it must be removable as soon as the stop returns.
        $orphaning = '$null = Start-Process -PassThru -WindowStyle Hidden -FilePath (Get-Process -Id $PID).Path -ArgumentList ''-NoProfile'',''-Command'',''Start-Sleep 90''; Start-Sleep 90'
        foreach ($attempt in 1..3) {
            $busy = Join-Path $scratch "busy $attempt"
            [void][IO.Directory]::CreateDirectory($busy)
            $held = Start-OwnedProcess $shell @('-NoProfile', '-NonInteractive', '-Command', $orphaning) $busy $out $err
            $clock = [Diagnostics.Stopwatch]::StartNew()
            if ($env:OS -eq 'Windows_NT') { while ($held.Job.ActiveProcesses -lt 2 -and $clock.Elapsed.TotalSeconds -lt 30) { Start-Sleep -Milliseconds 100 } }
            $left = @(Stop-OwnedProcess $held 10)
            $removal = try { [IO.Directory]::Delete($busy); '' } catch { $_.Exception.Message }
            Assert-Check ($left.Count -eq 0 -and -not $removal) "the working folder is free once the job is stopped (attempt $attempt) $removal"
        }
    } finally {
        $still = if ($orphan) { Get-Process -Id $orphan -ErrorAction SilentlyContinue } else { $null }
        if ($still -and $still.Path -eq $shell) { Stop-Process -Id $orphan -Force -ErrorAction SilentlyContinue }
    }
}
Assert-Check ($script:LiveStreams.Count -eq 0) 'no stream is left registered'

Use-Scratch {
    param($scratch)
    $folder = Join-Path $scratch ('pasta com espa' + [char]0x00E7 + 'os ' + [char]0x00E3 + 'o')
    $scriptPath = Join-Path $folder 'args test.ps1'
    Write-TestFile $scriptPath 'param([string]$a, [string]$b) "A=[$($a.Length)] B=[$($b.Length)] DIR=[$((Split-Path -Leaf $PWD).Length)]"'
    $r = Invoke-Streamed $shell @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $scriptPath, 'a b', 'c"d') $folder 60
    Assert-Check ($r.ExitCode -eq 0 -and $r.Output -match 'A=\[3\] B=\[3\] DIR=\[\d+\]') "paths and arguments with spaces, accents and quotes pass intact: $($r.Output)"
    Assert-Check ((ConvertTo-ArgumentString @('a b', 'x', '')) -eq '"a b" x ""') 'argument quoting'
    Assert-Check ((ConvertTo-ArgumentString @('c"d')) -eq '"c\"d"' -and (ConvertTo-ArgumentString @('C:\dir with space\')) -eq '"C:\dir with space\\"') 'quotes and trailing backslashes are escaped'
}

# ---- tools\test.ps1 itself
$testScript = Join-Path $script:Tools 'test.ps1'
$bad = Invoke-Streamed $shell @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $testScript, '-Group', 'Nope') $script:Root 60
Assert-Check ($bad.ExitCode -eq 2 -and $bad.Output -match 'Unknown test group') 'an unknown group exits 2'
$list = Invoke-Streamed $shell @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $testScript, '-ListGroups') $script:Root 60
Assert-Check ($list.ExitCode -eq 0 -and $list.Output -match 'BuildTestReleaseHardening') '-ListGroups lists the new group and exits 0'
$planned = Invoke-Streamed $shell @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $testScript, '-Group', 'BuildTestReleaseHardening', '-Plan') $script:Root 90
$steps = @($planned.Lines | Where-Object { $_ -cmatch '^PLAN\|' })
Assert-Check ($planned.ExitCode -eq 0 -and $steps.Count -ge 7) "the plan lists the steps of the group without running them ($($steps.Count))"
Assert-Check (($planned.Output -match 'Runtime workflow') -and ($planned.Output -match 'Release hardening') -and ($planned.Output -match 'Test runner')) 'the plan names the hardening scripts'
Assert-Check (-not ($planned.Output -match '(?m)^(RUNNING|== )')) 'a plan pass runs nothing'

Complete-Tests 'test_runner_tests'
