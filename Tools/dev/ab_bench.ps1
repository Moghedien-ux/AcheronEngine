# ==========================================================================
#  Interleaved A/B with per-pass means (AcheronStudio --bench), under the GPU lock.
#    powershell -NoProfile -ExecutionPolicy Bypass -File Tools\dev\ab_bench.ps1 `
#      -A "--phase3-demo --lights 64 --local-shadows" -B "--phase3-demo --lights 64" `
#      -Passes "Material Resolve|VSM Page Update|VSM Render Pages" [-Rounds 3] [-Frames 400]
#  Prints per round: frame span, graphics busy, async, and each listed pass (mean ms) for A and B,
#  then the per-round deltas and their median. A and B alternate (A,B,A,B,...) so thermal drift
#  hits both. --bench forces --deterministic and pins the camera.
# ==========================================================================
param([string]$A, [string]$B, [string]$Passes = '', [int]$Rounds = 3, [int]$Frames = 400, [string]$Tag = 'ab')
$root = Resolve-Path "$PSScriptRoot\..\.."
. (Join-Path $root 'Tools\dev\lib\common.ps1')
$PassList = @($Passes -split '[|,]' | ForEach-Object { $_.Trim() } | Where-Object { $_ });
$gpuTok = Enter-GpuLock 'ab_bench'
try {
  Set-Location (Join-Path $root 'build-acheron')
  function Invoke-Bench([string]$cfg, [string]$name) {
    $argv = @('--bench', $name, '--frames', "$Frames") + ($cfg -split ' ' | Where-Object { $_ -ne '' })
    $null = & .\AcheronStudio.exe @argv 2>&1 | Out-String
    $j = Get-Content (Join-Path $root "Tools\logs\bench\$name.json") -Raw | ConvertFrom-Json
    $r = [ordered]@{ span = $j.frameSpanMs.mean; busy = $j.graphicsBusyMs.mean; async = $j.asyncComputeMs.mean }
    foreach ($p in $PassList) {
      $sum = 0.0
      foreach ($prop in $j.passes.PSObject.Properties) { if ($prop.Value.name -eq $p) { $sum += [double]$prop.Value.meanMs } }
      $r[$p] = $sum
    }
    return $r
  }
  $keys = @("span", "busy", "async") + $PassList
  $deltas = @{}; foreach ($k in $keys) { $deltas[$k] = @() }
  for ($i = 1; $i -le $Rounds; $i++) {
    $ra = Invoke-Bench $A "${Tag}_a$i"
    $rb = Invoke-Bench $B "${Tag}_b$i"
    $line = "round $i"
    foreach ($k in $keys) {
      $d = $ra[$k] - $rb[$k]; $deltas[$k] += $d
      $line += ("  {0}: {1:N3}/{2:N3} ({3:+0.000;-0.000})" -f $k, $ra[$k], $rb[$k], $d)
    }
    $line
  }
  $med = "median delta (A-B):"
  foreach ($k in $keys) { $s = $deltas[$k] | Sort-Object; $med += ("  {0} {1:+0.000;-0.000}" -f $k, $s[[int][Math]::Floor($s.Count / 2)]) }
  $med
} finally { Exit-GpuLock $gpuTok }
