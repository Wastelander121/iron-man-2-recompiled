# Release naming, version, content scanner, ZIP safety, SHA-256 sidecars and transactional publishing on synthetic packages in
# temporary folders. Nothing is built, packaged from the real tree, published or uploaded.
. (Join-Path $PSScriptRoot 'hardening_test_support.ps1')
. (Join-Path $script:Tools 'rexruntime-patch.ps1')
. (Join-Path $script:Tools 'release-check.ps1')
. (Join-Path $script:Tools '_test_runner.ps1')
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

$shell = (Get-Process -Id $PID).Path
$utf8 = New-Object System.Text.UTF8Encoding $false

# ---- version and names
$version = Get-ReleaseVersion $script:Root
Assert-Check ($version -match '^\d+\.\d+\.\d+$') "the project version comes from CMakeLists.txt ($version)"
$cmakeText = [IO.File]::ReadAllText((Join-Path $script:Root 'CMakeLists.txt'))
Assert-Check (([regex]::Matches($cmakeText, '(?m)^\s*project\(')).Count -eq 1) 'CMakeLists.txt declares the project once'
Assert-Check ($cmakeText -match 'IM2_PORT_VERSION_TEXT=\\"\$\{PROJECT_VERSION\}\\"') 'the program takes its version text from the project version'
$literals = @(Get-ChildItem -LiteralPath (Join-Path $script:Root 'src') -Recurse -File -Include *.cpp, *.h |
    Select-String -Pattern ([regex]::Escape($version) -replace '^', '(?<![\d.])' -replace '$', '(?![\d.])') | Select-Object -First 3)
Assert-Check ($literals.Count -eq 0) "no source file repeats the version $version"

$notes = @(Get-ChildItem -LiteralPath (Join-Path $script:Root '.github') -File -Filter 'release-notes-*.md' | ForEach-Object Name)
Assert-Check ($notes.Count -eq 1 -and $notes[0] -ceq "release-notes-v$version.md") "the only release notes are those of v$version ($($notes -join ', '))"
$stale = @(foreach ($relative in 'README.md', 'docs\building.md', 'docs\release.md', 'tools\package-release.ps1', 'tools\release-check.ps1', ".github\release-notes-v$version.md") {
    $path = Join-Path $script:Root $relative
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { "$relative is missing"; continue }
    $text = [IO.File]::ReadAllText($path)
    foreach ($match in [regex]::Matches($text, '(?:IronMan2Recompiled-v|release-notes-v|releases/download/v|releases/tag/v|Recompiled v|packages of v|The v|\*\*v)(\d+\.\d+\.\d+)')) {
        if ($match.Groups[1].Value -ne $version) { "$relative`: $($match.Value)" }
    }
})
Assert-Check ($stale.Count -eq 0) "documents and examples name v$version only $($stale -join '; ')"

$win = Get-ReleaseNames $version 'windows'
$lin = Get-ReleaseNames $version 'linux'
Assert-Check ($win.Asset -ceq "IronMan2Recompiled-v$version-windows-x64.zip" -and $win.Sidecar -ceq "$($win.Asset).sha256") 'Windows asset and sidecar names'
Assert-Check ($lin.Asset -ceq "IronMan2Recompiled-v$version-x86_64.AppImage" -and $lin.Sidecar -ceq "$($lin.Asset).sha256") 'Linux asset and sidecar names'
$config = [IO.File]::ReadAllText((Join-Path $script:Root 'src\update_config.cpp'))
foreach ($suffix in '-windows-x64.zip', '-windows-x64.zip.sha256', '-x86_64.AppImage', '-x86_64.AppImage.sha256') {
    Assert-Check ($config.Contains("`"IronMan2Recompiled-v`" + version.CoreString() + `"$suffix`"")) "the updater looks for the name ending $suffix"
}

# ---- one module list for build, staging, package, scanner and updater
$modules = @($script:ReleaseRuntimeModules)
$omits = @(Get-RuntimeBaselineList 'SDK_RELEASE_OMITS')
$fromBaseline = @(Get-RuntimeBaselineList 'SDK_WINDOWS_MODULES' | Where-Object { $omits -notcontains $_ } | ForEach-Object { "$_.dll" })
Assert-Check (Test-RuntimeModular) 'the active stack is the modular runtime'
Assert-Check ($modules.Count -gt 2 -and ($modules -join ',') -ceq ($fromBaseline -join ',')) "the release modules are the baseline list, in order: $($modules -join ', ')"
Assert-Check (($modules -join ',') -ceq (@(Get-RuntimeDllNames 'Release') -join ',')) 'staging and the package use the same names'
foreach ($required in 'rexgpu-xenos-d3d12.dll', 'rexgpu-xenos-vulkan.dll', 'rexgpu-xenos-null.dll', 'rexkernel.dll', 'SDL3.dll') {
    Assert-Check ($modules -contains $required) "the package carries $required"
}
foreach ($leaf in @('iron_man_2.exe', 'trg-updater.exe', $RuntimeStampName) + $modules) {
    Assert-Check ($script:ReleaseRootFiles -contains $leaf) "the package requires $leaf"
}
foreach ($old in 'rexruntime.dll', 'rexgpu-xenos.dll', 'rexruntimerd.dll', 'rexgpu-xenosrd.dll', 'rexbaserd.dll', 'SDL3rd.dll', 'rexkerneld.dll') {
    Assert-Check ($script:ReleaseRootFiles -notcontains $old -and $script:ReleaseForbiddenNames -contains $old) "the package refuses $old"
}
$sdkCmake = [IO.File]::ReadAllText((Join-Path $script:Root 'cmake\Sdk.cmake'))
Assert-Check ($sdkCmake.Contains('SDK_WINDOWS_MODULES') -and $sdkCmake.Contains('SDK_RELEASE_OMITS') -and $sdkCmake.Contains('IM2_RELEASE_RUNTIME_DLLS')) 'CMake builds the module list from baseline.env'
Assert-Check ($cmakeText -match 'IM2_RELEASE_RUNTIME_DLLS=\\"\$\{_im2_release_dlls\}\\"') 'the updater is compiled with that list'
Assert-Check ($config.Contains('ReleaseRuntimeModules()') -and $config.Contains('RuntimePackageProblem(') -and $config.Contains('config.retired_files = RetiredRuntimeFiles()')) 'the updater requires and checks every module'
Assert-Check ($config -match 'required_staged_files = \{std::string\(kProgramName\), "trg-updater.exe", std::string\(kRuntimeStampName\)\}') 'the updater requires the program, the helper and the runtime stamp'
$packageCpp = [IO.File]::ReadAllText((Join-Path $script:Root 'src\runtime_package.cpp'))
$retiredText = ($script:ReleaseRetiredFiles | ForEach-Object { "`"$_`"" }) -join ', '
Assert-Check ($packageCpp.Contains("return {$retiredText};")) "the updater and the scanner retire the same files: $retiredText"
$packageScript = [IO.File]::ReadAllText((Join-Path $script:Tools 'package-release.ps1'))
Assert-Check ($packageScript.Contains('$script:ReleaseRuntimeModules') -and $packageScript.Contains('$RuntimeStampName') -and $packageScript -notmatch "'rexruntime\.dll'|'rexgpu-xenos\.dll'") 'packaging takes the module list from release-check.ps1 and ships the stamp'
Assert-Check ($packageScript.Contains("Join-Path `$Root 'tools\rexglue\win-amd64'")) 'packaging reads the installed Windows SDK by default'
foreach ($good in $win.Asset, $win.Sidecar, $lin.Asset, $lin.Sidecar) { Assert-Check (Test-ReleaseAssetName $good) "a release name is accepted: $good" }
foreach ($bad in '', 'x.zip', '..\IronMan2Recompiled-v0.0.1-windows-x64.zip', 'IronMan2Recompiled-v1.2-windows-x64.zip', 'IronMan2Recompiled-v1.2.3-windows-x64.zip.exe', 'Other-v1.2.3-windows-x64.zip', 'IronMan2Recompiled-v1.2.3-windows-x64.zip.sha256.bak', 'IronMan2Recompiled-v1.2.3-WINDOWS-x64.zip') {
    Assert-Check (-not (Test-ReleaseAssetName $bad)) "a foreign name is refused: '$bad'"
}
Assert-Throws { Get-ReleaseNames '1.2' 'windows' } 'Not a release version' 'a malformed version is refused'
Assert-Throws { Get-ReleaseNames $version 'macos' } 'Unsupported' 'an unknown platform is refused'

# ---- updater test overrides exist only in development configurations, and no package carries them
$launcherCmake = [IO.File]::ReadAllText((Join-Path $script:Root 'cmake\Launcher.cmake'))
Assert-Check ($launcherCmake.Contains('$<$<NOT:$<CONFIG:Release>>:IM2_UPDATE_TEST_OVERRIDES>')) 'the launcher defines the overrides outside Release only'
Assert-Check ($config.IndexOf('#if defined(IM2_UPDATE_TEST_OVERRIDES)') -lt $config.IndexOf('Environment("IM2_UPDATE_TEST")') -and
    ($config -split '#if defined\(IM2_UPDATE_TEST_OVERRIDES\)').Count -eq 3) 'every override is compiled conditionally'
Assert-Check ([IO.File]::ReadAllText((Join-Path $script:Tools 'check-appdir.sh')).Contains("-e 'Updater test mode'")) 'the AppDir check refuses a program with test overrides'

# ---- the programs keep stack protection and identify themselves
$topCmake = [IO.File]::ReadAllText((Join-Path $script:Root 'CMakeLists.txt'))
Assert-Check ($topCmake.Contains('-fstack-protector-strong') -and $topCmake.IndexOf('-fstack-protector-strong') -lt $topCmake.IndexOf('add_library(')) 'every host target is built with the stack protector'
$hostCmake = [IO.File]::ReadAllText((Join-Path $script:Root 'cmake\LauncherHost.cmake'))
$versionResource = [IO.File]::ReadAllText((Join-Path $script:Root 'packaging\windows\iron_man_2_version.rc.in'))
Assert-Check ($hostCmake.Contains('im2_add_version_resource(iron_man_2 ') -and $launcherCmake.Contains('im2_add_version_resource(trg-updater ')) 'both programs link a version resource'
Assert-Check ($versionResource.Contains('FILEVERSION @IM2_VERSION_COMMA@') -and $versionResource.Contains('"ProductVersion", "@PROJECT_VERSION@"') -and
    $versionResource.Contains('"OriginalFilename", "@IM2_INTERNAL_NAME@.exe"') -and -not $versionResource.Contains($version) -and
    $versionResource -notmatch 'CompanyName|LegalCopyright') 'the version resource takes the project version and claims no company or copyright'

Use-Scratch {
    param($scratch)
    function New-Program([int]$Characteristics) {
        $bytes = New-Object byte[] 256
        $bytes[0] = 0x4D; $bytes[1] = 0x5A
        [BitConverter]::GetBytes([int]128).CopyTo($bytes, 0x3C)
        [BitConverter]::GetBytes([uint32]0x4550).CopyTo($bytes, 128)
        [BitConverter]::GetBytes([uint16]0x8664).CopyTo($bytes, 132)
        [BitConverter]::GetBytes([uint16]0x20B).CopyTo($bytes, 152)
        [BitConverter]::GetBytes([uint16]$Characteristics).CopyTo($bytes, 222)
        $path = Join-Path $scratch 'iron_man_2.exe'
        Write-TestBytes $path $bytes
        return @(Get-ProgramHardeningProblems $path)
    }
    Assert-Check (@(New-Program 0x8160).Count -eq 0) 'a program with ASLR and DEP is accepted'
    Assert-Check (((New-Program 0x8100) -join ';') -match 'ASLR or DEP') 'a program without ASLR is refused'
    Assert-Check (((New-Program 0x8060) -join ';') -match 'ASLR or DEP') 'a program without DEP is refused'
    Write-TestFile (Join-Path $scratch 'text.exe') ('not a program ' * 20)
    Assert-Check (((Get-ProgramHardeningProblems (Join-Path $scratch 'text.exe')) -join ';') -match 'not an x64') 'a file that is not an x64 executable is refused'
}

# ---- packaging stages outside dist and never touches a folder the program was run from
Assert-Check ($packageScript.Contains('$Stage = Join-Path $Scratch $Names.Folder') -and $packageScript -notmatch 'Join-Path \$Dist \$Names\.Folder') 'packaging stages in its own temporary folder'
Assert-Check ($packageScript.Contains('$Clean = Join-Path $Dist "$($Names.Folder)-clean"') -and $packageScript.Contains('Get-ProgramHardeningProblems')) 'the inspection folder is separate and the programs are checked'

# ---- the released helper is the tools\build-updater.ps1 build of the CMake target's own sources
$helperSources = @(Get-UpdaterHelperSources $script:Root)
Assert-Check ($helperSources -contains 'src/updater/helper_main.cpp' -and $helperSources -contains 'src/updater/install_transaction.cpp' -and
    $launcherCmake.Contains('add_executable(trg-updater WIN32 EXCLUDE_FROM_ALL ${IM2_UPDATER_HELPER_SOURCES})')) "the helper build and the CMake target share one source list: $($helperSources -join ', ')"
$updaterScript = [IO.File]::ReadAllText((Join-Path $script:Tools 'build-updater.ps1'))
Assert-Check ($updaterScript.Contains('Get-UpdaterHelperSources') -and $updaterScript.Contains("'-fstack-protector-strong'") -and $updaterScript.Contains("'-static'") -and
    $updaterScript.Contains("'--strip-all'") -and $updaterScript.Contains('trg-updater.manifest') -and $updaterScript -notmatch 'Remove-Item') 'the helper build reads that list, keeps the stack protector, the manifest and a static runtime, strips symbols and deletes no folder itself'
Assert-Check ($packageScript.Contains("'out\build\trg-updater-clang64'") -and $packageScript.Contains('Get-UpdaterHelperProblems') -and
    $packageScript -notmatch "BuildFiles = @\('iron_man_2\.exe', 'trg-updater\.exe'") 'packaging ships the tools\build-updater.ps1 helper, never the CMake target'

# ---- license notices for the runtime that ships
$thirdParty = [IO.File]::ReadAllText((Join-Path $script:Root 'packaging\licenses\THIRD-PARTY-LICENSES.txt'))
$thirdPartyLinux = [IO.File]::ReadAllText((Join-Path $script:Root 'packaging\licenses\THIRD-PARTY-LICENSES-LINUX.txt'))
$sdkVersion = (Read-RuntimeBaseline)['SDK_VERSION']
Assert-Check ($thirdParty.Contains("ReXGlue SDK $sdkVersion") -and $thirdPartyLinux.Contains("ReXGlue SDK $sdkVersion")) "the notices name the SDK version that ships ($sdkVersion)"
Assert-Check (-not $thirdParty.Contains('0.10.0') -and -not $thirdPartyLinux.Contains('0.10.0')) 'the notices no longer describe the v0.10.0 runtime'
foreach ($module in $modules) { Assert-Check ($thirdParty.Contains($module)) "the notices list $module" }
foreach ($component in 'ExCrypt', 'SHA-2 by Brian Gladman', 'TLSF', 'Dear ImGui fonts: ProggyClean', 'glslang', 'Vulkan Memory Allocator', 'Vulkan-Headers', 'FFmpeg', 'libmspack',
        'GNU Lesser General Public License version 2.1', 'SDL3', 'Dear ImGui', 'spdlog', 'toml++', 'SIMDe', 'xxHash', 'NVIDIA Image Scaling SDK', 'AMD FidelityFX') {
    Assert-Check ($thirdParty.Contains("`n$component")) "the notices carry $component"
}
foreach ($gone in 'o1heap', 'utfcpp', 'disruptorplus', 'TinySHA1', 'cppDES', 'aes_128', 'Stephan Brumme', 'librexruntime.so', 'librexgpu-xenos.so') {
    Assert-Check (-not $thirdParty.Contains($gone) -and -not $thirdPartyLinux.Contains($gone)) "the notices drop $gone, which the runtime no longer contains"
}
$minizLicense = [IO.File]::ReadAllText((Join-Path $script:Root 'src\updater\third_party\miniz\LICENSE')).Replace("`r`n", "`n").Trim()
Assert-Check ($thirdPartyLinux.Replace("`r`n", "`n").Contains($minizLicense)) 'the Linux notices carry the miniz license of the vendored copy'
Assert-Check (@(Get-ReleaseNoticeProblems (Join-Path $script:Root 'packaging\licenses\THIRD-PARTY-LICENSES.txt')).Count -eq 0) 'the Windows notices carry the miniz license and the MinGW-w64 runtime notices'
$sdkLicense = Join-Path $script:Root 'tools\rexglue\win-amd64\licenses\LICENSE'
if (Test-Path -LiteralPath $sdkLicense -PathType Leaf) {
    $shipped = [IO.File]::ReadAllText((Join-Path $script:Root 'packaging\licenses\ReXGlue-LICENSE.txt')).Replace("`r`n", "`n").TrimEnd()
    Assert-Check ($shipped -ceq ([IO.File]::ReadAllText($sdkLicense).Replace("`r`n", "`n").TrimEnd())) 'ReXGlue-LICENSE.txt is the license of the installed SDK'
} else { Write-Host 'NOT RUN: the installed SDK license is absent, so ReXGlue-LICENSE.txt was not compared.' }

# ---- the Linux packaging script, by inspection (it is not run here)
$linuxScript = [IO.File]::ReadAllText((Join-Path $script:Tools 'package-linux.sh'))
Assert-Check ($linuxScript.Contains('SHA_OUT="$OUT.sha256"') -and -not $linuxScript.Contains('$NAME.sha256')) 'the Linux sidecar is named after the AppImage, as the updater expects'
Assert-Check ($linuxScript.Contains('TMP_OUT=') -and $linuxScript.Contains('mv -f "$TMP_OUT" "$OUT"') -and $linuxScript.Contains('trap ')) 'the Linux package is written aside and swapped in with its hash'

# ---- documents carry no local paths
foreach ($doc in 'README.md', 'packaging\windows\README.txt') {
    $text = [IO.File]::ReadAllText((Join-Path $script:Root $doc))
    $leaks = @(Get-LeakPaths | Where-Object { $text.IndexOf($_, [StringComparison]::OrdinalIgnoreCase) -ge 0 })
    Assert-Check ($leaks.Count -eq 0) "$doc holds no local path"
}
Assert-Check (([IO.File]::ReadAllText((Join-Path $script:Root 'packaging\windows\README.txt'))).Contains('@VERSION@')) 'the packaged README carries the version placeholder'
foreach ($ignoredPath in 'dist/x.zip', 'out/test-history/timings.json') {
    & git -C $script:Root check-ignore -q $ignoredPath
    Assert-Check ($LASTEXITCODE -eq 0) "$ignoredPath is ignored by Git"
}

# ---- fixtures
function New-Pe([string]$Path, [string]$Text = '') { Write-TestBytes $Path ([byte[]](0x4D, 0x5A, 0x90, 0x00) + [byte[]](1..80) + [Text.Encoding]::ASCII.GetBytes($Text)) }

$fingerprint = Get-TextSha256 'synthetic runtime inputs'

# A runtime stamp as tools/rexruntime-patch.ps1 writes it, recording the modules found in $Folder.
function Write-FixtureStamp([string]$Folder, [string]$Fingerprint = $fingerprint) {
    $lines = @('sdk_version=0.13.1', "sdk_commit=$('a' * 40)", "inputs_sha256=$Fingerprint", 'patches=0001-fixture.patch')
    foreach ($module in $modules) {
        $path = Join-Path $Folder $module
        if (Test-Path -LiteralPath $path -PathType Leaf) { $lines += "$(Get-FileSha256 $path)  bin/$module" }
    }
    Write-TestFile (Join-Path $Folder $RuntimeStampName) (($lines -join "`n") + "`n")
}

function New-GoodFolder([string]$Folder) {
    New-Pe (Join-Path $Folder 'iron_man_2.exe') "program built against $fingerprint"
    New-Pe (Join-Path $Folder 'trg-updater.exe') 'update helper'
    foreach ($module in $modules) { New-Pe (Join-Path $Folder $module) "patched $module" }
    Write-FixtureStamp $Folder
    Write-TestFile (Join-Path $Folder 'README.txt') "Readme`r`n"
    Write-TestFile (Join-Path $Folder 'LICENSE') 'license'
    Write-FixtureNotices $Folder
    Write-TestFile (Join-Path $Folder 'assets\launcher\header.png') 'png'
}

function Write-FixtureNotices([string]$Folder) {
    foreach ($leaf in $script:ReleaseLicenseFiles) {
        Write-TestFile (Join-Path $Folder "licenses\$leaf") ([IO.File]::ReadAllText((Join-Path $script:Root "packaging\licenses\$leaf")))
    }
}

function Remove-FixtureNotice([string]$Folder, [string]$Line) {
    $path = Join-Path $Folder 'licenses\THIRD-PARTY-LICENSES.txt'
    Write-TestFile $path ([IO.File]::ReadAllText($path).Replace($Line, ''))
}

function Get-Problems([string]$Folder) { return @(Get-ReleaseFolderProblems $Folder @(Get-LeakPaths 'C:\Fixture\Secret\')) }

function New-ReleaseZip([string]$Folder, [string]$Zip, [string]$Name) {
    $stream = [IO.File]::Open($Zip, [IO.FileMode]::CreateNew)
    try {
        $archive = New-Object IO.Compression.ZipArchive($stream, [IO.Compression.ZipArchiveMode]::Create)
        try {
            foreach ($item in Get-ChildItem -LiteralPath $Folder -Recurse -File) {
                [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $item.FullName, "$Name/" + $item.FullName.Substring($Folder.Length + 1).Replace('\', '/'))
            }
        } finally { $archive.Dispose() }
    } finally { $stream.Dispose() }
}

function Test-Rejected([string]$Name, [scriptblock]$Mutate, [string]$Expect) {
    Use-Scratch {
        param($scratch)
        $folder = Join-Path $scratch 'pkg'
        New-GoodFolder $folder
        & $Mutate $folder
        $found = (Get-Problems $folder) -join '|'
        Assert-Check ($found -match $Expect) "${Name}: expected /$Expect/, got: $found"
    }
}

Use-Scratch {
    param($scratch)
    $folder = Join-Path $scratch 'pkg'
    New-GoodFolder $folder
    Assert-Check ((Get-Problems $folder).Count -eq 0) "a clean package has no problems: $((Get-Problems $folder) -join '|')"
}

# ---- modular staging: the build folder receives exactly the Release modules and the stamp, as packaging copies them
Use-Scratch {
    param($scratch)
    $sdk = Join-Path $scratch 'sdk'
    $build = Join-Path $scratch 'build'
    New-Pe (Join-Path $build 'iron_man_2.exe') "program built against $fingerprint"
    foreach ($module in $modules) { New-Pe (Join-Path $sdk "bin\$module") "patched $module" }
    New-Pe (Join-Path $sdk 'bin\rexbaserd.dll') 'development build'
    Copy-Item -LiteralPath (Join-Path $sdk 'bin') -Destination (Join-Path $scratch 'stamped') -Recurse
    Write-FixtureStamp (Join-Path $scratch 'stamped')
    Copy-Item -LiteralPath (Join-Path $scratch "stamped\$RuntimeStampName") -Destination $sdk
    Assert-Check (@(Test-StagedRuntime $sdk $build 'Release').Count -gt 0) 'an unstaged build folder is reported'
    Sync-StagedRuntime $sdk $build 'Release'
    Assert-Check (@(Test-StagedRuntime $sdk $build 'Release').Count -eq 0) "staging copies every Release module and the stamp: $((Test-StagedRuntime $sdk $build 'Release') -join '|')"
    $staged = @(Get-ChildItem -LiteralPath $build -File | ForEach-Object Name | Sort-Object)
    $expected = @(@('iron_man_2.exe', $RuntimeStampName) + $modules | Sort-Object)
    Assert-Check (($staged -join ',') -ceq ($expected -join ',')) "the build folder holds exactly the program, the modules and the stamp: $($staged -join ', ')"
    New-Pe (Join-Path $build 'rexgpu-xenos-vulkanrd.dll') 'development build'
    Assert-Check ((@(Test-StagedRuntime $sdk $build 'Release') -join '|') -match 'rexgpu-xenos-vulkanrd.dll \(RelWithDebInfo\).*mixed configuration') 'a development module beside the Release build is a mixed configuration'
    Remove-Item -LiteralPath (Join-Path $build 'rexgpu-xenos-vulkanrd.dll')

    $package = Join-Path $scratch 'pkg'
    [IO.Directory]::CreateDirectory($package) | Out-Null
    foreach ($leaf in @('iron_man_2.exe', $RuntimeStampName) + $modules) { Copy-Item -LiteralPath (Join-Path $build $leaf) -Destination $package }
    New-Pe (Join-Path $package 'trg-updater.exe') 'update helper'
    Write-TestFile (Join-Path $package 'README.txt') "Readme`r`n"
    Write-FixtureNotices $package
    Assert-Check ((Get-Problems $package).Count -eq 0) "a package made from the staged build is clean: $((Get-Problems $package) -join '|')"
}

Test-Rejected 'a game folder' { param($f) Write-TestFile (Join-Path $f 'game\xex\default.xex') 'x' } 'forbidden name: game|forbidden file type: game\\xex\\default.xex'
Test-Rejected 'user data' { param($f) Write-TestFile (Join-Path $f 'user_data\saves\a.sav') 'x' } 'forbidden name: user_data'
Test-Rejected 'logs' { param($f) Write-TestFile (Join-Path $f 'logs\session.log') 'x' } 'forbidden name: logs'
Test-Rejected 'settings' { param($f) Write-TestFile (Join-Path $f 'settings.toml') 'x' } 'forbidden name: settings.toml'
Test-Rejected 'a crash dump' { param($f) Write-TestFile (Join-Path $f 'iron_man_2_001.dmp') 'x' } 'forbidden file type: iron_man_2_001.dmp'
Test-Rejected 'debug symbols' { param($f) Write-TestFile (Join-Path $f 'iron_man_2.pdb') 'x' } 'forbidden file type: iron_man_2.pdb'
Test-Rejected 'a shader cache' { param($f) Write-TestFile (Join-Path $f 'cache\a.xsh') 'x' } 'forbidden name: cache|forbidden file type: cache\\a.xsh'
Test-Rejected 'a Vulkan pipeline cache' { param($f) Write-TestFile (Join-Path $f 'assets\pipelines.vkpc') 'x' } 'forbidden file type: assets\\pipelines.vkpc'
Test-Rejected 'the development runtime' { param($f) New-Pe (Join-Path $f 'rexruntimerd.dll') } 'forbidden name: rexruntimerd.dll'
Test-Rejected 'the code generator' { param($f) New-Pe (Join-Path $f 'rexglue.exe') } 'forbidden name: rexglue.exe'
Test-Rejected 'a bug report' { param($f) Write-TestFile (Join-Path $f 'bug_reports\r.json') 'x' } 'forbidden file type: bug_reports'
Test-Rejected 'a stray file' { param($f) Write-TestFile (Join-Path $f 'notes.md') 'x' } 'unexpected file: notes.md'
Test-Rejected 'a stray folder' { param($f) Write-TestFile (Join-Path $f 'extra\a.txt') 'x' } 'unexpected folder: extra'
Test-Rejected 'a stray license' { param($f) Write-TestFile (Join-Path $f 'licenses\other.txt') 'x' } 'unexpected item: licenses\\other.txt'
Test-Rejected 'an odd asset type' { param($f) Write-TestFile (Join-Path $f 'assets\tool.bat') 'x' } 'unexpected asset type'
Test-Rejected 'a missing executable' { param($f) Remove-Item -LiteralPath (Join-Path $f 'iron_man_2.exe') } 'missing: iron_man_2.exe'
Test-Rejected 'a development module' { param($f) New-Pe (Join-Path $f 'rexkernelrd.dll') } 'forbidden name: rexkernelrd.dll'
Test-Rejected 'a debug module' { param($f) New-Pe (Join-Path $f 'SDL3d.dll') } 'forbidden name: SDL3d.dll'
Test-Rejected 'the v0.10 runtime beside the modules' { param($f) New-Pe (Join-Path $f 'rexruntime.dll') } 'forbidden name: rexruntime.dll'
Test-Rejected 'the v0.10 GPU plugin beside the modules' { param($f) New-Pe (Join-Path $f 'rexgpu-xenos.dll') } 'forbidden name: rexgpu-xenos.dll'
Test-Rejected 'a library the runtime does not use' { param($f) New-Pe (Join-Path $f 'extra.dll') } 'unexpected file: extra.dll'
Test-Rejected 'a missing module' { param($f) Remove-Item -LiteralPath (Join-Path $f 'rexkernel.dll') } 'missing: rexkernel.dll'
Test-Rejected 'a missing GPU plugin' { param($f) Remove-Item -LiteralPath (Join-Path $f 'rexgpu-xenos-vulkan.dll') } 'missing: rexgpu-xenos-vulkan.dll'
Test-Rejected 'a missing runtime stamp' { param($f) Remove-Item -LiteralPath (Join-Path $f $RuntimeStampName) } "missing: $([regex]::Escape($RuntimeStampName))"
Test-Rejected 'a damaged runtime stamp' { param($f) Write-TestFile (Join-Path $f $RuntimeStampName) "sdk_version=0.13.1`n" } 'is damaged'
Test-Rejected 'a stale module' { param($f) New-Pe (Join-Path $f 'rexgpu.dll') 'an older patched rexgpu.dll' } 'rexgpu.dll is not the library'
Test-Rejected 'a stock module' { param($f) New-Pe (Join-Path $f 'rexkernel.dll') 'stock rexkernel.dll' } 'rexkernel.dll is not the library'
Test-Rejected 'a module the stamp does not record' { param($f) $s = Join-Path $f $RuntimeStampName; Write-TestFile $s (([IO.File]::ReadAllText($s)) -replace '(?m)^.*  bin/rexxam\.dll\n', '') } 'does not record rexxam.dll'
Test-Rejected 'an incompatible runtime' { param($f) Write-FixtureStamp $f (Get-TextSha256 'other runtime inputs') } 'iron_man_2.exe was not built against the runtime'
Test-Rejected 'a missing license' { param($f) Remove-Item -LiteralPath (Join-Path $f 'licenses\ReXGlue-LICENSE.txt') } 'missing: licenses\\ReXGlue-LICENSE.txt'
Test-Rejected 'notices without the miniz license' { param($f) Remove-FixtureNotice $f 'Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC' } 'lacks the miniz license'
Test-Rejected 'notices without the MinGW-w64 notice' { param($f) Remove-FixtureNotice $f 'Copyright (c) 2009, 2010, 2011, 2012, 2013 by the mingw-w64 project' } 'lacks the MinGW-w64 runtime notices'
Test-Rejected 'notices without the gdtoa notice' { param($f) Remove-FixtureNotice $f 'The author of this software is David M. Gay.' } 'lacks the MinGW-w64 runtime notices'
Test-Rejected 'an empty module' { param($f) Write-TestBytes (Join-Path $f 'rexgpu-xenos-d3d12.dll') ([byte[]]@()) } 'empty: rexgpu-xenos-d3d12.dll'
Test-Rejected 'a module that is not a Windows executable' { param($f) Write-TestFile (Join-Path $f 'rexbase.dll') ('text ' * 30) } 'not a Windows executable: rexbase.dll'
Test-Rejected 'a local path in ASCII' { param($f) Write-TestFile (Join-Path $f 'README.txt') 'built at C:\Fixture\Secret\build' } 'local path in file: README.txt'
Test-Rejected 'a local path in UTF-16' { param($f) [IO.File]::WriteAllBytes((Join-Path $f 'iron_man_2.exe'), [byte[]](0x4D, 0x5A, 0, 0) + [Text.Encoding]::Unicode.GetBytes('x C:\Fixture\Secret\ y')) } 'local path in file: iron_man_2.exe'
Test-Rejected 'a local path with forward slashes' { param($f) Write-TestFile (Join-Path $f 'README.txt') 'C:/fixture/secret/x' } 'local path in file: README.txt'
Test-Rejected 'a temporary debug marker' { param($f) Write-TestFile (Join-Path $f 'README.txt') 'x DEBUG_SAULO y' } 'DEBUG_SAULO marker in file: README.txt'
Test-Rejected 'a program built with updater test overrides' { param($f) Write-TestFile (Join-Path $f 'iron_man_2.exe') 'MZ Updater test mode: reporting version 9.9.9 and more bytes to pass the header size check' } 'updater test overrides in file: iron_man_2.exe'
foreach ($magic in 'XEX2', 'LIVE', 'PIRS', 'CON ') {
    Test-Rejected "an Xbox 360 file ($magic)" { param($f) Write-TestFile (Join-Path $f 'assets\launcher\x.txt') "${magic}0000" } 'Xbox 360 package or executable'
}
Test-Rejected 'the real user profile' { param($f) Write-TestFile (Join-Path $f 'README.txt') $env:USERPROFILE } 'local path in file: README.txt'
Test-Rejected 'the repository path' { param($f) Write-TestFile (Join-Path $f 'README.txt') $script:Root } 'local path in file: README.txt'

Use-Scratch {
    param($scratch)
    $folder = Join-Path $scratch 'pkg'
    New-GoodFolder $folder
    $target = (New-Item -ItemType Directory -Path (Join-Path $scratch 'elsewhere')).FullName
    $link = Join-Path $folder 'assets\jump'
    $made = $true
    try { New-Item -ItemType Junction -Path $link -Target $target | Out-Null } catch { $made = $false }
    if ($made) {
        try { Assert-Check (((Get-Problems $folder) -join '|') -match 'link: assets\\jump') 'a link inside the package is refused' }
        finally { [IO.Directory]::Delete($link) }
    } else { Assert-Check $true 'links cannot be created here; the link check is not exercised' }
}

# ---- ZIP
function New-TestZip([string]$Path, $Entries) {
    $stream = [IO.File]::Open($Path, [IO.FileMode]::CreateNew)
    try {
        $archive = New-Object IO.Compression.ZipArchive($stream, [IO.Compression.ZipArchiveMode]::Create)
        try {
            foreach ($pair in $Entries) {
                $entry = $archive.CreateEntry($pair[0])
                $writer = $entry.Open()
                try { $bytes = $utf8.GetBytes([string]$pair[1]); $writer.Write($bytes, 0, $bytes.Length) } finally { $writer.Dispose() }
            }
        } finally { $archive.Dispose() }
    } finally { $stream.Dispose() }
}

function Get-ScratchCount { return @(Get-ChildItem -LiteralPath (Get-BuildTempRoot) -Directory -Filter 'im2-build-*' -ErrorAction SilentlyContinue).Count }

Use-Scratch {
    param($scratch)
    $good = Join-Path $scratch 'pkg'
    New-GoodFolder $good
    $name = $win.Folder
    $zip = Join-Path $scratch $win.Asset
    $leaks = @(Get-LeakPaths 'C:\Fixture\Secret\')
    $before = Get-ScratchCount

    $wrongRoot = Join-Path $scratch 'wrong-root.zip'
    New-ReleaseZip $good $wrongRoot 'pkg'
    Assert-Throws { Get-ReleaseZipProblems $wrongRoot $name $leaks } 'outside' 'a ZIP whose entries sit outside the release folder is refused'
    Assert-Check ((Get-ScratchCount) -eq $before) 'a refused ZIP leaves no extraction folder behind'
    Assert-Check (@(Get-ReleaseZipProblems $wrongRoot '' $leaks).Count -eq 0) 'a ZIP with one top-level folder is accepted when no folder name is required'

    New-ReleaseZip $good $zip $name
    $zipWithFolder = $zip
    Assert-Check (@(Get-ReleaseZipProblems $zip $name $leaks).Count -eq 0) 'a ZIP with the release folder is accepted'
    Assert-Check ((Get-ScratchCount) -eq $before) 'a checked ZIP leaves no extraction folder behind'

    $sentinel = Join-Path (Split-Path -Parent $scratch) 'im2-escape-sentinel.txt'
    $cases = [ordered]@{
        'parent traversal' = @(@("$name/a.txt", 'x'), @("$name/../../im2-escape-sentinel.txt", 'evil'))
        'a leading slash' = @(, @("/$name/a.txt", 'x'))
        'a backslash' = @(, @("$name\a.txt", 'x'))
        'a drive letter' = @(, @("C:/$name/a.txt", 'x'))
        'an alternate data stream' = @(, @("$name/a.txt:evil", 'x'))
        'a folder entry' = @(, @("$name/sub/", ''))
        'a duplicate name' = @(@("$name/a.txt", 'x'), @("$name/A.TXT", 'y'))
        'a foreign root' = @(, @('other/a.txt', 'x'))
    }
    foreach ($case in $cases.Keys) {
        $path = Join-Path $scratch ("case-$($case -replace '\W', '').zip")
        New-TestZip $path $cases[$case]
        Assert-Throws { Get-ReleaseZipProblems $path $name } 'ZIP' "a ZIP with $case is refused"
    }
    Assert-Check (-not (Test-Path -LiteralPath $sentinel)) 'no entry was written outside the extraction folder'
    Assert-Check ((Get-ScratchCount) -eq $before) 'refused ZIPs leave no extraction folder behind'

    $savedEntries = $script:ReleaseMaxZipEntries
    $script:ReleaseMaxZipEntries = 3
    Assert-Throws { Get-ReleaseZipProblems $zipWithFolder $name } 'more than 3 entries' 'too many entries are refused'
    $script:ReleaseMaxZipEntries = $savedEntries
    $savedBytes = $script:ReleaseMaxZipBytes
    $script:ReleaseMaxZipBytes = 10
    Assert-Throws { Get-ReleaseZipProblems $zipWithFolder $name } 'size limit' 'an oversized expansion is refused'
    $script:ReleaseMaxZipBytes = $savedBytes
    Assert-Check ((Get-ScratchCount) -eq $before) 'size and count refusals leave no extraction folder behind'

    $notZip = Join-Path $scratch 'broken.zip'
    Write-TestFile $notZip 'this is not a zip'
    Assert-Throws { Get-ReleaseZipProblems $notZip $name } '.' 'a file that is not a ZIP is refused'
    Assert-Check ((Get-ScratchCount) -eq $before) 'an unreadable ZIP leaves no extraction folder behind'

    # ---- SHA-256 sidecars
    $sidecar = "$zip.sha256"
    $hash = Write-Sha256Sidecar $zip $sidecar
    $independent = ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([IO.File]::ReadAllBytes($zip))) -replace '-', '').ToLowerInvariant()
    Assert-Check ($hash -ceq $independent) 'the sidecar hash equals an independent SHA-256'
    Assert-Check (([IO.File]::ReadAllText($sidecar)) -ceq "$hash  $($win.Asset)`n") 'the sidecar is "<sha256>  <asset name>" with one line feed'
    Assert-Check (@(Get-Sha256SidecarProblems $zip $sidecar).Count -eq 0) 'a matching sidecar has no problems'
    $variants = [ordered]@{
        'a changed ZIP' = $null
        'another file name' = "$hash  other.zip`n"
        'an upper-case hash' = "$($hash.ToUpperInvariant())  $($win.Asset)`n"
        'a short hash' = "$($hash.Substring(1))  $($win.Asset)`n"
        'two lines' = "$hash  $($win.Asset)`n$hash  $($win.Asset)`n"
        'an empty file' = ''
        'a path in the name' = "$hash  ..\$($win.Asset)`n"
        'one space' = "$hash $($win.Asset)`n"
    }
    foreach ($variant in $variants.Keys) {
        if ($null -eq $variants[$variant]) {
            $changed = Join-Path $scratch 'changed.zip'
            Copy-Item -LiteralPath $zip -Destination $changed
            [IO.File]::AppendAllText($changed, 'x')
            $count = @(Get-Sha256SidecarProblems $changed $sidecar).Count
        } else {
            $other = Join-Path $scratch 'other.sha256'
            [IO.File]::WriteAllText($other, $variants[$variant])
            $count = @(Get-Sha256SidecarProblems $zip $other).Count
        }
        Assert-Check ($count -ge 1) "a sidecar with $variant is refused"
    }
    Assert-Check (@(Get-Sha256SidecarProblems $zip (Join-Path $scratch 'absent.sha256')).Count -eq 1) 'a missing sidecar is reported'

    # ---- transactional publish
    $dist = Join-Path $scratch 'dist'
    [IO.Directory]::CreateDirectory($dist) | Out-Null
    $finalZip = Join-Path $dist $win.Asset
    $finalSha = Join-Path $dist $win.Sidecar
    function New-Pair([string]$ZipText, [string]$ShaText) {
        $tz = Join-Path $dist 'new.zip.tmp'; $ts = Join-Path $dist 'new.sha.tmp'
        Write-TestFile $tz $ZipText; Write-TestFile $ts $ShaText
        return @(@{ Temp = $tz; Final = $finalZip }, @{ Temp = $ts; Final = $finalSha })
    }
    function Get-DistNames { return (@(Get-ChildItem -LiteralPath $dist -Force | ForEach-Object Name | Sort-Object) -join ',') }

    Publish-ReleaseFiles (New-Pair 'zip 1' 'sha 1')
    Assert-Check ([IO.File]::ReadAllText($finalZip) -eq 'zip 1' -and [IO.File]::ReadAllText($finalSha) -eq 'sha 1') 'a first publish creates the pair'
    Assert-Check ((Get-DistNames) -eq "$($win.Asset),$($win.Sidecar)") 'a publish leaves no temporary or backup file'
    Publish-ReleaseFiles (New-Pair 'zip 2' 'sha 2')
    Assert-Check ([IO.File]::ReadAllText($finalZip) -eq 'zip 2' -and [IO.File]::ReadAllText($finalSha) -eq 'sha 2') 'a second publish replaces both files'
    Assert-Check ((Get-DistNames) -eq "$($win.Asset),$($win.Sidecar)") 'a replacing publish leaves no backup file'

    Assert-Throws { Publish-ReleaseFiles (New-Pair 'zip 3' 'sha 3') { param($final) if ($final -eq $finalSha) { throw 'injected failure after the hash file' } } } 'injected failure' 'a failure after the last step is reported'
    Assert-Check ([IO.File]::ReadAllText($finalZip) -eq 'zip 2' -and [IO.File]::ReadAllText($finalSha) -eq 'sha 2') 'a failure after both files rolls both back to the previous pair'
    Assert-Check ((Get-DistNames) -eq "$($win.Asset),$($win.Sidecar)") 'a rolled-back publish leaves no temporary or backup file'

    Assert-Throws { Publish-ReleaseFiles (New-Pair 'zip 4' 'sha 4') { param($final) if ($final -eq $finalZip) { throw 'injected failure after the ZIP' } } } 'injected failure' 'a failure after the ZIP is reported'
    Assert-Check ([IO.File]::ReadAllText($finalZip) -eq 'zip 2' -and [IO.File]::ReadAllText($finalSha) -eq 'sha 2') 'a failure after the ZIP restores the ZIP and keeps the old hash file'
    Assert-Check ((Get-DistNames) -eq "$($win.Asset),$($win.Sidecar)") 'that rollback also leaves nothing behind'

    $pair = New-Pair 'zip 5' 'sha 5'
    Remove-Item -LiteralPath $pair[1].Temp
    Assert-Throws { Publish-ReleaseFiles $pair } '.' 'a missing hash file stops the publish'
    Assert-Check ([IO.File]::ReadAllText($finalZip) -eq 'zip 2' -and [IO.File]::ReadAllText($finalSha) -eq 'sha 2') 'a missing second file restores the first'
    Assert-Check ((Get-DistNames) -eq "$($win.Asset),$($win.Sidecar)") 'a stopped publish removes its temporary file'

    Remove-Item -LiteralPath $finalZip, $finalSha
    Assert-Throws { Publish-ReleaseFiles (New-Pair 'zip 6' 'sha 6') { param($final) if ($final -eq $finalSha) { throw 'injected failure on a first publish' } } } 'injected failure' 'a failed first publish is reported'
    Assert-Check ((Get-DistNames) -eq '') 'a failed first publish leaves neither a ZIP nor a hash file'

    $stray = @{ Temp = (Join-Path $dist 'a.tmp'); Final = (Join-Path $scratch $win.Asset) }
    Write-TestFile $stray.Temp 'x'
    Assert-Throws { Publish-ReleaseFiles @($stray) } 'different folders' 'files from different folders are refused'
    $foreign = @{ Temp = (Join-Path $dist 'b.tmp'); Final = (Join-Path $dist 'notes.txt') }
    Write-TestFile $foreign.Temp 'x'
    Assert-Throws { Publish-ReleaseFiles @($foreign) } 'Not a release asset name' 'only release asset names are replaced'
    Assert-Check (-not (Test-Path -LiteralPath (Join-Path $dist 'notes.txt'))) 'a refused name is never created'
    Assert-Check (-not (Test-Path -LiteralPath $stray.Temp) -and -not (Test-Path -LiteralPath $foreign.Temp)) 'a refused publish removes its temporary files'

    # ---- deletion safety
    $staging = Join-Path $dist $win.Folder
    [IO.Directory]::CreateDirectory($staging) | Out-Null
    Assert-Check ((Assert-RemovableReleaseFolder $staging $dist) -eq (Get-NormalizedPath $staging)) 'a release staging folder under dist may be removed'
    foreach ($unsafe in @($null, '', $dist, $scratch, (Split-Path -Parent $scratch), $script:Root, (Split-Path -Parent $script:Root), (Join-Path $script:Root '.git'),
            (Join-Path $dist '..'), (Join-Path $dist 'other'), (Join-Path $script:Root "dist\$($win.Folder)"), "$([IO.Path]::GetPathRoot($scratch))")) {
        $shown = if ($unsafe) { $unsafe } else { '(empty)' }
        Assert-Throws { Assert-RemovableReleaseFolder $unsafe $dist } '.' "deleting is refused for $shown"
    }
    Assert-Throws { Assert-RemovableReleaseFolder $staging '' } 'empty path' 'an empty allowed parent refuses deletion'
    foreach ($leaf in 'user_data', 'game', 'logs', 'settings.toml') {
        $played = Join-Path $staging $leaf
        [IO.Directory]::CreateDirectory($played) | Out-Null
        Assert-Throws { Assert-RemovableReleaseFolder $staging $dist } "holds $([regex]::Escape($leaf))" "a folder the program was run from is kept: $leaf"
        [IO.Directory]::Delete($played)
    }
}

# ---- the scripts as a user runs them
Use-Scratch {
    param($scratch)
    $good = Join-Path $scratch 'pkg'
    New-GoodFolder $good
    $zip = Join-Path $scratch $win.Asset
    New-ReleaseZip $good $zip $win.Folder
    $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File')
    $check = Invoke-Streamed $shell ($arguments + @((Join-Path $script:Tools 'release-check.ps1'), '-ReleasePath', $good)) $script:Root 120
    Assert-Check ($check.ExitCode -eq 0 -and $check.Output -match 'Release content is clean') "release-check.ps1 accepts a clean folder: $($check.Output)"
    Write-TestFile (Join-Path $good 'settings.toml') 'x'
    $check = Invoke-Streamed $shell ($arguments + @((Join-Path $script:Tools 'release-check.ps1'), '-ReleasePath', $good)) $script:Root 120
    Assert-Check ($check.ExitCode -eq 1 -and $check.Output -match 'RELEASE CHECK FAILED' -and $check.Output -match 'settings.toml') 'release-check.ps1 exits 1 and names the file'
    Remove-Item -LiteralPath (Join-Path $good 'settings.toml')

    $package = Invoke-Streamed $shell ($arguments + @((Join-Path $script:Tools 'package-release.ps1'), '-VerifyOnly', $zip)) $script:Root 120
    Assert-Check ($package.ExitCode -eq 0 -and $package.Output -match 'Release content is clean') "package-release.ps1 -VerifyOnly accepts a clean ZIP: $($package.Output)"
    $outDir = Join-Path $scratch 'out'
    $emptySdk = Join-Path $scratch 'sdk'
    [IO.Directory]::CreateDirectory($emptySdk) | Out-Null
    $refused = Invoke-Streamed $shell ($arguments + @((Join-Path $script:Tools 'package-release.ps1'), '-BuildDir', $good, '-SdkDir', $emptySdk, '-OutDir', $outDir)) $script:Root 120
    Assert-Check ($refused.ExitCode -ne 0 -and $refused.Output -match 'rexruntime-patch.txt is missing') 'packaging refuses a build without the current patched runtime'
    Assert-Check (-not (Test-Path -LiteralPath $outDir) -or @(Get-ChildItem -LiteralPath $outDir -Force).Count -eq 0) 'a refused packaging run writes no release file'
}

Complete-Tests 'release_hardening_tests'
