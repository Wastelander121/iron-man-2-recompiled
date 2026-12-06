[CmdletBinding()]
param(
    # Check: validates the Worker's configuration and entry point only; nothing is run.
    # DryRun: also asks wrangler to bundle the Worker without publishing it (`wrangler deploy --dry-run`).
    [ValidateSet('Check', 'DryRun')]
    [string]$Mode = 'Check',
    [string]$WorkerDir,
    # A wrangler to use instead of the local, global or npx --no-install one. Used by the tests with a stand-in.
    [string]$WranglerPath,
    [int]$TimeoutSeconds = 120
)

# This script never publishes: it has no deploy mode, creates and changes no Cloudflare resources, runs no remote
# migration, and sets no secret. Publishing is a manual step, see docs/bug-reports.md.

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
if (-not $WorkerDir) { $WorkerDir = Join-Path $Root 'server/iron-man-2-bug-reports' }
$WorkerDir = [IO.Path]::GetFullPath($WorkerDir)

function Stop-Worker([string]$Message, [int]$Code = 1) {
    [Console]::Error.WriteLine("worker: $Message")
    exit $Code
}

function Test-WorkerConfiguration([string]$Dir) {
    if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { Stop-Worker "Worker folder not found: $Dir" }
    $config = Join-Path $Dir 'wrangler.toml'
    if (-not (Test-Path -LiteralPath $config -PathType Leaf)) { Stop-Worker 'wrangler.toml is missing' }
    $text = Get-Content -LiteralPath $config -Raw

    if ($text -notmatch '(?m)^\s*name\s*=\s*"iron-man-2-bug-reports"\s*$') { Stop-Worker 'wrangler.toml does not name the Iron Man 2 Worker (iron-man-2-bug-reports)' }
    if ($text -match '(?im)^\s*name\s*=\s*"[^"]*(tmnt|dragon|turtles)[^"]*"') { Stop-Worker 'wrangler.toml names another game''s Worker' }
    $main = [regex]::Match($text, '(?m)^\s*main\s*=\s*"([^"]+)"\s*$')
    if (-not $main.Success) { Stop-Worker 'wrangler.toml has no main entry' }
    $entry = [IO.Path]::GetFullPath((Join-Path $Dir $main.Groups[1].Value))
    if (-not $entry.StartsWith($Dir + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) { Stop-Worker 'the Worker entry is outside the Worker folder' }
    if (-not (Test-Path -LiteralPath $entry -PathType Leaf)) { Stop-Worker "the Worker entry does not exist: $($main.Groups[1].Value)" }
    if ($text -notmatch '(?s)\[\[durable_objects\.bindings\]\]\s*name\s*=\s*"REPORTS"\s*class_name\s*=\s*"IronMan2Reports"') { Stop-Worker 'the REPORTS Durable Object binding is missing' }
    if ($text -notmatch '(?s)\[\[migrations\]\]\s*tag\s*=\s*"v1"\s*new_sqlite_classes\s*=\s*\["IronMan2Reports"\]') { Stop-Worker 'the Durable Object migration v1 is missing or was changed' }
    if ($text -match '(?im)^\s*(ADMIN_TOKEN|[A-Z_]*(SECRET|API_TOKEN|PASSWORD))\s*=') { Stop-Worker 'wrangler.toml holds a secret value; secrets are set with wrangler, never in the file' }
    if ($text -match '(?im)^\s*(account_id|routes?|zone_id)\s*=') { Stop-Worker 'wrangler.toml names an account or a route; the address is chosen when publishing by hand' }
    if ($text -match '(?im)^\s*workers_dev\s*=\s*true') { Stop-Worker 'workers_dev must stay off' }

    $export = Select-String -LiteralPath $entry -Pattern 'export\s+class\s+IronMan2Reports' -Quiet
    if (-not $export) { Stop-Worker 'the entry does not export the IronMan2Reports class' }
    return $entry
}

function Resolve-Wrangler([string]$Dir, [string]$Explicit) {
    if ($Explicit) {
        if (-not (Test-Path -LiteralPath $Explicit -PathType Leaf)) { Stop-Worker "wrangler not found: $Explicit" }
        return @{ File = (Resolve-Path -LiteralPath $Explicit).Path; Prefix = @(); Source = 'explicit' }
    }
    $onWindows = $env:OS -eq 'Windows_NT'
    $local = Join-Path $Dir ('node_modules/.bin/wrangler' + $(if ($onWindows) { '.cmd' } else { '' }))
    if (Test-Path -LiteralPath $local -PathType Leaf) { return @{ File = $local; Prefix = @(); Source = 'local' } }
    $suffix = if ($onWindows) { '.cmd' } else { '' }
    $global = Get-Command ('wrangler' + $suffix) -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($global) { return @{ File = $global.Source; Prefix = @(); Source = 'global' } }
    $npx = Get-Command ('npx' + $suffix) -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    # --no-install: a missing wrangler is an error, never a download.
    if ($npx) { return @{ File = $npx.Source; Prefix = @('--no-install', 'wrangler'); Source = 'npx --no-install' } }
    return $null
}

function Invoke-Bounded([string]$File, [string[]]$Arguments, [string]$WorkingDirectory, [int]$Seconds) {
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ("im2-worker-" + [Guid]::NewGuid().ToString('N'))
    [void](New-Item -ItemType Directory -Path $scratch)
    $stdout = Join-Path $scratch 'out.txt'
    $stderr = Join-Path $scratch 'err.txt'
    $saved = @{}
    foreach ($name in 'CLOUDFLARE_API_TOKEN', 'CLOUDFLARE_ACCOUNT_ID', 'CF_API_TOKEN', 'CF_ACCOUNT_ID', 'ADMIN_TOKEN') {
        $saved[$name] = [Environment]::GetEnvironmentVariable($name)
        [Environment]::SetEnvironmentVariable($name, $null)
    }
    $savedMetrics = $env:WRANGLER_SEND_METRICS
    $env:WRANGLER_SEND_METRICS = 'false'
    try {
        $arguments = @($Arguments | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } })
        $process = Start-Process -FilePath $File -ArgumentList $arguments -WorkingDirectory $WorkingDirectory -PassThru `
            -NoNewWindow -RedirectStandardOutput $stdout -RedirectStandardError $stderr
        $null = $process.Handle
        if (-not $process.WaitForExit($Seconds * 1000)) {
            try { $process.Kill($true) } catch { }
            $process.WaitForExit(5000) | Out-Null
            Get-Content -LiteralPath $stdout, $stderr -ErrorAction SilentlyContinue | Write-Host
            Stop-Worker "wrangler did not finish within $Seconds s and was stopped" 124
        }
        $process.WaitForExit()
        Get-Content -LiteralPath $stdout, $stderr -ErrorAction SilentlyContinue | Write-Host
        return $process.ExitCode
    } finally {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name]) }
        $env:WRANGLER_SEND_METRICS = $savedMetrics
        if ((Split-Path -Leaf $scratch) -like 'im2-worker-*' -and (Test-Path -LiteralPath $scratch)) {
            Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

$entry = Test-WorkerConfiguration $WorkerDir
Write-Host "worker: configuration and entry point are valid ($([IO.Path]::GetFileName($entry)))"

if ($Mode -eq 'Check') {
    Write-Host 'worker: Check validated files only. No Worker was bundled or run.'
    exit 0
}

if (-not (Get-Command node -ErrorAction SilentlyContinue)) { Stop-Worker 'node is not installed' }
$wrangler = Resolve-Wrangler $WorkerDir $WranglerPath
if (-not $wrangler) { Stop-Worker 'wrangler is not available: install it locally (npm install --save-dev wrangler in the Worker folder) or globally. Nothing is downloaded.' }

$out = Join-Path ([IO.Path]::GetTempPath()) ("im2-worker-bundle-" + [Guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory -Path $out)
try {
    $arguments = @($wrangler.Prefix) + @('deploy', '--dry-run', '--outdir', $out)
    Write-Host "worker: DryRun with $($wrangler.Source) wrangler (bundles only, publishes nothing)"
    $code = Invoke-Bounded $wrangler.File $arguments $WorkerDir $TimeoutSeconds
} finally {
    if ((Split-Path -Leaf $out) -like 'im2-worker-bundle-*' -and (Test-Path -LiteralPath $out)) {
        Remove-Item -LiteralPath $out -Recurse -Force -ErrorAction SilentlyContinue
    }
}
if ($code -ne 0) { Stop-Worker "wrangler exited with $code" $code }
Write-Host 'worker: DryRun finished. This was a bundle check, not a published or running Worker.'
exit 0
