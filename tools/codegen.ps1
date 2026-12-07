param(
    [switch]$Check,
    [switch]$IfNeeded,
    [string]$SdkDir
)
$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path -LiteralPath (Split-Path $PSScriptRoot -Parent)).ProviderPath
. (Join-Path $PSScriptRoot 'rexruntime-patch.ps1')
. (Join-Path $PSScriptRoot 'build-common.ps1')
. (Join-Path $PSScriptRoot 'codegen-inputs.ps1')
if (-not $SdkDir) { $SdkDir = Join-Path $Root 'tools/rexglue/win-amd64' }
$SdkDir = [IO.Path]::GetFullPath($SdkDir)
$stampPath = Confirm-LocalPath $Root (Join-Path $Root $CodegenStamp)
$output = Confirm-LocalPath $Root (Join-Path $Root $CodegenOutput)
$generator = Join-Path $SdkDir 'bin/rexglue.exe'

function Get-CurrentInputs {
    $issues = @(Test-PatchedRuntime $SdkDir)
    if ($issues.Count) { throw "Prepare the pinned SDK and patched runtime first.`n$($issues -join "`n")" }
    return Get-CodegenInputStamp $Root $SdkDir (Get-CodegenInputItems $Root)
}

function Invoke-GuestCodegen {
    if ($Check -and -not (Test-Path -LiteralPath $stampPath -PathType Leaf)) { throw 'No verified guest output. Run tools\codegen.ps1.' }
    $inputs = Get-CurrentInputs
    $identity = Get-GameIdentity $Root
    if ($Check -or $IfNeeded) {
        try {
            Assert-CodegenOutputStamp $stampPath $inputs $output $identity (Read-RuntimeStamp $SdkDir).Values['inputs_sha256']
            Write-Host "Codegen current (guest entry $($identity.EntryPoint))."
            return
        } catch {
            if ($Check) { throw }
            Write-Host $_.Exception.Message
        }
    }

    $scratch = New-BuildScratch
    try {
        $items = Get-CodegenInputItems $Root
        foreach ($key in $items.Keys) { [void](Copy-IfChanged $items[$key] (Confirm-LocalPath $scratch (Join-Path $scratch $key))) }
        if ((Get-CodegenInputStamp $scratch $SdkDir (Get-CodegenInputItems $scratch)) -cne $inputs) {
            throw 'Codegen inputs changed while being copied. Retry.'
        }
        $folder = Confirm-LocalPath $scratch (Join-Path $scratch $CodegenOutput)
        $previous = Get-StampedCodegenOutputs $stampPath
        Initialize-CodegenPartition $output $folder $previous
        $log = Confirm-LocalPath $Root (Join-Path $Root 'generated/codegen.log')
        [IO.Directory]::CreateDirectory((Split-Path -Parent $log)) | Out-Null
        Push-Location -LiteralPath $scratch
        try {
            $ErrorActionPreference = 'Continue'
            & $generator codegen --ignore-stamp $CodegenManifest 2>&1 |
                ForEach-Object { "$_" } | Tee-Object -FilePath $log |
                Where-Object { $_ -notmatch '^Codegen summary:' }
            if ($LASTEXITCODE) { throw "ReXGlue codegen failed ($LASTEXITCODE). See $log" }
        } finally {
            $ErrorActionPreference = 'Stop'
            Pop-Location
        }
        Assert-PlainScratchTree $scratch
        $names = @(Get-CodegenOutputFiles $folder $identity)
        Assert-CodegenOutputListed $folder $names
        if ($CodegenPartition -notin $names) { throw 'Missing generated partition sidecar.' }
        if ((Get-CurrentInputs) -cne $inputs) { throw 'Codegen inputs changed while generating. Retry.' }
        $stamp = Join-Path $scratch 'codegen-inputs.stamp'
        [IO.File]::WriteAllText($stamp, (Get-CodegenStampText $inputs $folder $names))
        $published = Publish-CodegenOutput $folder $output $names $previous $stamp $stampPath
        Write-Host "Codegen publication: $($published.Written) written, $($published.Unchanged) unchanged, $($published.Deleted) deleted."
    } finally {
        Remove-BuildScratch $scratch
    }
}

if ($Check -and $IfNeeded) { throw 'Use either -Check or -IfNeeded.' }
$lock = [Threading.Mutex]::new($false, ('im2-codegen-' + (Get-TextSha256 $output.ToUpperInvariant())))
try {
    try { [void]$lock.WaitOne() } catch [Threading.AbandonedMutexException] {}
    try { Invoke-GuestCodegen } finally { $lock.ReleaseMutex() }
} finally {
    $lock.Dispose()
}
