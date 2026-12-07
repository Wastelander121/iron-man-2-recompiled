# The ReXGlue v0.13.1 migration: stack selector, baseline, patch inventory and ledger. Reads files only.
. (Join-Path $PSScriptRoot 'hardening_test_support.ps1')
. (Join-Path $script:Tools 'rexruntime-patch.ps1')

$activeDir = $RuntimePatchDir
$stackDir = Join-Path $script:Root 'patches/rexglue-sdk-v0.13'
$legacyDir = Join-Path $script:Root 'patches/rexglue-sdk'
$ledgerPath = Join-Path $script:Root 'docs/rexglue-v0.13-migration-ledger.md'

function Read-Env([string]$Path) {
    $values = [ordered]@{}
    foreach ($line in [IO.File]::ReadAllLines($Path)) {
        if ($line -match '^\s*([A-Za-z0-9_./-]+)\s*=\s*(.*?)\s*$') { $values[$Matches[1]] = $Matches[2] }
    }
    return $values
}

# Selector: the v0.13.1 stack is active; the v0.10 stack stays in the tree for rollback.
Assert-Check ((Get-RexglueStackName $script:Root) -ceq 'rexglue-sdk-v0.13') 'the v0.13.1 stack is active after the cutover'
Assert-Check ((Split-Path $activeDir -Leaf) -ceq 'rexglue-sdk-v0.13') 'RuntimePatchDir follows the selector'
Assert-Check (Test-Path -LiteralPath (Join-Path $stackDir 'baseline.env') -PathType Leaf) 'the v0.13 stack has a baseline'
Assert-Check (Test-Path -LiteralPath (Join-Path $legacyDir 'baseline.env') -PathType Leaf) 'the v0.10 stack is kept for rollback'
Use-Scratch {
    param($scratch)
    Assert-Check ((Get-RexglueStackName $scratch) -ceq 'rexglue-sdk') 'a tree without a selector uses rexglue-sdk'
    Write-TestFile (Join-Path $scratch 'patches/rexglue-sdk-stack.env') "ACTIVE_SDK_STACK=../rexglue-sdk`n"
    Assert-Throws { Get-RexglueStackName $scratch } 'must set ACTIVE_SDK_STACK' 'a selector naming a path is refused'
    Write-TestFile (Join-Path $scratch 'patches/rexglue-sdk-stack.env') "ACTIVE_SDK_STACK=rexglue-sdk-v0.13`r`n"
    Assert-Throws { Get-RexglueStackName $scratch } 'does not exist' 'a selector naming a stack without a baseline is refused'
    Write-TestFile (Join-Path $scratch 'patches/rexglue-sdk-v0.13/baseline.env') "SDK_RUNTIME_LAYOUT=modular`n"
    Assert-Check ((Get-RexglueStackName $scratch) -ceq 'rexglue-sdk-v0.13') 'a CRLF selector naming an existing stack is accepted'
}

# Baseline identity: the official v0.13.1 tag, no invented per-file stock hashes.
$baseline = Read-Env (Join-Path $stackDir 'baseline.env')
Assert-Check ($baseline.SDK_VERSION -ceq '0.13.1' -and $baseline.SDK_TAG -ceq 'v0.13.1') 'the baseline names v0.13.1'
Assert-Check ($baseline.SDK_COMMIT -ceq '0834472ee354e10b90555019c89a921dc14369f0') 'the baseline pins the v0.13.1 commit'
Assert-Check ($baseline.SDK_GIT_TREE -ceq '133b5acddcf5509a4c43fd560d954a525ba6ca1a') 'the baseline pins the v0.13.1 tree'
Assert-Check ($baseline.SDK_ZIP_SHA256 -cmatch '^[0-9A-F]{64}$' -and $baseline.SDK_LINUX_ZIP_SHA256 -cmatch '^[0-9A-F]{64}$') 'release archive digests are SHA-256'
Assert-Check ($baseline.SDK_RUNTIME_LAYOUT -ceq 'modular') 'the v0.13 runtime is modular'
Assert-Check (@($baseline.Keys | Where-Object { $_ -like 'SHA256_*' -or $_ -like 'OFFICIAL_*' }).Count -eq 0) 'no unverified stock file hash is recorded'
foreach ($platform in 'WINDOWS', 'LINUX') {
    $modules = @($baseline["SDK_${platform}_MODULES"] -split ',')
    $patched = @($baseline["SDK_${platform}_PATCHED_MODULES"] -split ',')
    Assert-Check ($patched.Count -gt 0 -and @($patched | Where-Object { $_ -notin $modules }).Count -eq 0) "$platform patched modules are runtime modules"
}
Assert-Check ('rexgpu-xenos-d3d12' -notin @($baseline.SDK_LINUX_PATCHED_MODULES -split ',')) 'Linux does not list the D3D12 plugin'
$legacy = Read-Env (Join-Path $legacyDir 'baseline.env')
Assert-Check ($legacy.SDK_VERSION -ceq '0.10.0' -and -not $legacy.Contains('SDK_RUNTIME_LAYOUT')) 'the v0.10 baseline is unchanged'

# The runtime tools tell the monolithic v0.10 layout from the modular v0.13.1 one.
$RuntimePatchDir = $legacyDir
Assert-Check (-not (Test-RuntimeModular)) 'the v0.10 stack is a monolithic runtime'
$RuntimePatchDir = $stackDir
Assert-Check (Test-RuntimeModular) 'the v0.13.1 stack is a modular runtime'

# Inventory: patches.txt matches the files, per platform and in order.
$inventory = @(Get-Content -LiteralPath (Join-Path $stackDir 'patches.txt') | Where-Object { $_ -notmatch '^\s*(#|$)' } | ForEach-Object {
        $fields = $_.Trim() -split '\s+'
        [pscustomobject]@{ Name = $fields[0]; Platforms = $fields[1] -split ','; Targets = $fields[2] -split ',' }
    })
$series = @{}
foreach ($platform in 'windows', 'linux') {
    $series[$platform] = @((Get-RuntimePatchFiles $platform) | ForEach-Object Name)
    $listed = @($inventory | Where-Object { $_.Platforms -contains $platform } | ForEach-Object Name)
    Assert-Check (($series[$platform] -join ',') -ceq ($listed -join ',')) "the $platform series matches patches.txt"
}
$RuntimePatchDir = $activeDir
$allModules = @($baseline.SDK_WINDOWS_MODULES -split ',') + @($baseline.SDK_PATCHED_TOOLS -split ',') + 'codegen-template', 'sdk-tests'
Assert-Check (@($inventory | ForEach-Object Targets | Where-Object { $_ -notin $allModules }).Count -eq 0) 'every patch names v0.13.1 build targets'

# Patch bodies: real git diffs on v0.13.1 paths, without v0.10 artifacts.
foreach ($row in $inventory) {
    $text = [IO.File]::ReadAllText((Join-Path $stackDir $row.Name))
    $first = $text.IndexOf("diff --git ")
    Assert-Check ($first -ge 0) "$($row.Name) is a git diff"
    if ($first -lt 0) { continue }
    Assert-Check ($text.Substring(0, $first) -notmatch '(?m)^(---|\+\+\+|@@) ') "$($row.Name) has no diff text in its description"
    Assert-Check ($text -notmatch '(?m)^\+\+\+ b/(include/rex/graphics/|src/graphics/|src/runtime/)') "$($row.Name) targets v0.13.1 paths only"
    $upscaler = $row.Name -match '^020[1-4]-'
    Assert-Check ($upscaler -or $text -notmatch 'guest_output_ffx|present_effect') "$($row.Name) carries presenter effect code only in the upscaler patches"
    Assert-Check ($text -notmatch '(?m)^\+.*[ 	]+$') "$($row.Name) adds no trailing whitespace"
}
$mount = [IO.File]::ReadAllText((Join-Path $stackDir '0191-xam-content-replace-keeps-previous.patch'))
Assert-Check ($mount.Contains('+  std::shared_ptr<std::atomic<bool>> write_failed = {};')) 'MountEntry::write_failed keeps aggregate initializers warning-free'

# Ledger: one decision for every v0.10 patch; carried patches are in the stack, dropped ones are not.
$valid = 'UPSTREAM_FULL', 'UPSTREAM_PARTIAL', 'UPSTREAM_EQUIVALENT', 'STILL_REQUIRED', 'REQUIRES_ADAPTATION', 'ARCHITECTURE_CONFLICT', 'OBSOLETE', 'GAME_SPECIFIC'
$ledger = [IO.File]::ReadAllText($ledgerPath)
$rows = @{}
foreach ($m in [regex]::Matches($ledger, '(?m)^\| `(?<name>\d{4}-[^`]+\.patch)` \| (?<platform>shared|windows|linux|windows,linux) \| (?<class>[A-Z_]+) \| (?<carried>`[^`]+`|-) \|')) {
    $rows[$m.Groups['name'].Value] = $m
}
$legacyNames = @(Get-ChildItem -LiteralPath $legacyDir -Filter '*.patch' -File | ForEach-Object Name)
Assert-Check ($legacyNames.Count -eq 158 -and $rows.Count -eq $legacyNames.Count) "the ledger decides every v0.10 patch ($($rows.Count) of $($legacyNames.Count))"
$stackNames = @{}
foreach ($row in $inventory) { $stackNames[$row.Name] = $row }
$carried = @{}
foreach ($name in $legacyNames) {
    $row = $rows[$name]
    if (-not $row) { Assert-Check $false "$name has a ledger decision"; continue }
    $class = $row.Groups['class'].Value
    Assert-Check ($class -in $valid) "$name has a valid classification ($class)"
    $dropped = $class -in 'UPSTREAM_FULL', 'UPSTREAM_EQUIVALENT', 'OBSOLETE', 'ARCHITECTURE_CONFLICT'
    $target = $row.Groups['carried'].Value.Trim('`')
    Assert-Check ($dropped -eq ($target -ceq '-')) "$name names a v0.13 patch exactly when it is carried ($class)"
    if ($target -cne '-') {
        $carried[$target] = $true
        Assert-Check ($stackNames.ContainsKey($target)) "$name is carried in the v0.13 stack as $target"
    }
}

# Patches the stack gained after the classification are documented in the ledger, not left unexplained.
$addedSection = [regex]::Match($ledger, '(?ms)^## Added patches\r?\n(?<body>.*?)(?=^## )').Groups['body'].Value
$added = @{}
foreach ($m in [regex]::Matches($addedSection, '(?m)^\| `(?<name>\d{4}-[^`]+\.patch)` \| (?<platform>[a-z,]+) \| (?<origin>[^|]+) \| (?<purpose>[^|]+) \|')) {
    $added[$m.Groups['name'].Value] = $m
}
Assert-Check ($added.Count -gt 0) 'the ledger documents the patches added after the classification'
foreach ($name in $added.Keys) {
    Assert-Check ($stackNames.ContainsKey($name) -and -not $carried.ContainsKey($name)) "$name is an added patch of the v0.13 stack"
    Assert-Check ((($stackNames[$name].Platforms) -join ',') -ceq $added[$name].Groups['platform'].Value) "$name lists the platforms of patches.txt"
}
$unexplained = @($stackNames.Keys | Where-Object { -not $carried.ContainsKey($_) -and -not $added.ContainsKey($_) })
Assert-Check ($unexplained.Count -eq 0) "every stack patch is carried or documented as added ($($unexplained -join ', '))"
$carriedRows = @($inventory | Where-Object { $carried.ContainsKey($_.Name) })
Assert-Check ($carriedRows.Count -eq 115) "the stack carries 115 v0.10 patches (now $($carriedRows.Count))"
Assert-Check ($inventory.Count -eq 115 + $added.Count) "the stack holds the carried patches plus $($added.Count) documented additions (now $($inventory.Count))"
$carriedWindows = @($carriedRows | Where-Object { $_.Platforms -contains 'windows' }).Count
$carriedLinux = @($carriedRows | Where-Object { $_.Platforms -contains 'linux' }).Count
Assert-Check ($carriedWindows -eq 97 -and $carriedLinux -eq 84) "carried series sizes are 97 Windows and 84 Linux (now $carriedWindows and $carriedLinux)"
$addedWindows = @($added.Values | Where-Object { $_.Groups['platform'].Value -match 'windows' }).Count
$addedLinux = @($added.Values | Where-Object { $_.Groups['platform'].Value -match 'linux' }).Count
Assert-Check ($series.windows.Count -eq $carriedWindows + $addedWindows -and $series.linux.Count -eq $carriedLinux + $addedLinux) "series sizes are the carried patches plus the additions (now $($series.windows.Count) and $($series.linux.Count))"
Assert-Check ($ledger.Contains('ARCHITECTURE_CONFLICT') -and $ledger -match 'user decision, preserve and adapt') 'the ledger records the launcher conflict and the upscaler decision'

# Spatial upscalers (0201 to 0204): preserved on the v0.13.1 presenter, with a pair on each renderer.
function Get-Stack([string]$Name) { [IO.File]::ReadAllText((Join-Path $stackDir $Name)) }
$shared = Get-Stack '0201-presenter-spatial-upscalers.patch'
$d3d12 = Get-Stack '0202-d3d12-presenter-spatial-upscalers.windows.patch'
$vulkan = Get-Stack '0203-vulkan-presenter-spatial-upscalers.patch'
$nis = Get-Stack '0204-d3d12-presenter-nvidia-image-scaling.windows.patch'
foreach ($setting in 'present_effect', 'present_cas_additional_sharpness', 'present_fsr_max_upsampling_passes', 'present_fsr_sharpness_reduction', 'present_nis_sharpness') {
    Assert-Check (($shared.Contains("REX_SETTING(")) -and ([regex]::IsMatch($shared, "(?m)^\+.*" + $setting))) "0201 declares gpu.xenos.$setting"
    Assert-Check ($ledger.Contains("| ``$setting`` | ``gpu.xenos.$setting`` |")) "the ledger aliases the legacy $setting setting"
}
Assert-Check ($shared -match '(?m)^\+.*std::string, present_effect, "bilinear"') 'the upscalers are off by default'
Assert-Check ($shared.Contains('Allowed("bilinear", "cas", "fsr", "nis")')) 'present_effect accepts bilinear, cas, fsr and nis only'
Assert-Check ($shared.Contains('ComputePresentRect') -or $shared.Contains('GetGuestOutputPaintFlow')) '0201 keeps the shared output rectangle and letterbox flow'
foreach ($effect in 'kCasSharpen', 'kCasResample', 'kFsrEasu', 'kFsrRcas', 'kNisScale', 'kNisSharpen') {
    Assert-Check ($shared.Contains($effect)) "0201 defines the $effect effect"
}
Assert-Check ($d3d12.Contains('guest_output_paint_intermediate_pipelines_') -and $d3d12.Contains('kGuestOutputIntermediateFormat') -and $d3d12.Contains('DiscardResource')) '0202 draws non-final effects into intermediate textures'
Assert-Check ($d3d12.Contains('D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE') -and $d3d12.Contains('ResourceBarrier(barrier_count, barriers)')) '0202 transitions intermediates between write and sampled states'
Assert-Check ($d3d12.Contains('AwaitSubmissionCompletion(') -and $d3d12.Contains('guest_output_intermediate_texture_last_usage')) '0202 awaits the last use before replacing intermediates'
Assert-Check ($vulkan.Contains('guest_output_intermediate_render_pass_') -and $vulkan.Contains('guest_output_intermediate_framebuffers') -and $vulkan.Contains('kGuestOutputDescriptorSetIntermediate0Sampled')) '0203 gives each intermediate image a framebuffer and descriptor set'
Assert-Check ($vulkan.Contains('SetEffect(GuestOutputPaintConfig::Effect::kFsr)')) '0203 runs nis as fsr on Vulkan'
Assert-Check ($nis.Contains('NVScalerUpdateConfig') -and $nis.Contains('NVSharpenUpdateConfig') -and $nis.Contains('nis_root_signature_')) '0204 dispatches NVScaler and NVSharpen'
Assert-Check ($nis.Contains('+++ b/src/gpu/xenos/host/shaders/nis/LICENSE.txt') -and $nis.Contains('guest_output_nis_scale_cs') -and $nis.Contains('guest_output_nis_sharpen_cs')) '0204 carries the NIS license, sources and compute bytecode'
Assert-Check ($nis.Contains('SetEffect(GuestOutputPaintConfig::Effect::kFsr)')) '0204 falls back to fsr without the compute pipelines'
foreach ($name in 'cas_resample_dither', 'cas_resample', 'cas_sharpen_dither', 'cas_sharpen', 'fsr_easu', 'fsr_rcas_dither', 'fsr_rcas') {
    Assert-Check ($d3d12.Contains("+++ b/src/gpu/xenos/host/shaders/bytecode/d3d12_5_1/guest_output_ffx_${name}_ps.h")) "0202 carries the d3d12 $name shader"
    Assert-Check ($vulkan.Contains("+++ b/src/gpu/xenos/host/shaders/vulkan_spirv/guest_output_ffx_${name}_ps.h")) "0203 carries the vulkan $name shader"
}
$pairs = @{}
foreach ($line in [IO.File]::ReadAllLines((Join-Path $stackDir 'patches.txt'))) {
    $f = $line.Trim() -split '\s+'
    if ($f.Count -ge 5 -and $f[0] -match '^020[1-4]-') { $pairs[$f[0].Substring(0, 4)] = $f[1] }
}
Assert-Check ($pairs['0201'] -ceq 'windows,linux' -and $pairs['0202'] -ceq 'windows' -and $pairs['0203'] -ceq 'windows,linux' -and $pairs['0204'] -ceq 'windows') 'the upscaler patches keep their platform split: D3D12 on Windows, Vulkan on both'
Assert-Check ($baseline.SDK_WINDOWS_PATCHED_MODULES -split ',' -contains 'rexgpu-xenos-vulkan') 'the Windows modules build the Vulkan plugin that 0203 patches'

# The Linux selector mirrors the Windows one.
$shell = [IO.File]::ReadAllText((Join-Path $script:Tools 'rexglue-stack.sh'))
Assert-Check ($shell.Contains('^rexglue-sdk(-v[0-9]+(\.[0-9]+)*)?$')) 'the shell selector accepts the same names'
$build = [IO.File]::ReadAllText((Join-Path $script:Tools 'build-patched-rexruntime.sh'))
Assert-Check ($build.Contains('PATCH_DIR="$ROOT/patches/$STACK"') -and $build.Contains('rexglue_runtime_modular "$BASELINE_FILE"')) 'the Linux runtime build follows the selector and builds the modular stack'
Assert-Check (-not $build.Contains('builds the monolithic') -and -not $build.Contains('does not build yet')) 'the Linux runtime build no longer refuses the modular stack'
Assert-Check ($build.Contains('SDK_LINUX_MODULES') -and $build.Contains('SDK_LINUX_STATIC_LIBS') -and $build.Contains('SDK_PACKAGE_VERSION')) 'the Linux runtime build reads the modules, static libraries and package version from baseline.env'
Assert-Check ($baseline.SDK_LINUX_MODULES -split ',' -contains 'rexgpu-xenos-vulkan') 'the Linux modules include the Vulkan GPU plugin'
# The scripts are exercised on fixtures by tools/test-linux-scripts.ps1 (LinuxVulkanParity).

# Upstream derives the version from the tags of its checkout, so the release tag and the floor are both one SDK.
Use-Scratch {
    param($scratch)
    function Get-FixtureIdentity([string]$Package, [string]$Config, [string]$Header) {
        Write-TestFile (Join-Path $scratch 'lib\cmake\rexglue\rexglueConfigVersion.cmake') "set(PACKAGE_VERSION `"$Package`")`n"
        Write-TestFile (Join-Path $scratch 'lib\cmake\rexglue\rexglueConfig.cmake') "set(REXGLUE_VERSION_STRING `"$Config`")`n"
        Write-TestFile (Join-Path $scratch 'include\rex\version.h') "#define REXGLUE_VERSION_STRING `"$Header`"`n"
        return @(Get-RuntimeSdkIdentityProblems $scratch $baseline) -join '|'
    }
    foreach ($version in $baseline.SDK_VERSION, $baseline.SDK_PACKAGE_VERSION) {
        Assert-Check (-not (Get-FixtureIdentity $version $version $version)) "an SDK that consistently states $version is accepted"
    }
    Assert-Check ((Get-FixtureIdentity '0.10.0' '0.10.0' '0.10.0') -match 'wrong ReXGlue install') 'another SDK version is refused'
    Assert-Check ((Get-FixtureIdentity $baseline.SDK_VERSION $baseline.SDK_VERSION $baseline.SDK_PACKAGE_VERSION) -match 'mixed ReXGlue versions') 'headers from another install than the package are refused'
}
Complete-Tests 'ReXGlue SDK v0.13.1 migration'
