@echo off
setlocal
rem Let Windows PowerShell use its native module defaults, including when called from PS7.
set "PSModulePath="
echo Starting Direct3D 11, 1x rendering upscaled to the screen with FSR 1.0.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Launch-Skate2.ps1" -Backend d3d11 -FrameRate unlimited -RenderScale 1 -FeatureLevel max -Telemetry -Optimizations all -Fsr
if errorlevel 1 (
    pause
    exit /b 1
)
exit /b 0
