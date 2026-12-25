# ==========================================================================
#  Performance baseline (T6.3): runs the canonical --bench scenes and
#  compares them with Tools/perf_baseline.json.
#    powershell -NoProfile -ExecutionPolicy Bypass -File Tools\dev\bench.ps1 [-Update] [-NoRun] [-BaselineFile path]
#  Prints BENCH_OK (exit 0) or a ranked list of regressions (exit 1).
#  -Update rewrites Tools/perf_baseline.json with the current numbers — use it
#  in the same step that intentionally changes cost, and log why in the phase
#  doc (Docs/Graphics/PhaseN.md). -NoRun re-compares the cached
#  Tools\logs\bench\*.json without running the GPU (no lock).
#  A pass is flagged when it is >10% slower than the baseline mean, or >0.05 ms
#  slower when the pass is small: implemented as delta > max(10% of base, 0.05 ms),
#  i.e. the 0.05 ms floor replaces the 10% rule below 0.5 ms (sub-0.1 ms passes
#  otherwise false-positive on +-0.01 ms run noise). The same rule applies to the
#  frame span. Per-bench JSON: Tools\logs\bench\<name>.json (AcheronStudio --bench).
#  T17.5: a fifth pass 'coldstart' runs --phase3-demo --frames 240 with --shader-cache
#  pointed at a wiped temp dir, so DXC + PSO creation run for real. It is gated on
#  time-to-first-frame and CPU hitch counts (hard budget: 0 frames over 50 ms after
#  the first frame, excluding present-wait throttling downstream of frame 0), see
#  the cold-start gate below.
#  T19.5: -Gate switches the flag rule to the stricter gate rule: a pass or
#  frameSpan flags when delta > GatePct% of the baseline mean AND delta > GateMs
#  (defaults 15% and 0.03 ms; both conditions must hold, so tiny passes do not
#  false-positive on run noise). -Gate prints BENCH_GATE_OK / BENCH_GATE_REGRESSIONS.
#  -ReportFile <path> writes the regression list as JSON (fields bench/what/pass/
#  match/base/cur/delta).
#  T16.5: 'bench.ps1 showcase' runs only the hero scene (2560x1440 out, scale 0.67) at noon and
#  at night and checks the frame span's 95th percentile against 60 fps: SHOWCASE_OK / SHOWCASE_SLOW.
#  T18.2: the render graph also reports one 'Barriers <batch>' entry per batch (barrier
#  drains and cross-queue waits, summed over segments). They are ordinary pass entries
#  here, so the ranking covers them and a new baseline records them.
# ==========================================================================
param([Parameter(Position = 0)][ValidateSet('', 'showcase')][string]$Set = '', [switch]$Update, [switch]$NoRun, [string]$BaselineFile = '', [int]$TimeoutMinutes = 8,
      [switch]$Gate, [double]$GatePct = 15.0, [double]$GateMs = 0.03, [string]$ReportFile = '')
. "$PSScriptRoot\lib\common.ps1"
# -NoRun: skip the GPU runs and re-compare the existing Tools\logs\bench\*.json (no lock needed).
$lockWait = [Diagnostics.Stopwatch]::StartNew()
$gpuTok = if ($NoRun) { $null } else { Enter-GpuLock 'bench' }
$lockWait.Stop()
$sw = [Diagnostics.Stopwatch]::StartNew()   # bench-only time; the 180 s budget excludes the lock wait
try {
  $root = Resolve-Path "$PSScriptRoot\..\.."
  $build = Join-Path $root "build-acheron"
  $benchDir = Join-Path $AchLogs 'bench'
  New-Item -ItemType Directory -Force $benchDir | Out-Null
  # NB: the param is $BaselineFile — a local $Baseline would collide case-insensitively and its
  # [string] type would coerce the parsed baseline object to a string.
  $baselinePath = if ($BaselineFile) { $BaselineFile } else { Join-Path $root 'Tools\perf_baseline.json' }

  # Canonical benchmarks: each pins its camera via --camera (or the scene default).
  # T17.5: 'coldstart' adds a cold-cache pass — the shader/PSO cache is wiped into a
  # temp dir right before the run, so DXC compiles and PSO creation happen for real.
  $coldName = 'coldstart'
  $coldDir  = Join-Path $benchDir 'coldcache'
  $benches = @(
    @{ name = 'phase3_default'; args = '--phase3-demo' },
    @{ name = 'phase3_horizon'; args = '--phase3-demo --camera 0,3,0,0.62,0.05' },
    @{ name = 'objects10k_csm'; args = '--objects 10000 --csm --binning' },
    @{ name = 'objects10k_rt';  args = '--objects 10000 --phase3-demo' },
    @{ name = 'forward';        args = '--forward --phase3-demo' },
    @{ name = $coldName; args = "--phase3-demo --frames 240 --shader-cache $coldDir"; cold = $true }
  )
  if ($Set -eq 'showcase') {
    $hero = '--frames 300 --hero-demo --viewport-size 2560,1440 --render-scale 0.67'
    $benches = @(@{ name = 'showcase_noon'; args = "$hero --time 12.5" }, @{ name = 'showcase_night'; args = "$hero --time 22" })
  }

  $results = [ordered]@{}
  $failures = 0
  foreach ($b in $benches) {
    $log = Join-Path $benchDir "$($b.name).log"
    $j = $null
    if ($NoRun) {
      $j = Read-Json (Join-Path $benchDir "$($b.name).json")
      if ($null -eq $j -or -not $j.frameSpanMs) { "{0,-16} no cached json (run without -NoRun)" -f $b.name; $failures++; continue }
    } else {
      if ($b.cold) {  # T17.5: wipe the temp cache dir so this run is genuinely cold
        if (Test-Path $coldDir) { Remove-Item -Recurse -Force $coldDir }
        New-Item -ItemType Directory -Force $coldDir | Out-Null
      }
      $argv = @('--bench', $b.name) + ($b.args -split ' ' | Where-Object { $_ -ne '' })
      $r = Invoke-Captured (Join-Path $build 'AcheronStudio.exe') $argv $build $log $TimeoutMinutes
      $j = Read-Json (Join-Path $benchDir "$($b.name).json")
      if ($r.TimedOut -or $null -eq $j -or -not $j.frameSpanMs) {
        "{0,-16} FAILED rc={1} timedOut={2} (log: {3})" -f $b.name, $r.Code, $r.TimedOut, $log
        $failures++
        continue
      }
    }
    $j | Add-Member -NotePropertyName args -NotePropertyValue $b.args -Force
    $results[$b.name] = $j
    $span = $j.frameSpanMs
    $md = $j.meshletsDrawn
    $coldExtra = ''
    if ($j.PSObject.Properties['timeToFirstFrameMs'] -and $j.cpuFrameMs) {  # T17.5 cold-start fields
      $o50excl = if ($j.cpuFrameMs.PSObject.Properties['framesOver50msAfterFirstExclPresentWait']) {
        $j.cpuFrameMs.framesOver50msAfterFirstExclPresentWait } else { $j.cpuFrameMs.framesOver50msAfterFirst }
      $coldExtra = " | first frame {0:N0} ms | CPU max {1:N2} ms p99 {2:N2} ms, hitches>33 {3:N0}, >50 after first {4:N0} ({5:N0} excl present-wait)" -f `
        $j.timeToFirstFrameMs, $j.cpuFrameMs.max, $j.cpuFrameMs.p99, `
        $j.cpuFrameMs.hitchesOver33msAfterFirst, $j.cpuFrameMs.framesOver50msAfterFirst, $o50excl
    }
    "{0,-16} span mean {1,7:N3} ms  p95 {2,7:N3} ms | passes {3,3} | meshlets drawn {4:N0} | vram {5:N0} MiB{6}" -f `
      $b.name, $span.mean, $span.p95, @($j.passes.PSObject.Properties).Count, $md.mean, ($j.vramBytes.dxgiCurrentUsage / 1048576), $coldExtra
  }

  if ($failures -gt 0) { "BENCH_FAILED ($failures runs failed)"; exit 1 }

  if ($Set -eq 'showcase') {  # never touches the baseline
    $slow = @($results.Keys | Where-Object { $results[$_].frameSpanMs.p95 -gt 1000.0 / 60.0 })
    if ($slow.Count) { "SHOWCASE_SLOW: p95 over 16.67 ms at $($slow -join ', ')"; exit 1 }
    'SHOWCASE_OK (60 fps at the 95th percentile)'; exit 0
  }

  if ($Update) {
    # NB: locals must not be named $Baseline/$base — that is the [string] param (case-insensitive
    # in PS 5.1) and assignment would coerce the object to a string.
    $baseObj = [ordered]@{
      version = 1
      updated = Now-Iso
      adapter = $results[$benches[0].name].adapter
      note    = 'Canonical --bench numbers on the RTX 4070 Laptop (see Docs/Graphics/Phase6.md). ' +
                'Update this file in the same step that intentionally changes cost; log why in the phase doc.'
      benches = $results
    }
    Write-Json $baselinePath $baseObj
    "BENCH_UPDATED -> $baselinePath ($($results.Count) benches, $($sw.Elapsed.TotalSeconds.ToString('N1')) s)"
    exit 0
  }

  # ---- compare with the baseline -------------------------------------------------
  # Flag rule (TRACK_NOW T6.3): a pass flags when it is >10% slower than the baseline mean,
  # or >0.05 ms slower when the pass is small. Read as a floor: the 0.05 ms absolute threshold
  # REPLACES the 10% rule for baseline passes below 0.5 ms, i.e. flag when
  #   delta > max(10% of base, 0.05 ms).
  # (Literal "10% OR 0.05ms-if-small" false-positives on sub-0.1 ms passes: measured run-to-run
  #  noise on this GPU is +-0.01 ms = 10-45% of such passes, so two identical builds flagged
  #  12 passes on 2026-12-14. The floor kills that noise; see Docs/Graphics/Phase6.md.)
  function Test-Regression([double]$base, [double]$cur) {
    $delta = $cur - $base
    if ($Gate) {
      # T19.5 gate rule: BOTH conditions must hold.
      if ($base -le 0) { return ($delta -gt $GateMs) }
      return (($delta -gt ($GatePct / 100.0) * $base) -and ($delta -gt $GateMs))
    }
    if ($base -le 0) { return ($delta -gt 0.05) }  # zero baseline: any cost >0.05 ms flags
    return ($delta -gt [Math]::Max(0.10 * $base, 0.05))
  }

  $baselineObj = Read-Json $baselinePath
  if (-not $baselineObj -or -not $baselineObj.benches) {
    "BENCH_NO_BASELINE ($baselinePath missing — run bench.ps1 -Update first)"
    exit 0
  }
  $regressions = @()
  foreach ($name in $results.Keys) {
    $cur = $results[$name]
    $ref = $baselineObj.benches.$name
    if (-not $ref) { continue }
    if (Test-Regression ([double]$ref.frameSpanMs.mean) ([double]$cur.frameSpanMs.mean)) {
      $regressions += [pscustomobject]@{
        bench = $name; what = 'frameSpanMs.mean'; pass = 'frameSpan'; queue = ''
        match = "$name|frameSpan"
        base = [double]$ref.frameSpanMs.mean; cur = [double]$cur.frameSpanMs.mean
        delta = [double]$cur.frameSpanMs.mean - [double]$ref.frameSpanMs.mean
      }
    }
    foreach ($p in $cur.passes.PSObject.Properties) {
      $pk = $p.Name
      $rp = $ref.passes.PSObject.Properties[$pk]
      if (-not $rp) { continue }   # new pass: not a regression
      $bMean = [double]$rp.Value.meanMs
      $cMean = [double]$p.Value.meanMs
      if (Test-Regression $bMean $cMean) {
        $regressions += [pscustomobject]@{
          bench = $name; what = "pass '$($p.Value.name)' ($($p.Value.queue))"
          pass = [string]$p.Value.name; queue = [string]$p.Value.queue
          match = "$name|$($p.Value.name)"
          base = $bMean; cur = $cMean; delta = $cMean - $bMean
        }
      }
    }
  }

  # ---- T17.5 cold-start gate ---------------------------------------------------
  # Hard budget: a cold-cache run may be slow in frame 0 (DXC + PSO warm-up), but must show
  # ZERO frames over 50 ms after the first frame — except swapchain 'Present wait' throttling
  # directly downstream of the allowed giant frame 0 (present-dominated frames are excluded
  # from the hard budget, but still reported and regression-gated below). Vs the baseline
  # 'coldstart' entry, any increase in hitches>33 ms / frames>50 ms after frame 0 flags, and
  # time-to-first-frame flags beyond max(+10%, +250 ms).
  $coldBudget = @{ MaxFramesOver50AfterFirst = 0; TtfSlackPct = 10.0; TtfSlackMs = 250.0 }
  $coldCur = $results[$coldName]
  if ($coldCur -and $coldCur.cpuFrameMs) {
    $o50 = [double]$coldCur.cpuFrameMs.framesOver50msAfterFirst
    $o50exclProp = $coldCur.cpuFrameMs.PSObject.Properties['framesOver50msAfterFirstExclPresentWait']
    $o50excl = if ($o50exclProp) { [double]$o50exclProp.Value } else { $o50 }
    if ($o50excl -gt $coldBudget.MaxFramesOver50AfterFirst) {
      $regressions += [pscustomobject]@{
        bench = $coldName; what = "cold-start framesOver50msAfterFirstExclPresentWait (hard budget $($coldBudget.MaxFramesOver50AfterFirst))"
        pass = 'cold-start'; queue = ''; match = "$coldName|cold-start"
        base = 0; cur = $o50excl; delta = $o50excl
      }
    }
    $refCold = $baselineObj.benches.$coldName
    if ($refCold -and $refCold.cpuFrameMs -and $refCold.timeToFirstFrameMs) {
      $h33 = [double]$coldCur.cpuFrameMs.hitchesOver33msAfterFirst
      $h33base = [double]$refCold.cpuFrameMs.hitchesOver33msAfterFirst
      if ($h33 -gt $h33base) {
        $regressions += [pscustomobject]@{
          bench = $coldName; what = 'cold-start hitchesOver33msAfterFirst'
          pass = 'cold-start'; queue = ''; match = "$coldName|cold-start"
          base = $h33base; cur = $h33; delta = $h33 - $h33base
        }
      }
      $o50base = [double]$refCold.cpuFrameMs.framesOver50msAfterFirst
      if ($o50 -gt $o50base) {
        $regressions += [pscustomobject]@{
          bench = $coldName; what = 'cold-start framesOver50msAfterFirst'
          pass = 'cold-start'; queue = ''; match = "$coldName|cold-start"
          base = $o50base; cur = $o50; delta = $o50 - $o50base
        }
      }
      $ttf = [double]$coldCur.timeToFirstFrameMs
      $ttfBase = [double]$refCold.timeToFirstFrameMs
      if ($ttf -gt [Math]::Max($ttfBase * (1.0 + $coldBudget.TtfSlackPct / 100.0), $ttfBase + $coldBudget.TtfSlackMs)) {
        $regressions += [pscustomobject]@{
          bench = $coldName; what = 'cold-start timeToFirstFrameMs'
          pass = 'cold-start'; queue = ''; match = "$coldName|cold-start"
          base = $ttfBase; cur = $ttf; delta = $ttf - $ttfBase
        }
      }
    }
  }

  # T19.5: machine-readable report.
  if ($ReportFile) {
    Write-Json $ReportFile ([ordered]@{
      mode = $(if ($Gate) { 'gate' } else { 'report' }); pct = $GatePct; ms = $GateMs
      baseline = $baselinePath; regressions = @($regressions)
    })
  }

  "bench.ps1: $($benches.Count) benches in $($sw.Elapsed.TotalSeconds.ToString('N1')) s (lock wait $($lockWait.Elapsed.TotalSeconds.ToString('N1')) s; budget 180 s)"
  if ($regressions.Count -eq 0) {
    if ($Gate) { "BENCH_GATE_OK (gate rule: delta > ${GatePct}% AND > ${GateMs} ms vs $baselinePath)"; exit 0 }
    "BENCH_OK (no pass slower than max(10%, 0.05 ms) vs $baselinePath)"
    exit 0
  }
  $ranked = @($regressions | Sort-Object -Property @{ Expression = { ($_.delta / [Math]::Max($_.base, 0.001)) } } -Descending)
  if ($Gate) {
    "BENCH_GATE_REGRESSIONS ($($ranked.Count)) - gate rule delta > ${GatePct}% AND > ${GateMs} ms, ranked by relative slowdown:"
  } else {
    "BENCH_REGRESSIONS ($($ranked.Count)) - ranked by relative slowdown:"
  }
  $i = 0
  foreach ($g in $ranked) {
    $i++
    $pct = 100.0 * $g.delta / [Math]::Max($g.base, 0.001)
    "  {0,2}. [{1}] {2}: {3:N4} -> {4:N4} ms  (+{5:N4} ms, +{6:N1}%)" -f $i, $g.bench, $g.what, $g.base, $g.cur, $g.delta, $pct
  }
  exit 1
} finally { Exit-GpuLock $gpuTok }
