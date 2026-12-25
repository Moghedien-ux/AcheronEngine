@echo off
rem Launches the GPU-driven demo interactively (build first with Tools\build_and_run.bat).
cd /d "%~dp0..\build-acheron"
if not exist GpuDrivenDemo.exe (
  echo GpuDrivenDemo.exe not found - run Tools\build_and_run.bat first.
  pause
  exit /b 1
)
start "" GpuDrivenDemo.exe %*
