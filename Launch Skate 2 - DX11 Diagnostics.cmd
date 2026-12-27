@echo off
setlocal
rem Let Windows PowerShell use its native module defaults, including when called from PS7.
set "PSModulePath="
echo Starting Direct3D 11 with diagnostics. This is slower; logs and statistics are saved in the logs folder.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Launch-Skate2.ps1" -Backend d3d11 -FrameRate unlimited -RenderScale 1 -DebugLayer -Diagnostics -Telemetry
if errorlevel 1 (
    pause
    exit /b 1
)
exit /b 0
