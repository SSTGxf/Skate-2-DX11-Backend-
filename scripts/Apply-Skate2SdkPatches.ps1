# Applies this project's changes to a pinned ReXGlue SDK checkout. Can be run again.
[CmdletBinding()]
param(
    [string]$SdkSource,
    # Only return the names of the patches, in the order they're applied in.
    [switch]$List,
    # Without the Direct3D 11 backend, for comparing with the previous runtime.
    [switch]$WithoutD3D11
)
$ErrorActionPreference = 'Stop'
$workspace = Split-Path -Parent $PSScriptRoot
$patchNames = @('windows-build', 'float16-pack', 'input-diagnostics', 'input-synchronization', 'audio-output',
    'cvar-toml-escaping', 'release-perf-counters', 'live-frame-capture', 'cvar-validator',
    'vertex-buffer-coherency', 'present-idleclean-diagnostic')
if (-not $WithoutD3D11) { $patchNames += 'd3d11-backend' }
$patchNames = @($patchNames | ForEach-Object { "rexglue-0.10.0-$_.patch" })
if ($List) { return $patchNames }

if (-not $SdkSource) { $SdkSource = Join-Path $workspace 'tools\rexglue-sdk-source' }
$SdkSource = (Resolve-Path -LiteralPath $SdkSource).Path
$sdkCommit = (& git -C $SdkSource rev-parse HEAD)
if ($LASTEXITCODE -ne 0 -or $sdkCommit.Trim() -ne 'f5337cdc947ff6d4c4196737e2c807a48f2a1fc2') {
    throw 'SDK source revision differs from the pinned, audited version.'
}

function Invoke-GitApply([string[]]$Arguments) {
    # Windows PowerShell represents redirected native stderr as error records.
    $previousPreference = $ErrorActionPreference
    try {
        $ErrorActionPreference = 'Continue'
        $output = @(& git -C $SdkSource apply @Arguments 2>&1 | ForEach-Object { $_.ToString() })
        return [pscustomobject]@{ Succeeded = ($LASTEXITCODE -eq 0); Output = ($output -join "`n") }
    } finally { $ErrorActionPreference = $previousPreference }
}

# Later patches change what earlier ones added, so an earlier patch may not be recognizable
# anymore. The last recognizable one tells that all the ones before it are applied.
$first = 0
for ($i = $patchNames.Count - 1; $i -ge 0; $i--) {
    if ((Invoke-GitApply @('--reverse', '--check', (Join-Path $workspace "patches\$($patchNames[$i])"))).Succeeded) { $first = $i + 1; break }
}
foreach ($patchName in $patchNames | Select-Object -Skip $first) {
    $patch = Join-Path $workspace "patches\$patchName"
    $result = Invoke-GitApply @($patch)
    if (-not $result.Succeeded) { throw "$patchName can't be applied. The SDK checkout may have other changes, or an older version of the patch. No files were changed by this patch. If there is nothing of yours in the checkout, delete its folder and run Bootstrap-Skate2Sdk.ps1 again.`n$($result.Output)" }
    Write-Host "Applied $patchName"
}

if (-not $WithoutD3D11) {
    # New files are kept as files rather than as a patch, so they can be reviewed and edited.
    $overlay = Join-Path $workspace 'sdk-overlay'
    $copied = 0
    foreach ($file in Get-ChildItem -LiteralPath $overlay -Recurse -File) {
        $relative = $file.FullName.Substring($overlay.Length + 1)
        $destination = Join-Path $SdkSource $relative
        if ((Test-Path -LiteralPath $destination -PathType Leaf) -and
            (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash -eq (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash) { continue }
        [IO.Directory]::CreateDirectory((Split-Path -Parent $destination)) | Out-Null
        [IO.File]::Copy($file.FullName, $destination, $true)
        # Copying preserves the time, but the file is new to the build.
        [IO.File]::SetLastWriteTimeUtc($destination, [DateTime]::UtcNow)
        $copied++
    }
    Write-Host "SDK overlay: $copied files updated"
}
