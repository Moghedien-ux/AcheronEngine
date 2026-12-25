# PerfBaseline — performance baseline policy (T6.3 doc, T19.5 gate)

This is the T6.3 doc for the performance baseline: `Tools/perf_baseline.json`, the
`--bench` machinery (`Docs/Graphics/Phase6.md` has the T6.3 implementation notes) and
the stricter **gate mode** (`-Gate`): a pass counts as slower at 15 % and 0.03 ms.

## The baseline

- `AcheronStudio.exe --bench <name> [scene args]` runs a deterministic 600-frame bench
  (pinned camera) and writes `Tools/logs/bench/<name>.json`: per-pass GPU ms mean/p95,
  `frameSpanMs`, `graphicsBusyMs`, `asyncComputeMs`, VRAM, meshlets drawn.
- `Tools/dev/bench.ps1` runs the 5 canonical benches (`phase3_default`,
  `phase3_horizon`, `objects10k_csm`, `forward`, `coldstart`) under the shared GPU lock
  and compares them with the **committed** `Tools/perf_baseline.json`.
  - default report rule: a pass or frame span flags when
    `delta > max(10% of baseline mean, 0.05 ms)` (the 0.05 ms floor absorbs the
    ±0.01 ms run noise on sub-0.5 ms passes) — prints `BENCH_OK` (exit 0) or a ranked
    `BENCH_REGRESSIONS` list (exit 1);
  - `-Update` rewrites the baseline with the current numbers (use it in the same step
    that intentionally changes cost, and log why in the phase doc);
  - `-NoRun` re-compares the cached `Tools/logs/bench/*.json` without the GPU;
  - `-BaselineFile <path>` compares against a different baseline (self-tests).

## Commands

| Command | Meaning |
|---|---|
| `Tools\dev\bench.ps1` | 5 canonical benches vs the committed baseline, report rule (10% / 0.05 ms) |
| `Tools\dev\bench.ps1 -Gate [-ReportFile f.json]` | gate rule (15% AND 0.03 ms); `BENCH_GATE_OK` / `BENCH_GATE_REGRESSIONS` |
| `Tools\dev\bench.ps1 -NoRun [-Gate] [-BaselineFile f]` | re-compare cached bench JSONs (no GPU) |
| `Tools\dev\bench.ps1 -Update` | rewrite `Tools/perf_baseline.json` with current numbers |

## Known limitations

- Benches render at the default windowed size (798x491), not the 1440p output target:
  the baseline is a relative per-pass regression detector, not the absolute 14 ms
  budget (use `perf.ps1` A/B at 1440p for absolute cost).
- Numbers are only comparable under the shared GPU lock; the gate runs under the
  merge-gate lock, so it is isolated from concurrent GPU work.
- Only means are compared (p95 is noisier); per-pass noise below 0.03 ms is absorbed
  by the absolute condition of the rule.
- Passes are keyed by profiler scope name: a renamed pass looks like "new pass" (not
  flagged) plus "removed pass" (ignored); rename in the same step as a `-Update`.
