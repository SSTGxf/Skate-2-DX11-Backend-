@echo off
setlocal
set "PSModulePath="
echo Starting Direct3D 11: RDNA1 Residency at 1x (select the RDNA1 GPU in Windows if multiple GPUs).
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Launch-Skate2.ps1" -Backend d3d11 -RenderScale 1 -HardwareProfile rdna1 -FrameRate unlimited -FeatureLevel profile -Optimizations residency -Telemetry
if errorlevel 1 (
    pause
    exit /b 1
)
exit /b 0
