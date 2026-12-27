# Builds the patched runtime (rexruntime.dll and rexgpu-xenos.dll) with the Direct3D 11 and 12
# backends, and the GPU tests. Needs no game files. Run Bootstrap-Skate2Sdk.ps1 first.
[CmdletBinding()]
param(
    [ValidateRange(1, 64)][int]$Jobs = 4,
    # Run the GPU tests after building.
    [switch]$Test,
    # With -Test: use the software adapter (WARP) instead of the default GPU.
    [switch]$Warp
)
$ErrorActionPreference = 'Stop'
$workspace = Split-Path -Parent $PSScriptRoot
$sdkSource = Join-Path $workspace 'tools\rexglue-sdk-source'
if (-not (Test-Path -LiteralPath $sdkSource -PathType Container)) { throw 'SDK source is missing. Run scripts/Bootstrap-Skate2Sdk.ps1 first.' }
& (Join-Path $PSScriptRoot 'Apply-Skate2SdkPatches.ps1') -SdkSource $sdkSource
. (Join-Path $workspace 'tools\Enter-BuildEnvironment.ps1')

function Invoke-Native([string]$Program, [string[]]$Arguments) {
    # Judged by the exit code, as Windows PowerShell turns redirected stderr into errors.
    $previousPreference = $ErrorActionPreference
    try {
        $ErrorActionPreference = 'Continue'
        & $Program @Arguments 2>&1 | ForEach-Object { $_.ToString() } | Out-Host
        $code = $LASTEXITCODE
    } finally { $ErrorActionPreference = $previousPreference }
    if ($code -ne 0) { throw "$Program failed with exit code $code" }
}

Push-Location $sdkSource
try {
    Invoke-Native cmake @('--preset', 'win-amd64', '-DCMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG -gline-tables-only -gcodeview', '-DREXGLUE_USE_D3D12=ON', '-DREXGLUE_USE_D3D11=ON',
        '-DREXGLUE_USE_VULKAN=OFF', '-DREXGLUE_ENABLE_FIDELITYFX=OFF', '-DREXGLUE_ENABLE_TRACY=OFF',
        '-DREXGLUE_BUILD_TESTS=OFF', '-DREXGLUE_BUILD_GPU_TESTS=ON',
        '-DREXGLUE_ENABLE_PERF_COUNTERS=ON', '-DREXGLUE_ENABLE_RELEASE_PERF_COUNTERS=ON')
    Invoke-Native cmake @('--build', 'out/build/win-amd64', '--config', 'Release', '--target', 'rexruntime',
        'rexgpu-xenos', 'gpu_backend_test', 'd3d11_unit_test', '--parallel', "$Jobs")
} finally { Pop-Location }
$output = Join-Path $sdkSource 'out\win-amd64\Release'
foreach ($name in @('rexruntime.dll', 'rexgpu-xenos.dll', 'gpu_backend_test.exe', 'd3d11_unit_test.exe')) {
    if (-not (Test-Path -LiteralPath (Join-Path $output $name) -PathType Leaf)) { throw "The build didn't produce $name." }
}
Write-Host "Runtime ready in $output"
if ($Test) {
    & (Join-Path $PSScriptRoot 'Test-Skate2Gpu.ps1') -BinaryDirectory $output -Warp:$Warp
}
