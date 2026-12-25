@echo off
setlocal EnableExtensions DisableDelayedExpansion
cd /d "%~dp0.."
set "LOGDIR=%CD%\Tools\logs"
> "%LOGDIR%\diag_status.txt" echo RUNNING
pushd build-acheron
AcheronStudio.exe --frames 5 --debug > "%LOGDIR%\diag1.log" 2>&1
>> "%LOGDIR%\diag_status.txt" echo debug rc=%ERRORLEVEL%
AcheronStudio.exe --frames 5 --debug --no-world > "%LOGDIR%\diag2.log" 2>&1
>> "%LOGDIR%\diag_status.txt" echo noworld rc=%ERRORLEVEL%
AcheronStudio.exe --frames 5 --debug --no-ui > "%LOGDIR%\diag3.log" 2>&1
>> "%LOGDIR%\diag_status.txt" echo noui rc=%ERRORLEVEL%
AcheronStudio.exe --frames 5 --debug --no-ui --no-world > "%LOGDIR%\diag4.log" 2>&1
>> "%LOGDIR%\diag_status.txt" echo none rc=%ERRORLEVEL%
AcheronStudio.exe --frames 30 > "%LOGDIR%\diag5.log" 2>&1
>> "%LOGDIR%\diag_status.txt" echo nodebug rc=%ERRORLEVEL%
popd
>> "%LOGDIR%\diag_status.txt" echo DONE
endlocal
