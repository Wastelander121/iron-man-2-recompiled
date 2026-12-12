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

function Initialize-OwnedProcessType {
    if ('Im2OwnedProcess' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public sealed class Im2OwnedProcess : IDisposable {
    [StructLayout(LayoutKind.Sequential)]
    struct SECURITY_ATTRIBUTES { public int nLength; public IntPtr lpSecurityDescriptor; public int bInheritHandle; }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct STARTUPINFO {
        public int cb; public string lpReserved; public string lpDesktop; public string lpTitle;
        public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute;
        public uint dwFlags; public short wShowWindow; public short cbReserved2; public IntPtr lpReserved2;
        public IntPtr hStdInput, hStdOutput, hStdError;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct PROCESS_INFORMATION { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }
    [StructLayout(LayoutKind.Sequential)]
    struct BASIC_LIMIT {
        public long PerProcessUserTimeLimit, PerJobUserTimeLimit; public uint LimitFlags;
        public UIntPtr MinimumWorkingSetSize, MaximumWorkingSetSize; public uint ActiveProcessLimit;
        public UIntPtr Affinity; public uint PriorityClass, SchedulingClass;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct IO_COUNTERS { public ulong Reads, Writes, Others, ReadBytes, WriteBytes, OtherBytes; }
    [StructLayout(LayoutKind.Sequential)]
    struct EXTENDED_LIMIT {
        public BASIC_LIMIT Basic; public IO_COUNTERS Io;
        public UIntPtr ProcessMemoryLimit, JobMemoryLimit, PeakProcessMemoryUsed, PeakJobMemoryUsed;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct BASIC_ACCOUNTING {
        public long TotalUserTime, TotalKernelTime, ThisPeriodTotalUserTime, ThisPeriodTotalKernelTime;
        public uint TotalPageFaultCount, TotalProcesses, ActiveProcesses, TotalTerminatedProcesses;
    }

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateJobObjectW(IntPtr attributes, string name);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool SetInformationJobObject(IntPtr job, int infoClass, ref EXTENDED_LIMIT info, int length);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool QueryInformationJobObject(IntPtr job, int infoClass, out BASIC_ACCOUNTING info, int length, IntPtr returned);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool QueryInformationJobObject(IntPtr job, int infoClass, IntPtr info, int length, IntPtr returned);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool TerminateJobObject(IntPtr job, uint code);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool TerminateProcess(IntPtr process, uint code);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateFileW(string name, uint access, uint share, ref SECURITY_ATTRIBUTES sa, uint disposition, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool CreateProcessW(string application, StringBuilder commandLine, IntPtr processAttributes, IntPtr threadAttributes,
                                      bool inheritHandles, uint flags, IntPtr environment, string directory, ref STARTUPINFO startup,
                                      out PROCESS_INFORMATION info);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern uint ResumeThread(IntPtr thread);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern uint WaitForSingleObject(IntPtr handle, uint milliseconds);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool GetExitCodeProcess(IntPtr process, out uint code);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern IntPtr OpenProcess(uint access, bool inherit, int id);

    IntPtr job, process;
    public int Id { get; private set; }

    static IntPtr OpenStandardHandle(string path, bool write, ref SECURITY_ATTRIBUTES inheritable) {
        // GENERIC_READ or GENERIC_WRITE; shared read, write and delete; OPEN_EXISTING or CREATE_ALWAYS.
        IntPtr handle = CreateFileW(path, write ? 0x40000000u : 0x80000000u, 7, ref inheritable, write ? 2u : 3u, 0, IntPtr.Zero);
        if (handle == new IntPtr(-1)) throw new Win32Exception(Marshal.GetLastWin32Error(), "cannot open " + path);
        return handle;
    }

    // Started suspended and placed in a kill-on-close job before it runs, so no descendant can be created outside the job.
    public static Im2OwnedProcess Start(string file, string arguments, string directory, string stdoutPath, string stderrPath) {
        var owned = new Im2OwnedProcess();
        IntPtr input = IntPtr.Zero, output = IntPtr.Zero, error = IntPtr.Zero;
        try {
            owned.job = CreateJobObjectW(IntPtr.Zero, null);
            if (owned.job == IntPtr.Zero) throw new Win32Exception();
            var limits = new EXTENDED_LIMIT();
            limits.Basic.LimitFlags = 0x2000;  // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
            if (!SetInformationJobObject(owned.job, 9, ref limits, Marshal.SizeOf(typeof(EXTENDED_LIMIT)))) throw new Win32Exception();
            var inheritable = new SECURITY_ATTRIBUTES();
            inheritable.nLength = Marshal.SizeOf(typeof(SECURITY_ATTRIBUTES));
            inheritable.bInheritHandle = 1;
            input = OpenStandardHandle("NUL", false, ref inheritable);
            output = OpenStandardHandle(stdoutPath, true, ref inheritable);
            error = OpenStandardHandle(stderrPath, true, ref inheritable);
            var startup = new STARTUPINFO();
            startup.cb = Marshal.SizeOf(typeof(STARTUPINFO));
            startup.dwFlags = 0x100;  // STARTF_USESTDHANDLES
            startup.hStdInput = input; startup.hStdOutput = output; startup.hStdError = error;
            var command = new StringBuilder("\"" + file + "\" " + arguments);
            PROCESS_INFORMATION info;
            // CREATE_SUSPENDED | CREATE_NO_WINDOW
            if (!CreateProcessW(file, command, IntPtr.Zero, IntPtr.Zero, true, 0x08000004, IntPtr.Zero, directory, ref startup, out info)) {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "cannot start " + file);
            }
            owned.process = info.hProcess;
            owned.Id = info.dwProcessId;
            if (!AssignProcessToJobObject(owned.job, info.hProcess)) {
                var failure = new Win32Exception();
                TerminateProcess(info.hProcess, 1);
                CloseHandle(info.hThread);
                throw failure;
            }
            ResumeThread(info.hThread);
            CloseHandle(info.hThread);
            return owned;
        } catch {
            owned.Dispose();
            throw;
        } finally {
            foreach (IntPtr handle in new[] { input, output, error }) { if (handle != IntPtr.Zero) CloseHandle(handle); }
        }
    }

    public bool HasExited { get { return WaitForSingleObject(process, 0) == 0; } }
    public bool WaitForExit(int milliseconds) { return WaitForSingleObject(process, (uint)Math.Max(0, milliseconds)) == 0; }
    public int ExitCode {
        get {
            uint code;
            if (!GetExitCodeProcess(process, out code)) throw new Win32Exception();
            return unchecked((int)code);
        }
    }
    public int ActiveProcesses {
        get {
            BASIC_ACCOUNTING info;
            if (!QueryInformationJobObject(job, 1, out info, Marshal.SizeOf(typeof(BASIC_ACCOUNTING)), IntPtr.Zero)) throw new Win32Exception();
            return (int)info.ActiveProcesses;
        }
    }
    public int[] ProcessIds() {
        const int capacity = 1024;
        int size = 8 + IntPtr.Size * capacity;
        IntPtr buffer = Marshal.AllocHGlobal(size);
        try {
            if (!QueryInformationJobObject(job, 3, buffer, size, IntPtr.Zero)) throw new Win32Exception();
            int count = Math.Min(capacity, Marshal.ReadInt32(buffer, 4));
            var ids = new int[count];
            for (int i = 0; i < count; ++i) ids[i] = (int)Marshal.ReadIntPtr(buffer, 8 + i * IntPtr.Size).ToInt64();
            return ids;
        } finally {
            Marshal.FreeHGlobal(buffer);
        }
    }

    // Ends every process of the job and waits at most the limit; the IDs still alive are returned. A process leaves the
    // job's count before its handles, its current directory among them, are closed: only its signaled object says they are.
    public int[] Stop(int milliseconds) {
        var clock = Stopwatch.StartNew();
        var members = new Dictionary<int, IntPtr>();
        try {
            foreach (int id in ProcessIds()) {
                IntPtr handle = OpenProcess(0x00100000, false, id);  // SYNCHRONIZE
                if (handle != IntPtr.Zero) members[id] = handle;
                else if (Marshal.GetLastWin32Error() != 87) throw new Win32Exception();  // 87: already gone
            }
            if (ActiveProcesses > 0) TerminateJobObject(job, 1);
            while (ActiveProcesses > 0 && clock.ElapsedMilliseconds < milliseconds) Thread.Sleep(50);
            var alive = new List<int>(ActiveProcesses > 0 ? ProcessIds() : new int[0]);
            foreach (var member in members) {
                int remaining = (int)Math.Max(0, milliseconds - clock.ElapsedMilliseconds);
                if (WaitForSingleObject(member.Value, (uint)remaining) != 0 && !alive.Contains(member.Key)) alive.Add(member.Key);
            }
            if (!WaitForExit((int)Math.Max(0, milliseconds - clock.ElapsedMilliseconds)) && !alive.Contains(Id)) alive.Add(Id);
            return alive.ToArray();
        } finally {
            foreach (IntPtr handle in members.Values) CloseHandle(handle);
        }
    }

    public void Dispose() {
        if (process != IntPtr.Zero) { CloseHandle(process); process = IntPtr.Zero; }
        if (job != IntPtr.Zero) { CloseHandle(job); job = IntPtr.Zero; }
    }
}
'@ -ErrorAction Stop
}

# A program and every process it starts, owned by this run, with standard input closed and the output in two files. On
# Windows they share a job object: taskkill /T follows parent IDs, which misses what Git's msys bash forks once a parent ended.
function Start-OwnedProcess([string]$File, [string[]]$Arguments, [string]$WorkingDirectory, [string]$StdoutPath, [string]$StderrPath) {
    $argumentText = ConvertTo-ArgumentString $Arguments
    if ($env:OS -eq 'Windows_NT') {
        Initialize-OwnedProcessType
        return [pscustomobject]@{ Job = [Im2OwnedProcess]::Start($File, $argumentText, $WorkingDirectory, $StdoutPath, $StderrPath); Process = $null }
    }
    $process = Start-Process -FilePath $File -ArgumentList $argumentText -WorkingDirectory $WorkingDirectory -PassThru `
        -RedirectStandardInput '/dev/null' -RedirectStandardOutput $StdoutPath -RedirectStandardError $StderrPath
    $null = $process.Handle
    return [pscustomobject]@{ Job = $null; Process = $process }
}

function Test-OwnedProcessExited($Owned) {
    if ($Owned.Job) { return $Owned.Job.HasExited }
    return $Owned.Process.HasExited
}

function Get-OwnedProcessExitCode($Owned) {
    if ($Owned.Job) { return $Owned.Job.ExitCode }
    return $Owned.Process.ExitCode
}

# Stops whatever is left of the program and its descendants, waits at most $Seconds and releases the handles. Returns the
# process IDs still alive, so the caller can fail on them.
function Stop-OwnedProcess($Owned, [int]$Seconds = 10) {
    if (-not $Owned) { return @() }
    if ($Owned.Job) {
        try { return @($Owned.Job.Stop($Seconds * 1000)) } finally { $Owned.Job.Dispose() }
    }
    $process = $Owned.Process
    try {
        if (-not $process.HasExited) { try { $process.Kill($true) } catch { $null = $_ } }
        if ($process.WaitForExit($Seconds * 1000)) { return @() }
        return @($process.Id)
    } finally {
        $process.Dispose()
    }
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
