[CmdletBinding()]
param(
    [ArgumentCompleter({
        param($command, $parameter, $word)
        'All', 'Installer', 'XDVDFS', 'InstallBuildDiagnostics', 'Icons', 'Media', 'Runtime', 'Worker', 'BringUp', 'Launcher', 'Sdk', 'Codegen', 'Environment', 'Incremental', 'OfflineSave', 'RuntimeMemory', 'GpuStability', 'AudioXma', 'CrashDiagnostics', 'CpuRuntime', 'GpuPerformance', 'DisplayTiming', 'InputController', 'LauncherParity', 'Localization', 'GameplayQoL', 'LauncherRobustness', 'SavesProfilesAchievements', 'UpdaterHardening', 'BugReportFeedback', 'LinuxVulkanParity', 'BuildTestReleaseHardening', 'AdvancedGraphics', 'ReXGlueSdkMigration' |
            Where-Object { $_ -like "$word*" }
    })]
    [string]$Group = 'All',
    [string]$BuildDir,
    [string]$Iso,
    [string]$SdkDir,
    [string]$TrgDir,
    [ValidateRange(0, 64)][int]$Jobs = 0,
    [switch]$Sequential,
    [switch]$ListGroups,
    # Lote 17.5: the same as -Group ReXGlueSdkMigration.
    [switch]$Lote17_5,
    [switch]$Plan
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$Results = [System.Collections.Generic.List[object]]::new()
$ValidGroups = @('All', 'Installer', 'XDVDFS', 'InstallBuildDiagnostics', 'Icons', 'Media', 'Runtime', 'Worker', 'BringUp', 'Launcher', 'Sdk', 'Codegen', 'Environment', 'Incremental', 'OfflineSave', 'RuntimeMemory', 'GpuStability', 'AudioXma', 'CrashDiagnostics', 'CpuRuntime', 'GpuPerformance', 'DisplayTiming', 'InputController', 'LauncherParity', 'Localization', 'GameplayQoL', 'LauncherRobustness', 'SavesProfilesAchievements', 'UpdaterHardening', 'BugReportFeedback', 'LinuxVulkanParity', 'BuildTestReleaseHardening', 'AdvancedGraphics', 'ReXGlueSdkMigration')

if ($Lote17_5) { $Group = 'ReXGlueSdkMigration' }
if ($ListGroups) {
    Write-Host 'Test groups (tools\test.ps1 -Group <name>):'
    foreach ($name in $ValidGroups) { Write-Host "  $name" }
    exit 0
}
$matched = @($ValidGroups | Where-Object { $_ -ieq $Group })
if (-not $matched.Count) {
    Write-Host "Unknown test group '$Group'. Valid groups: $($ValidGroups -join ', ')" -ForegroundColor Red
    exit 2
}
$Group = $matched[0]

. (Join-Path $PSScriptRoot 'build-common.ps1')
. (Join-Path $PSScriptRoot '_progress.ps1')
. (Join-Path $PSScriptRoot '_test_history.ps1')
. (Join-Path $PSScriptRoot '_test_runner.ps1')

$script:Clock = [Diagnostics.Stopwatch]::StartNew()
$script:StartClock = [datetime]::Now
$script:Platform = if ($env:OS -eq 'Windows_NT') { 'windows' } else { 'linux' }
$script:Progress = $null
$script:History = $null
$script:PlannedNames = @()
$script:StepChecks = $null
$script:Totals = @{ Tests = 0; Checks = 0; Warnings = 0; Compiled = 0; BuildActions = 0 }
$script:JobPlan = Get-JobPlan -RequestedJobs $Jobs -EnvOverride "$($env:IM2_BUILD_JOBS)" -AvailableMemoryMB (Get-AvailableMemoryMB) -Sequential:$Sequential
$script:JobEnvironment = Get-JobEnvironment $script:JobPlan

# The steps this group will run, from a plan-only pass of this script in its own process; empty when that pass fails.
function Get-PlannedStepNames {
    $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath, '-Group', $Group, '-Plan')
    foreach ($pair in @(@('-BuildDir', $BuildDir), @('-Iso', $Iso), @('-SdkDir', $SdkDir), @('-TrgDir', $TrgDir))) {
        if ($pair[1]) { $arguments += $pair }
    }
    $run = Invoke-Streamed (Get-Process -Id $PID).Path $arguments $Root 90
    if ($run.TimedOut -or $run.ExitCode) { return @() }
    return @($run.Lines | Where-Object { $_ -cmatch '^PLAN\|' } | ForEach-Object { $_.Substring(5) } | Select-Object -Unique)
}

function Write-StepLine([string]$Text, $Color = $null) {
    if ($script:Progress) { Clear-ProgressLine $script:Progress }
    if ($Color) { Write-Host $Text -ForegroundColor $Color } else { Write-Host $Text }
}

function Start-Step([string]$Name) {
    $step = Get-ProgressGroup $script:Progress $Name
    if (-not $step) {
        $step = New-ProgressGroup $Name $script:Platform
        Add-ProgressGroup $script:Progress $step
    }
    $script:StepChecks = $null
    Start-ProgressGroup $script:Progress $Name $script:Clock.Elapsed.TotalSeconds
    $step.Detail = "group $Group"
}

function Complete-Step([string]$Name, [string]$Status) {
    Clear-ProgressLine $script:Progress
    Complete-ProgressGroup $script:Progress $Status $script:Clock.Elapsed.TotalSeconds $script:StepChecks $Name
    $finished = Get-ProgressGroup $script:Progress $Name
    $null = Add-TimingSample $script:History (Get-TimingKey $script:Platform $Group $Name) $Status $finished.Seconds $script:StepChecks
    if ($finished.Seconds -ge 30) { $null = Save-TestHistory $script:History }
    if ($null -ne $script:StepChecks) { $script:Totals.Checks += $script:StepChecks }
    $Results.Add([pscustomobject]@{ Check = $Name; Status = $Status; Seconds = [Math]::Round($finished.Seconds, 2); Checks = $script:StepChecks })
}

function Invoke-Check([string]$Name, [scriptblock]$Body) {
    if ($Plan) { $script:PlannedNames += $Name; return }
    Start-Step $Name
    Write-StepLine "== $Name"
    $status = 'PASS'
    try {
        & $Body
    } catch {
        $message = $_.Exception.Message
        if ($message -cmatch '^(BLOCKED_BY_ENVIRONMENT|NOT RUN|SKIP):') {
            Write-StepLine $message Yellow
            $status = $Matches[1]
        } else {
            Write-StepLine $message Red
            $status = 'FAIL'
        }
    }
    Complete-Step $Name $status
}

# A step that cannot run on this host or in this configuration: listed with its own state and never counted as PASS.
function Add-NotRun([string]$Name, [string]$Reason = '') {
    if ($Plan) { $script:PlannedNames += $Name; return }
    if ($Reason) { Write-StepLine "NOT RUN: $Name ($Reason)" Yellow }
    Start-Step $Name
    Complete-Step $Name 'NOT RUN'
}

# Runs a program under a real-time limit. Its lines are shown as they arrive and feed the progress line, the test and
# check counts and the warning count; the progress line is refreshed while it runs. Only this process tree is stopped.
function Invoke-Tool([string]$File, [string[]]$Arguments, [string]$WorkingDirectory, [int]$Seconds, [switch]$Quiet) {
    $onLine = {
        param($line)
        $child = ConvertFrom-ChildProgress $line
        if ($child) {
            $null = Set-ProgressChecks $script:Progress $script:Clock.Elapsed.TotalSeconds $child.Checks $child.Expected $child.Estimate $child.Detail
            return
        }
        if ($line -match '\bwarning:') { $script:Totals.Warnings++ }
        if ($line -match '^\[\d+/\d+\] (Building|Linking|Generating|Copying|Running|Creating)') {
            $script:Totals.BuildActions++
            if ($Matches[1] -eq 'Building') { $script:Totals.Compiled++ }
        }
        if ($line -match 'tests? passed, \d+ tests? failed out of (\d+)') { $script:Totals.Tests += [int]$Matches[1] }
        if (-not $Quiet) { Write-StepLine $line }
    }
    $onTick = { $null = Update-Progress $script:Progress $script:Clock.Elapsed.TotalSeconds }
    $run = Invoke-Streamed $File $Arguments $WorkingDirectory $Seconds $onLine $onTick $script:JobEnvironment
    $count = Get-FinalCheckCount $run.Lines
    if ($null -ne $count) { $script:StepChecks = $count }
    return $run
}

# Like Invoke-Tool with the output shown; the exit code is returned and a timeout is an error.
function Invoke-Bounded([string]$File, [string[]]$Arguments, [string]$WorkingDirectory, [int]$Seconds) {
    $run = Invoke-Tool $File $Arguments $WorkingDirectory $Seconds
    if ($run.TimedOut) { throw "$([IO.Path]::GetFileName($File)) did not finish within $Seconds s and was stopped" }
    return $run.ExitCode
}

# Like Invoke-Bounded, with the output captured; the exit code and the text are returned.
function Invoke-Captured([string]$File, [string[]]$Arguments, [string]$WorkingDirectory, [int]$Seconds) {
    $run = Invoke-Tool $File $Arguments $WorkingDirectory $Seconds -Quiet
    if ($run.TimedOut) { throw "$([IO.Path]::GetFileName($File)) did not finish within $Seconds s and was stopped" }
    return @{ ExitCode = $run.ExitCode; Output = ($run.Output + "`n") }
}

$WorkerDir = Join-Path $Root 'server/iron-man-2-bug-reports'

# Git's own bash, never the WSL launcher in the Windows folder.
function Get-ProjectBash {
    if ($env:OS -ne 'Windows_NT') {
        $found = Get-Command bash -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { return $found.Source }
        return $null
    }
    $git = Get-Command git -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $git) { return $null }
    $gitRoot = Split-Path (Split-Path $git.Source -Parent) -Parent
    foreach ($candidate in (Join-Path $gitRoot 'bin\bash.exe'), (Join-Path $gitRoot 'usr\bin\bash.exe')) {
        if ((Test-Path -LiteralPath $candidate -PathType Leaf) -and $candidate -notmatch '\\(Windows|WindowsApps)\\') { return $candidate }
    }
    return $null
}

function ConvertTo-PosixArgument([string]$Path) {
    return ([IO.Path]::GetFullPath($Path)) -replace '\\', '/'
}

$script:LinuxScratch = $null
$script:LinuxPreparedDir = $null

# The Linux and the Windows patch series applied, in order, on a clean copy of the pinned baseline, in a folder of this run.
function Initialize-PreparedSdkTrees {
    $baseline = Read-RuntimeBaseline
    $modular = Test-RuntimeModular
    $workName = if ($modular) { "rexglue-sdk-$($baseline.SDK_VERSION)-$($baseline.SDK_COMMIT.Substring(0, 12))" } else { 'rexglue-sdk-src' }
    $source = Join-Path $Root "out/$workName"
    $git = Get-Command git -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    $systemTar = Join-Path $env:SystemRoot 'System32\tar.exe'
    $tar = if (Test-Path -LiteralPath $systemTar -PathType Leaf) { [pscustomobject]@{ Source = $systemTar } } else { Get-Command tar -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1 }
    if (-not $git -or -not $tar) { throw 'BLOCKED_BY_ENVIRONMENT: git and tar are required to prepare the baseline trees.' }
    if (-not (Test-Path -LiteralPath (Join-Path $source '.git'))) {
        throw "BLOCKED_BY_ENVIRONMENT: out/$workName (the pinned ReXGlue clone) is absent; nothing is downloaded."
    }
    $safe = ConvertTo-PosixArgument $source
    $kind = Invoke-Captured $git.Source @('-c', "safe.directory=$safe", '-C', $source, 'cat-file', '-t', $baseline.SDK_COMMIT) $Root 60
    $baseRef = $baseline.SDK_COMMIT
    if ($kind.ExitCode -or $kind.Output.Trim() -ne 'commit') {
        $treeKind = $null
        if ($modular -and $baseline.SDK_GIT_TREE) {
            $treeKind = Invoke-Captured $git.Source @('-c', "safe.directory=$safe", '-C', $source, 'cat-file', '-t', "$($baseline.SDK_GIT_TREE)^{tree}") $Root 60
        }
        if (-not $treeKind -or $treeKind.ExitCode -or $treeKind.Output.Trim() -ne 'tree') {
            throw "BLOCKED_BY_ENVIRONMENT: the pinned baseline commit $($baseline.SDK_COMMIT) is not in out/$workName."
        }
        $baseRef = $baseline.SDK_GIT_TREE
    }
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ("im2-linux-prepared-" + [Guid]::NewGuid().ToString('N'))
    [void](New-Item -ItemType Directory -Path $scratch)
    $script:LinuxScratch = $scratch
    foreach ($platform in 'linux', 'windows') {
        $tree = Join-Path $scratch $platform
        [void](New-Item -ItemType Directory -Path $tree)
        $archive = Join-Path $scratch "$platform.tar"
        $code = Invoke-Bounded $git.Source @('-c', "safe.directory=$safe", '-C', $source, 'archive', '--format=tar', '-o', $archive,
            $baseRef, 'src', 'include', 'cmake', 'CMakeLists.txt', 'resources', 'tests') $Root 180
        if ($code) { throw "git archive of the baseline exited with $code" }
        $code = Invoke-Bounded $tar.Source @('-xf', $archive, '-C', $tree) $Root 180
        if ($code) { throw "tar exited with $code" }
        Remove-Item -LiteralPath $archive -Force
        $applied = 0
        foreach ($patch in Get-RuntimePatchFiles $platform) {
            $result = Invoke-Captured $git.Source @('-C', $tree, 'apply', '--whitespace=nowarn', $patch.FullName) $tree 60
            if ($result.ExitCode) { throw "$($patch.Name) does not apply to the $platform series on the baseline:`n$($result.Output)" }
            ++$applied
        }
        Write-Host "$platform series: $applied patches applied in order on the baseline $($baseline.SDK_COMMIT.Substring(0, 8))"
    }
    $script:LinuxPreparedDir = Join-Path $scratch 'linux'
}

# The release policy and the glibc gate of the AppDir, run against synthetic AppDirs and ELF files in a folder of this run.
function Test-LinuxAppDirGates {
    $bash = Get-ProjectBash
    if (-not $bash) { throw 'BLOCKED_BY_ENVIRONMENT: no POSIX shell (Git for Windows bash) was found; the WSL launcher is never used.' }
    $tools = Get-Command readelf -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $tools) { throw 'BLOCKED_BY_ENVIRONMENT: readelf (binutils) is not on PATH.' }
    $fixtureTool = Join-Path $BuildDir $(if ($env:OS -eq 'Windows_NT') { 'iron_man_2_linux_vulkan_parity_tests.exe' } else { 'iron_man_2_linux_vulkan_parity_tests' })
    if (-not (Test-Path -LiteralPath $fixtureTool -PathType Leaf)) { throw 'The fixture writer was not built.' }
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ("im2-appdir-gates-" + [Guid]::NewGuid().ToString('N'))
    [void](New-Item -ItemType Directory -Path $scratch)
    try {
        $made = Invoke-Captured $fixtureTool @('--write-fixtures', $scratch) $Root 60
        if ($made.ExitCode) { throw "The fixture writer exited with $($made.ExitCode):`n$($made.Output)" }
        $glibcGate = ConvertTo-PosixArgument (Join-Path $PSScriptRoot 'check-glibc-baseline.sh')
        $appDirGate = ConvertTo-PosixArgument (Join-Path $PSScriptRoot 'check-appdir.sh')
        $self = Invoke-Captured $bash @($glibcGate, '--self-test') $Root 60
        if ($self.ExitCode) { throw "check-glibc-baseline.sh --self-test exited with $($self.ExitCode):`n$($self.Output)" }

        $expectations = @{
            'missing-program' = 'missing: usr/bin/iron_man_2'
            'missing-gpu-plugin' = 'missing: usr/bin/librexgpu-xenos-vulkan.so'
            'missing-runtime-module' = 'missing: usr/bin/librexkernel.so'
            'stock-monolithic-runtime' = 'library outside the ReXGlue stack in usr/bin: librexruntime.so'
            'missing-licenses' = 'missing: usr/share/doc/iron_man_2/THIRD-PARTY-LICENSES-LINUX.txt'
            'missing-icon' = 'is not in the AppDir root'
            'missing-hicolor-icon' = 'missing: usr/share/icons/hicolor/256x256/apps/iron_man_2.png'
            'icon-not-png' = 'iron_man_2.png is not a PNG file'
            'icon-wrong-size' = 'usr/share/icons/hicolor/256x256/apps/iron_man_2.png is 128x128, not 256x256'
            'icon-not-square' = '.DirIcon is 256x192, not 256x256'
            'icon-sixteen-bit' = 'iron_man_2.png is not an 8-bit RGB or RGBA PNG'
            'icon-palette' = 'iron_man_2.png is not an 8-bit RGB or RGBA PNG'
            'wrong-wm-class' = 'StartupWMClass'
            'game-executable' = 'forbidden name: usr/bin/default.xex'
            'game-folder' = 'forbidden name: usr/bin/game'
            'iso-image' = 'forbidden file type: usr/share/disc.iso'
            'title-update' = 'forbidden file type: usr/share/update.xexp'
            'user-data' = 'forbidden name: usr/bin/user_data'
            'profiles-and-achievements' = 'forbidden name: usr/bin/profiles'
            'logs-and-dumps' = 'forbidden file type: usr/bin/crash.dmp'
            'caches' = 'forbidden name: usr/bin/cache'
            'settings-file' = 'forbidden name: usr/bin/settings.toml'
            'renderdoc-library' = 'RenderDoc or Vulkan layer file: usr/lib/librenderdoc.so'
            'validation-layer' = 'RenderDoc or Vulkan layer file: usr/lib/libVkLayer_khronos_validation.so'
            'layer-manifest' = 'RenderDoc or Vulkan layer file: usr/share/vulkan/implicit_layer.d'
            'links-renderdoc' = 'links RenderDoc'
            'windows-binary' = 'Windows binary: usr/bin/tool.bin'
            'xbox-package' = 'Xbox 360 package: usr/share/pack.bin'
            'temporary-diagnostics' = 'DEBUG_SAULO'
            'developer-path' = 'local path in file: usr/share/build-info.txt'
            'unexpected-root-entry' = 'unexpected root entry: extras'
            'absolute-runpath' = 'not relative to $ORIGIN'
            'mixed-runpath' = "RUNPATH entry '/opt/local/lib'"
            'program-without-runpath' = 'usr/bin/iron_man_2 has no RUNPATH'
            'glibc-too-new' = 'needs GLIBC_2.35, above the glibc 2.31 baseline'
            'glibc-runtime-bundled' = 'glibc runtime is bundled'
            'bundled-cxx-too-old' = 'the bundled libstdc++ provides GLIBCXX_3.4.28'
        }
        $rows = @(Get-Content -LiteralPath (Join-Path $scratch 'manifest.tsv') -Encoding UTF8 | Where-Object { $_ })
        $good = 0
        $refused = 0
        $logs = Join-Path $scratch 'logs'
        [void](New-Item -ItemType Directory -Path $logs)
        $running = @()
        $finished = @{}
        $collect = {
            param($entry)
            $entry.Process.WaitForExit()
            $text = ''
            foreach ($file in $entry.Out, $entry.Err) {
                if (Test-Path -LiteralPath $file) { $text += [string](Get-Content -LiteralPath $file -Raw -Encoding UTF8) + "`n" }
            }
            $finished[$entry.Name] = @{ ExitCode = $entry.Process.ExitCode; Output = $text }
        }
        $deadlineSeconds = 120
        $workers = 4
        try {
            foreach ($row in $rows) {
                $fields = $row -split "`t"
                while (@($running | Where-Object { -not $_.Process.HasExited }).Count -ge $workers) { Start-Sleep -Milliseconds 100 }
                foreach ($done in @($running | Where-Object { $_.Process.HasExited })) { & $collect $done; $running = @($running | Where-Object { $_ -ne $done }) }
                $entry = @{ Name = $fields[0]; Out = Join-Path $logs "$($fields[0]).out"; Err = Join-Path $logs "$($fields[0]).err"; Started = Get-Date }
                $quoted = @($appDirGate, '--forbid-path', '/home/builder', (ConvertTo-PosixArgument $fields[2])) | ForEach-Object { if ($_ -match '[\s"]') { '"' + $_ + '"' } else { $_ } }
                $entry.Process = Start-Process -FilePath $bash -ArgumentList $quoted -WorkingDirectory $Root -PassThru -NoNewWindow `
                    -RedirectStandardOutput $entry.Out -RedirectStandardError $entry.Err
                $null = $entry.Process.Handle
                $running += $entry
                foreach ($late in $running) {
                    if (-not $late.Process.HasExited -and ((Get-Date) - $late.Started).TotalSeconds -gt $deadlineSeconds) {
                        throw "The AppDir fixture '$($late.Name)' did not finish within $deadlineSeconds s."
                    }
                }
            }
            while ($running.Count) {
                foreach ($late in $running) {
                    if (-not $late.Process.HasExited -and ((Get-Date) - $late.Started).TotalSeconds -gt $deadlineSeconds) {
                        throw "The AppDir fixture '$($late.Name)' did not finish within $deadlineSeconds s."
                    }
                }
                foreach ($done in @($running | Where-Object { $_.Process.HasExited })) { & $collect $done; $running = @($running | Where-Object { $_ -ne $done }) }
                if ($running.Count) { Start-Sleep -Milliseconds 100 }
            }
        } finally {
            foreach ($left in $running) {
                if (-not $left.Process.HasExited) { try { $left.Process.Kill($true) } catch { } }
            }
        }
        foreach ($row in $rows) {
            $fields = $row -split "`t"
            $name = $fields[0]
            $result = $finished[$name]
            if (-not $result) { throw "The AppDir fixture '$name' produced no result." }
            if ([int]$fields[1] -eq 0) {
                if ($result.ExitCode) { throw "The AppDir fixture '$name' must pass the policy but exited with $($result.ExitCode):`n$($result.Output)" }
                ++$good
            } else {
                if ($result.ExitCode -ne 1) { throw "The AppDir fixture '$name' must be refused (exit 1) but exited with $($result.ExitCode):`n$($result.Output)" }
                if (-not $expectations.ContainsKey($name)) { throw "The AppDir fixture '$name' has no expected message." }
                if (-not $result.Output.Contains($expectations[$name])) { throw "The AppDir fixture '$name' was refused for another reason than '$($expectations[$name])':`n$($result.Output)" }
                ++$refused
            }
        }
        if ($good -lt 2 -or $refused -ne $expectations.Count) { throw "Unexpected fixture set: $good accepted, $refused refused, $($expectations.Count) expected." }
        Write-Host "AppDir policy: $good layouts accepted, $refused refused for the expected reason."
    } finally {
        Remove-OwnScratch $scratch 'im2-appdir-gates-'
    }
}

# AppRun picks the bundled C++ runtime only when the system's lacks GLIBCXX_3.4.32; checked with Git's bash, a stand-in for
# ldconfig and a stand-in for the program, all in a folder of this run.
function Test-LinuxAppRunSelection {
    $bash = Get-ProjectBash
    if (-not $bash) { throw 'BLOCKED_BY_ENVIRONMENT: no POSIX shell (Git for Windows bash) was found; the WSL launcher is never used.' }
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ("im2-apprun-" + [Guid]::NewGuid().ToString('N'))
    [void](New-Item -ItemType Directory -Path $scratch)
    $savedPath = $env:PATH
    $savedLibraryPath = $env:LD_LIBRARY_PATH
    try {
        $app = Join-Path $scratch 'app'
        $fakeBin = Join-Path $scratch 'bin'
        $system = Join-Path $scratch 'system'
        foreach ($folder in "$app\usr\bin", "$app\usr\lib", $fakeBin, $system) { [void](New-Item -ItemType Directory -Path $folder) }
        $utf8 = New-Object System.Text.UTF8Encoding($false)
        Copy-Item -LiteralPath (Join-Path $Root 'packaging\linux\AppRun') -Destination (Join-Path $app 'AppRun')
        [IO.File]::WriteAllText((Join-Path $app 'usr\bin\iron_man_2'), "#!/bin/sh`necho `"LD=`${LD_LIBRARY_PATH-unset}`"`necho `"ARGS=`$#:`$1|`$2`"`n", $utf8)
        [IO.File]::WriteAllText((Join-Path $app 'usr\lib\libstdc++.so.6'), "bundled GLIBCXX_3.4.32`n", $utf8)
        $systemLibrary = ConvertTo-PosixArgument (Join-Path $system 'libstdc++.so.6')
        [IO.File]::WriteAllText((Join-Path $fakeBin 'ldconfig'), "#!/bin/sh`nif [ -f `"$systemLibrary`" ]; then echo `"`tlibstdc++.so.6 (libc6,x86-64) => $systemLibrary`"; fi`n", $utf8)
        $appRun = ConvertTo-PosixArgument (Join-Path $app 'AppRun')
        $bundled = ConvertTo-PosixArgument (Join-Path $app 'usr\lib')
        $env:PATH = "$fakeBin;$savedPath"
        $cases = @(
            @{ Name = 'a system libstdc++ with GLIBCXX_3.4.32 wins'; Library = "system GLIBCXX_3.4.32`n"; Inherited = $null; Expected = 'LD=unset' }
            @{ Name = 'a system libstdc++ with GLIBCXX_3.4.32 keeps the inherited path'; Library = "system GLIBCXX_3.4.32`n"; Inherited = '/opt/x'; Expected = 'LD=/opt/x' }
            @{ Name = 'an older system libstdc++ gets the bundled copy first'; Library = "system GLIBCXX_3.4.28`n"; Inherited = $null; Expected = "LD=$bundled" }
            @{ Name = 'the bundled copy goes before an inherited path'; Library = "system GLIBCXX_3.4.28`n"; Inherited = '/opt/x'; Expected = "LD=${bundled}:/opt/x" }
        )
        foreach ($case in $cases) {
            [IO.File]::WriteAllText((Join-Path $system 'libstdc++.so.6'), $case.Library, $utf8)
            if ($null -eq $case.Inherited) { Remove-Item Env:\LD_LIBRARY_PATH -ErrorAction SilentlyContinue } else { $env:LD_LIBRARY_PATH = $case.Inherited }
            $result = Invoke-Captured $bash @($appRun, 'first argument', 'second') $Root 60
            if ($result.ExitCode) { throw "AppRun ($($case.Name)) exited with $($result.ExitCode):`n$($result.Output)" }
            $drive = if ($case.Expected -match '^LD=([A-Za-z]):(/.*)$') { "LD=/$($Matches[1].ToLowerInvariant())$($Matches[2])" } else { $case.Expected }
            if (-not ($result.Output -split "`r?`n" | Where-Object { $_ -ceq $case.Expected -or $_ -ceq $drive })) {
                throw "AppRun ($($case.Name)): expected '$($case.Expected)' in:`n$($result.Output)"
            }
            if (-not ($result.Output -split "`r?`n" | Where-Object { $_ -ceq 'ARGS=2:first argument|second' })) {
                throw "AppRun ($($case.Name)) did not pass its arguments through:`n$($result.Output)"
            }
        }
        Write-Host "AppRun library selection: $($cases.Count) cases as expected."
    } finally {
        $env:PATH = $savedPath
        if ($null -eq $savedLibraryPath) { Remove-Item Env:\LD_LIBRARY_PATH -ErrorAction SilentlyContinue } else { $env:LD_LIBRARY_PATH = $savedLibraryPath }
        Remove-OwnScratch $scratch 'im2-apprun-'
    }
}

function Remove-OwnScratch([string]$Path, [string]$Prefix) {
    if ($Path -and (Split-Path -Leaf $Path) -like "$Prefix*" -and
        [IO.Path]::GetFullPath((Split-Path -Parent $Path)).TrimEnd('\', '/') -eq [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\', '/') -and
        (Test-Path -LiteralPath $Path)) {
        Remove-Item -LiteralPath $Path -Recurse -Force -ErrorAction SilentlyContinue
    }
}

# The Worker's own protocol code behind a WebSocket on 127.0.0.1, with a free port and a finite life, owned by this run.
function Start-ReportService([int]$Seconds) {
    $node = Get-Command node -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $node) { throw 'node is not installed; the report service tests cannot run.' }
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ("im2-report-service-" + [Guid]::NewGuid().ToString('N'))
    [void](New-Item -ItemType Directory -Path $scratch)
    $stdout = Join-Path $scratch 'out.txt'
    $stderr = Join-Path $scratch 'err.txt'
    $server = Join-Path $WorkerDir 'local/server.js'
    $process = Start-Process -FilePath $node.Source -ArgumentList @("`"$server`"", '--max-seconds', "$Seconds") -WorkingDirectory $WorkerDir `
        -PassThru -NoNewWindow -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    $null = $process.Handle
    $service = @{ Process = $process; Scratch = $scratch; Url = $null }
    $until = [DateTime]::UtcNow.AddSeconds(20)
    while ([DateTime]::UtcNow -lt $until -and -not $process.HasExited) {
        $text = if (Test-Path -LiteralPath $stdout) { Get-Content -LiteralPath $stdout -Raw -ErrorAction SilentlyContinue } else { '' }
        if ($text -match 'LISTENING 127\.0\.0\.1:(\d+)') {
            $service.Url = "ws://127.0.0.1:$($Matches[1])/reports"
            return $service
        }
        Start-Sleep -Milliseconds 100
    }
    Stop-ReportService $service
    throw 'The loopback report service did not start.'
}

function Stop-ReportService($Service) {
    if (-not $Service) { return }
    $process = $Service.Process
    if ($process -and -not $process.HasExited) {
        try { $process.Kill($true) } catch { }
        [void]$process.WaitForExit(5000)
    }
    Remove-OwnScratch $Service.Scratch 'im2-report-service-'
}

function Invoke-WorkerSuite {
    $node = Get-Command node -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $node) { throw 'node is not installed.' }
    $code = Invoke-Bounded $node.Source @('--test', '--test-concurrency=1', 'test/') $WorkerDir 300
    if ($code) { throw "Node tests exited with $code" }
}

# tools/worker.ps1 against a stand-in wrangler: it must bundle without publishing, run in the Worker folder and pass the exit code on.
function Test-WorkerScript {
    $hostPath = (Get-Process -Id $PID).Path
    $script = Join-Path $PSScriptRoot 'worker.ps1'
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ("im2-worker-test-" + [Guid]::NewGuid().ToString('N'))
    [void](New-Item -ItemType Directory -Path $scratch)
    try {
        $code = Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script, '-Mode', 'Check') $Root 60
        if ($code) { throw "worker.ps1 -Mode Check exited with $code on the real configuration" }

        $broken = Join-Path $scratch 'broken'
        [void](New-Item -ItemType Directory -Path $broken)
        [IO.File]::WriteAllText((Join-Path $broken 'wrangler.toml'), "name = `"iron-man-2-bug-reports`"`nmain = `"src/worker.js`"`n")
        if ((Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script, '-Mode', 'Check', '-WorkerDir', $broken) $Root 60) -eq 0) {
            throw 'worker.ps1 accepted a Worker folder without its entry point'
        }
        $secret = Join-Path $scratch 'secret'
        Copy-Item -LiteralPath $WorkerDir -Destination $secret -Recurse -Exclude 'node_modules'
        Add-Content -LiteralPath (Join-Path $secret 'wrangler.toml') -Value "`nADMIN_TOKEN = `"placeholder`""
        if ((Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script, '-Mode', 'Check', '-WorkerDir', $secret) $Root 60) -eq 0) {
            throw 'worker.ps1 accepted a wrangler.toml that holds a secret'
        }

        $windows = $env:OS -eq 'Windows_NT'
        $record = Join-Path $scratch 'record.txt'
        foreach ($exit in 0, 7) {
            $fake = Join-Path $scratch $(if ($windows) { "wrangler$exit.cmd" } else { "wrangler$exit.sh" })
            if ($windows) {
                [IO.File]::WriteAllText($fake, "@echo off`r`n(echo %CD%& echo %*& echo token=%CLOUDFLARE_API_TOKEN%) > `"$record`"`r`nexit /b $exit`r`n")
            } else {
                [IO.File]::WriteAllText($fake, "#!/bin/sh`n{ pwd; echo `"`$*`"; echo token=`$CLOUDFLARE_API_TOKEN; } > `"$record`"`nexit $exit`n")
                & chmod +x $fake
            }
            if (Test-Path -LiteralPath $record) { Remove-Item -LiteralPath $record -Force }
            $env:CLOUDFLARE_API_TOKEN = 'must-not-reach-wrangler'
            try {
                $code = Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script, '-Mode', 'DryRun', '-WranglerPath', $fake) $Root 120
            } finally {
                Remove-Item Env:\CLOUDFLARE_API_TOKEN -ErrorAction SilentlyContinue
            }
            if ($code -ne $exit) { throw "worker.ps1 -Mode DryRun returned $code for a wrangler that exited with $exit" }
            $lines = @(Get-Content -LiteralPath $record)
            if ($lines.Count -lt 3) { throw 'The stand-in wrangler recorded nothing.' }
            if ($lines[1] -notmatch '(^|\s)deploy --dry-run --outdir ') { throw "Unexpected wrangler arguments: $($lines[1])" }
            if ($lines[1] -match 'publish|secret|migrations|--no-dry-run') { throw "Unexpected wrangler arguments: $($lines[1])" }
            if ([IO.Path]::GetFullPath($lines[0].Trim()).TrimEnd('\', '/') -ne [IO.Path]::GetFullPath($WorkerDir).TrimEnd('\', '/')) { throw "wrangler ran in $($lines[0]), not in the Worker folder" }
            if ($lines[2] -notmatch '^token=\s*$' -and $lines[2] -ne 'token=%CLOUDFLARE_API_TOKEN%') { throw 'A Cloudflare credential reached wrangler.' }
        }
        if ((Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script, '-Mode', 'DryRun', '-WranglerPath', (Join-Path $scratch 'missing.cmd')) $Root 60) -eq 0) {
            throw 'worker.ps1 -Mode DryRun succeeded without a wrangler'
        }
    } finally {
        Remove-OwnScratch $scratch 'im2-worker-test-'
    }
}

# The real Worker bundled by an installed wrangler, through tools/worker.ps1: nothing is published, no login, nothing downloaded.
function Test-WorkerRealDryRun {
    $suffix = if ($env:OS -eq 'Windows_NT') { '.cmd' } else { '' }
    $local = Join-Path $WorkerDir ('node_modules/.bin/wrangler' + $suffix)
    $installed = (Test-Path -LiteralPath $local -PathType Leaf) -or
        [bool](Get-Command ('wrangler' + $suffix) -CommandType Application -ErrorAction SilentlyContinue)
    if (-not $installed) {
        Write-Host 'Real wrangler DryRun: not run. wrangler is not installed in the Worker folder or globally; nothing is downloaded. The stand-in checks above still ran.'
        return
    }
    $hostPath = (Get-Process -Id $PID).Path
    $code = Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot 'worker.ps1'), '-Mode', 'DryRun', '-TimeoutSeconds', '120') $Root 180
    if ($code) { throw "worker.ps1 -Mode DryRun exited with $code against the installed wrangler" }
}

# The other PowerShell edition on this machine (5.1 beside 7 and the reverse); null when it is not installed.
function Get-OtherPowerShell {
    if ($PSVersionTable.PSEdition -eq 'Core') {
        $path = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
        if ($env:OS -eq 'Windows_NT' -and (Test-Path -LiteralPath $path -PathType Leaf)) { return $path }
        return $null
    }
    $found = Get-Command pwsh -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) { return $found.Source }
    return $null
}

# A PowerShell test script in its own process, under the current edition and, when asked, the other one. A script reports
# "<name>: passed (N checks)" and exits 0; its failures are printed as FAIL lines.
function Invoke-ScriptTest([string]$Relative, [int]$Seconds, [bool]$BothEditions) {
    $script = Join-Path $Root $Relative
    if (-not (Test-Path -LiteralPath $script -PathType Leaf)) { throw "The test script $Relative is missing." }
    $hosts = @([pscustomobject]@{ Path = (Get-Process -Id $PID).Path; Name = "PowerShell $($PSVersionTable.PSVersion)" })
    if ($BothEditions) {
        $other = Get-OtherPowerShell
        if ($other) { $hosts += [pscustomobject]@{ Path = $other; Name = 'the other PowerShell edition' } }
        else { Write-Host "${Relative}: the other PowerShell edition is not installed; it was not run there." -ForegroundColor Yellow }
    }
    $checks = 0
    foreach ($candidate in $hosts) {
        Write-Host "-- $Relative under $($candidate.Name)"
        $run = Invoke-Tool $candidate.Path @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $script) $Root $Seconds
        if ($run.TimedOut) { throw "$Relative did not finish within $Seconds s and was stopped" }
        if ($run.ExitCode) { throw "$Relative exited with $($run.ExitCode) under $($candidate.Name)" }
        if ($run.Output -notmatch 'passed \((\d+) checks\)') { throw "$Relative did not report its checks under $($candidate.Name)" }
        $checks += [int]$Matches[1]
    }
    $script:StepChecks = $checks
}

$InstallerLabel = if ($Group -eq 'XDVDFS') { '^xdvdfs$' } else { '^installer$' }
$CompiledGroups = @(
    @{ Groups = 'Installer', 'XDVDFS'; Check = 'Installer and XDVDFS'; Target = 'iron_man_2_installer_group'; Label = $InstallerLabel; Runtime = $false }
    @{ Groups = @('InstallBuildDiagnostics'); Check = 'Install source formats, build and content diagnostics, locators, import gate and Bug Report section'; Target = 'iron_man_2_install_build_diagnostics_group'; Label = '^install-build-diagnostics$'; Runtime = $false }
    @{ Groups = @('Icons'); Check = 'Launcher icons and Play gate'; Target = 'iron_man_2_icons_group'; Label = '^(icons|gate)$'; Runtime = $false }
    @{ Groups = @('OfflineSave'); Check = 'Offline save, profile and achievement persistence'; Target = 'iron_man_2_offline_save_group'; Label = '^(offline-save|profile|achievement)$'; Runtime = $true }
    @{ Groups = @('RuntimeMemory'); Check = 'Runtime memory and physical heap stress'; Target = 'iron_man_2_runtime_memory_group'; Label = '^runtime-memory$'; Runtime = $true }
    @{ Groups = @('GpuStability'); Check = 'GPU stability tests'; Target = 'iron_man_2_gpu_stability_group'; Label = '^gpu-stability$'; Runtime = $true }
    @{ Groups = @('AudioXma'); Check = 'Audio XMA tests'; Target = 'iron_man_2_audio_xma_group'; Label = '^audio-xma$'; Runtime = $true }
    @{ Groups = @('CrashDiagnostics'); Check = 'Crash diagnostics tests'; Target = 'iron_man_2_crash_diagnostics_group'; Label = '^crash-diagnostics$'; Runtime = $true }
    @{ Groups = @('CpuRuntime'); Check = 'CPU runtime, synchronization and PowerPC instruction tests'; Target = 'iron_man_2_cpu_runtime_group'; Label = '^cpu-runtime$'; Runtime = $true }
    @{ Groups = @('GpuPerformance'); Check = 'GPU performance, register, EDRAM and submission tests'; Target = 'iron_man_2_gpu_performance_group'; Label = '^gpu-performance$'; Runtime = $true }
    @{ Groups = @('DisplayTiming'); Check = 'Frame pacing, presentation and display settings tests'; Target = 'iron_man_2_display_timing_group'; Label = '^display-timing$'; Runtime = $true }
    @{ Groups = @('InputController'); Check = 'Controls, keyboard remapping, controller database and cursor tests'; Target = 'iron_man_2_input_controller_group'; Label = '^input-controller$'; Runtime = $true }
    @{ Groups = @('LauncherParity'); Check = 'Launcher pages, settings, graphics card, Skip intro and in-game readouts'; Target = 'iron_man_2_launcher_parity_group'; Label = '^launcher-parity$'; Runtime = $true }
    @{ Groups = @('Localization'); Check = 'One Language setting and its migration, Portuguese (Brazil) game text and achievement tables, translated string table package and the removed Aspect Ratio and Button prompts'; Target = 'iron_man_2_localization_group'; Label = '^localization$'; Runtime = $true }
    @{ Groups = @('GameplayQoL'); Check = 'Subtitles setting and guest preference, six-language Exit Game labels, row selection wiring and the one-shot host exit'; Target = 'iron_man_2_gameplay_qol_group'; Label = '^gameplay-qol$'; Runtime = $true }
    @{ Groups = @('LauncherRobustness'); Check = 'Launcher pacing, first frame, graphics detection and recovery, displays, placement, F11 and lifecycle'; Target = 'iron_man_2_launcher_robustness_group'; Label = '^launcher-robustness$'; Runtime = $true }
    @{ Groups = @('SavesProfilesAchievements'); Check = 'Saves, sign-in, profile settings, achievements, user_data migration and offline services'; Target = 'iron_man_2_saves_profiles_achievements_group'; Label = '^saves-profiles-achievements$'; Runtime = $true }
    @{ Groups = @('UpdaterHardening'); Check = 'Updater releases, checksums, downloads, ZIP safety, install transaction, recovery and helper'; Target = 'iron_man_2_updater_hardening_group'; Label = '^updater-hardening$'; Runtime = $true }
    @{ Groups = @('BugReportFeedback'); Check = 'Bug Report client, receipts, messages, player feedback and crash dumps against the Worker protocol on loopback'; Target = 'iron_man_2_bug_report_feedback_group'; Label = '^bug-report-feedback$'; Runtime = $true; Service = $true }
    @{ Groups = @('BuildTestReleaseHardening'); Check = 'Host CPU requirements, release naming and version tests (compiled)'; Target = 'iron_man_2_build_test_release_hardening_group'; Label = '^build-test-release-hardening$'; Runtime = $true }
    @{ Groups = @('AdvancedGraphics'); Check = 'Graphics page options, removed graphics settings, MSAA and render target path, configuration and patches 0201 to 0204'; Target = 'iron_man_2_advanced_graphics_group'; Label = '^advanced-graphics$'; Runtime = $true; LinuxTree = $true }
    @{ Groups = @('ReXGlueSdkMigration'); Check = 'v0.13.1 runtime identity and module hashes, settings migration of old player files, session log and lifecycle, Skip intro hook, physical heap, save persistence and render scale rules'; Target = 'iron_man_2_rexglue_sdk_migration_group'; Label = '^rexglue-sdk-migration$'; Runtime = $true }
    @{ Groups = @('LinuxVulkanParity'); Check = 'Vulkan pipeline cache helper, Linux patch contents, prepared Linux tree, RenderDoc policy and AppDir fixtures'; Target = 'iron_man_2_linux_vulkan_parity_group'; Label = '^linux-vulkan-parity$'; Runtime = $true; LinuxTree = $true }
)
$Selected = @($CompiledGroups | Where-Object { $Group -eq 'All' -or $_.Groups -contains $Group })
$ReadMedia = $Group -eq 'Media' -or ($Iso -and $Group -in 'All', 'Installer', 'XDVDFS')
$CTest = $null

if (-not $Plan) {
    $script:PlannedNames = @(Get-PlannedStepNames)
    $script:History = New-TestHistory (Join-Path $Root 'out/test-history/timings.json')
    $interactive = Test-InteractiveConsole
    $planned = @($script:PlannedNames | ForEach-Object {
        $estimate = Get-DurationEstimate $script:History $script:Platform $Group $_
        New-ProgressGroup $_ $script:Platform $estimate.Seconds $estimate.Known $estimate.Previous
    })
    $script:Progress = New-ProgressReporter $planned $script:Clock.Elapsed.TotalSeconds $interactive {
        param([string]$Text, [bool]$NoNewline)
        if ($NoNewline) { Write-Host $Text -NoNewline } else { Write-Host $Text }
    } 0 $script:StartClock
    $memory = if ($null -ne $script:JobPlan.AvailableMemoryMB) { "$($script:JobPlan.AvailableMemoryMB) MiB free" } else { 'memory unknown' }
    Write-Host "Group ${Group}: $($planned.Count) step(s) planned. Jobs: $($script:JobPlan.Jobs) ($($script:JobPlan.Source); $memory, $($script:JobPlan.CpuCount) logical CPUs); tests run one at a time."
    Write-Host $(if ($interactive) { 'Progress: animated line (IM2_TEST_ANIMATE=0 for plain lines)' } else { 'Progress: plain RUNNING lines every 30 s (IM2_TEST_ANIMATE=1 forces the animated line)' }) -ForegroundColor DarkGray
    if ($script:History.Problem) { Write-Host "Timing history: the file was $($script:History.Problem), so this run starts without it." -ForegroundColor Yellow }
}

if ($Selected.Count -or $ReadMedia) {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    . (Join-Path $PSScriptRoot 'build-common.ps1')
    . (Join-Path $PSScriptRoot 'test-build.ps1')
    Invoke-Check 'Test configuration, runtime staging and incremental build' {
        $script:BuildDir = Resolve-TestBuildDir $Root $BuildDir
        $targets = @($Selected | ForEach-Object { $_.Target })
        if ($ReadMedia) { $targets += 'iron_man_2_installer_tests' }
        $script:CTest = Invoke-TestBuild $Root $script:BuildDir ($targets | Select-Object -Unique) (@($Selected | Where-Object { $_.Runtime }).Count -gt 0)
    }
}

if ($Group -in 'All', 'LinuxVulkanParity', 'AdvancedGraphics') {
    Invoke-Check 'Linux and Windows patch series apply in order on the pinned baseline' { Initialize-PreparedSdkTrees }
}

foreach ($entry in $Selected) {
    Invoke-Check $entry.Check {
        if (-not $CTest) { throw 'Not run: the test build did not succeed.' }
        $service = $null
        try {
            if ($entry.LinuxTree) {
                if (-not $script:LinuxPreparedDir) { throw 'NOT RUN: the prepared Linux tree is unavailable, so its source checks cannot run.' }
                $env:IM2_LINUX_PREPARED_DIR = $script:LinuxPreparedDir
            }
            if ($entry.Service) {
                $service = Start-ReportService 420
                $env:IM2_TEST_REPORT_SERVICE = $service.Url
                Write-Host "Loopback report service on $($service.Url)"
            }
            $run = Invoke-Tool $CTest @('--test-dir', $BuildDir, '-L', $entry.Label, '--output-on-failure', '--parallel', '1', '--no-tests=error', '--timeout', '240') $Root 1500
            if ($run.TimedOut) { throw 'CTest did not finish within 1500 s and was stopped' }
            if ($run.ExitCode) { throw "CTest exited with $($run.ExitCode)" }
        } finally {
            Remove-Item Env:\IM2_TEST_REPORT_SERVICE -ErrorAction SilentlyContinue
            Remove-Item Env:\IM2_LINUX_PREPARED_DIR -ErrorAction SilentlyContinue
            Stop-ReportService $service
        }
    }
}

if ($Group -in 'All', 'BuildTestReleaseHardening') {
    $hardeningTests = @(
        @{ Check = 'Runtime workflow: baseline, fingerprint, stamp, stock and stale files, staging and platform independence'; Script = 'tests/runtime_workflow_tests.ps1'; Seconds = 150; Both = $true }
        @{ Check = 'Incremental build: timestamps, stable partitions, precompiled headers and write-if-changed on isolated fixtures'; Script = 'tests/incremental_build_tests.ps1'; Seconds = 400; Both = $false }
        @{ Check = 'Codegen and CPU gates: declared, compiled and linked symbols, instruction baseline'; Script = 'tests/codegen_cpu_gate_tests.ps1'; Seconds = 300; Both = $false }
        @{ Check = 'Codegen publication: required headers, incomplete output, regeneration and write-if-changed'; Script = 'tests/codegen_publication_tests.ps1'; Seconds = 240; Both = $false }
        @{ Check = 'Test runner: progress, ETA, history, job plan, timeouts and exit codes'; Script = 'tests/test_runner_tests.ps1'; Seconds = 240; Both = $true }
        @{ Check = 'Release hardening: version, names, SHA-256, content scanner and packaging safety'; Script = 'tests/release_hardening_tests.ps1'; Seconds = 300; Both = $true }
    )
    foreach ($entry in $hardeningTests) {
        Invoke-Check $entry.Check { Invoke-ScriptTest $entry.Script $entry.Seconds $entry.Both }
    }
}

if ($Group -in 'All', 'ReXGlueSdkMigration') {
    Invoke-Check 'ReXGlue v0.13.1 migration: stack selector, baseline, patch inventory and ledger' {
        Invoke-ScriptTest 'tests/rexglue_sdk_migration_tests.ps1' 120 $true
    }
}

if ($ReadMedia) {
    Invoke-Check 'Original disc metadata and executable fingerprint' {
        if (-not $CTest) { throw 'Not run: the test build did not succeed.' }
        if (-not $Iso) { throw 'Pass -Iso for the read-only source check.' }
        $name = if ($env:OS -eq 'Windows_NT') { 'iron_man_2_installer_tests.exe' } else { 'iron_man_2_installer_tests' }
        & (Join-Path $BuildDir $name) --validate-source (Resolve-Path -LiteralPath $Iso).Path
        if ($LASTEXITCODE) { throw "ISO validation exited with $LASTEXITCODE" }
    }
}

if ($Group -in 'All', 'LinuxVulkanParity') {
    Invoke-Check 'Linux AppDir release policy and glibc gate on synthetic AppDirs and ELF files' { Test-LinuxAppDirGates }
    Invoke-Check 'Linux AppRun selection of the bundled C++ runtime with a stand-in ldconfig and program' { Test-LinuxAppRunSelection }
    . (Join-Path $PSScriptRoot 'test-linux-scripts.ps1')
    Invoke-Check 'Modular Linux runtime scripts on a synthetic SDK with a stand-in compiler (not a Linux build)' { Test-LinuxRuntimeScripts }
}

if ($Group -in 'All', 'Runtime', 'ReXGlueSdkMigration', 'LinuxVulkanParity', 'AdvancedGraphics', 'CpuRuntime', 'GpuPerformance', 'DisplayTiming', 'InputController', 'LauncherParity', 'LauncherRobustness', 'SavesProfilesAchievements', 'UpdaterHardening', 'BugReportFeedback') {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    Invoke-Check 'ReXGlue patch inventory' {
        $baseline = Read-RuntimeBaseline
        if ($baseline.SDK_COMMIT -cnotmatch '^[0-9a-f]{40}$') { throw 'Invalid SDK commit' }
        $inventory = @(Get-Content -LiteralPath (Join-Path $RuntimePatchDir 'patches.txt') |
            Where-Object { $_ -notmatch '^\s*(#|$)' } | ForEach-Object {
                $fields = $_.Trim() -split '\s+'
                if ($fields.Count -lt 2) { throw "Invalid patch row: $_" }
                [pscustomobject]@{ Name = $fields[0]; Platforms = $fields[1] -split ',' }
            })
        foreach ($platform in 'windows', 'linux') {
            $actual = @((Get-RuntimePatchFiles $platform) | ForEach-Object Name)
            $listed = @($inventory | Where-Object { $_.Platforms -contains $platform } | ForEach-Object Name)
            if (($actual -join ',') -cne ($listed -join ',')) { throw "Patch order or platform differs for $platform" }
            Write-Host "$platform series: $($actual.Count) patches"
        }
    }

    $sdkPlatform = if ($env:OS -eq 'Windows_NT') { 'win-amd64' } else { 'linux-amd64' }
    $sdkDir = Join-Path $Root "tools/rexglue/$sdkPlatform"
    if (Test-Path -LiteralPath $sdkDir -PathType Container) {
        Invoke-Check 'Installed runtime, GPU plugin and fingerprint' {
            if ($env:OS -eq 'Windows_NT') {
                $hostPath = (Get-Process -Id $PID).Path
                & $hostPath -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build-patched-rexruntime.ps1') -Check
            } else {
                & bash (Join-Path $PSScriptRoot 'build-patched-rexruntime.sh') --check $sdkDir
            }
            if ($LASTEXITCODE) { throw "Runtime verification exited with $LASTEXITCODE" }
        }
    } else {
        Add-NotRun 'Installed runtime, GPU plugin and fingerprint' 'the project SDK is absent'
    }
}

if ($Group -eq 'CpuRuntime') {
    Invoke-Check 'Build directories with MinGW/MSYS tools and game build directories are refused' {
        foreach ($config in 'relwithdebinfo', 'release') {
            $refused = $false
            try { [void](Resolve-TestBuildDir $Root (Join-Path $Root "out/build/$(Get-TestPlatform)-$config")) } catch { $refused = $true }
            if (-not $refused) { throw "The test wrapper accepted the $config game build directory." }
        }
        $scratch = New-BuildScratch
        try {
            $cache = Join-Path $scratch 'CMakeCache.txt'
            [IO.File]::WriteAllText($cache, "CMAKE_GENERATOR:INTERNAL=Ninja`nCMAKE_MAKE_PROGRAM:FILEPATH=C:/Tools/ninja.exe`n")
            if (Find-ForeignTool $scratch) { throw 'A Visual Studio cache was reported as MinGW/MSYS.' }
            [IO.File]::AppendAllText($cache, "CMAKE_AR:FILEPATH=C:/msys64/mingw64/bin/ar.exe`n")
            if (-not (Find-ForeignTool $scratch)) { throw 'A MinGW/MSYS cache entry was not detected.' }
            [IO.File]::WriteAllText($cache, "CMAKE_GENERATOR:INTERNAL=Ninja`n")
            $detected = Join-Path $scratch 'CMakeFiles/4.0.0'
            [void](New-Item -ItemType Directory -Path $detected)
            [IO.File]::WriteAllText((Join-Path $detected 'CMakeCXXCompiler.cmake'), "set(CMAKE_RANLIB `"C:/msys64/mingw64/bin/ranlib.exe`")`n")
            if (-not (Find-ForeignTool $scratch)) { throw 'MinGW/MSYS tools in the compiler detection files were not detected.' }
        } finally {
            Remove-BuildScratch $scratch
        }
    }

    Invoke-Check 'Guest sources match the installed code generator' {
        $hostPath = (Get-Process -Id $PID).Path
        & $hostPath -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'codegen.ps1') -Check
        if ($LASTEXITCODE) { throw "Codegen verification exited with $LASTEXITCODE" }
    }
}

if ($Group -eq 'ReXGlueSdkMigration') {
    Invoke-Check 'Guest sources match the installed v0.13.1 code generator' {
        $hostPath = (Get-Process -Id $PID).Path
        & $hostPath -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'codegen.ps1') -Check
        if ($LASTEXITCODE) { throw "Codegen verification exited with $LASTEXITCODE" }
    }
}

if ($Group -eq 'GpuPerformance') {
    Invoke-Check 'GPU plugin ThinLTO and PGO without a foreign profile' {
        $windows = @((Get-RuntimePatchFiles 'windows') | ForEach-Object Name)
        foreach ($name in '0052-gpu-plugin-thinlto.windows.patch', '0056-gpu-plugin-pgo.windows.patch') {
            if ($windows -notcontains $name) { throw "$name is missing from the Windows series" }
        }
        $pgoDir = Join-Path $Root 'patches/rexglue-sdk-pgo'
        $mode = (Get-RuntimePgo).Mode
        if (Test-Path -LiteralPath $pgoDir) {
            Write-Host "GPU plugin PGO: $mode (profile in patches/rexglue-sdk-pgo)"
        } elseif ($mode -ne 'off') {
            throw "PGO is $mode without a project profile"
        } else {
            Write-Host 'GPU plugin PGO: off (no Iron Man 2 profile)'
        }
    }
}

if ($Group -in 'All', 'Worker', 'BugReportFeedback') {
    Invoke-Check 'Bug Report Worker: protocol, receipts, messages, feedback, crash dumps, dashboard and retention' { Invoke-WorkerSuite }
    Invoke-Check 'Worker script: configuration checks, bundle-only DryRun, exit codes and no credentials' { Test-WorkerScript }
    Invoke-Check 'Worker bundle: real wrangler DryRun when one is installed' { Test-WorkerRealDryRun }
}

if ($Group -eq 'BringUp') {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    . (Join-Path $PSScriptRoot 'build-common.ps1')
    . (Join-Path $PSScriptRoot 'codegen-inputs.ps1')
    . (Join-Path $PSScriptRoot 'dev-media.ps1')
    . (Join-Path $PSScriptRoot 'test-bringup.ps1')
    Invoke-Check 'Scratch path safety and cleanup' { Test-ScratchCleanup }
    if (@($Results | Where-Object Status -eq 'FAIL').Count) { exit 1 }
    Invoke-Check 'Host syntax and missing guest gate' { Test-GuestHost $SdkDir $TrgDir }
    if (@($Results | Where-Object Status -eq 'FAIL').Count) { exit 1 }
    Invoke-Check 'Guest metadata and staged fingerprint' { Test-BringUpFailures }
    Invoke-Check 'Development flow without a media argument' { Test-DevFlow }
}

if ($Group -eq 'Sdk') {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    . (Join-Path $PSScriptRoot 'build-common.ps1')
    . (Join-Path $PSScriptRoot 'sdk-source.ps1')
    . (Join-Path $PSScriptRoot 'test-bringup.ps1')
    . (Join-Path $PSScriptRoot 'test-sdk.ps1')
    Invoke-Check 'SDK tree verification and reuse' { Test-SdkSetup }
    Invoke-Check 'SDK download gate' { Test-SdkDownloadGate }
    Invoke-Check 'SDK download failures' { Test-SdkDownload }
}

# The translation against the player's own installed English table; the game text itself is never in the repository.
if ($Group -in 'All', 'Localization') {
    $installedTables = @(@(Join-Path $Root 'game') + @(Get-ChildItem -LiteralPath (Join-Path $Root 'out/build') -Directory -ErrorAction SilentlyContinue |
        ForEach-Object { Join-Path $_.FullName 'game' }) | Where-Object { Test-Path -LiteralPath (Join-Path $_ 'DVD_StringTables.pkg') -PathType Leaf })
    $python = Get-Command python -ErrorAction SilentlyContinue
    if ($installedTables -and $python) {
        Invoke-Check 'Portuguese (Brazil) coverage and integrity against the installed game (tools/localization/ptbr.py)' {
            $code = Invoke-Bounded $python.Source @('-I', '-X', 'utf8', (Join-Path $PSScriptRoot 'localization/ptbr.py'), 'coverage') $Root 120
            if ($code) { throw "ptbr.py coverage exited with $code" }
        }
    } else {
        Add-NotRun 'Portuguese (Brazil) coverage and integrity against the installed game (tools/localization/ptbr.py)' 'no installed game or no Python'
    }
}

if ($Group -in 'All', 'Localization', 'GameplayQoL') {
    $python = Get-Command python -ErrorAction SilentlyContinue
    if ($python) {
        Invoke-Check 'Gameplay QoL six-language strings (tools/localization/ptbr.py qol)' {
            $code = Invoke-Bounded $python.Source @('-I', '-X', 'utf8', (Join-Path $PSScriptRoot 'localization/ptbr.py'), 'qol') $Root 60
            if ($code) { throw "ptbr.py qol exited with $code" }
        }
    } else {
        Add-NotRun 'Gameplay QoL six-language strings (tools/localization/ptbr.py qol)' 'no Python'
    }
}

if ($Group -in 'All', 'Codegen') {
    Invoke-Check 'Function overrides and discovered functions' {
        & python (Join-Path $PSScriptRoot 'check-function-config.py')
        if ($LASTEXITCODE) { throw "Function configuration check exited with $LASTEXITCODE" }
    }
    if (Test-Path -LiteralPath (Join-Path $Root 'generated/default/iron_man_2_register.cpp')) {
        Invoke-Check 'Discovered functions in the generated sources' {
            & python (Join-Path $PSScriptRoot 'find-missing-functions.py') --verify
            if ($LASTEXITCODE) { throw "Discovered function verification exited with $LASTEXITCODE" }
        }
        Invoke-Check 'Missing-function scanner regression checks' {
            & python -I (Join-Path $PSScriptRoot 'find-missing-functions.py') --self-check
            if ($LASTEXITCODE) { throw "Scanner self-check exited with $LASTEXITCODE" }
        }
    } else {
        Add-NotRun 'Discovered functions in the generated sources' 'generated sources are absent'
    }
}

if ($Group -eq 'Codegen') {
    Invoke-Check 'Codegen publication: required headers, incomplete output, regeneration and write-if-changed' {
        Invoke-ScriptTest 'tests/codegen_publication_tests.ps1' 240 $false
    }
    if (Test-Path -LiteralPath (Join-Path $Root 'generated/codegen-inputs.stamp')) {
        Invoke-Check 'Guest output is complete and current' {
            $hostPath = (Get-Process -Id $PID).Path
            $code = Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot 'codegen.ps1'), '-Check') $Root 120
            if ($code) { throw "Codegen verification exited with $code" }
        }
        Invoke-Check 'Generated declarations, definitions and registrations agree' {
            $hostPath = (Get-Process -Id $PID).Path
            $code = Invoke-Bounded $hostPath @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot 'check-guest-symbols.ps1')) $Root 180
            if ($code) { throw "Guest symbol check exited with $code" }
        }
        if ($env:OS -eq 'Windows_NT') {
            Invoke-Check 'Generated guest units compile (PCH, init, register, first partition)' {
                . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
                . (Join-Path $PSScriptRoot 'build-common.ps1')
                . (Join-Path $PSScriptRoot 'test-build.ps1')
                $directory = Resolve-TestBuildDir $Root $BuildDir
                [void](Invoke-TestBuild $Root $directory @('iron_man_2_guest_compile_check') $false)
            }
        }
    } else {
        Add-NotRun 'Guest output is complete and current' 'generated sources are absent'
    }
}

if ($Group -eq 'Environment') {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    . (Join-Path $PSScriptRoot 'build-common.ps1')
    . (Join-Path $PSScriptRoot 'test-bringup.ps1')
    Invoke-Check 'Visual Studio environment import and restore' { Test-BuildEnvironment }
}

if ($Group -eq 'Incremental') {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    . (Join-Path $PSScriptRoot 'build-common.ps1')
    . (Join-Path $PSScriptRoot 'codegen-inputs.ps1')
    . (Join-Path $PSScriptRoot 'test-bringup.ps1')
    Invoke-Check 'Incremental publication, runtime staging and failure handling' { Test-BringUpFailures }
    if (@($Results | Where-Object Status -eq 'FAIL').Count) { exit 1 }
    Invoke-Check 'Codegen process failure' { Test-CodegenProcessFailure }
    if (@($Results | Where-Object Status -eq 'FAIL').Count) { exit 1 }
    Invoke-Check 'Memory-aware job selection' {
        if ((Get-BuildJobLimit -AvailableMemoryMB 3500 -CpuCount 16).Jobs -ne 1 -or
            (Get-BuildJobLimit -AvailableMemoryMB 9000 -CpuCount 16).Jobs -ne 4 -or
            (Get-BuildJobLimit -AvailableMemoryMB 16384 -CpuCount 16).Jobs -ne 8 -or
            (Get-BuildJobLimit -CpuCount 16 -EnvOverride '5').Jobs -ne 5 -or
            (Get-BuildJobLimit -RequestedJobs 3 -EnvOverride '5').Jobs -ne 3) {
            throw 'Unexpected job limit.'
        }
    }
}

if ($Group -eq 'Launcher') {
    . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
    . (Join-Path $PSScriptRoot 'build-common.ps1')
    . (Join-Path $PSScriptRoot 'test-bringup.ps1')
    Invoke-Check 'TRG Launcher patch series' { Test-LauncherSeries $TrgDir }
}

if ($script:LinuxScratch) { Remove-OwnScratch $script:LinuxScratch 'im2-linux-prepared-' }

if ($Group -eq 'LinuxVulkanParity') {
    $linuxBuild = Join-Path $Root 'out/build/linux-amd64-release'
    $bash = Get-ProjectBash
    if ($env:OS -ne 'Windows_NT' -and $bash -and (Test-Path -LiteralPath (Join-Path $linuxBuild 'iron_man_2') -PathType Leaf)) {
        Invoke-Check 'Linux ELF symbols (GLIBC, GLIBCXX, CXXABI) and RUNPATH of the real release build' {
            . (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
            # The Release libraries as tools/rexglue-stack.sh (rexglue_staged_names) stages them.
            $omits = @(Get-RuntimeBaselineList 'SDK_RELEASE_OMITS')
            $libraries = @(Get-RuntimeBaselineList 'SDK_LINUX_MODULES' | Where-Object { $omits -notcontains $_ } |
                ForEach-Object { if ($_ -eq 'SDL3') { 'libSDL3.so.0' } else { "lib$_.so" } })
            $files = @('iron_man_2') + $libraries | ForEach-Object { Join-Path $linuxBuild $_ }
            $code = Invoke-Bounded $bash (@((Join-Path $PSScriptRoot 'check-glibc-baseline.sh'), '--max', '2.31') + $files) $Root 120
            if ($code) { throw "check-glibc-baseline.sh exited with $code" }
        }
    } else {
        Add-NotRun 'Linux ELF symbols (GLIBC, GLIBCXX, CXXABI) and RUNPATH of the real release build' 'no Linux release build on this host'
    }
    Add-NotRun 'Linux compilation, linking and runtime (POSIX waits, shared memory, Vulkan, VSync, no-display, AppImage)' 'needs a Linux build and run'
    if (-not $Plan) { Write-Host 'LinuxVulkanParity: the checks above that PASS were run on this host. Linux platform approval is NOT granted: the rows marked NOT RUN or BLOCKED_BY_ENVIRONMENT need a Linux build and run.' -ForegroundColor Yellow }
}

if ($Plan) {
    foreach ($name in $script:PlannedNames) { Write-Output "PLAN|$name" }
    exit 0
}

$now = $script:Clock.Elapsed.TotalSeconds
$failed = @($Results | Where-Object Status -eq 'FAIL')
Clear-ProgressLine $script:Progress
Write-Host ''
$previousRun = Get-PreviousRun $script:History $Group
foreach ($line in (Format-TimingReport $script:Progress $now $previousRun)) {
    if ($line -like 'WARNING:*') { Write-Host $line -ForegroundColor Yellow } else { Write-Host $line }
}
$null = Add-RunSample $script:History $Group (-not $failed.Count) $now $script:Progress.Groups.Count
$null = Save-TestHistory $script:History
if ($script:History.SaveProblem) { Write-Host "Timing history: not saved ($($script:History.SaveProblem))" -ForegroundColor Yellow }

Write-Host ''
$Results | Format-Table Check, Status, Seconds, Checks -AutoSize
$counts = foreach ($state in 'PASS', 'FAIL', 'SKIP', 'NOT RUN', 'BLOCKED_BY_ENVIRONMENT') { '{0} {1}' -f @($Results | Where-Object Status -eq $state).Count, $state }
Write-Host ("Result: {0} | Tests {1} | Checks {2} | Compiled units {3} | Compiler warnings {4}" -f ($counts -join ', '), $script:Totals.Tests, (Format-Count $script:Totals.Checks), $script:Totals.Compiled, $script:Totals.Warnings)
if ($failed.Count) { exit 1 }
if (-not @($Results | Where-Object Status -eq 'PASS').Count) { exit 2 }
exit 0