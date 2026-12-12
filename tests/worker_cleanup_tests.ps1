# The failure paths of the Worker script tests' lifecycle: nothing is left running or on disk, and a cleanup that cannot
# finish is an error. Only its own temporary folders and processes are touched.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$script:Failures = 0
$script:Checks = 0

function Check([bool]$condition, [string]$what) {
    $script:Checks++
    if (-not $condition) {
        $script:Failures++
        Write-Host "FAIL $what" -ForegroundColor Red
    }
}

function Get-Refusal([scriptblock]$action) {
    try { & $action; return '' } catch { return "$_" }
}

. (Join-Path $PSScriptRoot 'worker_test_support.ps1')

$prefix = 'im2-worker-cleanup-tests'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$node = (Get-Command node -ErrorAction Stop).Source
$root = New-OwnTestRoot $prefix
try {
    Check ((Get-Refusal { Remove-OwnTestRoot $repo $prefix }) -match 'unsafe test folder') 'the repository is never removed'
    Check ((Get-Refusal { Remove-OwnTestRoot (Get-TempRoot) $prefix }) -match 'unsafe test folder') 'the temporary folder itself is never removed'

    $held = New-OwnTestRoot $prefix
    $stream = [IO.File]::Open((Join-Path $held 'held.txt'), 'CreateNew', 'Write', 'None')
    try {
        if ($env:OS -eq 'Windows_NT') {
            Check ((Get-Refusal { Remove-OwnTestRoot $held $prefix }) -ne '') 'a folder with an open file is reported as not removed'
        }
    } finally {
        $stream.Dispose()
        Remove-OwnTestRoot $held $prefix
    }
    Check (-not (Test-Path -LiteralPath $held)) 'the folder is gone once the file is closed'

    $stubbornFile = Join-Path $root 'stubborn.js'
    Set-Content -LiteralPath $stubbornFile -Encoding ASCII -Value @(
        "process.stdout.write('LISTENING 1\n');",
        'setTimeout(() => process.exit(0), 60000);')
    $stubborn = Start-LoopbackService $node $stubbornFile
    $stubbornId = $stubborn.Process.Id
    Check ((Get-Refusal { Stop-LoopbackService $stubborn.Process }) -match 'did not stop') 'a service that ignores the end of its input is an error'
    Check ($null -eq (Get-Process -Id $stubbornId -ErrorAction SilentlyContinue)) 'and it is not left running'

    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = (Get-Process -Id $PID).Path
    $info.Arguments = "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$(Join-Path $PSScriptRoot 'worker_script_tests.ps1')`" -FailAfterStart"
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $child = [Diagnostics.Process]::Start($info)
    $childId = $child.Id
    $out = $child.StandardOutput.ReadToEndAsync()
    $err = $child.StandardError.ReadToEndAsync()
    if (-not $child.WaitForExit(90000)) { Stop-ProcessTree $child }
    $code = $child.ExitCode
    $output = $out.Result + $err.Result
    $child.Dispose()
    Check ($code -ne 0 -and $output -match 'injected failure') "a failure after the services started fails the run ($code): $output"
    $ids = @([regex]::Matches($output, 'service pid ([0-9]+)') | ForEach-Object { [int]$_.Groups[1].Value })
    Check ($ids.Count -eq 5) "five services had started ($($ids.Count))"
    Check (@($ids | Where-Object { Get-Process -Id $_ -ErrorAction SilentlyContinue }).Count -eq 0) 'no service is left running'
    Check (@(Get-ChildItem -LiteralPath (Get-TempRoot) -Filter "im2-worker-script-tests-$childId-*").Count -eq 0) 'no folder of that run is left'
} finally {
    Remove-OwnTestRoot $root $prefix
}

Write-Host "worker cleanup: $($script:Checks) checks, $($script:Failures) failures"
if ($script:Failures -ne 0) { exit 1 }
Write-Host "worker cleanup: passed ($($script:Checks) checks)"
exit 0
