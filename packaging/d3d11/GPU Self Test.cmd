@echo off
setlocal
set "PSModulePath="
powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -File "%~dp0scripts\Test-Skate2Gpu.ps1"
set "result=%errorlevel%"
pause
exit /b %result%
