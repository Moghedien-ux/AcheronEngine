# ==========================================================================
#  Quiet wrapper around validate.ps1 (takes the shared GPU/build lock).
#    powershell -NoProfile -ExecutionPolicy Bypass -File Tools\dev\run_validate.ps1 [-Quick] [-Rows a,b|none]
#  Success: prints VALIDATE_OK (plus any "<-- WARN" image-compare rows), exit 0.
#  Failure: prints the FAIL/WARN rows (max 60) + VALIDATE_FAILED, exit = failed rows (>=1).
#  Full raw output: Tools\logs\validate_last.log; per-run logs: Tools\logs\validate\*.log.
#  A hung run is killed after -TimeoutMinutes (engine processes of this checkout included).
# ==========================================================================
param([switch]$Quick, [string]$Rows = '', [int]$TimeoutMinutes = 330)
. "$PSScriptRoot\lib\common.ps1"
New-Item -ItemType Directory -Force $AchLogs | Out-Null
$log = Join-Path $AchLogs 'validate_last.log'
$tok = Enter-GpuLock 'validate'
try {
  $a = @(); if ($Quick) { $a += '-Quick' }; if ($Rows) { $a += @('-Rows', $Rows) }
  if ($tok) { $a += '-Share' }   # not when a caller above holds the lock: it counts on keeping it
  $r = Invoke-DevScript (Join-Path $PSScriptRoot 'validate.ps1') $a $log $TimeoutMinutes
  if ($r.TimedOut) { Stop-EngineProcesses (Join-Path $AchRoot 'build-acheron') }
} finally { Exit-GpuLock $tok }
$text = $r.Out + "`n" + $r.Err
Copy-Item $log (Join-Path $AchLogs ("validate_{0}.log" -f (Get-Date -Format 'yyyyMMdd_HHmmss'))) -ErrorAction SilentlyContinue
if ($r.TimedOut) { "VALIDATE_FAILED (timed out after $TimeoutMinutes min; log: $log)"; exit 1 }
$warn = @(Get-FilteredLines $text '<-- WARN' 10)
if ($r.Code -eq 0 -and $text -match '(?m)^VALIDATE_OK') { 'VALIDATE_OK'; $warn; exit 0 }
$lines = @(Get-FilteredLines $text '(<-- FAIL|<-- WARN|VALIDATE_FAILED|Exception|error)' 60)
if ($lines.Count -eq 0) { $lines = @($text -split "`r?`n" | Where-Object { $_.Trim() } | Select-Object -Last 30) }
$lines
"VALIDATE_FAILED (exit $($r.Code); log: $log)"
if ($r.Code -gt 0) { exit $r.Code } else { exit 1 }
