@echo off
setlocal
set "PSModulePath="
echo Starting Direct3D 11: Residency automatic hardware policy at 1x.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Launch-Skate2.ps1" -Backend d3d11 -RenderScale 1 -HardwareProfile residency-auto -FrameRate unlimited -FeatureLevel profile -Optimizations residency -Telemetry
if errorlevel 1 (
    pause
    exit /b 1
)
exit /b 0
