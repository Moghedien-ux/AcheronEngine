# ==========================================================================
#  Quiet build wrapper around build.bat (takes the shared GPU/build lock).
#    powershell -NoProfile -ExecutionPolicy Bypass -File Tools\dev\run_build.ps1 [-ShowWarnings]
#  Success: prints BUILD_OK (plus warning lines with -ShowWarnings), exit 0.
#  Failure: prints the filtered error/warning/FAIL lines (max 60) + BUILD_FAILED, exit 1.
#  Full raw output: Tools\logs\build_last.log (and a timestamped copy).
# ==========================================================================
param([switch]$ShowWarnings, [int]$TimeoutMinutes = 40)
. "$PSScriptRoot\lib\common.ps1"
New-Item -ItemType Directory -Force $AchLogs | Out-Null
$log = Join-Path $AchLogs 'build_last.log'
$tok = Enter-GpuLock 'build'
try {
  $r = Invoke-Captured (Join-Path $env:SystemRoot 'System32\cmd.exe') @('/c', (Join-Path $PSScriptRoot 'build.bat')) $AchRoot $log $TimeoutMinutes
} finally { Exit-GpuLock $tok }
$text = $r.Out + "`n" + $r.Err
Copy-Item $log (Join-Path $AchLogs ("build_{0}.log" -f (Get-Date -Format 'yyyyMMdd_HHmmss'))) -ErrorAction SilentlyContinue
if ($r.TimedOut) { "BUILD_FAILED (timed out after $TimeoutMinutes min; log: $log)"; exit 1 }
if ($r.Code -eq 0 -and $text -match '(?m)^BUILD_OK') {
  'BUILD_OK'
  if ($ShowWarnings) { Get-FilteredLines $text '(?i)\bwarning\b' 60 }
  exit 0
}
$lines = @(Get-FilteredLines $text '(?i)(\berror\b|\bwarning\b|FAILED|NO_MSVC|CONFIGURE_FAILED)' 60)
if ($lines.Count -eq 0) { $lines = @($text -split "`r?`n" | Where-Object { $_.Trim() } | Select-Object -Last 30) }
$lines
"BUILD_FAILED (exit $($r.Code); log: $log)"
exit 1
