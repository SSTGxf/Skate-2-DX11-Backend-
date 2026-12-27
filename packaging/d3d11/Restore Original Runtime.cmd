@echo off
setlocal
set "PSModulePath="
powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -File "%~dp0scripts\Install-Skate2D3D11.ps1" -Restore
set "result=%errorlevel%"
pause
exit /b %result%
