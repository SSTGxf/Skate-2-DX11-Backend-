@echo off
setlocal
rem Let Windows PowerShell use its native module defaults, including when called from PS7.
set "PSModulePath="
echo Starting Direct3D 12, 2x rendering and unlimited FPS.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Launch-Skate2.ps1" -Backend d3d12 -FrameRate unlimited -RenderScale 2
if errorlevel 1 (
    pause
    exit /b 1
)
exit /b 0
