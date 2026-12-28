@echo off
setlocal
net session >nul 2>&1
if %errorlevel% neq 0 (
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  if %errorlevel% neq 0 echo Elevation refused; cannot continue.
  exit /b
)
echo Vortex must be inside a game world before the scan finds live objects.
echo The scan runs inside Vortex and can take up to 90 seconds. Watch the progress lines.
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0VxDiag.ps1"
echo.
echo DONE. Send back diag.txt (and diag.progress if it is there).
start "" explorer "%~dp0"
pause
