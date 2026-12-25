# ==========================================================================
#  A/B timing: alternates two argument sets, 3 rounds each, and prints the
#  average GPU frame span the editor reports (Profiler "frame span", ms).
#    powershell -ExecutionPolicy Bypass -File Tools\dev\perf.ps1 -A "--phase3-demo" -B "--phase3-demo --no-clouds"
#  Use the same camera for both sets. Numbers differ +-5 % run to run: report all rounds.
# ==========================================================================
param([string]$A, [string]$B, [int]$Frames = 400, [int]$Rounds = 3)
# Shared GPU lock (one build, validation, screenshot or benchmark at a time).
. "$PSScriptRoot\lib\common.ps1"
$gpuTok = Enter-GpuLock 'perf'
try {
$root = Resolve-Path "$PSScriptRoot\..\.."
Set-Location (Join-Path $root "build-acheron")
function Measure-Run([string]$a) {
  $argv = @("--frames", "$Frames") + ($a -split ' ' | Where-Object { $_ -ne '' })
  $out = & .\AcheronStudio.exe @argv 2>&1 | Out-String
  $m = [regex]::Match($out, "graphics busy ([\d.]+) ms, async compute ([\d.]+) ms, graphics frame span ([\d.]+) ms")
  if ($m.Success) { "span {0} ms (busy {1}, async {2})" -f $m.Groups[3].Value, $m.Groups[1].Value, $m.Groups[2].Value } else { "no timing line (rc=$LASTEXITCODE)" }
}
for ($r = 1; $r -le $Rounds; $r++) {
  "round $r  A: $(Measure-Run $A)   B: $(Measure-Run $B)"
}
} finally { Exit-GpuLock $gpuTok }
