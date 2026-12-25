@echo off
rem Builds only GameModule.dll, the C++ code in Game\ (T21.3). The Studio calls this; it can also be run by hand.
setlocal
cd /d "%~dp0.."
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH (echo Visual Studio with C++ was not found & exit /b 1)
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" > nul 2>&1
cmake --build build-acheron --target GameModule 2>&1
exit /b %ERRORLEVEL%
