# Process and temporary folder lifecycle of the Worker script tests. Windows PowerShell 5.1 and PowerShell 7.

function Get-TempRoot {
    return [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\', '/')
}

function Assert-OwnTestRoot([string]$root, [string]$prefix) {
    $full = [IO.Path]::GetFullPath($root)
    if ((Split-Path -Parent $full).TrimEnd('\', '/') -ne (Get-TempRoot) -or (Split-Path -Leaf $full) -notlike "$prefix-*") {
        throw "unsafe test folder $root"
    }
    return $full
}

function New-OwnTestRoot([string]$prefix) {
    $root = Join-Path (Get-TempRoot) "$prefix-$PID-$([Guid]::NewGuid().ToString('N'))"
    $root = Assert-OwnTestRoot $root $prefix
    $null = New-Item -ItemType Directory -Path $root
    return $root
}

function Remove-OwnTestRoot([string]$root, [string]$prefix) {
    $full = Assert-OwnTestRoot $root $prefix
    if (-not (Test-Path -LiteralPath $full)) { return }
    $items = @(Get-Item -LiteralPath $full -Force) + @(Get-ChildItem -LiteralPath $full -Recurse -Force)
    if ($items | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }) {
        throw "refusing to remove ${full}: it holds a link"
    }
    Remove-Item -LiteralPath $full -Recurse -Force -ErrorAction Stop
    if (Test-Path -LiteralPath $full) { throw "$full is still there" }
}

# Process.Kill($true) does not exist in Windows PowerShell 5.1.
function Stop-ProcessTree($process) {
    if (-not $process.HasExited) {
        # A process that exits first makes taskkill write to stderr, which Windows PowerShell 5.1 turns into an error.
        try {
            if ($env:OS -eq 'Windows_NT') { $null = & taskkill.exe /F /T /PID $process.Id 2>&1 } else { $process.Kill($true) }
        } catch { }
    }
    if (-not $process.WaitForExit(10000)) { throw "process $($process.Id) did not stop" }
}

# The script must print "LISTENING <port>" and exit when its standard input ends.
function Start-LoopbackService([string]$node, [string]$script, [hashtable]$environment = @{}) {
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $node
    $info.Arguments = "`"$script`""
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    foreach ($key in $environment.Keys) { $info.EnvironmentVariables[$key] = [string]$environment[$key] }
    $process = [Diagnostics.Process]::Start($info)
    $line = $process.StandardOutput.ReadLineAsync()
    if ($line.Wait(10000) -and $line.Result -match '^LISTENING ([0-9]+)$') {
        return @{ Url = "http://127.0.0.1:$($Matches[1])"; Process = $process }
    }
    Stop-ProcessTree $process
    $process.Dispose()
    throw 'the test service did not start'
}

# Throws when the service had to be killed; it is gone either way.
function Stop-LoopbackService($process) {
    $id = $process.Id
    try {
        try { $process.StandardInput.BaseStream.Close() } catch [IO.IOException] { }
        if (-not $process.WaitForExit(5000)) {
            Stop-ProcessTree $process
            throw "the test service $id did not stop when its input ended"
        }
        $process.StandardOutput.Close()
    } finally {
        $process.Dispose()
    }
}
