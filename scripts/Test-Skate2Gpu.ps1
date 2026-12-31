# Runs the synthetic GPU tests on this PC, and compares what Direct3D 11 and 12 draw.
# No game files are used, and nothing is changed in the installation.
[CmdletBinding()]
param(
    [string]$BinaryDirectory,
    [string]$ReportDirectory,
    [switch]$Warp,
    # Index of the adapter if there's more than one.
    [ValidateRange(-1, 32)][int]$Adapter = -1,
    # Or a part of its name, such as 'GTX 570'.
    [ValidatePattern('^[A-Za-z0-9 ()-]*$')][string]$AdapterName,
    # GPUs without Direct3D 12 feature level 11_0 support, such as the GeForce GTX 570 on some drivers.
    [switch]$SkipD3D12,
    [ValidateSet(1, 2, 3)][int[]]$Scales = @(1, 2)
)
$ErrorActionPreference = 'Stop'
if (-not $BinaryDirectory) { $BinaryDirectory = Join-Path (Split-Path -Parent $PSScriptRoot) 'selftest' }
$BinaryDirectory = (Resolve-Path -LiteralPath $BinaryDirectory).Path
if (-not $ReportDirectory) { $ReportDirectory = Join-Path $BinaryDirectory ('reports\gpu-' + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
[IO.Directory]::CreateDirectory($ReportDirectory) | Out-Null
$ReportDirectory = (Resolve-Path -LiteralPath $ReportDirectory).Path
$adapterIndex = if ($Warp) { -2 } else { $Adapter }
$rows = [Collections.Generic.List[object]]::new()

function Invoke-Test([string]$Name, [string]$Program, [string[]]$Arguments, [bool]$Required = $true) {
    $log = Join-Path $ReportDirectory "$Name.txt"
    if ($AdapterName -and $Arguments -contains '--test_backend=d3d11' -and $Arguments -notcontains '--d3d11_adapter=31') { $Arguments += "--d3d11_adapter_name=$AdapterName" }
    # Long logs continue in a new file, and the older parts are numbered.
    Remove-Item -Path (Join-Path $ReportDirectory 'gpu_backend_test*.log') -Force -ErrorAction SilentlyContinue
    $process = [Diagnostics.Process]::new()
    $process.StartInfo.FileName = Join-Path $BinaryDirectory $Program
    $process.StartInfo.Arguments = ($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $process.StartInfo.WorkingDirectory = $ReportDirectory
    $process.StartInfo.UseShellExecute = $false
    $process.StartInfo.RedirectStandardOutput = $true
    $process.StartInfo.RedirectStandardError = $true
    [void]$process.Start()
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    $timedOut = -not $process.WaitForExit(900000)
    if ($timedOut) { $process.Kill() }
    $process.WaitForExit()
    $text = $stdout.Result + $stderr.Result
    [IO.File]::WriteAllText($log, $text)
    $passed = -not $timedOut -and $process.ExitCode -eq 0
    $lines = @($text -split "`r?`n" | Where-Object { $_ -match 'FAILED|FATAL|MISSING|Failed|scenes passed|comparison failures|^Passed|window test|Direct3D 10 interface|presents with the overlay|Direct3D 11 device' })
    Write-Host ("{0} {1}" -f $(if ($passed) { 'PASS' } elseif ($Required) { 'FAIL' } else { 'INFO' }), $Name)
    $lines | Select-Object -First 25 | ForEach-Object { Write-Host "     $_" }
    if (-not $passed) { Write-Host "     exit code $($process.ExitCode)$(if ($timedOut) { ', timed out' }), see $log" }
    $testLog = Join-Path $ReportDirectory 'gpu_backend_test.log'
    if (Test-Path -LiteralPath $testLog -PathType Leaf) {
        $logCopy = Join-Path $ReportDirectory "$Name.log"
        $parts = @(Get-ChildItem -Path (Join-Path $ReportDirectory 'gpu_backend_test.*.log') |
            Where-Object { $_.Name -match '^gpu_backend_test\.\d+\.log$' } |
            Sort-Object { [int]($_.Name -replace '\D', '') } -Descending | ForEach-Object { $_.FullName }) + $testLog
        if ($parts.Count -eq 1) { Move-Item -LiteralPath $testLog -Destination $logCopy -Force } else {
            $writer = [IO.StreamWriter]::new($logCopy, $false)
            foreach ($part in $parts) {
                # A line for each unknown register is what makes them long.
                foreach ($line in [IO.File]::ReadLines($part)) { if (-not $line.Contains('unknown register')) { $writer.WriteLine($line) } }
                Remove-Item -LiteralPath $part -Force
            }
            $writer.Close()
        }
        # Ended without reaching its own result.
        if ($timedOut -or $process.ExitCode -notin 0, 1) {
            Write-Host '     Last output:'
            @($text -split "`r?`n") + @(Get-Content -LiteralPath $logCopy | Where-Object { $_ -notmatch 'unknown register' }) | Select-Object -Last 45 | ForEach-Object { Write-Host "       $_" }
        }
    }
    $rows.Add([ordered]@{ Name = $Name; Passed = $passed; Required = $Required; ExitCode = $process.ExitCode; Summary = $lines })
}

$unitArguments = @(); if ($Warp) { $unitArguments += '--warp' }
Invoke-Test 'd3d11-unit' 'd3d11_unit_test.exe' $unitArguments
Invoke-Test 'd3d11-hardware-profile-unit' 'd3d11_hardware_profile_test.exe' @()
foreach ($scale in $Scales) {
    $common = @("--draw_resolution_scale_x=$scale", "--draw_resolution_scale_y=$scale")
    $d3d11 = $common + @('--test_backend=d3d11', "--d3d11_adapter=$adapterIndex")
    Invoke-Test "d3d11-${scale}x" 'gpu_backend_test.exe' ($d3d11 + @("--test_output=out-d3d11-${scale}x", "--gpu_telemetry_json=d3d11-${scale}x.json"))
    Invoke-Test "d3d11-stencil-scan-${scale}x" 'gpu_backend_test.exe' ($d3d11 + @('--d3d11_stencil_transfer_scan=true', '--test_filter=depth'))
    Invoke-Test "d3d11-max-${scale}x" 'gpu_backend_test.exe' ($d3d11 + @('--d3d11_feature_level=max'))
    # The optimizations must not change a single bit, except where a scene allows it.
    Invoke-Test "d3d11-optimized-${scale}x" 'gpu_backend_test.exe' ($d3d11 + @('--d3d11_optimizations=all', "--test_output=out-d3d11-optimized-${scale}x"))
    Invoke-Test "compare-optimized-${scale}x" 'gpu_backend_test.exe' @("--test_compare=out-d3d11-${scale}x,out-d3d11-optimized-${scale}x")
    Invoke-Test "d3d11-max-optimized-${scale}x" 'gpu_backend_test.exe' ($d3d11 + @('--d3d11_feature_level=max', '--d3d11_optimizations=all', "--test_output=out-d3d11-max-optimized-${scale}x"))
    Invoke-Test "compare-max-optimized-${scale}x" 'gpu_backend_test.exe' @("--test_compare=out-d3d11-${scale}x,out-d3d11-max-optimized-${scale}x")
    # Force profiles on WARP to cover both capability paths; these aren't hardware benchmarks.
    foreach ($profile in 'gf110', 'rdna2') {
        Invoke-Test "momentum-$profile-${scale}x" 'gpu_backend_test.exe' ($d3d11 + @(
            "--d3d11_hardware_profile=$profile", '--d3d11_feature_level=profile',
            '--d3d11_optimizations=profile', "--test_output=out-momentum-$profile-${scale}x",
            "--gpu_telemetry_json=momentum-$profile-${scale}x.json"))
        Invoke-Test "compare-momentum-$profile-${scale}x" 'gpu_backend_test.exe' @(
            "--test_compare=out-d3d11-${scale}x,out-momentum-$profile-${scale}x")
    }
    # Overdrive keeps Momentum available and tests both architecture policies
    # independently. Force the fallback buffer for the targeted partial-write scenes.
    foreach ($profile in 'gf110', 'rdna2') {
        Invoke-Test "overdrive-$profile-${scale}x" 'gpu_backend_test.exe' ($d3d11 + @(
            "--d3d11_hardware_profile=$profile", '--d3d11_feature_level=profile',
            '--d3d11_optimizations=overdrive', "--test_output=out-overdrive-$profile-${scale}x"))
        Invoke-Test "compare-overdrive-$profile-${scale}x" 'gpu_backend_test.exe' @(
            "--test_compare=out-d3d11-${scale}x,out-overdrive-$profile-${scale}x")
    }
    Invoke-Test "overdrive-resident-fallback-${scale}x" 'gpu_backend_test.exe' ($d3d11 + @(
        '--d3d11_hardware_profile=gf110', '--d3d11_optimizations=overdrive,-direct',
        '--test_filter=edram_resident', "--test_output=out-resident-${scale}x"))
    Invoke-Test "compare-resident-fallback-${scale}x" 'gpu_backend_test.exe' @(
        '--test_filter=edram_resident', "--test_compare=out-d3d11-${scale}x,out-resident-${scale}x")
    foreach ($profile in 'gf110', 'rdna1', 'rdna2') {
        Invoke-Test "residency-$profile-${scale}x" 'gpu_backend_test.exe' ($d3d11 + @(
            "--d3d11_hardware_profile=$profile", '--d3d11_feature_level=profile',
            '--d3d11_optimizations=residency', "--test_output=out-residency-$profile-${scale}x"))
        Invoke-Test "compare-residency-$profile-${scale}x" 'gpu_backend_test.exe' @(
            "--test_compare=out-d3d11-${scale}x,out-residency-$profile-${scale}x")
    }
    # Tiled resources, which Direct3D 12 uses for scaling, don't work in WARP on Windows Server
    # 2022, and rasterizer ordered views are too slow there.
    if (-not $SkipD3D12 -and -not ($Warp -and $scale -gt 1)) {
        # Draws are skipped while pipelines are being created without this.
        $d3d12 = $common + @('--test_backend=d3d12', "--d3d12_adapter=$adapterIndex", '--async_shader_compilation=false')
        if ($Warp) { $d3d12 += '--d3d12_tiled_shared_memory=false' }
        Invoke-Test "d3d12-rtv-${scale}x" 'gpu_backend_test.exe' ($d3d12 + @('--render_target_path_d3d12=rtv', "--test_output=out-d3d12-rtv-${scale}x")) $false
        if (-not $Warp) { Invoke-Test "d3d12-rov-${scale}x" 'gpu_backend_test.exe' ($d3d12 + @('--render_target_path_d3d12=rov', "--test_output=out-d3d12-rov-${scale}x")) $false }
        # Direct3D 12 still has the original resolve of 4x multisampled depth, which reads some
        # pixels from the wrong row.
        Invoke-Test "d3d11-like-d3d12-${scale}x" 'gpu_backend_test.exe' ($d3d11 + @('--d3d11_contiguous_depth_resolve=false', "--test_output=out-d3d11-like-d3d12-${scale}x"))
        Invoke-Test "d3d11-like-d3d12-optimized-${scale}x" 'gpu_backend_test.exe' ($d3d11 + @('--d3d11_contiguous_depth_resolve=false', '--d3d11_optimizations=all', "--test_output=out-d3d11-like-d3d12-optimized-${scale}x"))
        Invoke-Test "compare-rtv-${scale}x" 'gpu_backend_test.exe' @("--test_compare=out-d3d12-rtv-${scale}x,out-d3d11-like-d3d12-${scale}x", '--test_compare_backends=true')
        Invoke-Test "compare-rtv-optimized-${scale}x" 'gpu_backend_test.exe' @("--test_compare=out-d3d12-rtv-${scale}x,out-d3d11-like-d3d12-optimized-${scale}x", '--test_compare_backends=true')
        # The two paths of Direct3D 12 themselves have differences, such as in blending precision.
        if (-not $Warp) { Invoke-Test "compare-rov-${scale}x" 'gpu_backend_test.exe' @("--test_compare=out-d3d12-rov-${scale}x,out-d3d11-like-d3d12-${scale}x", '--test_compare_backends=true') $false }
    }
}
# Each optimization alone, and everything without it, where the EDRAM contents change the owner.
Invoke-Test 'd3d11-edram' 'gpu_backend_test.exe' (@("--d3d11_adapter=$adapterIndex") + @('--test_backend=d3d11', '--test_filter=edram', '--test_output=out-edram'))
foreach ($name in 'clear', 'overwrite', 'lazy', 'stencil', 'known', 'batching', 'extent', 'resolve', 'shaders', 'memory', 'direct', 'readahead', 'cbuffers', 'prewarm', 'repeat', 'transfercache', 'resident', 'v0.2') {
    $sets = if ($name -eq 'transfercache') { @('transfercache', 'all,transfercache') } elseif ($name -eq 'resident') { @('resident', 'all,resident,-direct') } else { @($name, "all,-$name") }
    foreach ($set in $sets) {
        if ($set -eq 'all,-v0.2') { continue }
        $id = $set -replace ',-', '-without-'
        Invoke-Test "d3d11-edram-$id" 'gpu_backend_test.exe' (@("--d3d11_adapter=$adapterIndex") + @('--test_backend=d3d11', '--test_filter=edram', "--d3d11_optimizations=$set", '--test_output=out-edram-set'))
        Invoke-Test "compare-edram-$id" 'gpu_backend_test.exe' @('--test_filter=edram', '--test_compare=out-edram,out-edram-set')
        Remove-Item -Path (Join-Path $ReportDirectory 'out-edram-set') -Recurse -Force -ErrorAction SilentlyContinue
    }
}
# The debug layer finds invalid usage that a driver may tolerate. It's an optional feature of Windows.
foreach ($configuration in @($Scales | ForEach-Object { @{ Scale = $_; Optimizations = 'none'; Suffix = '' } }) + @(@{ Scale = $Scales[0]; Optimizations = 'all'; Suffix = '-optimized' },
    @{ Scale = $Scales[0]; Optimizations = 'profile'; Suffix = '-gf110'; Profile = 'gf110' },
    @{ Scale = $Scales[0]; Optimizations = 'profile'; Suffix = '-rdna2'; Profile = 'rdna2' },
    @{ Scale = $Scales[0]; Optimizations = 'overdrive,-direct'; Suffix = '-overdrive'; Profile = 'gf110' })) {
    $scale = $configuration.Scale
    $name = "d3d11-debug-${scale}x$($configuration.Suffix)"
    $debugArgs = @("--d3d11_optimizations=$($configuration.Optimizations)", '--test_backend=d3d11', "--d3d11_adapter=$adapterIndex", '--d3d11_debug=true', "--draw_resolution_scale_x=$scale", "--draw_resolution_scale_y=$scale")
    if ($configuration.Profile) { $debugArgs += "--d3d11_hardware_profile=$($configuration.Profile)" }
    Invoke-Test $name 'gpu_backend_test.exe' $debugArgs
    $debugLog = @(Get-Content -LiteralPath (Join-Path $ReportDirectory "$name.log") -ErrorAction SilentlyContinue)
    if (@($debugLog | Where-Object { $_ -match 'device with the debug layer \(HRESULT' }).Count) { Write-Host 'INFO The debug layer is not installed.'; continue }
    $messages = @($debugLog | Where-Object { $_ -match 'Direct3D 11 debug layer: ' })
    $messages -replace '^.*Direct3D 11 debug layer: ', '' | Group-Object | Select-Object -First 20 | ForEach-Object { "$($_.Count)x $($_.Name)" } | ForEach-Object { Write-Host "     $_" }
    $clean = $debugLog.Count -gt 0 -and $messages.Count -eq 0
    $rows.Add([ordered]@{ Name = "$name-no-messages"; Passed = $clean; Required = $true })
    Write-Host ("{0} {1}-no-messages" -f $(if ($clean) { 'PASS' } else { 'FAIL' }), $name)
}
# Persistent shader storage: written in the first session, used in the second.
foreach ($session in 1, 2) {
    Invoke-Test "d3d11-storage-$session" 'gpu_backend_test.exe' @('--test_backend=d3d11', "--d3d11_adapter=$adapterIndex", '--test_shader_storage=storage', "--gpu_telemetry_json=storage-$session.json")
}
$storage = Get-Content -LiteralPath (Join-Path $ReportDirectory 'storage-2.json') -Raw -ErrorAction SilentlyContinue
$storagePassed = $storage -and ($storage | ConvertFrom-Json).totals.shaders_translated -eq 0
$rows.Add([ordered]@{ Name = 'd3d11-storage-used'; Passed = [bool]$storagePassed; Required = $true })
Write-Host ("{0} d3d11-storage-used" -f $(if ($storagePassed) { 'PASS' } else { 'FAIL' }))
# With the least memory: everything not needed for a frame is evicted.
Invoke-Test 'd3d11-memory-budget' 'gpu_backend_test.exe' @('--d3d11_optimizations=all', '--test_backend=d3d11', "--d3d11_adapter=$adapterIndex", '--d3d11_memory_budget_mb=1')
Invoke-Test 'momentum-memory-pressure' 'gpu_backend_test.exe' @(
    '--d3d11_hardware_profile=gf110', '--d3d11_optimizations=profile',
    '--test_backend=d3d11', "--d3d11_adapter=$adapterIndex", '--d3d11_memory_budget_mb=1',
    '--test_frame_benchmark=160', '--gpu_telemetry_json=momentum-memory-pressure.json')

Invoke-Test 'd3d11-window' 'gpu_backend_test.exe' @('--test_backend=d3d11', "--d3d11_adapter=$adapterIndex", '--test_window=120')
# FSR 1.0 in the presenter, with each set of shaders.
foreach ($path in 'pixel', 'compute', 'compute16') {
    Invoke-Test "d3d11-window-fsr-$path" 'gpu_backend_test.exe' @('--test_backend=d3d11', "--d3d11_adapter=$adapterIndex", '--test_window=30', '--d3d11_fsr=true', "--d3d11_fsr_path=$path")
    $fsrLog = Join-Path $ReportDirectory "d3d11-window-fsr-$path.log"
    $fsrPassed = (Test-Path -LiteralPath $fsrLog) -and (Get-Content -LiteralPath $fsrLog -Raw) -match 'FSR 1\.0 from'
    $rows.Add([ordered]@{ Name = "d3d11-window-fsr-$path-used"; Passed = [bool]$fsrPassed; Required = $true })
    Write-Host ("{0} d3d11-window-fsr-{1}-used" -f $(if ($fsrPassed) { 'PASS' } else { 'FAIL' }), $path)
}
# Overlays draw from inside of Present, which must not affect what the game draws.
Invoke-Test 'd3d11-overlay' 'gpu_backend_test.exe' @('--test_backend=d3d11', "--d3d11_adapter=$adapterIndex", '--test_window=200', '--test_overlay=true', '--d3d11_present_measure_overlay=true', '--d3d11_optimizations=all')
$overlayLog = Join-Path $ReportDirectory 'd3d11-overlay.log'
$overlayPassed = (Test-Path -LiteralPath $overlayLog) -and (Get-Content -LiteralPath $overlayLog -Raw) -match 'overlay test draws'
$rows.Add([ordered]@{ Name = 'd3d11-overlay-noticed'; Passed = $overlayPassed; Required = $true; ExitCode = 0; Summary = @() })
if (Test-Path -LiteralPath $overlayLog) { Select-String -LiteralPath $overlayLog -Pattern 'overlay' | Select-Object -First 5 | ForEach-Object { Write-Host "     $($_.Line)" } }
Write-Host ("{0} d3d11-overlay-noticed" -f $(if ($overlayPassed) { 'PASS' } else { 'FAIL' }))
# An adapter that doesn't exist must be an error, not a switch to another adapter or API.
Invoke-Test 'd3d11-no-fallback' 'gpu_backend_test.exe' @('--test_backend=d3d11', '--d3d11_adapter=31') $false
$noFallback = $rows[$rows.Count - 1]
$noFallbackText = Get-Content -LiteralPath (Join-Path $ReportDirectory 'd3d11-no-fallback.txt') -Raw
$noFallbackPassed = -not $noFallback.Passed -and $noFallbackText -match 'Unable to initialize Direct3D 11' -and $noFallbackText -notmatch 'scenes passed'
$rows.Add([ordered]@{ Name = 'd3d11-no-fallback-is-error'; Passed = [bool]$noFallbackPassed; Required = $true })
Write-Host ("{0} d3d11-no-fallback-is-error" -f $(if ($noFallbackPassed) { 'PASS' } else { 'FAIL' }))

Remove-Item -Path (Join-Path $ReportDirectory 'out-*') -Recurse -Force -ErrorAction SilentlyContinue
$failed = @($rows | Where-Object { $_.Required -and -not $_.Passed })
$gpus = @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | ForEach-Object { [ordered]@{ Name = $_.Name; DriverVersion = $_.DriverVersion } })
[ordered]@{ SchemaVersion = 1; Passed = ($failed.Count -eq 0); Software = [bool]$Warp; GPUs = $gpus; Windows = [Environment]::OSVersion.VersionString; Tests = $rows.ToArray()
    Limits = 'Synthetic scenes only. This is not evidence of the game being rendered correctly.' } |
    ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $ReportDirectory 'report.json') -Encoding UTF8
Write-Host "Report: $ReportDirectory"
if ($failed.Count) { throw "$($failed.Count) of $($rows.Count) GPU tests failed: $(($failed | ForEach-Object { $_.Name }) -join ', ')" }
Write-Host 'All required GPU tests passed.'
