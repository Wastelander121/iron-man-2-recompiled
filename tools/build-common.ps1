function Get-BuildToolchain {
    if ($script:BuildToolchain) { return $script:BuildToolchain }
    $vsRoot = Get-VisualStudioRoot
    $llvm = Join-Path $vsRoot 'VC\Tools\Llvm\x64\bin'
    $toolchain = @{
        VsDevCmd = Join-Path $vsRoot 'Common7\Tools\VsDevCmd.bat'
        LlvmBin  = $llvm
        Clang    = Join-Path $llvm 'clang.exe'
        ClangXX  = Join-Path $llvm 'clang++.exe'
        LldLink  = Join-Path $llvm 'lld-link.exe'
        CMake    = Join-Path $vsRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
        Ninja    = Join-Path $vsRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
    }
    foreach ($tool in @($toolchain.VsDevCmd, $toolchain.Clang, $toolchain.ClangXX, $toolchain.LldLink, $toolchain.CMake, $toolchain.Ninja)) {
        if (-not (Test-Path -LiteralPath $tool)) { throw "Required tool not found: $tool" }
    }
    $script:BuildToolchain = $toolchain
    return $toolchain
}

function Save-BuildEnvironment {
    return [Environment]::GetEnvironmentVariables()
}

function Restore-BuildEnvironment($Saved) {
    foreach ($name in @([Environment]::GetEnvironmentVariables().Keys)) {
        if (-not $Saved.Contains($name)) { Remove-Item -LiteralPath "Env:$name" -ErrorAction SilentlyContinue }
    }
    foreach ($name in $Saved.Keys) { Set-Item -LiteralPath "Env:$name" -Value $Saved[$name] }
}

function Import-BuildEnvironment($Toolchain) {
    if (-not $Toolchain.ContainsKey('Environment')) {
        $start = [Diagnostics.ProcessStartInfo]::new()
        $start.FileName = Join-Path $env:SystemRoot 'System32\cmd.exe'
        $start.Arguments = '/d /s /c ""' + $Toolchain.VsDevCmd + '" -arch=x64 -host_arch=x64 -no_logo >nul && set"'
        $start.UseShellExecute = $false
        $start.CreateNoWindow = $true
        $start.RedirectStandardOutput = $true
        $start.RedirectStandardError = $true
        # Keep cmd's environment expansions within its 8191-character limit.
        $vars = $start.EnvironmentVariables
        $vars.Clear()
        foreach ($name in 'SystemRoot', 'SystemDrive', 'ComSpec', 'TEMP', 'TMP', 'ProgramFiles', 'ProgramFiles(x86)',
            'ProgramW6432', 'CommonProgramFiles', 'CommonProgramFiles(x86)', 'ProgramData', 'USERPROFILE', 'LOCALAPPDATA', 'APPDATA', 'PROCESSOR_ARCHITECTURE') {
            $value = [Environment]::GetEnvironmentVariable($name)
            if ($value) { $vars[$name] = $value }
        }
        $installer = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer'
        $vars['PATH'] = "$env:SystemRoot\System32;$env:SystemRoot;$installer"
        $vars['PATHEXT'] = '.COM;.EXE;.BAT;.CMD'
        $vars['VSCMD_SKIP_SENDTELEMETRY'] = '1'
        $process = [Diagnostics.Process]::Start($start)
        try {
            $stdout = $process.StandardOutput.ReadToEndAsync()
            $stderr = $process.StandardError.ReadToEndAsync()
            $process.WaitForExit()
            $diagnostics = $stderr.Result.Trim()
            if ($process.ExitCode -or $diagnostics) { throw "VsDevCmd.bat failed ($($process.ExitCode)): $diagnostics" }
            $imported = @{}
            foreach ($line in ($stdout.Result -split '\r?\n')) {
                if ($line -match '^([^=]+)=(.*)$' -and ($Matches[1] -eq 'PATH' -or -not $vars.ContainsKey($Matches[1]) -or $vars[$Matches[1]] -cne $Matches[2])) {
                    $imported[$Matches[1]] = $Matches[2]
                }
            }
        } finally { $process.Dispose() }
        if (-not $imported['VCToolsVersion'] -or $imported['VSCMD_ARG_TGT_ARCH'] -ne 'x64') {
            throw 'VsDevCmd.bat did not set up the x64 environment'
        }
        $Toolchain.Environment = $imported
    }
    $paths = @($Toolchain.LlvmBin, (Split-Path $Toolchain.CMake), (Split-Path $Toolchain.Ninja))
    $paths += $Toolchain.Environment.PATH -split ';'
    $paths += Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0'
    $git = Get-Command git.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($git) { $paths += Split-Path $git.Source }
    foreach ($name in $Toolchain.Environment.Keys) {
        if ($name -ne 'PATH') { [Environment]::SetEnvironmentVariable($name, $Toolchain.Environment[$name]) }
    }
    $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $merged = (@($paths) + ($env:PATH -split ';') | Where-Object {
        $_ -and $_ -notmatch '(?:^|[\\/])msys64(?:[\\/]|$)' -and $seen.Add($_.TrimEnd('\', '/'))
    }) -join ';'
    $env:PATH = if ($merged.Length -lt 8000) { $merged } else { $paths -join ';' }
    if (($env:PATHEXT -split ';') -notcontains '.EXE') { $env:PATHEXT = ".EXE;$env:PATHEXT" }
    $env:CC = $Toolchain.Clang
    $env:CXX = $Toolchain.ClangXX
}

$script:BuildScratchPaths = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)

function Get-NormalizedPath([string]$Path) {
    if ($Path -notmatch '^[A-Z]:[\\/]' -and $Path -notmatch '^\\\\[^?.\\]+\\[^\\]+(?:\\|$)') {
        throw "Expected an absolute filesystem path: $Path"
    }
    $full = [IO.Path]::GetFullPath($Path)
    $volume = [IO.Path]::GetPathRoot($full)
    if ($full.Length -eq $volume.Length) { return $volume }
    return $full.TrimEnd('\')
}

function Test-PathUnder([string]$Path, [string]$Root) {
    return $Path.StartsWith(($Root.TrimEnd('\') + '\'), [StringComparison]::OrdinalIgnoreCase)
}

function Assert-PlainPath([string]$Path) {
    for ($cursor = $Path; $cursor; $cursor = [IO.Path]::GetDirectoryName($cursor)) {
        if ([IO.Path]::GetFileName($cursor) -in '.git', '.claude') { throw "Protected path: $cursor" }
        try { $attributes = [IO.File]::GetAttributes($cursor) }
        catch [IO.FileNotFoundException] { continue }
        catch [IO.DirectoryNotFoundException] { continue }
        if ($attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Linked path: $cursor" }
    }
}

function Confirm-LocalPath([string]$Root, [string]$Path) {
    $rootPath = Get-NormalizedPath $Root
    $full = Get-NormalizedPath $Path
    if (-not (Test-PathUnder $full $rootPath)) {
        throw "Path escapes $Root`: $Path"
    }
    Assert-PlainPath $full
    return $full
}

function Get-BuildTempRoot {
    $parent = Get-NormalizedPath ((Resolve-Path -LiteralPath ([IO.Path]::GetTempPath())).ProviderPath)
    $repo = Get-NormalizedPath (Split-Path -Parent $PSScriptRoot)
    if ($parent -eq $repo -or (Test-PathUnder $parent $repo)) { throw "Temporary root is inside the repository: $parent" }
    Assert-PlainPath $parent
    return $parent
}

function New-BuildScratch {
    $parent = Get-BuildTempRoot
    $scratch = Join-Path $parent ('im2-build-' + [Guid]::NewGuid().ToString('N'))
    $created = (New-Item -ItemType Directory -Path $scratch -ErrorAction Stop).FullName
    [void]$script:BuildScratchPaths.Add($created)
    return $created
}

function Assert-PlainScratchTree([string]$Folder) {
    foreach ($item in Get-ChildItem -LiteralPath $Folder -Force) {
        if ($item.Name -in '.git', '.claude' -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Unexpected scratch contents at $($item.FullName). Preserved $Folder."
        }
        if ($item.PSIsContainer) { Assert-PlainScratchTree $item.FullName }
    }
}

function Confirm-BuildScratch([string]$Path) {
    $parent = Get-BuildTempRoot
    $full = Confirm-LocalPath $parent $Path
    if ($Path -match '(?:^|[\\/])\.{1,2}(?:[\\/]|$)' -or
        -not [string]::Equals([IO.Path]::GetDirectoryName($full), $parent, [StringComparison]::OrdinalIgnoreCase) -or
        [IO.Path]::GetFileName($full) -notmatch '^im2-build-[a-f0-9]{32}$' -or
        -not $script:BuildScratchPaths.Contains($full)) { throw "Unsafe or unowned scratch directory: $Path" }
    $item = Get-Item -LiteralPath $full -Force -ErrorAction Stop
    if (-not $item.PSIsContainer -or -not [string]::Equals($item.FullName, $full, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Unsafe scratch directory: $Path"
    }
    Assert-PlainScratchTree $full
    return $full
}

function Remove-BuildScratch([string]$Path) {
    $full = Confirm-BuildScratch $Path
    Remove-Item -LiteralPath $full -Recurse -Force -ErrorAction Stop
    if (Test-Path -LiteralPath $full) { throw "Scratch directory remains: $full" }
    [void]$script:BuildScratchPaths.Remove($full)
}

function Get-ChangedFileTime([string]$Target) {
    $now = [DateTime]::UtcNow
    if (Test-Path -LiteralPath $Target -PathType Leaf) {
        $previous = [IO.File]::GetLastWriteTimeUtc($Target)
        $next = $previous.AddTicks(-($previous.Ticks % [TimeSpan]::TicksPerSecond)).AddSeconds(1)
        if ($next -gt $now) { return $next }
    }
    return $now
}

function Test-SameFileContent([string]$Source, [string]$Target) {
    return (Test-Path -LiteralPath $Target -PathType Leaf) -and
        (Get-Item -LiteralPath $Source).Length -eq (Get-Item -LiteralPath $Target).Length -and
        (Get-FileSha256 $Source) -eq (Get-FileSha256 $Target)
}

function Copy-IfChanged([string]$Source, [string]$Target) {
    Assert-PlainPath $Target
    if (Test-SameFileContent $Source $Target) { return $false }
    $time = Get-ChangedFileTime $Target
    [IO.Directory]::CreateDirectory((Split-Path -Parent $Target)) | Out-Null
    [IO.File]::Copy($Source, $Target, $true)
    [IO.File]::SetLastWriteTimeUtc($Target, $time)
    return $true
}

function Read-CMakeCache([string]$BuildDir) {
    $entries = @{}
    $path = Join-Path $BuildDir 'CMakeCache.txt'
    if (Test-Path -LiteralPath $path -PathType Leaf) {
        foreach ($line in [IO.File]::ReadLines($path)) {
            if ($line -match '^([^/#:=]+):[A-Z]+=(.*)$') { $entries[$Matches[1]] = $Matches[2] }
        }
    }
    return $entries
}

function Find-ForeignTool([string]$BuildDir) {
    $toolVariables = @(
        'CMAKE_C_COMPILER', 'CMAKE_CXX_COMPILER', 'CMAKE_ASM_COMPILER', 'CMAKE_CUDA_COMPILER',
        'CMAKE_C_COMPILER_AR', 'CMAKE_CXX_COMPILER_AR', 'CMAKE_C_COMPILER_RANLIB', 'CMAKE_CXX_COMPILER_RANLIB',
        'CMAKE_LINKER', 'CMAKE_AR', 'CMAKE_RANLIB', 'CMAKE_MT', 'CMAKE_RC_COMPILER', 'CMAKE_NM',
        'CMAKE_OBJCOPY', 'CMAKE_OBJDUMP', 'CMAKE_STRIP', 'CMAKE_MAKE_PROGRAM', 'CMAKE_LIPO',
        'CMAKE_INSTALL_NAME_TOOL'
    )
    $files = @(Join-Path $BuildDir 'CMakeCache.txt')
    $versions = Join-Path $BuildDir 'CMakeFiles'
    if (Test-Path -LiteralPath $versions -PathType Container) {
        $files += Get-ChildItem -LiteralPath $versions -Directory |
            ForEach-Object { Get-ChildItem -LiteralPath $_.FullName -Filter 'CMake*Compiler.cmake' -File } |
            ForEach-Object FullName
    }
    foreach ($file in $files) {
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { continue }
        foreach ($line in [IO.File]::ReadAllLines($file)) {
            $name = $null
            $value = $null
            if ($line -match '^([^/#:=]+):[A-Z]+=(.*)$') {
                $name = $Matches[1]
                $value = $Matches[2]
            }
            elseif ($line -match '^set\(\s*([A-Za-z0-9_]+)\s+"([^"]*)"') {
                $name = $Matches[1]
                $value = $Matches[2]
            }
            elseif ($line -match '^set\(\s*([A-Za-z0-9_]+)\s+([^\)\s]+)') {
                $name = $Matches[1]
                $value = $Matches[2]
            }
            if ($name -and $toolVariables -contains $name -and
                $value -match '[\\/](msys64|msys2|mingw64|mingw32|mingw)[\\/]') {
                return $line
            }
        }
    }
    return $null
}

function Test-CMakeCacheTool($Cache, [string]$BuildDir, [string]$Language, [string]$Tool) {
    $key = "CMAKE_${Language}_COMPILER"
    $cached = $Cache[$key]
    if ($cached -and [IO.Path]::IsPathRooted($cached)) { return (Get-NormalizedPath $cached) -eq $Tool }
    if (-not $Cache['CMAKE_CACHE_MAJOR_VERSION'] -or -not $cached) { return $false }
    foreach ($folder in Get-ChildItem -LiteralPath (Join-Path $BuildDir 'CMakeFiles') -Directory -ErrorAction SilentlyContinue) {
        $path = Join-Path $folder.FullName "CMake${Language}Compiler.cmake"
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { continue }
        foreach ($line in [IO.File]::ReadLines($path)) {
            if ($line -match "^set\($key `"([^`"]+)`"\)" -and (Get-NormalizedPath $Matches[1]) -eq $Tool) { return $true }
        }
    }
    return $false
}

function Test-BuildGraphRunsCodegen([string]$BuildDir) {
    $ninja = Join-Path $BuildDir 'build.ninja'
    return (Test-Path -LiteralPath $ninja -PathType Leaf) -and
        [bool](Select-String -LiteralPath $ninja -Pattern 'rexglue(\.exe)?["'']?\s+codegen\b' -Quiet)
}

$script:MaxAutoBuildJobs = 8
$script:LowMemoryThresholdMB = 4096
$script:ReserveMemoryMB = 2048
$script:MemoryPerBuildJobMB = 1536

function Get-AvailableMemoryMB {
    try {
        if (-not ('IronMan2NativeMemory' -as [type])) {
            Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class IronMan2NativeMemory {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Auto)]
    public class MEMORYSTATUSEX {
        public uint dwLength = (uint)Marshal.SizeOf(typeof(MEMORYSTATUSEX));
        public uint dwMemoryLoad;
        public ulong ullTotalPhys;
        public ulong ullAvailPhys;
        public ulong ullTotalPageFile;
        public ulong ullAvailPageFile;
        public ulong ullTotalVirtual;
        public ulong ullAvailVirtual;
        public ulong ullAvailExtendedVirtual;
    }
    [DllImport("kernel32.dll", CharSet = CharSet.Auto, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool GlobalMemoryStatusEx([In, Out] MEMORYSTATUSEX lpBuffer);
    public static long GetAvailableMB() {
        var status = new MEMORYSTATUSEX();
        if (!GlobalMemoryStatusEx(status)) return -1;
        return (long)(status.ullAvailPhys / (1024UL * 1024UL));
    }
}
'@ -ErrorAction Stop
        }
        $mb = [IronMan2NativeMemory]::GetAvailableMB()
        if ($mb -gt 0) { return [long]$mb }
    } catch { $null = $_ }
    try {
        $os = Get-CimInstance -ClassName Win32_OperatingSystem -ErrorAction Stop
        if ($os -and $os.FreePhysicalMemory -gt 0) { return [long][Math]::Floor($os.FreePhysicalMemory / 1024.0) }
    } catch { $null = $_ }
    return $null
}

function Get-BuildJobLimit(
    [int]$RequestedJobs = 0,
    $AvailableMemoryMB = $null,
    [int]$CpuCount = 0,
    [string]$EnvOverride = ''
) {
    if ($CpuCount -le 0) { $CpuCount = [Math]::Max(1, [Environment]::ProcessorCount) }
    if ($RequestedJobs -gt 0) {
        return [pscustomobject]@{ Jobs = $RequestedJobs; Source = 'cli'; AvailableMemoryMB = $AvailableMemoryMB; CpuCount = $CpuCount }
    }
    if (-not [string]::IsNullOrWhiteSpace($EnvOverride)) {
        $parsed = 0
        if ([int]::TryParse($EnvOverride.Trim(), [ref]$parsed) -and $parsed -gt 0) {
            return [pscustomobject]@{ Jobs = $parsed; Source = 'env'; AvailableMemoryMB = $AvailableMemoryMB; CpuCount = $CpuCount }
        }
    }
    if ($null -eq $AvailableMemoryMB -or [double]$AvailableMemoryMB -le 0) {
        $fallback = [Math]::Max(1, [Math]::Min(2, $CpuCount))
        return [pscustomobject]@{ Jobs = $fallback; Source = 'fallback'; AvailableMemoryMB = $null; CpuCount = $CpuCount }
    }
    $avail = [double]$AvailableMemoryMB
    if ($avail -lt $script:LowMemoryThresholdMB) {
        return [pscustomobject]@{ Jobs = 1; Source = 'low-memory'; AvailableMemoryMB = [long]$avail; CpuCount = $CpuCount }
    }
    $cpuCap = [Math]::Max(1, [Math]::Min($script:MaxAutoBuildJobs, [int][Math]::Floor($CpuCount / 2)))
    $memJobs = [Math]::Max(1, [int][Math]::Floor(($avail - $script:ReserveMemoryMB) / $script:MemoryPerBuildJobMB))
    $jobs = [Math]::Max(1, [Math]::Min($cpuCap, $memJobs))
    return [pscustomobject]@{ Jobs = $jobs; Source = 'memory-aware'; AvailableMemoryMB = [long]$avail; CpuCount = $CpuCount }
}
