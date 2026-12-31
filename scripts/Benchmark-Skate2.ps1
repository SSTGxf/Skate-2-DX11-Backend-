# Runs the game once with the given settings and records the statistics of a part of the run.
# See docs/BENCHMARKING.md. Nothing is uploaded.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('d3d11', 'd3d12')][string]$Backend,
    [Parameter(Mandatory)][ValidateSet(1, 2, 3, 4)][int]$RenderScale,
    [ValidateSet('original', '60', '120', '144', '165', '200', '240', 'unlimited')][string]$FrameRate = 'unlimited',
    [ValidateSet('11_0', 'max', 'profile')][string]$FeatureLevel,
    [ValidateSet('off', 'auto', 'residency-auto', 'gf110', 'rdna1', 'rdna2')][string]$HardwareProfile,
    [ValidatePattern('^[a-z0-9.,-]*$')][string]$Optimizations,
    [ValidatePattern('^[A-Za-z0-9 ()-]*$')][string]$AdapterName,
    [ValidateRange(0, 65536)][int]$MemoryBudgetMB = 0,
    # The measured part, in seconds from the first frame of the game.
    [ValidateRange(0, 7200)][int]$StartSeconds = 180,
    [ValidateRange(10, 7200)][int]$DurationSeconds = 120,
    # What was measured, such as "Community Center, standing still".
    [Parameter(Mandatory)][string]$Scene,
    # PCI Express slot setting used in the BIOS, for the records. The actual link is read as well.
    [string]$PcieSetting = '',
    # Optional: PresentMon executable, for the frames actually displayed.
    [string]$PresentMon
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$reports = Join-Path $root 'benchmarks'
[IO.Directory]::CreateDirectory($reports) | Out-Null
$name = '{0}-{1}-{2}x-{3}' -f (Get-Date -Format 'yyyyMMdd-HHmmss'), $Backend, $RenderScale, $FrameRate

function Get-PcieLinks {
    # The current link state as reported by the driver. Idle GPUs often lower the speed.
    @(Get-PnpDevice -Class Display -PresentOnly -ErrorAction SilentlyContinue | ForEach-Object {
        $device = $_
        $values = @{}
        foreach ($key in 'CurrentLinkSpeed', 'CurrentLinkWidth', 'MaxLinkSpeed', 'MaxLinkWidth') {
            $values[$key] = (Get-PnpDeviceProperty -InstanceId $device.InstanceId -KeyName "DEVPKEY_PciDevice_$key" -ErrorAction SilentlyContinue).Data
        }
        [ordered]@{ Device = $device.FriendlyName; Generation = $values.CurrentLinkSpeed; Width = $values.CurrentLinkWidth; MaxGeneration = $values.MaxLinkSpeed; MaxWidth = $values.MaxLinkWidth }
    })
}

function Get-Statistics([double[]]$Times) {
    if (-not $Times.Count) { return $null }
    [Array]::Sort($Times)
    $count = $Times.Count
    $percentile = { param($p) $Times[[Math]::Min($count - 1, [Math]::Max(0, [int][Math]::Ceiling($p * $count) - 1))] }
    # The average of the slowest frames, not a percentile.
    $low = { param($p) $n = [Math]::Max(1, [int][Math]::Ceiling($p * $count)); $sum = 0.0; for ($i = $count - $n; $i -lt $count; $i++) { $sum += $Times[$i] }; 1000.0 * $n / $sum }
    $total = 0.0; foreach ($time in $Times) { $total += $time }
    [ordered]@{
        Frames = $count; Seconds = [Math]::Round($total / 1000, 3); AverageFps = [Math]::Round(1000.0 * $count / $total, 2)
        Low1PercentFps = [Math]::Round((& $low 0.01), 2); Low01PercentFps = [Math]::Round((& $low 0.001), 2)
        AverageMs = [Math]::Round($total / $count, 3); P50Ms = & $percentile 0.5; P95Ms = & $percentile 0.95; P99Ms = & $percentile 0.99; P999Ms = & $percentile 0.999; MaxMs = $Times[$count - 1]
    }
}

$executable = @('skate2.exe', 'bin\skate2.exe', 'skate2\out\build\win-amd64-release\skate2.exe') | ForEach-Object { Join-Path $root $_ } |
    Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
if (-not $executable) { throw 'skate2.exe is missing.' }
$telemetryRoot = Join-Path (Split-Path -Parent $executable) 'logs\performance'
$before = @(Get-ChildItem -LiteralPath $telemetryRoot -Filter 'gpu-*.csv' -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName })
$idleLinks = Get-PcieLinks

$arguments = "-NoProfile -ExecutionPolicy Bypass -File `"$(Join-Path $PSScriptRoot 'Launch-Skate2.ps1')`" -Backend $Backend -RenderScale $RenderScale -FrameRate $FrameRate -Telemetry -TelemetrySkipSeconds $StartSeconds"
if ($Backend -eq 'd3d11') {
    if ($FeatureLevel) { $arguments += " -FeatureLevel $FeatureLevel" }
    if ($HardwareProfile) { $arguments += " -HardwareProfile $HardwareProfile" }
    if ($Optimizations) { $arguments += " -Optimizations $Optimizations" }
    if ($AdapterName) { $arguments += " -AdapterName `"$AdapterName`"" }
    if ($MemoryBudgetMB) { $arguments += " -MemoryBudgetMB $MemoryBudgetMB" }
}
Write-Host "Be in the scene '$Scene' $StartSeconds s after the first frame, and stay for $DurationSeconds s. Then wait 15 s more, as statistics are saved every 10 s, and quit the game."
$presentMonProcess = $null
if ($PresentMon) {
    $presentCsv = Join-Path $reports "$name-presentmon.csv"
    $presentMonProcess = Start-Process -FilePath $PresentMon -ArgumentList "--process_name skate2.exe --output_file `"$presentCsv`" --terminate_on_proc_exit --stop_existing_session" -PassThru -WindowStyle Hidden
}
$launcher = Start-Process -FilePath (Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe') -ArgumentList $arguments -PassThru -NoNewWindow
$null = $launcher.Handle
$linkSamples = [Collections.Generic.List[object]]::new()
$started = Get-Date
while (-not $launcher.HasExited) {
    Start-Sleep -Seconds 1
    $elapsed = ((Get-Date) - $started).TotalSeconds
    # Reading it is not free, so it's done rarely.
    if ([int]$elapsed % 30 -eq 0) { $linkSamples.Add([ordered]@{ Seconds = [int]$elapsed; Links = Get-PcieLinks }) }
}
if ($launcher.ExitCode -ne 0) { throw 'The game did not finish successfully. No result was recorded.' }
if ($presentMonProcess) { [void]$presentMonProcess.WaitForExit(15000) }

$csv = Get-ChildItem -LiteralPath $telemetryRoot -Filter 'gpu-*.csv' | Where-Object { $_.FullName -notin $before } | Sort-Object LastWriteTime -Descending | Select-Object -First 1
if (-not $csv) { throw 'The game wrote no statistics.' }
$frameTimes = [Collections.Generic.List[double]]::new(); $gpuTimes = [Collections.Generic.List[double]]::new()
$totals = [ordered]@{}
$summed = @('draws', 'dispatches', 'readback_waits', 'readback_wait_us', 'frame_queue_waits', 'frame_queue_wait_us', 'occlusion_waits', 'occlusion_wait_us', 'upload_bytes', 'constant_bytes', 'index_bytes', 'readback_bytes', 'gpu_copy_bytes', 'memexport_vertex_draws', 'memexport_pixel_draws', 'memexport_bytes', 'rt_transfer_draws', 'resolve_copies', 'shaders_translated', 'pipelines_created', 'failed_draws')
$sums = New-Object 'double[]' $summed.Count
$culture = [Globalization.CultureInfo]::InvariantCulture
$reader = [IO.StreamReader]::new($csv.FullName)
try {
    $header = $reader.ReadLine().Split(',')
    $timeColumn = [Array]::IndexOf($header, 'time_s'); $frameColumn = [Array]::IndexOf($header, 'frame_ms'); $gpuColumn = [Array]::IndexOf($header, 'gpu_ms')
    $columns = @($summed | ForEach-Object { [Array]::IndexOf($header, $_) })
    $lastTime = 0.0
    while ($null -ne ($line = $reader.ReadLine())) {
        $values = $line.Split(',')
        if ($values.Count -ne $header.Count) { continue }
        $lastTime = [double]::Parse($values[$timeColumn], $culture)
        if ($lastTime -lt $StartSeconds -or $lastTime -ge $StartSeconds + $DurationSeconds) { continue }
        $frameTimes.Add([double]::Parse($values[$frameColumn], $culture))
        $gpu = 0.0
        if ([double]::TryParse($values[$gpuColumn], [Globalization.NumberStyles]::Float, $culture, [ref]$gpu) -and $gpu -gt 0) { $gpuTimes.Add($gpu) }
        for ($i = 0; $i -lt $columns.Count; $i++) { $sums[$i] += [double]::Parse($values[$columns[$i]], $culture) }
    }
} finally { $reader.Dispose() }
if ($lastTime -lt $StartSeconds + $DurationSeconds) { throw "The run ended at $([int]$lastTime) s, before the measured part did. No result was recorded." }
for ($i = 0; $i -lt $summed.Count; $i++) { $totals[$summed[$i]] = [long]$sums[$i] }

$cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
$gpus = @(Get-CimInstance Win32_VideoController | ForEach-Object { [ordered]@{ Name = $_.Name; DriverVersion = $_.DriverVersion; Refresh = $_.CurrentRefreshRate } })
$result = [ordered]@{
    SchemaVersion = 1; Name = $name; CreatedUtc = [DateTime]::UtcNow.ToString('o'); Scene = $Scene
    Backend = $Backend; RenderScale = $RenderScale; FrameRate = $FrameRate; FeatureLevel = $FeatureLevel; MemoryBudgetMB = $MemoryBudgetMB
    HardwareProfile = $HardwareProfile; Optimizations = $Optimizations; AdapterName = $AdapterName
    StartSeconds = $StartSeconds; DurationSeconds = $DurationSeconds; PcieSetting = $PcieSetting
    Cpu = $cpu.Name.Trim(); Gpus = $gpus; Windows = [Environment]::OSVersion.VersionString
    RuntimeSHA256 = (Get-FileHash -LiteralPath (Join-Path (Split-Path -Parent $executable) 'rexgpu-xenos.dll') -Algorithm SHA256).Hash
    PcieLinksIdle = $idleLinks; PcieLinksDuringRun = $linkSamples.ToArray()
    GuestFrames = Get-Statistics $frameTimes.ToArray()
    GpuFrameTimes = Get-Statistics $gpuTimes.ToArray()
    Totals = $totals
    TelemetryCsv = $csv.FullName
    PresentMonCsv = $(if ($PresentMon) { $presentCsv } else { $null })
    Notes = @('Guest frames are what the game rendered, not what the display showed: use PresentMon for that.', 'Byte counts are what was requested from the graphics API, not measured PCI Express traffic.', 'With Direct3D 12, only draws, readback and frame queue waits and readback bytes are counted.')
}
$path = Join-Path $reports "$name.json"
$result | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $path -Encoding UTF8
$frames = $result.GuestFrames
Write-Host ("{0}: {1} FPS average, {2} 1% low, {3} 0.1% low, {4} ms p99. Saved to {5}" -f $name, $frames.AverageFps, $frames.Low1PercentFps, $frames.Low01PercentFps, $frames.P99Ms, $path)
