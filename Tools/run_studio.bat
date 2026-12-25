@echo off
rem Launches Acheron Studio (build first with Tools\build_and_run.bat).
cd /d "%~dp0..\build-acheron"
if not exist AcheronStudio.exe (
  echo AcheronStudio.exe not found - run Tools\build_and_run.bat first.
  pause
  exit /b 1
)
start "" AcheronStudio.exe %*
