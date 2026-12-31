@echo off
setlocal
set "PSModulePath="
echo Starting Direct3D 11: RDNA2 Residency at 2x (select the RDNA2 GPU in Windows if multiple GPUs).
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Launch-Skate2.ps1" -Backend d3d11 -RenderScale 2 -HardwareProfile rdna2 -FrameRate unlimited -FeatureLevel profile -Optimizations residency -Telemetry
if errorlevel 1 (
    pause
    exit /b 1
)
exit /b 0
