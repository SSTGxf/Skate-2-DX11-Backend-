@echo off
setlocal
set "PSModulePath="
echo Which GPU should be measured? Type a part of its name, such as GTX 570 or 5700 XT.
set "gpu="
set /p "gpu=GPU (Enter for the default one): "
if defined gpu (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Search-Skate2Optimizations.ps1" -AdapterName "%gpu%"
) else (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Search-Skate2Optimizations.ps1"
)
set "result=%errorlevel%"
pause
exit /b %result%
