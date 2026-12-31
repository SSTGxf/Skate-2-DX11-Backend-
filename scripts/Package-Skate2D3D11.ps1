# Stages the Direct3D 11 test package: a runtime update for an existing Skate 2 PC v0.1.1
# installation. Contains no game files and no game executable. Run Build-Skate2GpuRuntime.ps1 first.
[CmdletBinding()]
param(
    [string]$Destination,
    [string]$TestReport,
    [string]$AbiReport
)
$ErrorActionPreference = 'Stop'
$workspace = Split-Path -Parent $PSScriptRoot
$binaries = Join-Path $workspace 'tools\rexglue-sdk-source\out\win-amd64\Release'
if (-not $Destination) { $Destination = 'packages\Skate2-DX11-Test-' + (Get-Date -Format 'yyyyMMdd-HHmmss') }
if (-not [IO.Path]::IsPathRooted($Destination)) { $Destination = Join-Path $workspace $Destination }
$Destination = [IO.Path]::GetFullPath($Destination)
if (Test-Path -LiteralPath $Destination) { throw 'Destination already exists. Choose a new folder.' }

$files = [ordered]@{}
foreach ($name in @('rexruntime.dll', 'rexgpu-xenos.dll')) { $files["runtime\$name"] = Join-Path $binaries $name }
# The tests load the runtime from their own directory.
foreach ($name in @('gpu_backend_test.exe', 'd3d11_unit_test.exe', 'd3d11_hardware_profile_test.exe', 'rexruntime.dll', 'rexgpu-xenos.dll')) { $files["selftest\$name"] = Join-Path $binaries $name }
foreach ($name in @('DX11', 'DX11 Optimized', 'GTX 570 Optimized', 'GTX 570 Baseline', 'GTX 570 v0.2', 'GTX 570 FSR', 'GTX 570 Momentum', 'RDNA2 Momentum', 'DX11 Momentum Auto', 'GTX 570 Overdrive', 'RDNA2 Overdrive', 'DX11 Overdrive Auto', 'GTX 570 Residency', 'RDNA1 Residency', 'RDNA2 Residency', 'DX11 Residency Auto', 'DX11 FSR', 'DX11 Performance', 'DX12', 'DX11 Diagnostics')) { $files["game-folder\Launch Skate 2 - $name.cmd"] = Join-Path $workspace "Launch Skate 2 - $name.cmd" }
foreach ($name in @('Launch-Skate2.ps1', 'Check-Skate2Runtime.ps1', 'Benchmark-Skate2.ps1', 'Compare-Skate2Benchmarks.ps1')) { $files["game-folder\scripts\$name"] = Join-Path $PSScriptRoot $name }
$files['scripts\Install-Skate2D3D11.ps1'] = Join-Path $PSScriptRoot 'Install-Skate2D3D11.ps1'
$files['scripts\Search-Skate2Optimizations.ps1'] = Join-Path $PSScriptRoot 'Search-Skate2Optimizations.ps1'
$files['scripts\Test-Skate2Gpu.ps1'] = Join-Path $PSScriptRoot 'Test-Skate2Gpu.ps1'
$files['Install.cmd'] = Join-Path $workspace 'packaging\d3d11\Install.cmd'
$files['Restore Original Runtime.cmd'] = Join-Path $workspace 'packaging\d3d11\Restore Original Runtime.cmd'
$files['GPU Self Test.cmd'] = Join-Path $workspace 'packaging\d3d11\GPU Self Test.cmd'
$files['Compare Optimizations.cmd'] = Join-Path $workspace 'packaging\d3d11\Compare Optimizations.cmd'
$files['START-HERE.txt'] = Join-Path $workspace 'packaging\d3d11\START-HERE.txt'
foreach ($name in @('D3D11_BACKEND.md', 'D3D11_OPTIMIZATIONS.md', 'FSR.md', 'D3D11_TESTING.md', 'D3D11_KNOWN_ISSUES.md', 'D3D11_MOMENTUM.md', 'D3D11_OVERDRIVE.md', 'BENCHMARKING.md')) { $files["docs\$name"] = Join-Path $workspace "docs\$name" }
$files['licenses\FidelityFX-FSR-LICENSE.txt'] = Join-Path $workspace 'packaging\d3d11\FidelityFX-FSR-LICENSE.txt'
$files['LICENSE'] = Join-Path $workspace 'LICENSE'
$files['THIRD_PARTY_NOTICES.md'] = Join-Path $workspace 'THIRD_PARTY_NOTICES.md'
foreach ($file in Get-ChildItem -LiteralPath (Join-Path $workspace 'licenses') -File) { $files["licenses\$($file.Name)"] = $file.FullName }
foreach ($source in $files.Values) { if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { throw "Missing: $source" } }

foreach ($entry in $files.GetEnumerator()) {
    $target = Join-Path $Destination $entry.Key
    [IO.Directory]::CreateDirectory((Split-Path -Parent $target)) | Out-Null
    [IO.File]::Copy($entry.Value, $target, $false)
}
$commit = (& git -C $workspace rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0) { throw 'Could not read the commit.' }
$clang = @((Join-Path $workspace 'tools\llvm-20.1.8\bin\clang.exe'), 'clang') | Where-Object { Get-Command $_ -ErrorAction SilentlyContinue } | Select-Object -First 1
$compiler = if ($clang) { @(& $clang --version)[0] } else { 'unknown' }
$dirty = @(& git -C $workspace status --porcelain).Count -ne 0
$tests = if ($TestReport) { Get-Content -LiteralPath $TestReport -Raw | ConvertFrom-Json } else { $null }
$abi = if ($AbiReport) { Get-Content -LiteralPath $AbiReport -Raw | ConvertFrom-Json } else { $null }
$inventory = @(Get-ChildItem -LiteralPath $Destination -Recurse -File | Sort-Object FullName | ForEach-Object {
    [ordered]@{ Path = $_.FullName.Substring($Destination.Length + 1).Replace('\', '/'); Bytes = $_.Length; SHA256 = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash }
})
[ordered]@{
    SchemaVersion = 1
    Kind = 'Direct3D 11 test runtime for an existing Skate 2 PC installation'
    CreatedUtc = [DateTime]::UtcNow.ToString('o')
    SourceRepository = 'https://github.com/SSTGxf/Skate-2-DX11-Backend-'
    SourceCommit = $commit
    SourceModified = $dirty
    SdkCommit = 'f5337cdc947ff6d4c4196737e2c807a48f2a1fc2'
    Configuration = 'Release; Windows x64; D3D12 and D3D11; performance counters on'
    Compiler = $compiler
    CompatibleWith = 'Skate 2 PC v0.1.1 (skate2.exe is not replaced)'
    GameFilesIncluded = $false
    SyntheticTests = $(if ($tests) { [ordered]@{ Passed = $tests.Passed; SoftwareAdapter = $tests.Software; Count = @($tests.Tests).Count } } else { 'not run for this package' })
    InterfaceComparison = $(if ($abi) { [ordered]@{ Passed = $abi.Passed; ApplicationImportsSatisfied = $abi.Application.AllSatisfied } } else { 'not run for this package' })
    ValidatedOnPhysicalGPU = $false
    ValidatedInGame = $false
    Files = $inventory
} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $Destination 'BUILD-MANIFEST.json') -Encoding UTF8
$sums = Get-ChildItem -LiteralPath $Destination -Recurse -File | Sort-Object FullName | ForEach-Object {
    '{0}  {1}' -f (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant(), $_.FullName.Substring($Destination.Length + 1).Replace('\', '/')
}
[IO.File]::WriteAllText((Join-Path $Destination 'SHA256SUMS.txt'), (($sums -join "`n") + "`n"), [Text.UTF8Encoding]::new($false))
Write-Host "Package: $Destination"
