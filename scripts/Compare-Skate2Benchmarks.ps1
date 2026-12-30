# Lists the results of Benchmark-Skate2.ps1 and writes them to benchmarks\summary.csv.
# Runs with the same settings are grouped, so the variation between them can be seen.
[CmdletBinding()]
param([string]$Directory)
$ErrorActionPreference = 'Stop'
if (-not $Directory) { $Directory = Join-Path (Split-Path -Parent $PSScriptRoot) 'benchmarks' }
$runs = @(Get-ChildItem -LiteralPath $Directory -Filter '*.json' | ForEach-Object { Get-Content -LiteralPath $_.FullName -Raw | ConvertFrom-Json } | Where-Object { $_.SchemaVersion -eq 1 -and $_.GuestFrames })
if (-not $runs.Count) { throw "No results in $Directory" }
$rows = @($runs | Group-Object { ($_.Scene, $_.Backend, $_.RenderScale, $_.FrameRate, $_.FeatureLevel, $_.HardwareProfile, $_.Optimizations, $_.AdapterName, $_.MemoryBudgetMB, $_.PcieSetting, $_.RuntimeSHA256) -join '|' } | ForEach-Object {
    $first = $_.Group[0]
    $fps = $_.Group | ForEach-Object { $_.GuestFrames.AverageFps } | Measure-Object -Average -Minimum -Maximum
    $low = $_.Group | ForEach-Object { $_.GuestFrames.Low1PercentFps } | Measure-Object -Average -Minimum -Maximum
    $waits = $_.Group | ForEach-Object { ($_.Totals.readback_wait_us + $_.Totals.frame_queue_wait_us + $_.Totals.occlusion_wait_us) / 1000.0 / $_.GuestFrames.Frames } | Measure-Object -Average
    [pscustomobject][ordered]@{
        Scene = $first.Scene; Backend = $first.Backend; Scale = $first.RenderScale; FrameRate = $first.FrameRate; HardwareProfile = $first.HardwareProfile; Optimizations = $first.Optimizations; AdapterName = $first.AdapterName; Pcie = $first.PcieSetting; BudgetMB = $first.MemoryBudgetMB; Runs = $_.Count
        AverageFps = [Math]::Round($fps.Average, 1); AverageFpsRange = '{0:N1}-{1:N1}' -f $fps.Minimum, $fps.Maximum
        Low1PercentFps = [Math]::Round($low.Average, 1); Low1PercentRange = '{0:N1}-{1:N1}' -f $low.Minimum, $low.Maximum
        WaitMsPerFrame = [Math]::Round($waits.Average, 3); Runtime = $first.RuntimeSHA256.Substring(0, 8)
    }
} | Sort-Object Scene, Scale, FrameRate, Pcie, Backend)
$rows | Export-Csv -LiteralPath (Join-Path $Directory 'summary.csv') -NoTypeInformation -Encoding UTF8
$rows | Format-Table -AutoSize | Out-Host
if (@($rows | Where-Object { $_.Runs -lt 3 }).Count) { Write-Host 'Some settings have fewer than 3 runs. A difference smaller than the range between runs is not a result.' }
