$CodegenManifest = 'iron_man_2_manifest.toml'
$CodegenXex = 'game/xex/default.xex'
$CodegenOutput = 'generated/default'
$CodegenStamp = 'generated/codegen-inputs.stamp'
$CodegenPartition = 'codegen.partition.json'
$CodegenOutputName = '^(sources\.cmake|codegen\.(partition\.json|mmio\.json|stamp|build\.stamp)|iron_man_2_(init\.(cpp|h)|register\.cpp|pch\.h|funcs(\.\d+)?\.h|recomp\.\d+\.cpp))$'

function Get-GameIdentity([string]$Root) {
    $header = [IO.File]::ReadAllText((Join-Path $Root 'src/game_manifest.h'))
    $digest = [regex]::Match($header, 'kXexSha256\s*=\s*\{([^}]+)\}')
    $hex = -join ([regex]::Matches($digest.Groups[1].Value, '0x([a-fA-F0-9]{2})') | ForEach-Object { $_.Groups[1].Value })
    $base = [regex]::Match($header, 'kImageBase\s*=\s*(0x[0-9A-Fa-f]{8})').Groups[1].Value
    $entry = [regex]::Match($header, 'kEntryPoint\s*=\s*(0x[0-9A-Fa-f]{8})').Groups[1].Value
    if ($hex.Length -ne 64 -or -not $base -or -not $entry) { throw 'Invalid guest identity in game_manifest.h' }
    return @{ XexSha256 = $hex.ToLowerInvariant(); ImageBase = $base; EntryPoint = $entry }
}

function Get-TomlIncludes([string]$Text) {
    foreach ($list in [regex]::Matches($Text, '(?m)^\s*includes\s*=\s*\[([^\]]*)\]')) {
        foreach ($item in [regex]::Matches($list.Groups[1].Value, '["'']([^"'']+)["'']')) { $item.Groups[1].Value }
    }
}

function Add-CodegenIncludes([string]$Root, [string]$Path, $Items) {
    foreach ($include in Get-TomlIncludes ([IO.File]::ReadAllText($Path))) {
        $full = Confirm-LocalPath $Root ([IO.Path]::Combine((Split-Path -Parent $Path), $include))
        $key = $full.Substring($Root.Length + 1).Replace('\', '/')
        if ($Items.Contains($key)) { continue }
        $Items[$key] = $full
        Add-CodegenIncludes $Root $full $Items
    }
}

function Get-CodegenInputItems([string]$Root) {
    $items = [ordered]@{}
    foreach ($key in $CodegenManifest, $CodegenXex, 'src/game_manifest.h') {
        $items[$key] = Confirm-LocalPath $Root (Join-Path $Root $key)
    }
    Add-CodegenIncludes $Root $items[$CodegenManifest] $items
    return $items
}

function Get-CodegenInputStamp([string]$Root, [string]$Sdk, $Items) {
    $runtime = Read-RuntimeStamp $Sdk
    $identity = Get-GameIdentity $Root
    $lines = @('schema=3', "rexglue=$($runtime.Hashes['bin/rexglue.exe'])", "loader_patches=$(Get-RuntimeCodegenPatchSha256)",
        "image_base=$($identity.ImageBase)", "entry_point=$($identity.EntryPoint)")
    foreach ($key in $Items.Keys) {
        if (-not (Test-Path -LiteralPath $Items[$key] -PathType Leaf)) { throw "Missing codegen input $key. Run tools\prepare-media.ps1 -Iso <file>." }
        if ($key -eq 'src/game_manifest.h') { continue }
        $hash = Get-FileSha256 $Items[$key]
        if ($key -eq $CodegenXex -and $hash -ne $identity.XexSha256) {
            throw "Unsupported XEX SHA-256 for $key"
        }
        $lines += "$hash  $key"
    }
    return $lines -join "`n"
}

function Get-CodegenOutputFiles([string]$Output, $Identity) {
    $sourceFile = Join-Path $Output 'sources.cmake'
    if (-not (Test-Path -LiteralPath $sourceFile -PathType Leaf)) { throw 'Missing generated/default/sources.cmake' }
    $lines = @(Get-Content -LiteralPath $sourceFile | ForEach-Object { $_.Trim() } | Where-Object { $_ -and -not $_.StartsWith('#') })
    $close = [Array]::IndexOf($lines, ')')
    if ($lines.Count -lt 5 -or $lines[0] -cne 'set(GENERATED_SOURCES' -or $close -lt 2 -or
        @($lines | Select-Object -Skip ($close + 1) | Where-Object { $_ -cne 'set(GENERATED_PREFIX "iron_man_2")' }).Count) {
        throw 'Unexpected sources.cmake format for ReXGlue 0.13.1'
    }
    $names = [Collections.Generic.List[string]]::new()
    foreach ($line in $lines[1..($close - 1)]) {
        if ($line -cnotmatch '^\$\{CMAKE_CURRENT_LIST_DIR\}/(iron_man_2_(init|register|recomp\.\d+)\.cpp)$' -or
            $names.Contains($Matches[1])) { throw "Unexpected generated source: $line" }
        $names.Add($Matches[1])
    }
    $parts = @($names | Where-Object { $_ -match '^iron_man_2_recomp\.(\d+)\.cpp$' })
    if (-not $parts.Count -or -not $names.Contains('iron_man_2_init.cpp') -or -not $names.Contains('iron_man_2_register.cpp')) {
        throw 'Incomplete generated source list'
    }
    $names.AddRange([string[]]@('sources.cmake', 'iron_man_2_init.h', 'iron_man_2_funcs.h', 'iron_man_2_pch.h'))
    foreach ($part in $parts) { $names.Add(($part -replace '_recomp\.(\d+)\.cpp$', '_funcs.$1.h')) }
    foreach ($sidecar in $CodegenPartition, 'codegen.mmio.json', 'codegen.stamp', 'codegen.build.stamp') {
        if (Test-Path -LiteralPath (Join-Path $Output $sidecar)) { $names.Add($sidecar) }
    }
    foreach ($name in $names) {
        $path = Confirm-LocalPath $Output (Join-Path $Output $name)
        if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or (Get-Item -LiteralPath $path).Length -eq 0) {
            throw "Incomplete codegen output: $name"
        }
    }
    Assert-CodegenIncludes $Output $names

    $pch = [IO.File]::ReadAllText((Join-Path $Output 'iron_man_2_pch.h'))
    if ($pch -notmatch "(?m)^#define REX_IMAGE_BASE $($Identity.ImageBase)ull\s*$") { throw 'Unexpected generated image base' }
    $init = [IO.File]::ReadAllText((Join-Path $Output 'iron_man_2_init.cpp'))
    $table = [regex]::Match($init, '(?s)PPCFuncMapping kPPCFuncMappings\[\]\s*=\s*\{(.*?)\};')
    $entry = [regex]::Match($table.Groups[1].Value, "(?im)^\s*\{\s*$($Identity.EntryPoint),\s*(\w+)\s*\},")
    if (-not $entry.Success -or $entry.Groups[1].Value -eq 'nullptr') { throw "No mapping for guest entry point $($Identity.EntryPoint)" }
    return $names
}

# Generated includes sit at the top of each file; one that is not published would only fail in the compiler.
function Assert-CodegenIncludes([string]$Output, $Names) {
    foreach ($name in $Names) {
        if ($name -cnotmatch '\.(h|cpp)$') { continue }
        foreach ($line in Get-Content -LiteralPath (Join-Path $Output $name) -TotalCount 16) {
            if ($line -cmatch '^#include "([^"]+)"' -and $Matches[1] -cnotin $Names) {
                throw "Incomplete codegen output: $name includes $($Matches[1])"
            }
        }
    }
}

# A staged file outside the list means the generator's layout changed; publishing would silently drop it.
function Assert-CodegenOutputListed([string]$Staged, $Names) {
    $unlisted = @(Get-ChildItem -LiteralPath $Staged -Force -File | Where-Object { $_.Name -cnotin $Names } | ForEach-Object Name)
    if ($unlisted.Count) { throw "Unpublished generator output: $($unlisted -join ', ')" }
}

function Get-CodegenOutputStamp([string]$Output, $Names) {
    foreach ($name in $Names) { "$(Get-FileSha256 (Join-Path $Output $name))  $name" }
}

function Get-CodegenStampText([string]$InputStamp, [string]$Output, $Names) {
    return "${InputStamp}`n[output]`n$(@(Get-CodegenOutputStamp $Output $Names) -join "`n")`n"
}

function Assert-CodegenOutputStamp([string]$StampPath, [string]$InputStamp, [string]$Output, $Identity, [string]$RuntimeFingerprint) {
    if (-not (Test-Path -LiteralPath $StampPath -PathType Leaf)) { throw 'No verified guest output. Run tools\codegen.ps1.' }
    $stored = [IO.File]::ReadAllText($StampPath)
    if ($RuntimeFingerprint -and $stored.StartsWith("schema=1`nruntime=$RuntimeFingerprint`n", [StringComparison]::Ordinal)) {
        $stored = $stored -creplace '\Aschema=1\nruntime=[0-9a-f]{64}\n', "schema=2`n"
        $stored = $stored -creplace '(?m)^[0-9a-f]{64}  src/game_manifest[.]h\n', ''
        $InputStamp = $InputStamp -creplace '(?m)^(loader_patches|image_base|entry_point)=[0-9a-fxA-F]+(\n|$)', ''
    }
    $names = @(Get-CodegenOutputFiles $Output $Identity)
    if ($stored -cne (Get-CodegenStampText $InputStamp $Output $names)) {
        throw 'Generated guest sources are stale or altered. Run tools\codegen.ps1.'
    }
}

function Get-StampedCodegenOutputs([string]$StampPath) {
    if (-not (Test-Path -LiteralPath $StampPath -PathType Leaf)) { return @{} }
    $hashes = @{}
    $outputSection = $false
    foreach ($line in [IO.File]::ReadLines($StampPath)) {
        if ($line -ceq '[output]') { $outputSection = $true; continue }
        if (-not $outputSection) { continue }
        if ($line -cnotmatch '^([0-9a-f]{64})  (.+)$') { return @{} }
        $digest = $Matches[1]
        $name = $Matches[2]
        if ($name -cnotmatch $CodegenOutputName -or $hashes.ContainsKey($name)) { return @{} }
        $hashes[$name] = $digest
    }
    return $hashes
}

function Initialize-CodegenPartition([string]$Previous, [string]$Staged, $Hashes) {
    $partition = Confirm-LocalPath $Previous (Join-Path $Previous $CodegenPartition)
    if ($Hashes.ContainsKey($CodegenPartition) -and (Test-Path -LiteralPath $partition -PathType Leaf) -and
        (Get-FileSha256 $partition) -eq $Hashes[$CodegenPartition]) {
        [void](Copy-IfChanged $partition (Join-Path $Staged $CodegenPartition))
        return
    }

    $register = 'iron_man_2_register.cpp'
    $parts = @($Hashes.Keys | Where-Object { $_ -cmatch '^iron_man_2_recomp\.\d+\.cpp$' })
    if (-not $parts.Count -or -not $Hashes.ContainsKey($register)) { return }
    foreach ($name in @($register) + $parts) {
        $file = Confirm-LocalPath $Previous (Join-Path $Previous $name)
        if (-not (Test-Path -LiteralPath $file -PathType Leaf) -or (Get-FileSha256 $file) -ne $Hashes[$name]) { return }
    }
    # Recover the v0.10.0 sidecar discarded by the old publisher, using verified definitions and registration.
    $addresses = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
    $table = [IO.File]::ReadAllText((Join-Path $Previous $register))
    foreach ($match in [regex]::Matches($table, 'registrar->SetFunction\(0x([0-9A-Fa-f]{8}), (\w+)\);')) {
        if ($addresses.ContainsKey($match.Groups[2].Value)) { return }
        $addresses.Add($match.Groups[2].Value, $match.Groups[1].Value.ToUpperInvariant())
    }
    $assignments = [Collections.Generic.SortedDictionary[string,int]]::new([StringComparer]::Ordinal)
    foreach ($name in $parts) {
        $bucket = [int]($name -replace '^.*\.(\d+)\.cpp$', '$1')
        if ($bucket -ge $parts.Count) { return }
        $source = [IO.File]::ReadAllText((Join-Path $Previous $name))
        foreach ($match in [regex]::Matches($source, '(?m)^DEFINE_REX_FUNC\((\w+)\)')) {
            $address = ''
            if (-not $addresses.TryGetValue($match.Groups[1].Value, [ref]$address) -or $assignments.ContainsKey($address)) { return }
            $assignments.Add($address, $bucket)
        }
    }
    if (-not $assignments.Count) { return }
    [IO.Directory]::CreateDirectory($Staged) | Out-Null
    $seed = @{ version = 2; file_count = $parts.Count; max_file_bytes = 1048576; assignments = $assignments }
    [IO.File]::WriteAllText((Join-Path $Staged $CodegenPartition), (ConvertTo-Json -InputObject $seed -Depth 4 -Compress))
}

function Publish-CodegenOutput([string]$Staged, [string]$Output, $Names, $Previous, [string]$Stamp, [string]$StampPath) {
    $changed = [ordered]@{}
    $obsolete = @()
    foreach ($name in @($Names) + @($Previous.Keys)) {
        if ($name -cnotmatch $CodegenOutputName) { throw "Invalid generated filename: $name" }
        $target = Confirm-LocalPath $Output (Join-Path $Output $name)
        if (Test-Path -LiteralPath $target -PathType Container) { throw "Expected a generated file: $target" }
    }
    foreach ($name in $Previous.Keys) {
        if ($name -in $Names) { continue }
        $target = Confirm-LocalPath $Output (Join-Path $Output $name)
        if ((Test-Path -LiteralPath $target -PathType Leaf) -and (Get-FileSha256 $target) -eq $Previous[$name]) {
            $obsolete += $target
        }
    }
    foreach ($name in $Names) {
        $source = Join-Path $Staged $name
        $target = Join-Path $Output $name
        if (-not (Test-SameFileContent $source $target)) { $changed[$target] = $source }
    }
    $written = $changed.Count
    if ($StampPath -and -not (Test-SameFileContent $Stamp $StampPath)) { $changed[$StampPath] = $Stamp }
    if (-not $changed.Count -and -not $obsolete.Count) { return @{ Written = 0; Unchanged = $Names.Count; Deleted = 0 } }

    $backup = [IO.Directory]::CreateDirectory((Join-Path $Staged ('.previous-' + [Guid]::NewGuid().ToString('N')))).FullName
    $saved = @{}
    foreach ($target in @($changed.Keys) + $obsolete) {
        if (-not (Test-Path -LiteralPath $target -PathType Leaf)) { continue }
        $path = Join-Path $backup ([string]$saved.Count)
        [IO.File]::Copy($target, $path)
        $saved[$target] = $path
    }
    $attempted = [Collections.Generic.List[string]]::new()
    try {
        foreach ($target in $changed.Keys) {
            if ($target -eq $StampPath) { continue }
            $attempted.Add($target)
            [void](Copy-IfChanged $changed[$target] $target)
        }
        foreach ($path in $obsolete) {
            $attempted.Add($path)
            [IO.File]::Delete((Confirm-LocalPath $Output $path))
        }
        if ($StampPath -and $changed.Contains($StampPath)) {
            $attempted.Add($StampPath)
            [void](Copy-IfChanged $Stamp $StampPath)
        }
    } catch {
        $attempted.Reverse()
        foreach ($target in $attempted) {
            Assert-PlainPath $target
            if ($saved.ContainsKey($target)) {
                $path = $saved[$target]
                if (-not (Test-SameFileContent $path $target)) { [IO.File]::Copy($path, $target, $true) }
                $time = [IO.File]::GetLastWriteTimeUtc($path)
                if ([IO.File]::GetLastWriteTimeUtc($target) -ne $time) { [IO.File]::SetLastWriteTimeUtc($target, $time) }
            } else {
                [IO.File]::Delete($target)
            }
        }
        throw
    }
    return @{ Written = $written; Unchanged = $Names.Count - $written; Deleted = $obsolete.Count }
}
