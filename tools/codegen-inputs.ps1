$CodegenManifest = 'iron_man_2_manifest.toml'
$CodegenXex = 'game/xex/default.xex'
$CodegenOutput = 'generated/default'
$CodegenStamp = 'generated/codegen-inputs.stamp'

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
    $lines = @('schema=1', "runtime=$($runtime.Values['inputs_sha256'])", "rexglue=$($runtime.Hashes['bin/rexglue.exe'])")
    foreach ($key in $Items.Keys) {
        if (-not (Test-Path -LiteralPath $Items[$key] -PathType Leaf)) { throw "Missing codegen input $key. Run tools\prepare-media.ps1 -Iso <file>." }
        $hash = Get-FileSha256 $Items[$key]
        if ($key -eq $CodegenXex -and $hash -ne (Get-GameIdentity $Root).XexSha256) {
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
    if ($lines.Count -lt 5 -or $lines[0] -cne 'set(GENERATED_SOURCES' -or $lines[-1] -cne ')') {
        throw 'Unexpected sources.cmake format for ReXGlue 0.10.0'
    }
    $names = [Collections.Generic.List[string]]::new()
    foreach ($line in $lines[1..($lines.Count - 2)]) {
        if ($line -cnotmatch '^\$\{CMAKE_CURRENT_LIST_DIR\}/(iron_man_2_(init|register|recomp\.\d+)\.cpp)$' -or
            $names.Contains($Matches[1])) { throw "Unexpected generated source: $line" }
        $names.Add($Matches[1])
    }
    $parts = @($names | Where-Object { $_ -match '^iron_man_2_recomp\.(\d+)\.cpp$' })
    if (-not $parts.Count -or -not $names.Contains('iron_man_2_init.cpp') -or -not $names.Contains('iron_man_2_register.cpp')) {
        throw 'Incomplete generated source list'
    }
    $names.AddRange([string[]]@('sources.cmake', 'iron_man_2_init.h', 'iron_man_2_pch.h', 'iron_man_2_funcs.h'))
    foreach ($part in $parts) { $names.Add(($part -replace '_recomp\.(\d+)\.cpp$', '_funcs.$1.h')) }
    foreach ($name in $names) {
        $path = Confirm-LocalPath $Output (Join-Path $Output $name)
        if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or (Get-Item -LiteralPath $path).Length -eq 0) {
            throw "Incomplete codegen output: $name"
        }
    }

    $pch = [IO.File]::ReadAllText((Join-Path $Output 'iron_man_2_pch.h'))
    if ($pch -notmatch "(?m)^#define REX_IMAGE_BASE $($Identity.ImageBase)ull\s*$") { throw 'Unexpected generated image base' }
    $init = [IO.File]::ReadAllText((Join-Path $Output 'iron_man_2_init.cpp'))
    $table = [regex]::Match($init, '(?s)PPCFuncMapping PPCFuncMappings\[\]\s*=\s*\{(.*?)\};')
    $entry = [regex]::Match($table.Groups[1].Value, "(?im)^\s*\{\s*$($Identity.EntryPoint),\s*(\w+)\s*\},")
    if (-not $entry.Success -or $entry.Groups[1].Value -eq 'nullptr') { throw "No mapping for guest entry point $($Identity.EntryPoint)" }
    return $names
}

function Get-CodegenOutputStamp([string]$Output, $Names) {
    foreach ($name in $Names) { "$(Get-FileSha256 (Join-Path $Output $name))  $name" }
}

function Get-CodegenStampText([string]$InputStamp, [string]$Output, $Names) {
    return "${InputStamp}`n[output]`n$(@(Get-CodegenOutputStamp $Output $Names) -join "`n")`n"
}

function Assert-CodegenOutputStamp([string]$StampPath, [string]$InputStamp, [string]$Output, $Identity) {
    if (-not (Test-Path -LiteralPath $StampPath -PathType Leaf)) { throw 'No verified guest output. Run tools\codegen.ps1.' }
    $names = @(Get-CodegenOutputFiles $Output $Identity)
    if ([IO.File]::ReadAllText($StampPath) -cne (Get-CodegenStampText $InputStamp $Output $names)) {
        throw 'Generated guest sources are stale or altered. Run tools\codegen.ps1.'
    }
}
