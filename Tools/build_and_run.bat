@echo off
rem ==========================================================================
rem  Acheron: configure + build (MSVC / Ninja, Release), smoke-run the demo and Studio.
rem  Everything is logged to Tools\logs\ ; Tools\logs\status.txt has the result.
rem ==========================================================================
setlocal EnableExtensions DisableDelayedExpansion
cd /d "%~dp0.."
set "ROOT=%CD%"
set "LOGDIR=%ROOT%\Tools\logs"
set "BUILDDIR=%ROOT%\build-acheron"
if not exist "%LOGDIR%" mkdir "%LOGDIR%"
> "%LOGDIR%\status.txt" echo RUNNING %date% %time%
> "%LOGDIR%\progress.log" echo start %time%

rem ---------------- Visual Studio environment ----------------
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSPATH="
if exist "%VSWHERE%" for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
>> "%LOGDIR%\progress.log" echo vspath=[%VSPATH%]
if not defined VSPATH (
  > "%LOGDIR%\status.txt" echo NO_MSVC
  goto :end
)
if not exist "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" (
  > "%LOGDIR%\status.txt" echo NO_VCVARS
  goto :end
)
>> "%LOGDIR%\progress.log" echo calling vcvars64 %time%
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" > "%LOGDIR%\vsenv.log" 2>&1
>> "%LOGDIR%\progress.log" echo vcvars done %time% errorlevel=%ERRORLEVEL%
where cl >> "%LOGDIR%\vsenv.log" 2>&1
where cmake >> "%LOGDIR%\vsenv.log" 2>&1
where ninja >> "%LOGDIR%\vsenv.log" 2>&1
>> "%LOGDIR%\vsenv.log" echo WindowsSdkDir=%WindowsSdkDir% WindowsSDKVersion=%WindowsSDKVersion%

rem ---------------- configure + build ----------------
>> "%LOGDIR%\progress.log" echo configure %time%
cmake -S "%ROOT%" -B "%BUILDDIR%" -G Ninja -DCMAKE_BUILD_TYPE=Release > "%LOGDIR%\build.log" 2>&1
if errorlevel 1 (
  > "%LOGDIR%\status.txt" echo CONFIGURE_FAILED
  goto :end
)
>> "%LOGDIR%\progress.log" echo build %time%
cmake --build "%BUILDDIR%" -- -k 0 >> "%LOGDIR%\build.log" 2>&1
if errorlevel 1 (
  > "%LOGDIR%\status.txt" echo BUILD_FAILED
  goto :end
)

rem Shaders are compiled at runtime from the build folder; the post-build copy only runs when
rem an executable relinks, so mirror them explicitly (shader-only edits).
robocopy "%ROOT%\Shaders" "%BUILDDIR%\Shaders" /E /NFL /NDL /NJH /NJS /NP > nul

rem ---------------- smoke run ----------------
set "FRAMES=900"
if exist "%LOGDIR%\frames.txt" set /p FRAMES=<"%LOGDIR%\frames.txt"
set "EXTRA="
if exist "%LOGDIR%\args.txt" set /p EXTRA=<"%LOGDIR%\args.txt"
>> "%LOGDIR%\progress.log" echo run %time% frames=%FRAMES% args=%EXTRA%
pushd "%BUILDDIR%"
GpuDrivenDemo.exe --frames %FRAMES% %EXTRA% > "%LOGDIR%\run.log" 2>&1
set "RC=%ERRORLEVEL%"
popd
>> "%LOGDIR%\progress.log" echo run done %time% rc=%RC%
if not "%RC%"=="0" (
  > "%LOGDIR%\status.txt" echo RUN_FAILED %RC%
  goto :end
)

rem ---------------- editor smoke run (debug layer, self test, screenshot) ----------------
>> "%LOGDIR%\progress.log" echo studio %time%
pushd "%BUILDDIR%"
AcheronStudio.exe --frames 240 --debug --selftest --select "Gold Sphere" --screenshot "%LOGDIR%\studio.bmp" > "%LOGDIR%\studio.log" 2>&1
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :studiofail
AcheronStudio.exe --frames 300 --lights 1024 --render-scale 0.67 --screenshot "%LOGDIR%\studio_lights.bmp" > "%LOGDIR%\studio_lights.log" 2>&1
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :studiofail
AcheronStudio.exe --frames 120 --debug --forward --screenshot "%LOGDIR%\studio_forward.bmp" > "%LOGDIR%\studio_forward.log" 2>&1
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :studiofail
AcheronStudio.exe --frames 300 --objects 10000 --screenshot "%LOGDIR%\studio_objects.bmp" > "%LOGDIR%\studio_objects.log" 2>&1
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :studiofail
AcheronStudio.exe --frames 300 --objects 10000 --no-lod --camera 0,30,-12,0,-0.38 --screenshot "%LOGDIR%\studio_objects_nolod.bmp" > "%LOGDIR%\studio_objects_nolod.log" 2>&1
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :studiofail
AcheronStudio.exe --frames 300 --objects 10000 --camera 0,30,-12,0,-0.38 --screenshot "%LOGDIR%\studio_objects_top.bmp" > "%LOGDIR%\studio_objects_top.log" 2>&1
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :studiofail
AcheronStudio.exe --frames 300 --objects 10000 --view 11 --camera 0,30,-12,0,-0.38 --screenshot "%LOGDIR%\studio_objects_lod.bmp" > "%LOGDIR%\studio_objects_lod.log" 2>&1
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :studiofail
AcheronStudio.exe --frames 300 --objects 10000 --csm --screenshot "%LOGDIR%\studio_objects_csm.bmp" > "%LOGDIR%\studio_objects_csm.log" 2>&1
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :studiofail
AcheronStudio.exe --frames 900 --debug --flythrough --texture-budget 8 --screenshot "%LOGDIR%\studio_streaming.bmp" > "%LOGDIR%\studio_streaming.log" 2>&1
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :studiofail
AcheronStudio.exe --frames 400 --streaming-gallery --texture-budget 256 --view 10 --screenshot "%LOGDIR%\studio_streaming_mips.bmp" > "%LOGDIR%\studio_streaming_mips.log" 2>&1
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :studiofail
AcheronStudio.exe --frames 400 --streaming-gallery --render-scale 1 --binning --screenshot "%LOGDIR%\studio_gallery_binned.bmp" > "%LOGDIR%\studio_gallery_binned.log" 2>&1
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :studiofail
AcheronStudio.exe --frames 400 --streaming-gallery --render-scale 1 --screenshot "%LOGDIR%\studio_gallery_unbinned.bmp" > "%LOGDIR%\studio_gallery_unbinned.log" 2>&1
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" goto :studiofail
AcheronStudio.exe --frames 300 --objects 10000 --binning --camera 0,30,-12,0,-0.38 --screenshot "%LOGDIR%\studio_objects_binned.bmp" > "%LOGDIR%\studio_objects_binned.log" 2>&1
set "RC=%ERRORLEVEL%"
popd
:studiofail
>> "%LOGDIR%\progress.log" echo studio done %time% rc=%RC%
if not "%RC%"=="0" (
  > "%LOGDIR%\status.txt" echo STUDIO_FAILED %RC%
  goto :end
)
> "%LOGDIR%\status.txt" echo OK %date% %time%

:end
>> "%LOGDIR%\progress.log" echo end %time%
endlocal
