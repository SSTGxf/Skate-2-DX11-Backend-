@echo off
setlocal
set "PSModulePath="
echo Starting Direct3D 11: GTX 570 Overdrive at 1x.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Launch-Skate2.ps1" -Backend d3d11 -AdapterName "GTX 570" -RenderScale 1 -HardwareProfile gf110 -FrameRate unlimited -FeatureLevel profile -Optimizations overdrive -Telemetry
if errorlevel 1 (
    pause
    exit /b 1
)
exit /b 0
