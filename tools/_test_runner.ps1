# Process execution with real-time limits, live progress and job planning for tools\test.ps1.
# Works in Windows PowerShell 5.1 and PowerShell 7. Requires _progress.ps1 when a progress reporter is given.

# The most workers any agent may use (AGENTS.md); nested tools inherit it through the environment.
$script:AgentWorkerCap = 4
$script:LiveStreams = New-Object System.Collections.Generic.List[object]

function ConvertTo-ArgumentString([string[]]$Arguments) {
    ($Arguments | ForEach-Object {
        if ($_ -match '[\s"]' -or $_ -eq '') { '"' + ($_ -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"' } else { $_ }
    }) -join ' '
}

# Stops a process and its children; Process.Kill($true) does not exist in Windows PowerShell 5.1.
function Stop-ProcessTree([System.Diagnostics.Process]$Process) {
    if (-not $Process) { return }
    try {
        if ($Process.HasExited) { return }
        if ($env:OS -eq 'Windows_NT') { & "$env:SystemRoot\System32\taskkill.exe" /PID $Process.Id /T /F *> $null }
        else { $Process.Kill() }
    } catch { $null = $_ }
    try { [void]$Process.WaitForExit(5000) } catch { $null = $_ }
}

function Stop-LiveStreams {
    foreach ($stream in $script:LiveStreams.ToArray()) { Stop-ProcessTree $stream.Process }
    $script:LiveStreams.Clear()
}

# Starts a program with stdout and stderr read line by line without blocking. Environment: variables set for the child only.
function Start-Streamed([string]$File, [string[]]$Arguments = @(), [string]$WorkingDirectory = '', [hashtable]$Environment = @{}) {
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $File
    if ($WorkingDirectory) { $info.WorkingDirectory = $WorkingDirectory }
    $info.Arguments = ConvertTo-ArgumentString $Arguments
    $info.UseShellExecute = $false
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.CreateNoWindow = $true
    $info.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $info.StandardErrorEncoding = [System.Text.Encoding]::UTF8
    foreach ($name in $Environment.Keys) { $info.EnvironmentVariables[$name] = [string]$Environment[$name] }
    $stream = [pscustomobject]@{ Process = $null; Readers = @(); Pending = @($null, $null)
                                 Lines = (New-Object System.Collections.Generic.List[string]); StartError = '' }
    try {
        $stream.Process = [System.Diagnostics.Process]::Start($info)
        $stream.Process.StandardInput.Close()
    } catch {
        $stream.StartError = "could not start ${File}: $($_.Exception.Message)"
        $stream.Lines.Add($stream.StartError)
        return $stream
    }
    $stream.Readers = @($stream.Process.StandardOutput, $stream.Process.StandardError)
    $stream.Pending = @($stream.Readers[0].ReadLineAsync(), $stream.Readers[1].ReadLineAsync())
    $script:LiveStreams.Add($stream)
    return $stream
}

# Takes the lines that have arrived and hands each to $OnLine; false once both streams have ended.
function Read-Streamed($Stream, [scriptblock]$OnLine) {
    foreach ($slot in 0, 1) {
        for ($count = 0; $count -lt 500 -and $Stream.Pending[$slot] -and $Stream.Pending[$slot].IsCompleted; $count++) {
            $line = $Stream.Pending[$slot].Result
            if ($null -eq $line) { $Stream.Pending[$slot] = $null; break }
            $Stream.Pending[$slot] = $Stream.Readers[$slot].ReadLineAsync()
            $Stream.Lines.Add($line)
            if ($OnLine) { & $OnLine $line }
        }
    }
    return [bool]($Stream.Pending[0] -or $Stream.Pending[1])
}

# Runs a program for at most $Seconds of real time. Lines go to $OnLine as they arrive; $OnTick runs about twice a second.
# Returns ExitCode (-1 when it could not start or timed out), TimedOut, Lines and Output. Only this process tree is stopped.
function Invoke-Streamed([string]$File, [string[]]$Arguments = @(), [string]$WorkingDirectory = '', [int]$Seconds = 120,
                         [scriptblock]$OnLine = $null, [scriptblock]$OnTick = $null, [hashtable]$Environment = @{}) {
    if ($Seconds -le 0) { throw 'A command needs a positive time limit.' }
    $stream = Start-Streamed $File $Arguments $WorkingDirectory $Environment
    if (-not $stream.Process) { return [pscustomobject]@{ ExitCode = -1; TimedOut = $false; Lines = $stream.Lines.ToArray(); Output = $stream.StartError } }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $timedOut = $false
    try {
        while ($true) {
            $more = Read-Streamed $stream $OnLine
            if (-not $more) { break }
            if ($clock.Elapsed.TotalSeconds -ge $Seconds) { $timedOut = $true; break }
            $active = @($stream.Pending | Where-Object { $_ })
            $null = [System.Threading.Tasks.Task]::WaitAny([System.Threading.Tasks.Task[]]$active, 250)
            if ($OnTick) { & $OnTick }
        }
        if ($timedOut) {
            Stop-ProcessTree $stream.Process
            [void](Read-Streamed $stream $OnLine)
        } elseif (-not $stream.Process.WaitForExit([Math]::Max(1000, [int](($Seconds - $clock.Elapsed.TotalSeconds) * 1000)))) {
            $timedOut = $true
            Stop-ProcessTree $stream.Process
        }
        if (-not $timedOut) { $stream.Process.WaitForExit() }
        $code = if ($timedOut) { -1 } else { $stream.Process.ExitCode }
        return [pscustomobject]@{ ExitCode = $code; TimedOut = $timedOut; Lines = $stream.Lines.ToArray(); Output = ($stream.Lines -join "`n") }
    } finally {
        Stop-ProcessTree $stream.Process
        [void]$script:LiveStreams.Remove($stream)
        $stream.Process.Dispose()
    }
}

# ---- job planning

$script:PchJobMB = 2560   # a job that builds or uses a large precompiled header

# Sizes a plan on top of Get-BuildJobLimit (build-common.ps1), which owns the explicit overrides and the memory policy:
# the agent worker cap, one job for steps that cannot run in parallel, the CPU shared among concurrent steps and the larger
# memory of precompiled-header jobs. Memory and CPU only size the plan: it is never refused, never waits, and shrinks to one job.
function Get-JobPlan(
    [int]$RequestedJobs = 0, [string]$EnvOverride = '', $AvailableMemoryMB = $null, [int]$CpuCount = 0,
    [string]$Kind = 'compile', [switch]$Sequential, [int]$ConcurrentSteps = 1, [switch]$AllowAboveCap
) {
    $cap = if ($AllowAboveCap) { [int]::MaxValue } else { $script:AgentWorkerCap }
    $result = { param($jobs, $source, $cpus) [pscustomobject]@{ Jobs = [int][Math]::Max(1, $jobs); Source = $source; Kind = $Kind; CpuCount = $cpus; AvailableMemoryMB = $AvailableMemoryMB } }
    if ($CpuCount -le 0) { $CpuCount = [Math]::Max(1, [Environment]::ProcessorCount) }
    if ($Sequential) { return & $result 1 'sequential' $CpuCount }
    if ($Kind -in 'ctest', 'codegen', 'script', 'worker') { return & $result 1 "$Kind-serial" $CpuCount }
    $base = Get-BuildJobLimit -RequestedJobs $RequestedJobs -AvailableMemoryMB $AvailableMemoryMB -CpuCount $CpuCount -EnvOverride $EnvOverride
    $jobs = $base.Jobs
    if ($base.Source -in 'memory-aware', 'fallback') {
        if ($Kind -eq 'pch' -and $null -ne $AvailableMemoryMB) {
            $jobs = [Math]::Min($jobs, [int][Math]::Floor(([double]$AvailableMemoryMB - $script:ReserveMemoryMB) / $script:PchJobMB))
        }
        $jobs = [int][Math]::Floor($jobs / [Math]::Max(1, $ConcurrentSteps))
    }
    return & $result ([Math]::Min($cap, $jobs)) $base.Source $CpuCount
}

# Environment for a nested tool, so that CMake, Ninja and CTest started below it do not each take every core.
function Get-JobEnvironment($Plan) {
    return @{
        IM2_BUILD_JOBS = "$($Plan.Jobs)"
        CMAKE_BUILD_PARALLEL_LEVEL = "$($Plan.Jobs)"
        CTEST_PARALLEL_LEVEL = '1'
    }
}
