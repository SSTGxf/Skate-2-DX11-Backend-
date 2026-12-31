# Installs the test package to a fake game folder and restores it. No game is needed or started.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$PackageDirectory)
$ErrorActionPreference = 'Stop'
$workspace = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$PackageDirectory = (Resolve-Path -LiteralPath $PackageDirectory).Path
$fixture = Join-Path $workspace ("reports\d3d11-package & test's " + [guid]::NewGuid().ToString('N').Substring(0, 6))
$game = Join-Path $fixture 'Skate 2'
foreach ($directory in 'scripts', 'userdata') { [IO.Directory]::CreateDirectory((Join-Path $game $directory)) | Out-Null }
foreach ($name in 'skate2.exe', 'rexruntime.dll', 'rexgpu-xenos.dll', 'scripts\Launch-Skate2.ps1', 'userdata\save') { [IO.File]::WriteAllText((Join-Path $game $name), "original $name") }
function Get-State { @(Get-ChildItem -LiteralPath $game -Recurse -File | Sort-Object FullName | ForEach-Object { $_.FullName + (Get-FileHash -LiteralPath $_.FullName).Hash }) -join "`n" }
function Invoke-Script([string]$Path, [string]$Arguments) {
    $process = Start-Process powershell.exe -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$Path`" $Arguments" -PassThru -Wait -NoNewWindow -RedirectStandardOutput (Join-Path $fixture 'output.txt')
    [pscustomobject]@{ ExitCode = $process.ExitCode; Output = [IO.File]::ReadAllText((Join-Path $fixture 'output.txt')) }
}
function Assert([bool]$Condition, [string]$Message) { if (-not $Condition) { throw $Message } }
$before = Get-State
$installer = Join-Path $PackageDirectory 'scripts\Install-Skate2D3D11.ps1'
$launcher = Join-Path $game 'scripts\Launch-Skate2.ps1'

foreach ($pass in 1, 2) { Assert ((Invoke-Script $installer "-GameFolder `"$game`"").ExitCode -eq 0) "Installation $pass failed." }
foreach ($name in 'rexruntime.dll', 'rexgpu-xenos.dll') {
    Assert ((Get-FileHash -LiteralPath (Join-Path $game $name)).Hash -eq (Get-FileHash -LiteralPath (Join-Path $PackageDirectory "runtime\$name")).Hash) "$name was not installed."
}
Assert ([IO.File]::ReadAllText((Join-Path $game 'skate2.exe')) -eq 'original skate2.exe') 'skate2.exe was changed.'
Assert ([IO.File]::ReadAllText((Join-Path $game 'userdata\save')) -eq 'original userdata\save') 'A save was changed.'

# With the new runtime, the launcher gets as far as looking for the game.
$result = Invoke-Script $launcher '-Backend d3d11 -CheckOnly'
Assert ($result.ExitCode -ne 0 -and $result.Output -match 'Game data is missing') "Unexpected: $($result.Output)"
# An explicit output cap must be accepted only with the updated DX11 runtime.
$result = Invoke-Script $launcher '-Backend d3d11 -OutputFps 30 -CheckOnly'
Assert ($result.ExitCode -ne 0 -and $result.Output -match 'Game data is missing') "Unexpected cap check: $($result.Output)"
$result = Invoke-Script $launcher '-Backend d3d12 -OutputFps 30 -CheckOnly'
Assert ($result.ExitCode -ne 0 -and $result.Output -match 'needs -Backend d3d11') "Unexpected backend guard: $($result.Output)"
# Momentum must accept the paired runtime and install all new wrappers.
foreach ($name in 'GTX 570 Momentum', 'RDNA2 Momentum', 'DX11 Momentum Auto', 'GTX 570 Overdrive', 'RDNA2 Overdrive', 'DX11 Overdrive Auto', 'GTX 570 Residency', 'RDNA1 Residency', 'RDNA2 Residency', 'DX11 Residency Auto') {
    Assert (Test-Path -LiteralPath (Join-Path $game "Launch Skate 2 - $name.cmd")) "Missing profile launcher: $name."
}
$result = Invoke-Script $launcher '-Backend d3d11 -HardwareProfile gf110 -CheckOnly'
Assert ($result.ExitCode -ne 0 -and $result.Output -match 'Game data is missing') "Unexpected profile result: $($result.Output)"
$result = Invoke-Script $launcher '-Backend d3d11 -HardwareProfile gf110 -Optimizations overdrive -CheckOnly'
Assert ($result.ExitCode -ne 0 -and $result.Output -match 'Game data is missing') "Unexpected Overdrive result: $($result.Output)"
$result = Invoke-Script $launcher '-Backend d3d11 -HardwareProfile gf110 -Optimizations residency -CheckOnly'
Assert ($result.ExitCode -ne 0 -and $result.Output -match 'Game data is missing') "Unexpected Residency result: $($result.Output)"
[IO.File]::WriteAllText((Join-Path $game 'rexruntime.dll'), 'd3d11_feature_level')
$result = Invoke-Script $launcher '-Backend d3d11 -HardwareProfile gf110 -CheckOnly'
Assert ($result.ExitCode -ne 0 -and $result.Output -match 'no hardware profiles') "Old profile runtime was not refused: $($result.Output)"
# With an old one, it must not start, as Direct3D 12 would be used.
[IO.File]::WriteAllText((Join-Path $game 'rexgpu-xenos.dll'), 'old')
$result = Invoke-Script $launcher '-Backend d3d11 -CheckOnly'
Assert ($result.ExitCode -ne 0 -and $result.Output -match 'no Direct3D 11 support') "Unexpected: $($result.Output)"

Assert ((Invoke-Script $installer "-GameFolder `"$game`" -Restore").ExitCode -eq 0) 'Restoring failed.'
Assert ((Get-State) -eq $before) 'The original files were not restored exactly.'

$sums = [IO.File]::ReadAllLines((Join-Path $PackageDirectory 'SHA256SUMS.txt'))
foreach ($line in $sums) {
    $hash, $path = $line -split '  ', 2
    Assert ((Get-FileHash -LiteralPath (Join-Path $PackageDirectory $path)).Hash -eq $hash) "Wrong checksum: $path"
}
$forbidden = @(Get-ChildItem -LiteralPath $PackageDirectory -Recurse -File | Where-Object { $_.Name -eq 'skate2.exe' -or $_.Extension -in '.xex', '.big', '.iso', '.pdb' })
Assert ($forbidden.Count -eq 0) 'The package has files that must not be in it.'
Remove-Item -LiteralPath $fixture -Recurse -Force
Write-Output "PASS: installed twice, restored exactly, old runtime refused, $($sums.Count) checksums."
