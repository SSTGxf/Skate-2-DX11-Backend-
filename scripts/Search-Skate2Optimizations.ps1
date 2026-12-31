# Finds which Direct3D 11 optimizations are the fastest on this GPU, without the game.
# Each set of them has to draw exactly the same test images as without any, or it's rejected, no
# matter how fast it is. The others are ranked by the GPU time of a frame that uses the EDRAM the
# way Skate 2 does. Nothing is changed in the installation or in the settings: a result here is
# a candidate for testing in the game, not a proof.
[CmdletBinding()]
param(
    [string]$BinaryDirectory,
    [string]$ReportDirectory,
    [switch]$Warp,
    [ValidateRange(-1, 32)][int]$Adapter = -1,
    # Or a part of its name, such as 'GTX 570'.
    [ValidatePattern('^[A-Za-z0-9 ()-]*$')][string]$AdapterName,
    [ValidateSet('off','auto','residency-auto','gf110','rdna1','rdna2')][string]$HardwareProfile = 'off',
    [ValidateSet(1, 2, 3)][int]$Scale = 1,
    [ValidateRange(10, 2000)][int]$Frames = 120,
    [ValidateRange(1, 9)][int]$Repeat = 3,
    # Sets to try. The first one is what the others are compared with.
    [string[]]$Candidates = @(
        'none', 'extent', 'clear', 'overwrite', 'lazy', 'lazy,stencil', 'lazy,stencil,known', 'shaders', 'resolve',
        'clear,overwrite,lazy,stencil,known,batching', 'v0.2', 'v0.2,direct', 'v0.2,readahead', 'v0.2,cbuffers', 'v0.2,repeat', 'all', 'all,-direct', 'all,-cbuffers', 'all,-extent', 'all,-overwrite', 'all,-stencil',
        'all,-known', 'all,-batching', 'all,-shaders', 'all,-resolve')
)
$ErrorActionPreference = 'Stop'
if (-not $BinaryDirectory) { $BinaryDirectory = Join-Path (Split-Path -Parent $PSScriptRoot) 'selftest' }
$BinaryDirectory = (Resolve-Path -LiteralPath $BinaryDirectory).Path
if (-not $ReportDirectory) { $ReportDirectory = Join-Path $BinaryDirectory ('reports\optimizations-' + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
[IO.Directory]::CreateDirectory($ReportDirectory) | Out-Null
$ReportDirectory = (Resolve-Path -LiteralPath $ReportDirectory).Path
$adapterIndex = if ($Warp) { -2 } else { $Adapter }
$common = @('--test_backend=d3d11', "--d3d11_adapter=$adapterIndex", "--draw_resolution_scale_x=$Scale", "--draw_resolution_scale_y=$Scale")
if ($AdapterName) { $common += "--d3d11_adapter_name=$AdapterName" }
$common += "--d3d11_hardware_profile=$HardwareProfile"
if ($HardwareProfile -ne 'off') {
    $common += '--d3d11_feature_level=profile'
    if (-not $PSBoundParameters.ContainsKey('Candidates')) {
        $Candidates = @('none', 'all', 'profile', 'overdrive', 'overdrive,-resident',
            'overdrive,-resolveconstants', 'overdrive,-adaptiveupload', 'overdrive,-direct', 'residency',
            'residency,-stagedupload', 'residency,-residencybudget', 'residency,-selectiveresident')
    }
}

function Invoke-Program([string]$Name, [string[]]$Arguments) {
    $process = [Diagnostics.Process]::new()
    $process.StartInfo.FileName = Join-Path $BinaryDirectory 'gpu_backend_test.exe'
    $process.StartInfo.Arguments = ($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $process.StartInfo.WorkingDirectory = $ReportDirectory
    $process.StartInfo.UseShellExecute = $false
    $process.StartInfo.RedirectStandardOutput = $true
    $process.StartInfo.RedirectStandardError = $true
    [void]$process.Start()
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    $timedOut = -not $process.WaitForExit(600000)
    if ($timedOut) { $process.Kill() }
    $process.WaitForExit()
    [IO.File]::WriteAllText((Join-Path $ReportDirectory "$Name.txt"), $stdout.Result + $stderr.Result)
    -not $timedOut -and $process.ExitCode -eq 0
}
function Get-Median([double[]]$Values) { $sorted = @($Values | Sort-Object); $sorted[[Math]::Floor(($sorted.Count - 1) / 2)] }

$baseline = $Candidates[0]
if (-not (Invoke-Program 'images-baseline' ($common + @('--test_filter=edram', "--d3d11_optimizations=$baseline", '--test_output=images-baseline')))) {
    throw "The test images could not be drawn even with '$baseline'. See $ReportDirectory."
}
$results = [Collections.Generic.List[object]]::new()
foreach ($candidate in $Candidates) {
    $results.Add([pscustomobject]@{ Optimizations = $candidate; Correct = $true; GpuMs = $null; GuestP99Ms = $null; PeakTextureBytes = $null; PeakAdapterBytes = $null; TransferMs = $null; Tiles = $null; StencilPasses = $null; Speedup = $null; Runs = [Collections.Generic.List[object]]::new() })
}
for ($i = 0; $i -lt $results.Count; ++$i) {
    $result = $results[$i]
    if ($i) {
        $result.Correct = (Invoke-Program "images-$i" ($common + @('--test_filter=edram', "--d3d11_optimizations=$($result.Optimizations)", '--test_output=images'))) -and
            (Invoke-Program "compare-$i" @('--test_filter=edram', '--test_compare=images-baseline,images'))
        Remove-Item -Path (Join-Path $ReportDirectory 'images') -Recurse -Force -ErrorAction SilentlyContinue
    }
    Write-Host ('{0,-46} {1}' -f $result.Optimizations, $(if ($result.Correct) { 'the same images' } else { 'REJECTED: different images' }))
}
# One run of each after another, not all runs of one at once, for the temperature and the clocks to
# affect all of them in the same way.
foreach ($run in 1..$Repeat) {
    Write-Host "Measuring, $run of $Repeat..."
    for ($i = 0; $i -lt $results.Count; ++$i) {
        $result = $results[$i]
        if (-not $result.Correct) { continue }
        $json = "run-$i-$run.json"
        if (-not (Invoke-Program "run-$i-$run" ($common + @("--test_frame_benchmark=$Frames", "--d3d11_optimizations=$($result.Optimizations)", "--gpu_telemetry_json=$json")))) {
            $result.Correct = $false
            Write-Host "$($result.Optimizations): REJECTED, failed while measuring"
            continue
        }
        $result.Runs.Add((Get-Content -LiteralPath (Join-Path $ReportDirectory $json) -Raw | ConvertFrom-Json))
    }
}
foreach ($result in $results) {
    if (-not $result.Correct -or -not $result.Runs.Count) { continue }
    if (@($result.Runs | Where-Object { $_.totals.failed_draws -gt 0 -or $_.total_frames -lt 1 }).Count) {
        $result.Correct = $false
        continue
    }
    $result.GuestP99Ms = Get-Median @($result.Runs | ForEach-Object { [double]$_.guest_frame_time.p99_ms })
    $result.PeakTextureBytes = ($result.Runs | ForEach-Object { $_.maximum.texture_bytes } | Measure-Object -Maximum).Maximum
    $result.PeakAdapterBytes = ($result.Runs | ForEach-Object { $_.maximum.adapter_memory_used_bytes } | Measure-Object -Maximum).Maximum
    $result.GpuMs = [Math]::Round((Get-Median @($result.Runs | ForEach-Object { [double]$_.gpu_time.p50_ms })), 3)
    if ($result.Runs[0].gpu_time_parts) { $result.TransferMs = [Math]::Round((Get-Median @($result.Runs | ForEach-Object { [double]$_.gpu_time_parts.transfer_average_ms })), 3) }
    $last = $result.Runs[$result.Runs.Count - 1]
    $result.Tiles = [Math]::Round($last.totals.rt_transfer_tiles / $last.total_frames)
    $result.StencilPasses = [Math]::Round($last.totals.stencil_passes / $last.total_frames)
}
$reference = $results[0].GpuMs
foreach ($result in $results) { if ($result.GpuMs) { $result.Speedup = [Math]::Round($reference / $result.GpuMs, 2) } }
$ranked = @($results | Where-Object { $_.Correct -and $_.GpuMs } | Sort-Object GpuMs, Tiles)
$rejected = @($results | Where-Object { -not $_.Correct })
$ranked | Format-Table Optimizations, GpuMs, Speedup, TransferMs, Tiles, StencilPasses -AutoSize | Out-String -Width 160 | Write-Host
if ($rejected.Count) { Write-Host "Rejected: $(($rejected | ForEach-Object { $_.Optimizations }) -join '; ')" }
$properties = if ($results[0].Runs.Count) { $results[0].Runs[0].properties } else { $null }
[ordered]@{
    SchemaVersion = 2; Properties = $properties; Software = [bool]$Warp; HardwareProfile = $HardwareProfile; Scale = $Scale; Frames = $Frames; Repeat = $Repeat
    Baseline = $baseline; Fastest = $(if ($ranked.Count) { $ranked[0].Optimizations } else { $null })
    Results = @($ranked + $rejected | Select-Object Optimizations, Correct, GpuMs, Speedup, TransferMs, Tiles, StencilPasses, GuestP99Ms, PeakTextureBytes, PeakAdapterBytes)
    Limits = 'A synthetic frame. The fastest set here has to be confirmed in the game. Software adapters say nothing about the speed of a GPU.'
} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $ReportDirectory 'optimizations.json') -Encoding UTF8
Remove-Item -Path (Join-Path $ReportDirectory 'images-baseline') -Recurse -Force -ErrorAction SilentlyContinue
Write-Host "Report: $(Join-Path $ReportDirectory 'optimizations.json')"
if ($rejected.Count) { throw "$($rejected.Count) of $($results.Count) sets were rejected." }
