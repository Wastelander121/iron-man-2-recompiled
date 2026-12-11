# Tests tools\worker.ps1 on isolated copies, with a recording npx in place of the real one and a loopback HTTP listener in
# place of the deployed service: no Wrangler runs, nothing reaches Cloudflare, and every credential is synthetic.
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

$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$source = Join-Path $repo 'tools\worker.ps1'
$shell = (Get-Process -Id $PID).Path
$windowsShell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$onWindows = $env:OS -eq 'Windows_NT'
$temp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$root = Join-Path $temp "im2-worker-script-tests-$PID"
if ($root.StartsWith($repo, [StringComparison]::OrdinalIgnoreCase) -or $repo.StartsWith($root, [StringComparison]::OrdinalIgnoreCase) -or
    (Split-Path -Parent $root).TrimEnd('\', '/') -ne $temp.TrimEnd('\', '/')) {
    throw "unsafe test folder $root"
}
if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
$null = New-Item -ItemType Directory -Path $root
$utf8 = New-Object Text.UTF8Encoding($false)

$nodeExe = (Get-Command node -ErrorAction Stop).Source
$nodeDir = Split-Path -Parent $nodeExe
$fakeBin = Join-Path $root 'nodejs'
$null = New-Item -ItemType Directory -Path $fakeBin
Set-Content -LiteralPath (Join-Path $fakeBin 'fake-wrangler.js') -Encoding ASCII -Value @'
const fs = require('fs');
const [, , ...args] = process.argv;
fs.appendFileSync(process.env.FAKE_NPX_LOG, `CWD=${process.cwd()}\nARGS=${args.join(' ')}\n`);
const exit = (name) => process.exit(Number(process.env[name] || 0));
if (args[2] === '--version') exit('FAKE_NPX_VERSION_EXIT');
if (args[2] === 'secret' && args[3] === 'put') {
  fs.writeFileSync(process.env.FAKE_NPX_STDIN, fs.readFileSync(0));
  exit('FAKE_NPX_PUT_EXIT');
}
if (args[2] === 'secret') {
  process.stdout.write(fs.readFileSync(process.env.FAKE_NPX_SECRETS));
  exit('FAKE_NPX_SECRETS_EXIT');
}
if (args[2] === 'deploy') process.stdout.write(fs.readFileSync(process.env.FAKE_NPX_BANNER));
exit('FAKE_NPX_EXIT');
'@
if ($onWindows) {
    Set-Content -LiteralPath (Join-Path $fakeBin 'npx.cmd') -Encoding ASCII -Value @('@echo off', 'node "%~dp0fake-wrangler.js" %*', 'exit /b %ERRORLEVEL%')
    Set-Content -LiteralPath (Join-Path $fakeBin 'npx.ps1') -Encoding ASCII -Value @(
        '$js = "$PSScriptRoot/fake-wrangler.js"',
        'if ($MyInvocation.ExpectingInput) { $input | & node $js $args } else { & node $js $args }',
        'exit $LASTEXITCODE')
} else {
    $npx = Join-Path $fakeBin 'npx'
    Set-Content -LiteralPath $npx -Encoding ASCII -Value @('#!/bin/sh', 'exec node "$(dirname "$0")/fake-wrangler.js" "$@"')
    & chmod +x $npx
}
$fakePath = "$fakeBin;$nodeDir;$(if ($onWindows) { Join-Path $env:SystemRoot 'System32' } else { '/usr/bin:/bin' })"

Set-Content -LiteralPath (Join-Path $root 'service.js') -Encoding ASCII -Value @'
const http = require('http');
const health = Number(process.env.IM2_SERVICE_HEALTH || 200);
const admin = Number(process.env.IM2_SERVICE_ADMIN || 401);
const body = JSON.stringify({
  service: process.env.IM2_SERVICE_NAME || 'iron-man-2-bug-reports',
  protocol: Number(process.env.IM2_SERVICE_PROTOCOL || 4),
  build: Number(process.env.IM2_SERVICE_BUILD || 1),
  status: 'ok',
});
const server = http.createServer((request, response) => {
  if (request.url === '/health') {
    response.writeHead(health, { 'Content-Type': 'application/json' });
    response.end(body);
    return;
  }
  if (request.url === '/admin/api/incidents') { response.writeHead(admin); response.end(); return; }
  response.writeHead(404); response.end();
});
server.listen(0, '127.0.0.1', () => process.stdout.write(`LISTENING ${server.address().port}\n`));
setTimeout(() => process.exit(0), 120000);
'@
$serviceFile = Join-Path $root 'service.js'
$script:Services = @()

function Start-Service([int]$health = 200, [int]$admin = 401, [string]$name = 'iron-man-2-bug-reports', [int]$protocol = 4, [int]$build = 1) {
    $out = Join-Path $root ("service-out-" + [Guid]::NewGuid().ToString('N') + ".txt")
    $err = Join-Path $root ("service-err-" + [Guid]::NewGuid().ToString('N') + ".txt")
    $saved = @{
        HEALTH = $env:IM2_SERVICE_HEALTH; ADMIN = $env:IM2_SERVICE_ADMIN; NAME = $env:IM2_SERVICE_NAME
        PROTOCOL = $env:IM2_SERVICE_PROTOCOL; BUILD = $env:IM2_SERVICE_BUILD
    }
    $env:IM2_SERVICE_HEALTH = "$health"
    $env:IM2_SERVICE_ADMIN = "$admin"
    $env:IM2_SERVICE_NAME = $name
    $env:IM2_SERVICE_PROTOCOL = "$protocol"
    $env:IM2_SERVICE_BUILD = "$build"
    try {
        $process = Start-Process -FilePath $nodeExe -ArgumentList @("`"$serviceFile`"") -PassThru -NoNewWindow `
            -RedirectStandardOutput $out -RedirectStandardError $err
    } finally {
        $env:IM2_SERVICE_HEALTH = $saved.HEALTH
        $env:IM2_SERVICE_ADMIN = $saved.ADMIN
        $env:IM2_SERVICE_NAME = $saved.NAME
        $env:IM2_SERVICE_PROTOCOL = $saved.PROTOCOL
        $env:IM2_SERVICE_BUILD = $saved.BUILD
    }
    $service = @{ Process = $process; Out = $out; Err = $err }
    $script:Services += $service
    for ($i = 0; $i -lt 100; $i++) {
        if ($process.HasExited) { break }
        $text = if (Test-Path -LiteralPath $out) { Get-Content -LiteralPath $out -Raw -ErrorAction SilentlyContinue } else { '' }
        if ($text -match 'LISTENING ([0-9]+)') { return @{ Url = "http://127.0.0.1:$($Matches[1])"; Process = $process } }
        Start-Sleep -Milliseconds 100
    }
    throw 'the test service did not start'
}

function Stop-Service($service) {
    if (-not $service -or -not $service.Process) { return }
    if (-not $service.Process.HasExited) {
        try { $service.Process.Kill($true) } catch { }
        [void]$service.Process.WaitForExit(5000)
    }
    try { $service.Process.Dispose() } catch { }
}

function New-Layout([string]$name, [string]$config, [string]$url, [bool]$entry = $true, [bool]$folder = $true,
                    [string]$package = '{"name": "iron-man-2-bug-reports", "private": true}') {
    $base = Join-Path $root "repo with spaces $name"
    $null = New-Item -ItemType Directory -Path (Join-Path $base 'tools')
    $null = New-Item -ItemType Directory -Path (Join-Path $base 'cmake')
    Copy-Item -LiteralPath $source -Destination (Join-Path $base 'tools\worker.ps1')
    Set-Content -LiteralPath (Join-Path $base 'cmake\Launcher.cmake') -Encoding ASCII `
        -Value "set(IM2_BUG_REPORT_URL `"$url`" CACHE STRING `"Iron Man 2 Bug Report WebSocket URL`")"
    if ($folder) {
        $worker = Join-Path $base 'server\iron-man-2-bug-reports'
        $null = New-Item -ItemType Directory -Path (Join-Path $worker 'src')
        Get-ChildItem -LiteralPath (Join-Path $repo 'server\iron-man-2-bug-reports\src') -File |
            Copy-Item -Destination (Join-Path $worker 'src')
        if ($config) { Set-Content -LiteralPath (Join-Path $worker 'wrangler.toml') -Value $config -Encoding UTF8 }
        if (-not $entry) { Remove-Item -LiteralPath (Join-Path $worker 'src\worker.js') -Force }
        if ($package) { Set-Content -LiteralPath (Join-Path $worker 'package.json') -Value $package -Encoding UTF8 }
    }
    return $base
}

$valid = "name = `"iron-man-2-bug-reports`"`nmain = `"src/worker.js`"`ncompatibility_date = `"2025-09-01`"`nworkers_dev = true`n" +
    "`n[[durable_objects.bindings]]`nname = `"REPORTS`"`nclass_name = `"IronMan2Reports`"`n" +
    "`n[[migrations]]`ntag = `"v1`"`nnew_sqlite_classes = [`"IronMan2Reports`"]`n" +
    "`n[[ratelimits]]`nname = `"WS_UPGRADE_LIMITER`"`nnamespace_id = `"53450836`"`nsimple = { limit = 30, period = 60 }`n"
$present = '[{"name":"IM2_DASHBOARD_TOKEN","type":"secret_text"}]'
$absent = '[{"name":"OTHER_SECRET","type":"secret_text"}]'
$synthetic = 'synthetic-Dashboard-Pass-0123'

function Invoke-Layout([string]$base, [string[]]$arguments = @(), [hashtable]$options = @{}) {
    $o = @{ NpxExit = 0; VersionExit = 0; Secrets = $present; SecretsExit = 0; PutExit = 0; Stdin = ''; Path = $fakePath; Banner = 'banner' }
    foreach ($key in $options.Keys) { $o[$key] = $options[$key] }
    $log = Join-Path $base 'npx.log'
    $stdinFile = Join-Path $base 'put-stdin.txt'
    $bannerFile = Join-Path $base 'banner.txt'
    $secretsFile = Join-Path $base 'secrets.txt'
    foreach ($file in $log, $stdinFile) { if (Test-Path -LiteralPath $file) { Remove-Item -LiteralPath $file } }
    [IO.File]::WriteAllText($secretsFile, $o.Secrets, $utf8)
    [IO.File]::WriteAllText($bannerFile, $o.Banner, $utf8)
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $shell
    $script = Join-Path $base 'tools\worker.ps1'
    $info.Arguments = (@('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$script`"") + $arguments) -join ' '
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = $utf8
    $info.StandardErrorEncoding = $utf8
    $environment = $info.EnvironmentVariables
    $environment['PATH'] = $o.Path
    $environment['FAKE_NPX_LOG'] = $log
    $environment['FAKE_NPX_STDIN'] = $stdinFile
    $environment['FAKE_NPX_BANNER'] = $bannerFile
    $environment['FAKE_NPX_EXIT'] = "$($o.NpxExit)"
    $environment['FAKE_NPX_VERSION_EXIT'] = "$($o.VersionExit)"
    $environment['FAKE_NPX_SECRETS'] = $secretsFile
    $environment['FAKE_NPX_SECRETS_EXIT'] = "$($o.SecretsExit)"
    $environment['FAKE_NPX_PUT_EXIT'] = "$($o.PutExit)"
    $process = [Diagnostics.Process]::Start($info)
    $out = $process.StandardOutput.ReadToEndAsync()
    $err = $process.StandardError.ReadToEndAsync()
    $stdinBytes = $utf8.GetBytes($o.Stdin)
    $process.StandardInput.BaseStream.Write($stdinBytes, 0, $stdinBytes.Length)
    $process.StandardInput.Close()
    $code = -1
    if ($process.WaitForExit(120000)) {
        $code = $process.ExitCode
    } else {
        try { $process.Kill($true) } catch { }
    }
    $output = $out.Result + $err.Result
    $process.Dispose()
    $record = if (Test-Path -LiteralPath $log) { Get-Content -Raw -LiteralPath $log } else { '' }
    $putBytes = if (Test-Path -LiteralPath $stdinFile) { , [IO.File]::ReadAllBytes($stdinFile) } else { $null }
    $put = if ($null -ne $putBytes) { $utf8.GetString($putBytes) } else { $null }
    return @{
        Code = $code; Output = $output; Npx = $record; PutInput = $put; PutBytes = $putBytes
        Deployed = $record -match '(?m)^ARGS=--no-install wrangler deploy(?: --outdir .+)?\s*$'
        Put = $record -match '(?m)^ARGS=--no-install wrangler secret put IM2_DASHBOARD_TOKEN --name iron-man-2-bug-reports\s*$'
        Listed = $record -match '(?m)^ARGS=--no-install wrangler secret list --name iron-man-2-bug-reports\s*$'
    }
}

try {
    $service = Start-Service 200 401
    $serviceNoSecret = Start-Service 200 404
    $serviceDown = Start-Service 500 401
    $serviceWrongIdentity = Start-Service 200 401 'other-game-bug-reports'
    $serviceOpenAdmin = Start-Service 200 200

    $base = New-Layout 'valid' $valid "ws://127.0.0.1:$([regex]::Match($service.Url, '[0-9]+$').Value)/reports"

    $run = Invoke-Layout $base @('-DryRun')
    Check ($run.Code -eq 0) "a valid dry run succeeds ($($run.Code)): $($run.Output)"
    Check ($run.Npx -match '(?m)^ARGS=--no-install wrangler deploy --dry-run --outdir ') "a dry run bundles only: $($run.Npx)"
    Check ($run.Npx -notmatch 'secret') 'a dry run touches no secret'
    Check ($run.Output -match 'dry run, nothing uploaded' -and $run.Output -notmatch 'deployment successful') 'a dry run says nothing was uploaded'
    $run = Invoke-Layout $base @('-DryRun') @{ NpxExit = 7 }
    Check ($run.Code -eq 7 -and $run.Output -match 'wrangler exited with code 7' -and $run.Output -notmatch 'bundle checked') "Wrangler's exit code comes back from a dry run ($($run.Code))"
    $run = Invoke-Layout $base @('-DryRun') @{ VersionExit = 5 }
    Check ($run.Code -eq 1 -and $run.Output -match 'wrangler is not available') 'a missing Wrangler is named before any bundle'

    $run = Invoke-Layout $base @('-DryRun', '-ConfigureSecret')
    Check ($run.Code -eq 1 -and $run.Output -match 'choose one of' -and [string]::IsNullOrEmpty($run.Npx)) 'the dry run and -ConfigureSecret do not combine'

    $run = Invoke-Layout $base
    Check ($run.Code -eq 0 -and $run.Deployed -and $run.Listed) "an existing secret: deploys and lists ($($run.Code)): $($run.Output)"
    Check (-not $run.Put -and $null -eq $run.PutInput -and $run.Output -match 'deployed and verified') 'an existing secret is never asked for or replaced'
    Check ($run.Output -match 'dashboard at http://127\.0\.0\.1:[0-9]+/admin') 'the dashboard address is reported'
    Check ($run.Npx.IndexOf('wrangler deploy') -lt $run.Npx.IndexOf('secret list')) 'the secret is checked after the deployment'

    $first = Invoke-Layout $base @() @{ Secrets = $absent; Stdin = "$synthetic`r`n$synthetic`r`n" }
    Check ($first.Code -eq 0 -and $first.Deployed -and $first.Listed -and $first.Put) "first deployment with a missing secret sets it ($($first.Code)): $($first.Output)"
    Check ($first.Npx.IndexOf('wrangler deploy') -lt $first.Npx.IndexOf('secret list') -and $first.Npx.IndexOf('secret list') -lt $first.Npx.IndexOf('secret put')) 'deploy, then list, then put'
    Check ($null -ne $first.PutInput -and $first.PutInput.Trim() -eq $synthetic) "wrangler secret put receives the password on its standard input: $($first.PutInput)"
    $expectedBytes = $utf8.GetBytes($synthetic)
    $same = $first.PutBytes.Length -ge $expectedBytes.Length -and $first.PutBytes.Length -le $expectedBytes.Length + 2
    for ($i = 0; $same -and $i -lt $expectedBytes.Length; $i++) { if ($first.PutBytes[$i] -ne $expectedBytes[$i]) { $same = $false } }
    Check $same 'the bytes reaching the stand-in are the password in UTF-8'
    Check ($first.Npx -notmatch [regex]::Escape($synthetic) -and $first.Output -notmatch [regex]::Escape($synthetic)) 'the password is in no argument, record or output'
    Check ($first.Output -match 'configured on iron-man-2-bug-reports' -and $first.Output -match 'deployed and verified') 'the run reports the secret and then the verified service'

    foreach ($case in @(
            @{ Name = 'mismatch'; Stdin = "$synthetic`n${synthetic}x`n"; Message = 'the two entries differ' },
            @{ Name = 'short'; Stdin = "short-pass`nshort-pass`n"; Message = 'fewer than 16' },
            @{ Name = 'empty'; Stdin = "`n`n"; Message = 'password is empty' },
            @{ Name = 'spaces'; Stdin = "synthetic pass 01234567`nsynthetic pass 01234567`n"; Message = 'spaces or control' })) {
        $run = Invoke-Layout $base @() @{ Secrets = $absent; Stdin = $case.Stdin }
        Check ($run.Code -eq 2 -and $run.Deployed -and -not $run.Put -and $null -eq $run.PutInput) "$($case.Name): no secret is put, exit 2 ($($run.Code)): $($run.Output)"
        Check ($run.Output -match $case.Message -and $run.Output -match 'administrative secret is missing' -and $run.Output -match '-ConfigureSecret') "$($case.Name): says why and names -ConfigureSecret"
        Check ($run.Output -notmatch 'deployed and verified') "$($case.Name): never reports completion"
    }

    $run = Invoke-Layout $base @() @{ Secrets = $absent; Stdin = "$synthetic`n$synthetic`n"; PutExit = 9 }
    Check ($run.Code -eq 9 -and $run.Put -and $run.Output -match 'secret-put failure' -and $run.Output -notmatch 'deployed and verified') 'a failed secret put keeps Wrangler''s code and is named'
    Check ($run.Output -notmatch [regex]::Escape($synthetic) -and $run.Npx -notmatch [regex]::Escape($synthetic)) 'a failed put still shows no password'

    $run = Invoke-Layout $base @() @{ Secrets = 'Error: something broke'; SecretsExit = 1 }
    Check ($run.Code -eq 1 -and $run.Deployed -and -not $run.Put -and $run.Output -match 'secret-list failure') 'a failed secret list is not a missing secret'
    $run = Invoke-Layout $base @() @{ Secrets = 'You are not authenticated. Run wrangler login.'; SecretsExit = 3; Stdin = "$synthetic`n$synthetic`n" }
    Check ($run.Code -eq 3 -and -not $run.Put -and $run.Output -match 'authentication failure' -and $run.Output -notmatch 'secret-list failure') 'an authentication failure is named and puts nothing'

    $run = Invoke-Layout $base @() @{ NpxExit = 7 }
    Check ($run.Code -eq 7 -and $run.Output -match 'wrangler exited with code 7' -and $run.Npx -notmatch 'secret list' -and $run.Output -notmatch 'deployment successful') "a failed deployment keeps Wrangler's code and touches no secret ($($run.Code))"

    $run = Invoke-Layout $base @('-ConfigureSecret') @{ Secrets = $absent; Stdin = "$synthetic`n$synthetic`n" }
    Check ($run.Code -eq 0 -and -not $run.Deployed -and $run.Put -and $run.PutInput.Trim() -eq $synthetic) "-ConfigureSecret sets the secret without deploying ($($run.Code))"
    Check ($run.Output -match 'secret configured and service verified' -and $run.Output -notmatch 'deployment successful') '-ConfigureSecret reports only the secret'
    $run = Invoke-Layout $base @('-ConfigureSecret')
    Check ($run.Code -eq 0 -and -not $run.Deployed -and -not $run.Put -and $run.Output -match 'already configured') '-ConfigureSecret never replaces an existing secret'
    $run = Invoke-Layout $base @('-ConfigureSecret') @{ Secrets = 'boom'; SecretsExit = 1 }
    Check ($run.Code -eq 1 -and -not $run.Put -and $run.Output -match 'secret-list failure') '-ConfigureSecret stops on a failed list'
    $run = Invoke-Layout $base @('-ConfigureSecret') @{ Secrets = $absent; Stdin = "$synthetic`n$synthetic`n"; PutExit = 5 }
    Check ($run.Code -eq 5 -and $run.Output -match 'secret-put failure') '-ConfigureSecret keeps the failing code of the put'

    $noSecret = New-Layout 'no-secret' $valid "ws://127.0.0.1:$([regex]::Match($serviceNoSecret.Url, '[0-9]+$').Value)/reports"
    $run = Invoke-Layout $noSecret
    Check ($run.Code -eq 4 -and $run.Output -match 'service verification failure' -and $run.Output -match 'secret is not active' -and $run.Output -notmatch 'deployed and verified') "a dashboard still closed fails the check ($($run.Code)): $($run.Output)"
    $down = New-Layout 'down' $valid "ws://127.0.0.1:$([regex]::Match($serviceDown.Url, '[0-9]+$').Value)/reports"
    $run = Invoke-Layout $down
    Check ($run.Code -eq 4 -and $run.Output -match 'service verification failure' -and $run.Output -match '/health answered 500') 'an unhealthy service fails the check'
    $wrong = New-Layout 'wrong-identity' $valid "ws://127.0.0.1:$([regex]::Match($serviceWrongIdentity.Url, '[0-9]+$').Value)/reports"
    $run = Invoke-Layout $wrong
    Check ($run.Code -eq 4 -and $run.Output -match 'did not identify iron-man-2-bug-reports') 'a service with another identity fails the check'
    $open = New-Layout 'open-admin' $valid "ws://127.0.0.1:$([regex]::Match($serviceOpenAdmin.Url, '[0-9]+$').Value)/reports"
    $run = Invoke-Layout $open
    Check ($run.Code -eq 4 -and $run.Output -match 'answered without a token') 'an admin API answering without a token fails the check'

    $run = Invoke-Layout $base @() @{ Path = $(if ($onWindows) { Join-Path $env:SystemRoot 'System32' } else { '/usr/bin:/bin' }) }
    Check ($run.Code -eq 1 -and $run.Output -match 'npx not found') 'a missing npx is reported'

    $cases = @(
        @{ Name = 'no-config'; Config = $null; Entry = $true; Folder = $true; Message = 'missing .*wrangler\.toml' },
        @{ Name = 'no-main'; Config = "name = `"iron-man-2-bug-reports`"`n"; Entry = $true; Folder = $true; Message = 'names no main entry point' },
        @{ Name = 'no-name'; Config = "main = `"src/worker.js`"`n"; Entry = $true; Folder = $true; Message = 'does not name the iron-man-2-bug-reports Worker' },
        @{ Name = 'other-worker'; Config = $valid.Replace('"iron-man-2-bug-reports"', '"tmnt-bug-reports"'); Entry = $true; Folder = $true; Message = 'does not name|another game' },
        @{ Name = 'no-entry'; Config = $valid; Entry = $false; Folder = $true; Message = 'missing .*worker\.js, the entry point' },
        @{ Name = 'outside'; Config = "name = `"iron-man-2-bug-reports`"`nmain = `"../outside.js`"`n"; Entry = $true; Folder = $true; Message = 'is outside' },
        @{ Name = 'no-package'; Config = $valid; Entry = $true; Folder = $true; Package = ''; Message = 'missing .*package\.json' },
        @{ Name = 'dependencies'; Config = $valid; Entry = $true; Folder = $true; Package = '{"dependencies": {"left-pad": "1.0.0"}}'; Message = 'declares dependencies' },
        @{ Name = 'no-folder'; Config = $null; Entry = $false; Folder = $false; Message = 'missing folder' },
        @{ Name = 'placeholder'; Config = $valid.Replace('"53450836"', '"SET_UNIQUE_IRON_MAN_2_RATE_LIMIT_NAMESPACE_ID"'); Entry = $true; Folder = $true; Message = 'placeholder|namespace_id' },
        @{ Name = 'used-namespace'; Config = $valid.Replace('"53450836"', '"5005"'); Entry = $true; Folder = $true; Message = 'belongs to another game' },
        @{ Name = 'secret'; Config = $valid + "`nIM2_DASHBOARD_TOKEN = `"placeholder`"`n"; Entry = $true; Folder = $true; Message = 'holds a secret' },
        @{ Name = 'workers-dev-off'; Config = $valid.Replace('workers_dev = true', 'workers_dev = false'); Entry = $true; Folder = $true; Message = 'workers_dev must stay on' },
        @{ Name = 'second-migration'; Config = $valid + "`n[[migrations]]`ntag = `"v2`"`nnew_sqlite_classes = [`"IronMan2Reports`"]`n"; Entry = $true; Folder = $true; Message = 'exactly one' })
    foreach ($case in $cases) {
        $package = if ($case.ContainsKey('Package')) { $case.Package } else { '{"name": "iron-man-2-bug-reports", "private": true}' }
        $layout = New-Layout $case.Name $case.Config "$($service.Url)/reports" $case.Entry $case.Folder $package
        if ($case.Name -eq 'outside') {
            $worker = Join-Path $layout 'server\iron-man-2-bug-reports'
            Set-Content -LiteralPath (Join-Path $worker '..\outside.js') -Value '' -Encoding UTF8
        }
        if ($case.Name -eq 'no-package' -or $case.Name -eq 'dependencies') {
            $worker = Join-Path $layout 'server\iron-man-2-bug-reports'
            Remove-Item -LiteralPath (Join-Path $worker 'package.json') -Force -ErrorAction SilentlyContinue
            if ($case.Name -eq 'dependencies') { Set-Content -LiteralPath (Join-Path $worker 'package.json') -Value $package -Encoding UTF8 }
        }
        $run = Invoke-Layout $layout
        Check ($run.Code -eq 1) "$($case.Name): refused ($($run.Code))"
        Check ($run.Output -match $case.Message) "$($case.Name): says why: $($run.Output)"
        Check ([string]::IsNullOrEmpty($run.Npx)) "$($case.Name): npx is never started"
    }

    $text = Get-Content -Raw -LiteralPath $source
    Check ($text -notmatch '(?i)--value|\bConvertFrom-SecureString|Set-Content|Out-File|Add-Content|Start-Transcript') 'the script writes and prints no password'
    Check ($text.Contains('Invoke-NpxInput') -and $text.Contains('StandardInput.BaseStream.Write')) 'the secret goes to wrangler secret put through standard input, with no value argument'
    Check ($text -notmatch 'secret put.+\$text|--value') 'the password is never part of the wrangler arguments'
    $config = Get-Content -Raw -LiteralPath (Join-Path $repo 'server\iron-man-2-bug-reports\wrangler.toml')
    Check ($config -match '(?m)^name = "iron-man-2-bug-reports"$') "the repository's Worker is Iron Man 2's own"
    Check ($config -match '(?m)^workers_dev = true$') 'the repository Worker is reachable at its workers.dev address'
    Check ($config -match '(?m)^namespace_id = "53450836"$') 'the repository Worker keeps its own rate-limit namespace'
    $cmake = Get-Content -Raw -LiteralPath (Join-Path $repo 'cmake\Launcher.cmake')
    Check ($cmake -match '(?m)^set\(IM2_BUG_REPORT_URL\s+"wss://iron-man-2-bug-reports\.saulobenigno\.workers\.dev/reports"') 'Launcher.cmake gives the launcher the expected service address'
} finally {
    foreach ($service in $script:Services) { Stop-Service $service }
    if ((Split-Path -Parent $root).TrimEnd('\', '/') -eq $temp.TrimEnd('\', '/') -and (Split-Path -Leaf $root) -like 'im2-worker-script-tests-*' -and
        (Test-Path -LiteralPath $root)) {
        for ($attempt = 0; $attempt -lt 5 -and (Test-Path -LiteralPath $root); $attempt++) {
            Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
            if (Test-Path -LiteralPath $root) { Start-Sleep -Milliseconds 200 }
        }
    }
}

Write-Host "worker script: $($script:Checks) checks, $($script:Failures) failures"
if ($script:Failures -ne 0) { exit 1 }
Write-Host "worker script: passed ($($script:Checks) checks)"
exit 0
