# Configuration, runtime staging and incremental build shared by the compiled test groups of test.ps1.
# Requires rexruntime-patch.ps1 and build-common.ps1.

$MaxTestBuildJobs = 4

function Get-TestPlatform {
    if ($env:OS -eq 'Windows_NT') { return 'win-amd64' }
    return 'linux-amd64'
}

function Resolve-TestBuildDir([string]$Root, [string]$Requested) {
    $path = if ($Requested) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Requested) }
            else { Join-Path $Root "out/build/$(Get-TestPlatform)-tests" }
    $full = [IO.Path]::GetFullPath($path).TrimEnd('\', '/')
    $repo = [IO.Path]::GetFullPath($Root).TrimEnd('\', '/')
    $separator = [IO.Path]::DirectorySeparatorChar
    if (-not $full -or $full -eq [IO.Path]::GetPathRoot($path).TrimEnd('\', '/') -or $full -eq $repo -or
        $repo.StartsWith("$full$separator", [StringComparison]::OrdinalIgnoreCase)) {
        throw "Refusing to build tests in $path"
    }
    return $full
}

function Find-ForeignTool([string]$BuildDir) {
    $files = @(Join-Path $BuildDir 'CMakeCache.txt')
    $versions = Join-Path $BuildDir 'CMakeFiles'
    if (Test-Path -LiteralPath $versions -PathType Container) {
        $files += Get-ChildItem -LiteralPath $versions -Directory |
            ForEach-Object { Get-ChildItem -LiteralPath $_.FullName -Filter 'CMake*Compiler.cmake' -File } |
            ForEach-Object FullName
    }
    foreach ($file in $files) {
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { continue }
        foreach ($line in [IO.File]::ReadLines($file)) {
            if ($line -match '^(set\(|[^/#:=]+:[A-Z]+=).*[\\/](msys64|msys2|mingw64|mingw32|mingw)[\\/]') { return $line }
        }
    }
    return $null
}

function Test-TestConfiguration([string]$Root, [string]$BuildDir, $Toolchain) {
    $cache = Read-CMakeCache $BuildDir
    if ($cache['CMAKE_GENERATOR'] -ne 'Ninja') { throw "$BuildDir is not a Ninja build directory" }
    if ([IO.Path]::GetFullPath("$($cache['CMAKE_HOME_DIRECTORY'])") -ne [IO.Path]::GetFullPath($Root)) {
        throw "$BuildDir was configured for another source tree"
    }
    if (-not $Toolchain) { return $cache }
    if (-not (Test-CMakeCacheTool $cache $BuildDir 'C' $Toolchain.Clang) -or
        -not (Test-CMakeCacheTool $cache $BuildDir 'CXX' $Toolchain.ClangXX)) {
        throw "$BuildDir does not use the Visual Studio Clang compiler. Choose another -BuildDir."
    }
    $foreign = Find-ForeignTool $BuildDir
    if ($foreign) { throw "$BuildDir uses MinGW/MSYS tools. Choose another -BuildDir.`n  $foreign" }
    return $cache
}

function Initialize-TestConfiguration([string]$Root, [string]$BuildDir, $Toolchain, [string]$CMake) {
    if (-not (Test-Path -LiteralPath (Join-Path $BuildDir 'CMakeCache.txt') -PathType Leaf)) {
        $arguments = @('-S', $Root, '-B', $BuildDir, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=RelWithDebInfo', '-DBUILD_TESTING=ON')
        if ($Toolchain) {
            $arguments += "-DCMAKE_C_COMPILER=$($Toolchain.Clang)"
            $arguments += "-DCMAKE_CXX_COMPILER=$($Toolchain.ClangXX)"
            $arguments += "-DCMAKE_MAKE_PROGRAM=$($Toolchain.Ninja)"
            $arguments += "-DCMAKE_AR=$(Join-Path $Toolchain.LlvmBin 'llvm-ar.exe')"
            $arguments += "-DCMAKE_RANLIB=$(Join-Path $Toolchain.LlvmBin 'llvm-ranlib.exe')"
        } else {
            $arguments += '-DCMAKE_C_COMPILER=clang-20', '-DCMAKE_CXX_COMPILER=clang++-20'
        }
        Invoke-Native 'Test configure' { & $CMake @arguments | Out-Host }
    }
    $cache = Test-TestConfiguration $Root $BuildDir $Toolchain
    if ($cache['BUILD_TESTING'] -ne 'ON') {
        Invoke-Native 'Test configure' { & $CMake -S $Root -B $BuildDir -DBUILD_TESTING=ON | Out-Host }
        $cache = Test-TestConfiguration $Root $BuildDir $Toolchain
    }
    return $cache
}

# Puts the installed patched runtime beside the test executables and returns the staged files.
function Sync-TestRuntime([string]$SdkDir, [string]$BuildDir, [string]$Config) {
    $problems = @(Test-PatchedRuntime $SdkDir)
    if ($problems.Count) {
        throw "The installed ReXGlue runtime is not the current patched build; run tools\build-patched-rexruntime.ps1.`n  $($problems -join "`n  ")"
    }
    Sync-StagedRuntime $SdkDir $BuildDir $Config
    $names = @(Get-RuntimeDllNames $Config)
    $tracy = "TracyClient$(@{ RelWithDebInfo = 'rd'; Release = '' }[$Config]).dll"
    if (Test-Path -LiteralPath (Join-Path $SdkDir "bin/$tracy") -PathType Leaf) {
        $target = Confirm-LocalPath $BuildDir (Join-Path $BuildDir $tracy)
        if (Copy-IfChanged (Join-Path $SdkDir "bin/$tracy") $target) { Write-Host "Restaged bin/$tracy from tools\rexglue" }
        $names += $tracy
    }
    return $names
}

function Assert-TestRuntime([string]$SdkDir, [string]$BuildDir, [string[]]$Names) {
    foreach ($name in $Names) {
        $expected = Get-FileSha256 (Join-Path $SdkDir "bin/$name")
        $actual = Get-FileSha256 (Join-Path $BuildDir $name)
        if ($expected -ne $actual) { throw "$name beside the tests is not the installed one ($actual, expected $expected)" }
        Write-Host "$name sha256 $actual"
    }
}

# Returns the ctest executable that belongs to the build that was just brought up to date.
function Invoke-TestBuild([string]$Root, [string]$BuildDir, [string[]]$Targets, [bool]$StageRuntime) {
    $sdk = Join-Path $Root "tools/rexglue/$(Get-TestPlatform)"
    if (-not (Test-Path -LiteralPath (Join-Path $sdk 'lib/cmake/rexglue/rexglueConfig.cmake') -PathType Leaf)) {
        throw "The project SDK is absent: $sdk"
    }
    $saved = Save-BuildEnvironment
    try {
        $toolchain = $null
        $cmake = 'cmake'
        $ctest = 'ctest'
        if ($env:OS -eq 'Windows_NT') {
            $toolchain = Get-BuildToolchain
            Import-BuildEnvironment $toolchain
            $cmake = $toolchain.CMake
            $ctest = Join-Path (Split-Path $toolchain.CMake) 'ctest.exe'
        }
        $cache = Initialize-TestConfiguration $Root $BuildDir $toolchain $cmake
        Write-Host "Build directory: $BuildDir ($($cache['CMAKE_BUILD_TYPE']))"
        if ($toolchain) { Write-Host "Compiler: $($toolchain.ClangXX)" }
        $staged = @()
        if ($StageRuntime -and $toolchain) { $staged = @(Sync-TestRuntime $sdk $BuildDir $cache['CMAKE_BUILD_TYPE']) }
        $plan = Get-BuildJobLimit -AvailableMemoryMB (Get-AvailableMemoryMB) -EnvOverride "$($env:IM2_BUILD_JOBS)"
        $jobs = [Math]::Min($MaxTestBuildJobs, $plan.Jobs)
        Write-Host "Incremental build of $($Targets -join ', ') with $jobs job(s)"
        Invoke-Native 'Test build' { & $cmake --build $BuildDir --target @Targets --parallel $jobs | Out-Host }
        if ($staged.Count) { Assert-TestRuntime $sdk $BuildDir $staged }
        return $ctest
    } finally {
        Restore-BuildEnvironment $saved
    }
}
