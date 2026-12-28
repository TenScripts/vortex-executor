@echo off
setlocal
net session >nul 2>&1
if %errorlevel% neq 0 (
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  if %errorlevel% neq 0 echo Elevation refused; cannot continue.
  exit /b
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0VxDiag.ps1"
echo DONE diag.txt is in this folder
start "" explorer "%~dp0"
pause
