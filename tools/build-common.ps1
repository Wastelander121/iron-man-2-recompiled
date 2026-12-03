function Get-BuildToolchain {
    if (($env:PATHEXT -split ';') -notcontains '.EXE') {
        $env:PATHEXT = ".EXE;$env:PATHEXT"
        Write-Host 'Windows build environment: restored .EXE in PATHEXT.'
    }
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
    # Keep MSYS2's gcc, cmake and ninja out of the build.
    $env:PATH = (($env:PATH -split ';') | Where-Object { $_ -and $_ -notmatch '\\msys64\\' -and $_ -notmatch '^C:\\msys64' }) -join ';'
    # VsDevCmd calls vswhere.exe by bare name; cmd does not resolve it from the current folder.
    $env:PATH = "$env:PATH;$(Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer')"
    foreach ($line in (cmd.exe /c "`"$($Toolchain.VsDevCmd)`" -arch=x64 -host_arch=x64 -no_logo >nul && set")) {
        if ($line -match '^([^=]+)=(.*)$') { Set-Item -Path "Env:$($Matches[1])" -Value $Matches[2] }
    }
    if (-not $env:VCToolsVersion) { throw 'VsDevCmd.bat did not set up the x64 environment' }
    $env:PATH = "$($Toolchain.LlvmBin);$(Split-Path $Toolchain.CMake);$(Split-Path $Toolchain.Ninja);$env:PATH"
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

function Copy-IfChanged([string]$Source, [string]$Target) {
    if ((Test-Path -LiteralPath $Target -PathType Leaf) -and
        (Get-FileSha256 $Source) -eq (Get-FileSha256 $Target)) { return }
    [IO.Directory]::CreateDirectory((Split-Path -Parent $Target)) | Out-Null
    [IO.File]::Copy($Source, $Target, $true)
    [IO.File]::SetLastWriteTimeUtc($Target, [DateTime]::UtcNow)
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
