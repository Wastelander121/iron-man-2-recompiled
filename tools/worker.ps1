<#
.SYNOPSIS
  Deploys the Iron Man 2 Bug Report Worker (server\iron-man-2-bug-reports) with Wrangler and sets its dashboard secret.
.DESCRIPTION
  The Wrangler configuration alone decides where it goes; this script holds no account, secret or address.
    .\tools\worker.ps1                    deploys, then sets IM2_DASHBOARD_TOKEN when the Worker has none, then checks the service
    .\tools\worker.ps1 -ConfigureSecret   only the secret and the check, for a Worker that is already deployed
    .\tools\worker.ps1 -DryRun            npx --no-install wrangler deploy --dry-run (bundles, uploads nothing)
  A missing secret is asked for here, not by Wrangler: masked, 16 characters or more, typed twice, and passed to
  wrangler secret put on its standard input (never an argument, a file, the output or the history). Without a terminal
  the two lines are read from the redirected standard input instead. An existing secret is never asked for or replaced.
  The console is UTF-8 while the script runs and restored afterwards. It uses the Wrangler already installed, never
  logs in, and keeps Wrangler's exit code. Other exit codes: 2 the secret is missing, 4 the service check failed.
#>
[CmdletBinding()]
param(
    [switch]$DryRun,
    [switch]$ConfigureSecret,
    # Bounds every Wrangler call; the tests use it on the stand-in.
    [int]$TimeoutSeconds = 180
)

$ErrorActionPreference = 'Stop'

$workerName = 'iron-man-2-bug-reports'
$secretName = 'IM2_DASHBOARD_TOKEN'
$secretMinimum = 16
$exitSecretMissing = 2
$exitServiceCheck = 4
$utf8 = New-Object Text.UTF8Encoding($false)

function Stop-Worker([int]$code, [string]$message) {
    if ($message) { [Console]::Error.WriteLine("worker: $message") }
    throw "worker-exit:$code"
}

function Use-Utf8Console {
    $saved = @{ Input = $null; Output = $null; Powershell = $global:OutputEncoding }
    try {
        $saved.Input = [Console]::InputEncoding
        $saved.Output = [Console]::OutputEncoding
        [Console]::InputEncoding = $utf8
        [Console]::OutputEncoding = $utf8
    } catch [System.IO.IOException] {
    }
    $global:OutputEncoding = $utf8
    return $saved
}

function Restore-Console($saved) {
    try {
        if ($saved.Input) { [Console]::InputEncoding = $saved.Input }
        if ($saved.Output) { [Console]::OutputEncoding = $saved.Output }
    } catch [System.IO.IOException] {
    }
    $global:OutputEncoding = $saved.Powershell
}

function Get-WorkerConstants([string]$Dir) {
    $file = Join-Path $Dir 'src/protocol.js'
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { Stop-Worker 1 "missing $file, the service identity" }
    $text = Get-Content -Raw -LiteralPath $file
    if ($text -notmatch "export const SERVICE = '([^']+)'") { Stop-Worker 1 "$file names no SERVICE" }
    $service = $Matches[1]
    if ($service -ne $workerName) { Stop-Worker 1 "$file announces $service, not $workerName" }
    if ($text -notmatch 'export const PROTOCOL = ([0-9]+)') { Stop-Worker 1 "$file names no PROTOCOL" }
    $protocol = [int]$Matches[1]
    if ($text -notmatch 'export const WORKER_BUILD = ([0-9]+)') { Stop-Worker 1 "$file names no WORKER_BUILD" }
    $build = [int]$Matches[1]
    return @{ Service = $service; Protocol = $protocol; Build = $build }
}

function Test-WorkerConfiguration([string]$Dir) {
    if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { Stop-Worker 1 "missing folder $Dir" }
    $root = [IO.Path]::GetFullPath($Dir).TrimEnd('\', '/')
    $config = Join-Path $root 'wrangler.toml'
    if (-not (Test-Path -LiteralPath $config -PathType Leaf)) { Stop-Worker 1 "missing $config, the Wrangler configuration" }
    $raw = Get-Content -Raw -LiteralPath $config
    $text = (($raw -split '\r?\n') | Where-Object { $_.TrimStart() -notmatch '^#' }) -join "`n"

    if ($text -notmatch '(?m)^\s*name\s*=\s*"' + [regex]::Escape($workerName) + '"\s*$') {
        Stop-Worker 1 "$config does not name the $workerName Worker"
    }
    if ($text -match '(?im)^\s*name\s*=\s*"[^"]*(tmnt|dragon|turtles|odin|shadow|sentinel|cfb|alienation|sons-of-sparta)[^"]*"') {
        Stop-Worker 1 "$config names another game's Worker"
    }
    if ($text -notmatch '(?m)^\s*main\s*=\s*"([^"]+)"\s*$') { Stop-Worker 1 "$config names no main entry point" }
    $entry = [IO.Path]::GetFullPath((Join-Path $root $Matches[1]))
    if (-not $entry.StartsWith($root + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        Stop-Worker 1 "the entry point $entry is outside $root"
    }
    if (-not (Test-Path -LiteralPath $entry -PathType Leaf)) { Stop-Worker 1 "missing $entry, the entry point named by wrangler.toml" }

    $package = Join-Path $root 'package.json'
    if (-not (Test-Path -LiteralPath $package -PathType Leaf)) { Stop-Worker 1 "missing $package" }
    $manifest = Get-Content -Raw -LiteralPath $package | ConvertFrom-Json
    if ($manifest.dependencies -and @($manifest.dependencies.PSObject.Properties).Count -gt 0) {
        Stop-Worker 1 "$package declares dependencies; the Worker is built without any"
    }

    if ($text -notmatch '(?s)\[\[durable_objects\.bindings\]\]\s*name\s*=\s*"REPORTS"\s*class_name\s*=\s*"IronMan2Reports"') {
        Stop-Worker 1 "$config lost the REPORTS Durable Object binding of IronMan2Reports"
    }
    if ($text -match '(?m)^\s*\[\[migrations\.(transferred|renamed|deleted)_classes\]\]') {
        Stop-Worker 1 "$config transfers, renames or deletes Durable Object classes; the Worker starts from new_sqlite_classes only"
    }
    $migrations = [regex]::Matches($text, '(?s)\[\[migrations\]\](.*?)(?=\n\[\[|\z)')
    if ($migrations.Count -ne 1) { Stop-Worker 1 "$config must hold exactly one Durable Object migration" }
    if ($migrations[0].Value -notmatch 'tag\s*=\s*"v1"' -or $migrations[0].Value -notmatch 'new_sqlite_classes\s*=\s*\["IronMan2Reports"\]') {
        Stop-Worker 1 "$config changed the v1 IronMan2Reports migration"
    }
    if ($text -notmatch '(?s)\[\[ratelimits\]\]\s*name\s*=\s*"WS_UPGRADE_LIMITER"') {
        Stop-Worker 1 "$config has no WS_UPGRADE_LIMITER rate limit"
    }
    if ($text -notmatch '(?m)^\s*namespace_id\s*=\s*"([^"]*)"\s*$') { Stop-Worker 1 "$config has no rate-limit namespace_id" }
    $namespace = $Matches[1]
    if ($namespace -notmatch '^[1-9][0-9]{2,8}$') {
        Stop-Worker 1 "namespace_id is still '$namespace' in $config. Set an integer that no other rate-limit binding in your Cloudflare account uses."
    }
    foreach ($used in '1001', '1301', '2002', '2701', '2802', '3003', '4004', '4101', '5005', '5006', '6201', '4707001', '4707002') {
        if ($namespace -eq $used) { Stop-Worker 1 "namespace_id $namespace belongs to another game's Worker" }
    }
    if ($text -notmatch 'simple\s*=\s*\{\s*limit\s*=\s*[1-9][0-9]*\s*,\s*period\s*=\s*[1-9][0-9]*\s*\}') {
        Stop-Worker 1 "$config has no finite rate-limit budget"
    }
    if ($text -match '(?im)^\s*workers_dev\s*=\s*false\s*$') {
        Stop-Worker 1 'workers_dev must stay on: the launcher uses the Worker address, and no route is configured'
    }
    if ($text -match '(?im)^\s*(IM2_DASHBOARD_TOKEN|[A-Z_]*?(SECRET|API_TOKEN|PASSWORD|TOKEN))\s*=') {
        Stop-Worker 1 "$config holds a secret value; secrets are set with wrangler, never in the file"
    }
    if ($text -match '(?im)^\s*(account_id|routes?|zone_id)\s*=') {
        Stop-Worker 1 "$config names an account or a route; the address is chosen when publishing by hand"
    }
    if ($text -match '(?im)^\s*\[vars\]') { Stop-Worker 1 "$config declares public variables; the service needs none" }
    if ($raw -match '(?i)(REPLACE|SET_UNIQUE|TODO|CHANGEME|PLACEHOLDER|YOUR_)') {
        Stop-Worker 1 "$config still holds a placeholder"
    }

    $pending = [System.Collections.Generic.Queue[string]]::new()
    $seen = @{}
    $pending.Enqueue($entry)
    while ($pending.Count -gt 0) {
        $file = $pending.Dequeue()
        if ($seen[$file]) { continue }
        $seen[$file] = $true
        $source = Get-Content -Raw -LiteralPath $file
        foreach ($match in [regex]::Matches($source, "(?:from|import)\s+'(\.[^']+)'")) {
            $module = [IO.Path]::GetFullPath((Join-Path (Split-Path -Parent $file) $match.Groups[1].Value))
            if (-not (Test-Path -LiteralPath $module -PathType Leaf)) { Stop-Worker 1 "missing $module, imported by $file" }
            $pending.Enqueue($module)
        }
    }
    if (-not (Select-String -LiteralPath $entry -Pattern 'export\s+class\s+IronMan2Reports' -Quiet)) {
        Stop-Worker 1 "$entry does not export the IronMan2Reports class"
    }

    $constants = Get-WorkerConstants $root
    Write-Host "worker: $workerName configuration, entry point, bindings and migration are valid"
    return @{ Entry = $entry; Service = $constants.Service; Protocol = $constants.Protocol; Build = $constants.Build }
}

function Get-ServiceBase {
    $text = ''
    foreach ($relative in 'cmake/Launcher.cmake', 'CMakeLists.txt') {
        $file = Join-Path $script:repoRoot $relative
        if (Test-Path -LiteralPath $file -PathType Leaf) { $text += "`n" + (Get-Content -Raw -LiteralPath $file) }
    }
    if ($text -notmatch 'set\(\s*IM2_BUG_REPORT_URL\s+"([^"]*)"') {
        Stop-Worker $exitServiceCheck 'service verification failure: Launcher.cmake names no IM2_BUG_REPORT_URL to check'
    }
    $url = $Matches[1]
    if ($url -match '^wss://([A-Za-z0-9.\-]+(?::[0-9]+)?)/reports$') { return "https://$($Matches[1])" }
    if ($url -match '^ws://(127\.0\.0\.1|localhost):([0-9]+)/reports$') { return "http://$($Matches[1]):$($Matches[2])" }
    Stop-Worker $exitServiceCheck "service verification failure: IM2_BUG_REPORT_URL is '$url', not an Iron Man 2 /reports address"
}

function Get-HttpResult([string]$Url) {
    $request = [Net.WebRequest]::Create($Url)
    $request.Timeout = 20000
    $request.ReadWriteTimeout = 20000
    $request.AllowAutoRedirect = $false
    $request.UserAgent = "IronMan2BugReportWorkerCheck"
    try {
        $response = $request.GetResponse()
    } catch [Net.WebException] {
        if (-not $_.Exception.Response) { return @{ Status = 0; Body = '' } }
        $response = $_.Exception.Response
    }
    $status = [int]$response.StatusCode
    $body = ''
    try {
        $reader = New-Object IO.StreamReader($response.GetResponseStream())
        try { $body = $reader.ReadToEnd() } finally { $reader.Dispose() }
    } catch {
        $body = ''
    } finally {
        $response.Close()
    }
    return @{ Status = $status; Body = $body }
}

function Test-Service($Constants) {
    $base = Get-ServiceBase
    $reason = ''
    for ($attempt = 1; $attempt -le 3; $attempt++) {
        $health = Get-HttpResult "$base/health"
        $admin = Get-HttpResult "$base/admin/api/incidents"
        $identity = $null
        if ($health.Status -eq 200) {
            try { $identity = $health.Body | ConvertFrom-Json } catch { $identity = $null }
        }
        $healthOk = $identity -and $identity.service -eq $Constants.Service -and
            $identity.protocol -eq $Constants.Protocol -and $identity.build -eq $Constants.Build -and $identity.status -eq 'ok'
        if ($healthOk -and $admin.Status -eq 401) { return $base }
        if ($health.Status -ne 200) { $reason = "/health answered $($health.Status), not 200" }
        elseif (-not $healthOk) { $reason = "/health did not identify $workerName protocol $($Constants.Protocol) build $($Constants.Build)" }
        elseif ($admin.Status -eq 200) { $reason = '/admin/api/incidents answered without a token' }
        elseif ($admin.Status -eq 404 -or $admin.Status -eq 503) { $reason = "the dashboard secret is not active ($($admin.Status))" }
        else { $reason = "/admin/api/incidents answered $($admin.Status) without a token, not 401" }
        if ($attempt -lt 3) { Start-Sleep -Seconds 2 }
    }
    Stop-Worker $exitServiceCheck "service verification failure: $reason (checked $base)"
}

function Format-Arguments([string[]]$arguments) {
    return @($arguments | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } })
}

function Read-CallOutput([string]$stdout, [string]$stderr) {
    $parts = @()
    foreach ($file in $stdout, $stderr) {
        if (Test-Path -LiteralPath $file) { $parts += [IO.File]::ReadAllText($file) }
    }
    return ($parts -join '')
}

function Stop-Call($process) {
    try { $process.Kill($true) } catch {
        try { Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue } catch { }
    }
    [void]$process.WaitForExit(5000)
}

function Invoke-Npx([string[]]$arguments, [switch]$Quiet) {
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ("im2-worker-call-" + [Guid]::NewGuid().ToString('N'))
    [void](New-Item -ItemType Directory -Path $scratch)
    $stdout = Join-Path $scratch 'out.txt'
    $stderr = Join-Path $scratch 'err.txt'
    try {
        $process = Start-Process -FilePath $npx.Source -ArgumentList (Format-Arguments $arguments) -WorkingDirectory $workerDir `
            -PassThru -NoNewWindow -RedirectStandardOutput $stdout -RedirectStandardError $stderr
        $null = $process.Handle
        if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
            Stop-Call $process
            $output = Read-CallOutput $stdout $stderr
            if ($output) { Write-Host $output }
            Stop-Worker 124 "wrangler did not finish within $TimeoutSeconds s and was stopped"
        }
        $process.WaitForExit()
        $output = Read-CallOutput $stdout $stderr
        if (-not $Quiet -and $output) { Write-Host $output }
        return @{ Code = $process.ExitCode; Output = $output }
    } finally {
        Remove-OwnScratch $scratch 'im2-worker-call-'
    }
}

function Invoke-NpxInput([string[]]$arguments, [string]$text) {
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $npx.Source
    $info.Arguments = ((Format-Arguments $arguments) -join ' ')
    $info.WorkingDirectory = $workerDir
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $process = [Diagnostics.Process]::Start($info)
    $out = $process.StandardOutput.ReadToEndAsync()
    $err = $process.StandardError.ReadToEndAsync()
    $bytes = $utf8.GetBytes($text + "`n")
    try {
        $process.StandardInput.BaseStream.Write($bytes, 0, $bytes.Length)
        $process.StandardInput.BaseStream.Flush()
        $process.StandardInput.Close()
    } finally {
        [Array]::Clear($bytes, 0, $bytes.Length)
    }
    if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
        Stop-Call $process
        $output = $out.Result + $err.Result
        if ($output) { Write-Host $output }
        Stop-Worker 124 "wrangler did not finish within $TimeoutSeconds s and was stopped"
    }
    $output = $out.Result + $err.Result
    if ($output) { Write-Host $output }
    return @{ Code = $process.ExitCode; Output = $output }
}

function Remove-OwnScratch([string]$Path, [string]$Prefix) {
    if ($Path -and (Split-Path -Leaf $Path) -like "$Prefix*" -and
        [IO.Path]::GetFullPath((Split-Path -Parent $Path)).TrimEnd('\', '/') -eq [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\', '/') -and
        (Test-Path -LiteralPath $Path)) {
        Remove-Item -LiteralPath $Path -Recurse -Force -ErrorAction SilentlyContinue
    }
}

function Invoke-Wrangler([string[]]$arguments) {
    Write-Host "worker: npx $($arguments -join ' ') in $workerDir"
    return (Invoke-Npx $arguments).Code
}

function Test-Wrangler {
    $result = Invoke-Npx @('--no-install', 'wrangler', '--version') -Quiet
    if ($result.Code -ne 0) {
        $detail = $result.Output.Trim()
        $message = 'wrangler is not available: install it locally (npm install --save-dev wrangler in the Worker folder) or globally. Nothing is downloaded.'
        if ($detail) { $message += "`n$detail" }
        Stop-Worker 1 $message
    }
}

function Get-SecretNames {
    $result = Invoke-Npx @('--no-install', 'wrangler', 'secret', 'list', '--name', $workerName) -Quiet
    $listed = $result.Output
    if ($result.Code -ne 0) {
        if ($listed.Trim()) { [Console]::Error.WriteLine($listed.TrimEnd()) }
        $kind = if ($listed -match '(?i)not authenticated|authentication|unauthorized|wrangler login|invalid api token|10000') {
            'authentication failure: run npx wrangler login, then run this script again'
        } else {
            "the secrets of $workerName could not be listed (secret-list failure); nothing was changed"
        }
        $exit = if ($result.Code -gt 0) { $result.Code } else { 1 }
        Stop-Worker $exit $kind
    }
    return @([regex]::Matches($listed, '"name"\s*:\s*"([^"]+)"') | ForEach-Object { $_.Groups[1].Value })
}

function Read-SecretChars([string]$prompt) {
    if ([Console]::IsInputRedirected) {
        Write-Host $prompt
        $line = New-Object 'System.Collections.Generic.List[char]'
        while (($next = [Console]::In.Read()) -ge 0 -and $next -ne 10) {
            if ($next -ne 13) { $line.Add([char]$next) }
        }
        $chars = $line.ToArray()
        $line.Clear()
        return , $chars
    }
    $secure = Read-Host -AsSecureString $prompt
    $pointer = [Runtime.InteropServices.Marshal]::SecureStringToGlobalAllocUnicode($secure)
    try {
        $chars = New-Object char[] $secure.Length
        [Runtime.InteropServices.Marshal]::Copy($pointer, $chars, 0, $chars.Length)
    } finally {
        [Runtime.InteropServices.Marshal]::ZeroFreeGlobalAllocUnicode($pointer)
        $secure.Dispose()
    }
    return , $chars
}

function Test-SecretRule([char[]]$chars) {
    if ($chars.Length -eq 0) { return 'the password is empty' }
    if ($chars.Length -lt $secretMinimum) { return "the password has fewer than $secretMinimum characters" }
    foreach ($c in $chars) { if ([char]::IsWhiteSpace($c) -or [char]::IsControl($c)) { return 'the password contains spaces or control characters' } }
    return ''
}

function Clear-Chars([char[]]$chars) {
    if ($chars) { [Array]::Clear($chars, 0, $chars.Length) }
}

function Read-NewSecret {
    $attempts = if ([Console]::IsInputRedirected) { 1 } else { 3 }
    for ($attempt = 1; $attempt -le $attempts; $attempt++) {
        $first = Read-SecretChars "Dashboard password for $workerName ($secretMinimum characters or more)"
        $second = $null
        try {
            $problem = Test-SecretRule $first
            if (-not $problem) {
                $second = Read-SecretChars 'Type it again to confirm'
                $same = $first.Length -eq $second.Length
                for ($i = 0; $same -and $i -lt $first.Length; $i++) { if ($first[$i] -ne $second[$i]) { $same = $false } }
                if ($same) { return , $first }
                $problem = 'the two entries differ'
            }
            [Console]::Error.WriteLine("worker: $problem")
        } finally {
            Clear-Chars $second
        }
        Clear-Chars $first
    }
    return $null
}

function Set-DashboardSecret {
    Write-Host "worker: $workerName has no $secretName; set it now"
    $chars = Read-NewSecret
    if (-not $chars) {
        Stop-Worker $exitSecretMissing "Worker deployed but the administrative secret is missing: the dashboard stays closed. Run .\tools\worker.ps1 -ConfigureSecret in a terminal"
    }
    $arguments = @('--no-install', 'wrangler', 'secret', 'put', $secretName, '--name', $workerName)
    Write-Host "worker: npx $($arguments -join ' ') in $workerDir (the password goes through standard input)"
    $text = $null
    try {
        $text = [string]::new($chars)
        $result = Invoke-NpxInput $arguments $text
        $code = $result.Code
    } finally {
        $text = $null
        Clear-Chars $chars
    }
    if ($code -ne 0) {
        Stop-Worker $code "secret-put failure: wrangler exited with code $code; $workerName has no $secretName and the dashboard stays closed. Run .\tools\worker.ps1 -ConfigureSecret"
    }
    Write-Host "worker: $secretName configured on $workerName"
}

function Invoke-Main {
    $script:repoRoot = Split-Path -Parent $PSScriptRoot
    $script:workerDir = Join-Path $repoRoot 'server\iron-man-2-bug-reports'
    if ($DryRun -and $ConfigureSecret) { Stop-Worker 1 'choose one of -DryRun and -ConfigureSecret' }

    $constants = Test-WorkerConfiguration $workerDir
    $script:npx = Get-Command npx -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $npx) { Stop-Worker 1 'npx not found; install Node.js (https://nodejs.org) and open a new terminal' }
    Test-Wrangler

    if ($DryRun) {
        $out = Join-Path ([IO.Path]::GetTempPath()) ("im2-worker-bundle-" + [Guid]::NewGuid().ToString('N'))
        [void](New-Item -ItemType Directory -Path $out)
        try {
            $code = Invoke-Wrangler @('--no-install', 'wrangler', 'deploy', '--dry-run', '--outdir', $out)
        } finally {
            if ((Split-Path -Leaf $out) -like 'im2-worker-bundle-*' -and (Test-Path -LiteralPath $out)) {
                Remove-Item -LiteralPath $out -Recurse -Force -ErrorAction SilentlyContinue
            }
        }
        if ($code -ne 0) { Stop-Worker $code "wrangler exited with code $code" }
        Write-Host 'worker: bundle checked (dry run, nothing uploaded).'
        return
    }

    if (-not $ConfigureSecret) {
        $code = Invoke-Wrangler @('--no-install', 'wrangler', 'deploy')
        if ($code -ne 0) { Stop-Worker $code "wrangler exited with code $code" }
        Write-Host 'worker: Worker deployment successful.'
    }

    if ((Get-SecretNames) -contains $secretName) {
        if ($ConfigureSecret) { Write-Host "worker: $secretName is already configured on $workerName and was left unchanged" }
    } else {
        Set-DashboardSecret
    }
    $base = Test-Service $constants
    Write-Host $(if ($ConfigureSecret) { 'worker: secret configured and service verified.' } else { 'worker: Worker deployed and verified.' })
    Write-Host "worker: dashboard at $base/admin"
}

$console = Use-Utf8Console
$exitCode = 0
try {
    Invoke-Main
} catch {
    if ($_.Exception.Message -match '^worker-exit:(\d+)$') {
        $exitCode = [int]$Matches[1]
    } else {
        [Console]::Error.WriteLine("worker: $($_.Exception.Message)")
        $exitCode = 1
    }
} finally {
    Restore-Console $console
}
exit $exitCode
