[CmdletBinding()]
param(
    [switch]$CheckOnly,
    [switch]$KeyboardTest,
    [switch]$Diagnostics,
    [switch]$InputDiagnostics,
    [switch]$PerformanceCapture,
    [ValidateSet('original', '60', '120', '144', '165', '200', '240', 'unlimited')]
    [string]$FrameRate,
    [ValidateSet('default', 'synchronous-shaders', 'synchronous-memexport')]
    [string]$GraphicsTest = 'synchronous-shaders',
    [switch]$PresentIdleCleanSync = $true,
    [ValidateSet(1, 2, 3, 4)][int]$RenderScale,
    [ValidateRange(0, 16)][int]$Monitor,
    [switch]$Windowed,
    [ValidateRange(-2, 32)][int]$Adapter = -1,
    # Graphics API. Without this, the saved setting is used (Direct3D 12 if never changed).
    [ValidateSet('d3d12', 'd3d11')][string]$Backend,
    # Direct3D 11 only. 11_0: what a GeForce GTX 400/500 supports, on any GPU. max: also optional features.
    [ValidateSet('11_0', 'max', 'profile')][string]$FeatureLevel,
    [ValidateSet('off', 'auto', 'residency-auto', 'gf110', 'rdna1', 'rdna2')][string]$HardwareProfile,
    [ValidateRange(0, 240)][int]$OutputFps,
    [ValidateSet('Auto','Shared','Isolated')][string]$OverlayMode,
    # Direct3D 11 only. Video memory to assume, such as 1280 for a GeForce GTX 570. 0 for the actual size.
    [ValidateRange(0, 65536)][int]$MemoryBudgetMB,
    # Direct3D 11 only. Part of the name of the GPU to use, such as 'GTX 570', instead of -Adapter.
    [ValidatePattern('^[A-Za-z0-9 ()-]*$')][string]$AdapterName,
    # Direct3D 11 only. all, none, or names such as lazy,stencil or all,-lazy, or v0.2 for those of that version. See docs/D3D11_OPTIMIZATIONS.md.
    [ValidatePattern('^[a-z0-9.,-]*$')][string]$Optimizations,
    # Direct3D 11 only. Upscale the finished image to the window with AMD FidelityFX Super Resolution 1.0
    # (EASU and RCAS). The game itself is drawn in the same resolution as without it. See docs/FSR.md.
    [switch]$Fsr,
    # 0 is the sharpest, each 1 halves the sharpening.
    [ValidateRange(0.0, 2.0)][double]$FsrSharpness = 0.2,
    [ValidateSet('pixel', 'compute', 'compute16')][string]$FsrPath = 'pixel',
    # Only EASU, without the sharpening.
    [switch]$NoRcas,
    # Direct3D 11 only, with -Telemetry. More detailed GPU times, which take some GPU time themselves.
    [switch]$GpuProfiling,
    # Direct3D 11 only. Log what's done with the EDRAM contents in this number of frames.
    [ValidateRange(0, 100)][int]$TransferTrace = 0,
    # Direct3D 11 only. For overlays that don't show otherwise. May corrupt the picture.
    [switch]$OverlayCompatibility,
    # Direct3D 11 only. Direct3D debug layer (needs the Graphics Tools optional feature of Windows).
    [switch]$DebugLayer,
    # Write per-frame statistics (CSV) and a summary (JSON) of either API to logs\performance.
    [switch]$Telemetry,
    # Seconds to leave out of the summary after the first frame, for reaching the measured scene.
    [ValidateRange(0, 3600)][int]$TelemetrySkipSeconds = 0
)

$ErrorActionPreference = 'Stop'
$launchRoot = Split-Path -Parent $PSScriptRoot

try {
    . (Join-Path $PSScriptRoot 'Check-Skate2Runtime.ps1')
    $runtimeStatus = Get-Skate2RuntimeStatus
    $candidates = @(
        (Join-Path $launchRoot 'skate2.exe'),
        (Join-Path $launchRoot 'bin\skate2.exe'),
        (Join-Path $launchRoot 'skate2\out\build\win-amd64-release\skate2.exe')
    )
    $executable = $candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
    if (-not $executable) {
        throw 'skate2.exe is missing. If you downloaded the source, follow docs/BUILD.md. If you have a player package, extract all of its files before launching.'
    }

    if ($PSBoundParameters.ContainsKey('OutputFps') -and $Backend -ne 'd3d11') {
        throw '-OutputFps needs -Backend d3d11.'
    }
    if ($Backend -eq 'd3d11' -or $Telemetry) {
        # An older runtime ignores the options it doesn't know, and would use Direct3D 12.
        $hasD3D11 = $true
        foreach ($marker in @(@('rexruntime.dll', 'd3d11_feature_level'), @('rexgpu-xenos.dll', 'd3d11_memory_budget_mb'))) {
            $library = Join-Path (Split-Path -Parent $executable) $marker[0]
            if (-not (Test-Path -LiteralPath $library -PathType Leaf) -or
                -not [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($library)).Contains($marker[1])) { $hasD3D11 = $false }
        }
        if (-not $hasD3D11) {
            throw 'The installed runtime has no Direct3D 11 support. Copy rexruntime.dll and rexgpu-xenos.dll from the Direct3D 11 package beside skate2.exe. Direct3D 12 was not started instead.'
        }
    }

    if ($Backend -eq 'd3d11' -and ($HardwareProfile -or $FeatureLevel -eq 'profile' -or
            $Optimizations -match '(^|,)(profile|transfercache|budgetaware|trimtargets|queryflush)(,|$)')) {
            $library = Join-Path (Split-Path -Parent $executable) 'rexruntime.dll'
            if (-not [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($library)).Contains('d3d11_hardware_profile')) {
                throw 'The installed runtime has no hardware profiles. Install the Momentum runtime first.'
            }
    }

    if ($Backend -eq 'd3d11' -and ($Optimizations -match '(^|,)-?(residency|residencybudget|stagedupload|lifetimeaudit|selectiveresident)(,|$)' -or
        $HardwareProfile -in @('rdna1','residency-auto') -or $OverlayMode)) {
        $gpu = Join-Path (Split-Path -Parent $executable) 'rexgpu-xenos.dll'
        $ui = Join-Path (Split-Path -Parent $executable) 'rexruntime.dll'
        if (-not [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($gpu)).Contains('resident_staging_bytes') -or
            -not [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($ui)).Contains('d3d11_present_rtss_auto')) {
            throw 'Install both Momentum V2.1 Residency runtime DLLs first.'
        }
    }

    if ($Backend -eq 'd3d11' -and $Optimizations -match '(^|,)\s*-?(overdrive|resident|resolveconstants|adaptiveupload)\s*(,|$)') {
        $library = Join-Path (Split-Path -Parent $executable) 'rexgpu-xenos.dll'
        if (-not [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($library)).Contains('resident_edram_tiles_requested')) {
            throw 'The installed runtime has no Overdrive support. Install both DLLs from the Overdrive package first.'
        }
    }

    if ($Backend -eq 'd3d11') {
        # The test package extracted to the game folder does nothing until it's installed.
        $newRuntime = Join-Path $launchRoot 'runtime\rexgpu-xenos.dll'
        $usedRuntime = Join-Path (Split-Path -Parent $executable) 'rexgpu-xenos.dll'
        if ((Test-Path -LiteralPath $newRuntime -PathType Leaf) -and (Test-Path -LiteralPath $usedRuntime -PathType Leaf) -and
            (Get-FileHash -LiteralPath $newRuntime -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $usedRuntime -Algorithm SHA256).Hash) {
            throw 'Another Direct3D 11 build was extracted to this folder, but it is not installed. Run Install.cmd and select this folder, then launch again.'
        }
    }

    if ($PSBoundParameters.ContainsKey('OutputFps')) {
        $runtime = Join-Path (Split-Path -Parent $executable) 'rexruntime.dll'
        if (-not [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($runtime)).Contains('d3d11_output_fps_limit')) {
            throw 'The installed DX11 runtime does not support the native output FPS limiter. Install the updated runtime.'
        }
    }

    $appRoot = $launchRoot
    if ($executable -eq $candidates[2]) { $appRoot = Join-Path $launchRoot 'skate2' }
    $gameCandidates = @(
        (Join-Path $launchRoot 'game'),
        (Join-Path $appRoot 'game')
    )
    # Optional developer-only locator, excluded from source and packages.
    $localGamePath = Join-Path $launchRoot '.local\game-directory.txt'
    if (Test-Path -LiteralPath $localGamePath -PathType Leaf) {
        $gameCandidates += (Get-Content -LiteralPath $localGamePath -Raw).Trim()
    }
    $gameRoot = $gameCandidates | Where-Object {
        (Test-Path -LiteralPath (Join-Path $_ 'default.xex') -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $_ 'data') -PathType Container)
    } | Select-Object -First 1
    if (-not $gameRoot) {
        throw 'Game data is missing. Run Import Game Files.cmd and select your extracted folder containing default.xex and data. See docs/INSTALL.md.'
    }

    $expectedHash = '116BA3EE37FCF0D8DB60B7D47C971FDB6D3EB2A7A4D3CFC3611A06704A588AE5'
    if ((Get-FileHash -LiteralPath (Join-Path $gameRoot 'default.xex') -Algorithm SHA256).Hash -ne $expectedHash) {
        throw 'Unsupported game executable. See docs/INSTALL.md for the required revision and SHA-256.'
    }
    $userRoot = Join-Path $appRoot 'userdata'
    $cacheRoot = Join-Path $appRoot 'cache'
    $arguments = @(
        "--game_data_root=$gameRoot", "--user_data_root=$userRoot", "--cache_root=$cacheRoot",
        '--gpu_plugin=xenos', '--input_backend=sdl', '--render_target_path_d3d12=rov'
    )
    if ($Backend) { $arguments += "--gpu_backend=$Backend" }
    if ($Backend -eq 'd3d11') {
        # Unlike Direct3D 12, off unless requested: Direct3D 11 itself orders the uploads and the
        # rendering, so this only made the CPU and the GPU wait for each other on every frame.
        $idleCleanSync = $PSBoundParameters.ContainsKey('PresentIdleCleanSync') -and [bool]$PresentIdleCleanSync
        $arguments += '--d3d11_present_idleclean_sync=' + $idleCleanSync.ToString().ToLowerInvariant()
        if ($PSBoundParameters.ContainsKey('Adapter')) { $arguments += "--d3d11_adapter=$Adapter" }
        if ($HardwareProfile) {
            $arguments += "--d3d11_hardware_profile=$HardwareProfile"
            if (-not $FeatureLevel) { $FeatureLevel = 'profile' }
            if (-not $Optimizations) { $Optimizations = 'profile' }
        }
        if ($FeatureLevel) { $arguments += "--d3d11_feature_level=$FeatureLevel" }
        if ($PSBoundParameters.ContainsKey('OutputFps')) { $arguments += "--d3d11_output_fps_limit=$OutputFps" }
        if ($PSBoundParameters.ContainsKey('MemoryBudgetMB')) { $arguments += "--d3d11_memory_budget_mb=$MemoryBudgetMB" }
        if ($DebugLayer) { $arguments += '--d3d11_debug=true' }
        if ($AdapterName) { $arguments += "--d3d11_adapter_name=$AdapterName" }
        if ($Optimizations) {
            # An older runtime would ignore this, and the run would be taken for an optimized one.
            $library = Join-Path (Split-Path -Parent $executable) 'rexgpu-xenos.dll'
            if (-not [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($library)).Contains('d3d11_optimizations')) {
                throw 'The installed runtime is older than the optimizations. Run Install.cmd of the new package, then launch again.'
            }
            $arguments += "--d3d11_optimizations=$Optimizations"
        }
        if ($GpuProfiling) { $arguments += '--d3d11_gpu_profiling=true' }
        if ($TransferTrace) { $arguments += "--d3d11_transfer_trace=$TransferTrace" }
        if (-not $OverlayMode -and $Optimizations -match '(^|,)residency(,|$)') { $OverlayMode = 'Auto' }
        if ($OverlayCompatibility -or $OverlayMode -eq 'Shared') {
            $arguments += '--d3d11_present_separate_state=false'
        } elseif ($OverlayMode -eq 'Isolated') {
            $arguments += @('--d3d11_present_separate_state=true', '--d3d11_present_rtss_auto=false')
        } elseif ($OverlayMode -eq 'Auto') {
            $arguments += '--d3d11_present_rtss_auto=true'
            if (Get-Process -Name RTSS -ErrorAction SilentlyContinue) {
                $arguments += '--d3d11_present_separate_state=false'
            }
        }
        if ($Fsr) {
            $library = Join-Path (Split-Path -Parent $executable) 'rexruntime.dll'
            if (-not [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($library)).Contains('d3d11_fsr_sharpness')) {
                throw 'The installed runtime has no FSR. Run Install.cmd of the new package, then launch again.'
            }
            $arguments += @('--d3d11_fsr=true', ('--d3d11_fsr_sharpness=' + $FsrSharpness.ToString([Globalization.CultureInfo]::InvariantCulture)),
                "--d3d11_fsr_path=$FsrPath", ('--d3d11_fsr_rcas=' + (-not $NoRcas).ToString().ToLowerInvariant()))
        } else {
            # Not what an earlier launch or the settings may have left.
            $arguments += '--d3d11_fsr=false'
        }
    } elseif ($HardwareProfile -or $FeatureLevel -or $DebugLayer -or $PSBoundParameters.ContainsKey('MemoryBudgetMB') -or $AdapterName -or
        $Optimizations -or $GpuProfiling -or $TransferTrace -or $OverlayCompatibility -or $OverlayMode -or $Fsr) {
        throw 'These options need -Backend d3d11: -HardwareProfile, -FeatureLevel, -MemoryBudgetMB, -DebugLayer, -AdapterName, -Optimizations, -GpuProfiling, -TransferTrace, -OverlayCompatibility, -Fsr.'
    }
    if ($Telemetry) {
        $telemetryRoot = Join-Path (Split-Path -Parent $executable) 'logs\performance'
        $telemetryName = 'gpu-{0}-{1}' -f (Get-Date -Format 'yyyyMMdd-HHmmss'), ([guid]::NewGuid().ToString('N').Substring(0, 6))
        if (-not $CheckOnly) { [IO.Directory]::CreateDirectory($telemetryRoot) | Out-Null }
        $telemetryPath = Join-Path $telemetryRoot $telemetryName
        $arguments += @("--gpu_telemetry_csv=$telemetryPath.csv", "--gpu_telemetry_json=$telemetryPath.json",
            "--gpu_telemetry_skip_seconds=$TelemetrySkipSeconds")
    }
    if ($KeyboardTest) { $arguments += '--mnk_mode=true' }
    if ($InputDiagnostics) { $arguments += '--input_diag=true' }
    if ($PSBoundParameters.ContainsKey('FrameRate')) { $arguments += "--skate2_frame_rate=$($FrameRate.ToLowerInvariant())" }
    # Each diagnostic changes one graphics option, without saving a preference.
    # Keep frame mode and the existing cache constant for a controlled comparison.
    if ($GraphicsTest -eq 'synchronous-shaders') { $arguments += '--async_shader_compilation=false' }
    if ($GraphicsTest -eq 'synchronous-memexport') { $arguments += '--readback_memexport_fast=false' }
    # Reproduce the successful run020 profile. Explicit false is available for
    # controlled comparisons and must override a previously saved true value.
    $arguments += '--d3d12_present_idleclean_sync=' + ([bool]$PresentIdleCleanSync).ToString().ToLowerInvariant()
    if ($PSBoundParameters.ContainsKey('RenderScale')) {
        $arguments += @('--resolution_scale=1', "--draw_resolution_scale_x=$RenderScale", "--draw_resolution_scale_y=$RenderScale")
    }
    if ($PSBoundParameters.ContainsKey('Monitor')) { $arguments += "--monitor=$Monitor" }
    if ($Windowed) { $arguments += '--fullscreen=false' }
    if ($PerformanceCapture) {
        $performanceRoot = Join-Path (Split-Path -Parent $executable) 'logs\performance'
        $performanceName = 'frames-{0}-{1}.csv' -f (Get-Date -Format 'yyyyMMdd-HHmmss'), ([guid]::NewGuid().ToString('N').Substring(0, 6))
        $performancePath = Join-Path $performanceRoot $performanceName
        if (-not $CheckOnly) { [IO.Directory]::CreateDirectory($performanceRoot) | Out-Null }
        $arguments += "--perf_log_csv=$performancePath"
    }
    # Omit the disabled capture option: this CLI parser rejects a trailing
    # empty --perf_log_csv= before applying ordinary startup flags. The app
    # already ignores saved capture paths unless explicitly passed on the CLI.
    if ($PSBoundParameters.ContainsKey('Adapter')) { $arguments += "--d3d12_adapter=$Adapter" }
    if ($Diagnostics) { $arguments += @('--log_level=debug', '--log_flush_interval=1') }
    if ($CheckOnly) {
        [pscustomobject]@{ Executable = $executable; GameData = $gameRoot; UserData = $userRoot; Cache = $cacheRoot; Arguments = $arguments; Runtime = $runtimeStatus }
        exit 0
    }
    if (-not $runtimeStatus.Ready) {
        throw ('Install or update the Microsoft Visual C++ x64 Runtime, then launch again. Open Install Visual C++ Runtime.url, or download it from ' + $runtimeStatus.Download)
    }
    Write-Host 'Starting Skate 2...'
    # Windows GUI programs must be waited on explicitly so their exit status is
    # reported correctly by both Windows PowerShell and PowerShell 7. These
    # arguments contain fixed switches and Windows paths (no embedded quotes).
    $quotedArguments = $arguments | ForEach-Object { '"' + $_ + '"' }
    $gameProcess = Start-Process -FilePath $executable -ArgumentList $quotedArguments `
        -WorkingDirectory (Split-Path -Parent $executable) -PassThru -Wait
    $exitCode = $gameProcess.ExitCode
    if ($exitCode -ne 0) {
        $hint = if ($Backend -eq 'd3d11') { ' If the GPU or its driver has no Direct3D 11 support (feature level 11_0), the log says so. Direct3D 12 is never used instead automatically.' } else { '' }
        throw "Skate 2 exited with code $exitCode. Check the logs folder beside the executable.$hint"
    }
} catch {
    Write-Host ("Skate 2 could not start: " + $_.Exception.Message) -ForegroundColor Red
    exit 1
}
