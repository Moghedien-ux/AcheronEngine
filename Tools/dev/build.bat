@echo off
rem ==========================================================================
rem  Developer build: configure + build Release with MSVC/Ninja, then mirror Shaders.
rem  Prints BUILD_OK on success. Always re-run after editing any .hlsl/.hlsli:
rem  shaders compile at runtime from build-acheron\Shaders, not from Shaders\.
rem  Usage:  Tools\dev\build.bat            (from anywhere)
rem ==========================================================================
setlocal EnableExtensions
cd /d "%~dp0..\.."
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSPATH="
if exist "%VSWHERE%" for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH (echo NO_MSVC & exit /b 1)
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" > nul 2>&1
set "CFG=-S . -B build-acheron -G Ninja -DCMAKE_BUILD_TYPE=Release"
rem A Visual Studio update removes the compiler the CMake cache points to: retry once with a fresh cache.
cmake %CFG% > nul 2>&1 || cmake --fresh %CFG% || (echo CONFIGURE_FAILED & exit /b 1)
cmake --build build-acheron -- -k 0 2>&1
rem "if errorlevel 1" would let negative codes through: a failed link gives -1.
if not "%ERRORLEVEL%"=="0" (echo BUILD_FAILED & exit /b 1)
robocopy Shaders build-acheron\Shaders /E /NFL /NDL /NJH /NJS /NP > nul
echo BUILD_OK
exit /b 0
