function New-SyntheticSdk([string]$Folder) {
    foreach ($leaf in 'bin/rexglue.exe', 'lib/cmake/rexglue/rexglueConfig.cmake', 'include/rex/a.h', 'include/rex/b.h') {
        $path = Join-Path $Folder $leaf
        [IO.Directory]::CreateDirectory((Split-Path -Parent $path)) | Out-Null
        [IO.File]::WriteAllText($path, "synthetic $leaf")
    }
    foreach ($leaf in $RuntimeFiles | Where-Object { $_ -ne 'bin/rexglue.exe' }) {
        $path = Join-Path $Folder $leaf
        [IO.Directory]::CreateDirectory((Split-Path -Parent $path)) | Out-Null
        [IO.File]::WriteAllText($path, "patched $leaf")
    }
}

function Test-SdkSetup {
    $scratch = New-BuildScratch
    try {
        $sdk = Join-Path $scratch 'other/tools/rexglue/win-amd64'
        New-SyntheticSdk $sdk
        $generator = Get-FileSha256 (Join-Path $sdk 'bin/rexglue.exe')
        $digest = Get-SdkTreeDigest $sdk
        if (Test-SdkTree $sdk $digest $generator) { throw 'A matching SDK tree was rejected.' }
        [IO.File]::WriteAllText((Join-Path $sdk 'bin/rexruntime.dll'), 'another game runtime')
        if ((Get-SdkTreeDigest $sdk) -ne $digest) { throw 'The runtime files must not affect the tree digest.' }
        if (-not (Test-SdkTree $sdk $digest ('0' * 64))) { throw 'An unofficial generator was accepted.' }
        $header = Join-Path $sdk 'include/rex/a.h'
        [IO.File]::AppendAllText($header, ' tampered')
        if (-not (Test-SdkTree $sdk $digest $generator)) { throw 'A modified file was accepted.' }
        [IO.File]::WriteAllText($header, 'synthetic include/rex/a.h')
        $extra = Join-Path $sdk 'include/rex/extra.h'
        [IO.File]::WriteAllText($extra, 'extra')
        if (-not (Test-SdkTree $sdk $digest $generator)) { throw 'An extra file was accepted.' }
        Remove-Item -LiteralPath $extra

        $self = Join-Path $scratch 'self'
        [IO.Directory]::CreateDirectory($self) | Out-Null
        if ((Find-SdkTree $self $digest $generator) -ne $sdk) { throw 'The verified sibling SDK was not found.' }
        if (Find-SdkTree $self ('1' * 64) $generator) { throw 'A sibling with another digest was used.' }

        $target = Join-Path $self 'tools/rexglue/win-amd64'
        [IO.Directory]::CreateDirectory((Split-Path -Parent $target)) | Out-Null
        Copy-SdkTree $sdk $target $digest $generator
        if (Test-SdkTree $target $digest $generator) { throw 'The copied SDK does not verify.' }
        if (Test-Path -LiteralPath (Join-Path $target 'bin/rexruntime.dll')) { throw 'A patched runtime file was copied from another project.' }
        if (Test-Path -LiteralPath "$target.partial") { throw 'The copy left its staging folder.' }
        $second = Join-Path $self 'tools/rexglue/second'
        [IO.File]::AppendAllText((Join-Path $sdk 'include/rex/b.h'), ' tampered')
        Assert-Rejected { Copy-SdkTree $sdk $second $digest $generator } '*Rejected SDK tree*'
        if (Test-Path -LiteralPath $second) { throw 'A rejected tree was copied.' }
    } finally { Remove-BuildScratch $scratch }
}

function Test-SdkDownloadGate {
    Assert-Rejected { Assert-SdkDownloadAllowed $false '' } '*not downloaded automatically*'
    Assert-Rejected { Assert-SdkDownloadAllowed $false '0' } '*not downloaded automatically*'
    Assert-SdkDownloadAllowed $true ''
    Assert-SdkDownloadAllowed $false '1'
}

function Test-SdkDownload {
    $scratch = New-BuildScratch
    try {
        $zip = Join-Path $scratch 'sdk.zip'
        $marker = Join-Path $scratch $SdkBlockMarkerName
        $url = 'https://example.invalid/sdk.zip'
        $script:Content = [Text.Encoding]::ASCII.GetBytes('synthetic official archive')
        $sha = Get-TextSha256 'synthetic official archive'
        $script:Calls = 0
        $script:Mode = 'good'
        function Invoke-WebRequest {
            param($Uri, $OutFile, [switch]$UseBasicParsing)
            $script:Calls++
            switch ($script:Mode) {
                'good' { [IO.File]::WriteAllBytes($OutFile, $script:Content) }
                'wrong' { [IO.File]::WriteAllBytes($OutFile, [byte[]](1, 2, 3)) }
                'empty' { [IO.File]::WriteAllBytes($OutFile, [byte[]]@()) }
                'cut' { [IO.File]::WriteAllBytes($OutFile, $script:Content[0..5]); throw 'The response ended prematurely.' }
                'virus' { [IO.File]::WriteAllBytes($OutFile, $script:Content[0..5]); throw 'Operation did not complete successfully because the file contains a virus or potentially unwanted software.' }
                'vanish' { }
            }
        }
        Save-SdkDownload $url $zip $sha $marker
        if (-not (Test-Path -LiteralPath $zip) -or (Test-Path -LiteralPath "$zip.partial")) { throw 'A complete download was not finished.' }
        Remove-Item -LiteralPath $zip

        foreach ($mode in 'wrong', 'empty') {
            $script:Mode = $mode
            Assert-Rejected { Save-SdkDownload $url $zip $sha $marker } '*incomplete*'
            if ((Test-Path -LiteralPath $zip) -or (Test-Path -LiteralPath "$zip.partial") -or (Test-Path -LiteralPath $marker)) {
                throw "Download mode $mode left files behind."
            }
        }
        $script:Mode = 'cut'
        Assert-Rejected { Save-SdkDownload $url $zip $sha $marker } '*interrupted*'
        if ((Test-Path -LiteralPath "$zip.partial") -or (Test-Path -LiteralPath $marker)) { throw 'An interrupted download left files behind.' }

        $script:Mode = 'virus'
        Assert-Rejected { Save-SdkDownload $url $zip $sha $marker } '*blocked by security software*'
        if (-not (Test-Path -LiteralPath $marker)) { throw 'A blocked download was not recorded.' }
        $before = $script:Calls
        $script:Mode = 'good'
        Assert-Rejected { Save-SdkDownload $url $zip $sha $marker } '*will not be retried*'
        if ($script:Calls -ne $before -or (Test-Path -LiteralPath $zip)) { throw 'A blocked download was retried.' }

        Remove-Item -LiteralPath $marker
        $script:Mode = 'vanish'
        Assert-Rejected { Save-SdkDownload $url $zip $sha $marker } '*quarantined*'
        if (-not (Test-Path -LiteralPath $marker)) { throw 'A quarantined download was not recorded.' }

        Assert-Rejected { Invoke-Native 'Synthetic step' { cmd.exe /c exit 3 } } '*failed (3)*'
        $failing = Join-Path $scratch 'fail.ps1'
        [IO.File]::WriteAllText($failing, "throw 'synthetic'")
        $ErrorActionPreference = 'Continue'
        $null = & (Get-Process -Id $PID).Path -NoProfile -ExecutionPolicy Bypass -File $failing 2>&1
        $code = $LASTEXITCODE
        $ErrorActionPreference = 'Stop'
        if (-not $code) { throw 'A failing script reported success.' }
    } finally { Remove-BuildScratch $scratch }
}
