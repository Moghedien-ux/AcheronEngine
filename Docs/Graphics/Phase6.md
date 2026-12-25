# Phase 6 - Tests and regression safety

Golden-image regression (T6.2), performance baselines (T6.3) and PSO warm-up (T6.4).

## T6.2 — Golden-image regression test — DONE (2026-12-14)

### Technique

Numeric image regression, without looking at a screenshot every time:

- `--deterministic` makes a `--frames N` run reproducible: fixed 60 Hz step instead of the wall
  clock (`EditorApp::run`), the shader clock frozen at 0 (`RenderSettings::deterministic` stops
  `WorldRenderer::m_animTime` accumulation, so wind/cloud/fog animation offsets are constant),
  the on-screen FPS/CPU readouts frozen, TAA jitter already starts from frame 0
  (`ViewportPane::jitterIndex`), and all GPU noise already derives from `g_View.frameIndex`
  (which starts at 0), e.g. GTAO `frameIndex & 63`, DDGI `FrameRotation(frameIndex)`,
  RT reflections `Rand2(id, frameIndex)`, fog/cloud slice jitter from the frame index.
- The one genuinely scheduler-dependent RNG was the GPU particle spawn ticket
  (`args.InterlockedAdd` in `ParticleSimCS`): the ticket decides which dead particles respawn
  and their RNG seed, and atomic order varies run to run. With `deterministic` set, the ticket
  is the particle's **rank among the dead particles in index order** instead:
  - `ParticleDeadCountCS` counts the dead particles of every 64-particle group into a shared
    1024 x u32 scratch buffer (`Particles.DeadCounts`);
  - `ParticleSimCS` adds up the counts of earlier groups and the dead lanes before it in its own
    group.

  Ranks 0..budget-1 spawn, so exactly the emitter's budget spawns each frame, as in normal
  mode, and the same particles every run.
  - The first version used `PcgHash(id.x ^ frameSeed) % maxParticles < budget`. That spawns
    each dead particle with probability budget/maxParticles, so the rate fell as the pool
    filled: a saturated emitter (1500/s, 2048 slots) settled near 1160 live particles instead
    of 2048. Replaced 2026-12-14.
  - Cost (deterministic mode only): sim pass 0.046 ms vs 0.021 ms in normal mode, with the
    Phase 3 demo's emitters. Normal mode is unchanged.
- `--compare <golden.bmp> [--tolerance pct]` runs after `--screenshot`: both BMPs are decoded
  with WIC (32bpp RGBA), per-pixel Rec.709 luminance difference is computed, and the run logs
  `IMAGE COMPARE: PSNR x dB, bad y% (...)` and exits with code **3** when the image is flagged.
  Flag condition: `bad > tolerance` (default 0.5%, bad = pixels with luminance error > 0.05)
  **or** `PSNR < 60 dB`. The PSNR floor exists because the compare runs on the 8-bit
  display-encoded BMP: a deliberate sun ×1.1 change only moves PSNR to ~51 dB with 0 bad pixels,
  so the 0.05 bad-pixel threshold alone would miss it. Self-compares measure 87+ dB, so 60 dB
  leaves a wide margin on both sides.

### CLI

| Flag | Meaning |
|---|---|
| `--deterministic` | fixed 1/60 s step, frozen shader clock, frozen FPS readout, deterministic particle spawn RNG |
| `--compare <golden.bmp>` | after `--screenshot`, compare the capture against the golden BMP; exit code 3 when flagged |
| `--tolerance <pct>` | bad-pixel tolerance in percent (default 0.5) |

### Golden images (`Tools/golden/`, 1680x980 full-window BMPs, 240 frames, `--deterministic`)

| File | Command (args after the common `--frames 240 --deterministic --screenshot ... --compare ...`) |
|---|---|
| `gold_phase3_default.bmp` | `--phase3-demo` |
| `gold_phase3_horizon.bmp` | `--phase3-demo --camera 0,3,0,0.62,0.05` |
| `gold_objects10k_csm.bmp` | `--objects 10000 --csm --binning` |
| `gold_forward.bmp` | `--forward --phase3-demo` |

`Tools/dev/validate.ps1` runs all four as `cmp_*` rows at the end of the matrix and prints
`rc`, `PSNR` and `bad%`; rc=3 shows as `<-- WARN image regression` and does **not** fail the
matrix yet (warnings at first; they become failures once stable across 3 runs).

### Code map

- `Editor/main.cpp` — parses `--deterministic`, `--compare`, `--tolerance`.
- `Editor/EditorApp.h` — `EditorOptions::{deterministic, compare, compareTolerancePct}`;
  `EditorApp::compareWithGolden()`.
- `Editor/EditorApp.cpp` — `readImageWic()` (WIC decode, anonymous namespace), fixed-dt loop and
  frozen FPS/CPU readouts in `--deterministic` mode, `compareWithGolden()` after
  `captureScreenshot()` in `run()` (returns exit code 3 when flagged).
- `Engine/Include/Acheron/Render/WorldRenderer.h` — `RenderSettings::deterministic`.
- `Engine/Source/Render/WorldRenderer.cpp` — `m_animTime` accumulates only when not deterministic;
  passes the flag to the particle system.
- `Engine/Include/Acheron/Render/ParticleSystem.h`, `Engine/Source/Render/ParticleSystem.cpp` —
  `ParticleCB::deterministic` and `deadCountUav` (144 -> 152 bytes), `addPasses(..., bool
  deterministic)`, the `Particles.DeadCounts` scratch buffer, and the dead-count dispatch with
  UAV barriers between emitters.
- `Shaders/World/Particles.hlsl` — `ParticleDeadCountCS`, and the dead-rank ticket in
  `ParticleSimCS`.
- `Engine/Include/Acheron/VFX/EmberVFX.h`, `Engine/Source/VFX/EmberVFX.cpp` —
  `EmberVFXSystem::seedRng()` (CPU ember RNG; the editor's `world::Scene` does not use
  `EmberVFXSystem`, the game runtime can seed it when a deterministic game mode is added).
- `Tools/dev/validate.ps1` — `cmp_*` warning rows.
- `Tools/golden/` — the four golden BMPs.

### Verification (2026-12-14, RTX 4070 Laptop)

- `Tools\dev\build.bat` -> `BUILD_OK`, no new warnings in touched files.
- 3 consecutive compare rounds, all four views, `--frames 240 --deterministic`:
  PSNR **87.1–999 dB**, bad **0.000%**, rc=0 every run (requirement was PSNR > 45 dB).
  (`gold_objects10k_csm` is bit-identical, PSNR 999.)
- Deliberate change test: sun color ×1.1 in `WorldRenderer.cpp` -> all three phase3 views
  flagged, rc=3 (PSNR 50.3–51.4 dB < 60 dB floor, bad 0.000%); reverted and re-verified clean.
- Full `Tools\dev\validate.ps1` matrix -> `VALIDATE_OK` including the 4 `cmp_*` warning rows.
- Particle spawn fix (2026-12-14):
  - A saturated test emitter (1500/s) now fills its pool in deterministic mode; before, the
    plume was visibly thinner.
  - The three goldens that show the particle fountain were regenerated deliberately. Only
    particle positions changed (new seeds). The old goldens are in
    `Tools/logs/backup/2026-12-14-particles/golden/`.
  - Three compare rounds gave 91.3–97.5 dB, bad 0.000%.
  - `--gpu-validation --deterministic`: 0 errors. The full matrix gives `VALIDATE_OK`.

### Known limitations

- The compare is on the final display-encoded 8-bit backbuffer (UI included), so it is
  insensitive to small HDR changes; the 60 dB PSNR floor compensates. A linear-HDR compare
  (capture before tonemap) would be sharper — possible follow-up.
- Alpha-blended (non-additive) particle emitters still composite in atomic alive-list order;
  order-independent for additive blending, so it does not affect the current goldens (all demo
  emitters are additive). Making the alive-list order deterministic needs a second compaction
  pass — noted for T6.3+ if an alpha emitter enters a golden view.
- Texture streaming residency at frame N is reproducible in these scenes, but a future golden
  with heavy streaming may need more warm-up frames.
- `--deterministic` is editor-only; the packaged game (`AcheronPlayer`) has no such flag yet.

### Continuation notes

- When the compares are stable across 3 full-matrix runs, promote the `cmp_*` rows from
  warnings to failures in `validate.ps1` (treat rc=3 like any other failed row).
- Regenerate goldens deliberately (only with a shader/build change that is meant to change the
  image) by re-running the four `--screenshot` commands into `Tools/golden/`.
- T6.3 (`--bench`, `Tools/dev/bench.ps1`) reuses `--deterministic` for stable numbers (done).

## T6.4 — Hitch-free shader and PSO warm-up — DONE (2026-12-14)

### Technique

A hash -> pipeline-desc database
next to the existing `ID3D12PipelineLibrary`.

- Every `PipelineCache::createGraphics/createCompute` serializes its desc field by field (name,
  every `ShaderDesc` incl. defines and in-memory `source`, raster/depth/stencil/blend/RT state;
  no struct padding) and keys it by the FNV hash of those bytes. New keys mark the database dirty;
  it is written atomically (`.tmp` + rename) to `<pipeline library dir>/pso_cache.bin` in
  `saveLibrary()` at device shutdown. Format: `u64 "ACHPSO01"`, `u32 count`, then
  `u32 size + bytes` per record.
- At `PipelineCache` construction (before any renderer exists) the database is loaded and every
  record is compiled on a warm-up thread that fans out to `hardware_concurrency/2` workers
  (shader compile through the DXC disk cache + PSO through the pipeline library, i.e. the
  regular `build()`).
- `create*()` with a key that is being warmed joins the warm-up thread (blocks only during
  start-up, before the first frame) and hands out the pre-built PSO: nothing compiles on the
  calling thread. Unknown keys compile as before and are recorded for the next launch.
- Records that fail to build at warm-up (shader removed/broken) are dropped from the database.
- `--pso-report` logs every PSO compiled synchronously on the calling (render) thread after
  frame 10 (`PipelineCache::kLateFrame`) with its compile time; a summary line
  `PSO report: N pipelines compiled on the render thread after frame 10 (M served by warm-up)` is
  always logged at shutdown. Async (job-thread) compiles and hot reloads are not counted.
- `GfxDevice::endFrame` logs `First frame submitted X ms after process start (PSO warm-up hits N,
  pipelines M)` (process creation time from `GetProcessTimes`).
- Packaging: `GamePackager` copies the editor's `ShaderCache/pso_cache.bin` (CWD-relative, the
  `GfxDeviceDesc` default) to `<game>/ShaderCache/pso_cache.bin`; the game sets
  `pipelineCachePath` to `<exe dir>/ShaderCache/AcheronPipelines.bin`, so it reads the shipped
  database and keeps its pipeline library next to it.

### CLI / switch

| Flag | Where | Meaning |
|---|---|---|
| `--pso-report` | editor, game | per-PSO log of late render-thread compiles |
| `--no-pso-warmup` | editor, game | skip the start-up compile (A/B); `GfxDeviceDesc::psoWarmUp` |

Decision: no `RenderSettings` flag / editor checkbox. Warm-up only runs once inside the
`GfxDevice` constructor, before any settings or UI exist, so a runtime toggle could not change
anything; the CLI flag + `GfxDeviceDesc::psoWarmUp` is the switch. Off = previous behaviour
(the database is still recorded).

### Cost (RTX 4070 Laptop, `--phase3-demo --frames 60`, warm DXC + pipeline-library caches, 3 rounds)

| | First frame submitted after process start |
|---|---|
| warm-up on | 751 / 735 / 759 ms (warm-up: 77 PSOs in 64–66 ms on 14 threads) |
| `--no-pso-warmup` | 851 / 824 / 755 ms |

Per-frame GPU/CPU cost: none (no per-frame code; the only hot-path addition is one desc
serialization + hash per `create*()` call, which happen at init). No image change, so no
screenshot/perf A/B of frames was taken. The first launch after a fresh clone measured 6189 ms
to the first frame (cold DXC cache) and then 680 ms with warm-up.

### Verification

- Editor, 2 launches `--phase3-demo --frames 120 --pso-report`: launch 1 records 77 PSOs and
  saves `pso_cache.bin`; launch 2 `PSO warm-up: 77 pipelines ... 0 failed`, `77 served by
  warm-up`, **0 pipelines compiled on the render thread after frame 10**.
- Packaged game (`Tools/logs/validate/pkg`, 2 launches `--frames 120 --pso-report`): already the
  first launch warms 77 records from the shipped `pso_cache.bin` (134–162 ms), 76 served by
  warm-up, **0 compiled on the render thread after frame 10**; first frame 859 / 1190 ms.
- `run_build -ShowWarnings` → `BUILD_OK`; `run_validate` → `VALIDATE_OK`. The 4 `cmp_*` rows
  warn (PSNR 36.9–53.5 dB). That drift was there before this step: `--no-pso-warmup` gives the
  same 43.27 dB on `gold_phase3_default`, so the goldens predate later image changes (T7.x).
  They need a deliberate regeneration (not done here).

### Code map

- `Engine/Include/Acheron/Gfx/PipelineCache.h`, `Engine/Source/Gfx/PipelineCache.cpp` —
  `serializeDesc/deserializeDesc`, `warmUp()`, `takeWarm()`, `saveDatabase()`, late-compile
  counter + `setReport()`.
- `Engine/Include/Acheron/Gfx/GfxDevice.h` — `GfxDeviceDesc::psoWarmUp`.
- `Engine/Source/Gfx/GfxDevice.cpp` — passes the flag, first-frame time log.
- `Engine/Source/Content/GamePackager.cpp` — ships `pso_cache.bin`.
- `Editor/main.cpp`, `Editor/EditorApp.{h,cpp}`, `Runtime/GameMain.cpp` — CLI.

### Known limitations

- The database only grows (union of every run); a desc that is no longer requested is still
  warmed each launch. Delete `ShaderCache/pso_cache.bin` to prune.
- Descs with an `inputLayout` are not recorded (they hold `SemanticName` pointers); no live
  caller uses one.
- Mesh-shader PSOs still bypass the pipeline library (driver mismatch, see `build()`), so their
  warm-up compile relies on the driver's own disk cache; it is off the render thread now.
- The shipped database is the editor's last saved one; package after running the scenes you
  ship so their PSOs are in it.
- If a desc's shader changed on disk between launches, warm-up compiles the new version (same
  desc key), so the result is still correct.

### Continuation notes

- Prune records not requested for N launches (store a last-seen launch counter per record).
- A `validate.ps1` row could assert `0 pipelines compiled on the render thread` on the second
  launch.

## T6.3 — Performance baseline and budgets — DONE (2026-12-14)

### Technique

- `--bench <name>` (editor) pins the camera path (no flythrough / camera spin), forces
  `--deterministic`, renders 600 frames by default (`--frames` overrides) and writes
  `Tools/logs/bench/<name>.json`:
  - per-pass GPU ms **mean and p95** over the steady-state frames (frame >= 30 skipped as
    warm-up; 570 samples of 600), keyed `"<pass name>|<queue>"` from the render-graph GPU
    profiler scopes;
  - `frameSpanMs`, `graphicsBusyMs`, `asyncComputeMs` (mean/p95);
  - `vramBytes` (`dxgiCurrentUsage`, `reserved`, `used`);
  - `meshletsDrawn` (mean/last), plus `adapter`, render size, `meshletPath`, frame/sample counts.
- `Tools/dev/bench.ps1` runs the 4 canonical benches under the shared GPU lock and compares
  each with `Tools/perf_baseline.json`. A pass (or the frame span) flags when
  `delta > max(10% of baseline mean, 0.05 ms)`; it prints `BENCH_OK` (exit 0) or a ranked
  regression list (exit 1). `-Update` rewrites the baseline with the current numbers (use it in
  the same step that intentionally changes cost and log why here); `-NoRun` re-compares the
  cached `Tools/logs/bench/*.json` without the GPU (no lock).
- Flag-rule reading: the spec says "more than 10% slower, or more than 0.05 ms slower if the
  pass is small". Implemented as a floor (`max(10%, 0.05 ms)`), because the literal "10% OR
  0.05 ms" flags sub-0.1 ms passes on pure noise: measured run-to-run noise on this GPU is
  ±0.01 ms = 10–45% of such passes, and two identical builds flagged 12 passes on 2026-12-14.
  Below 0.5 ms baseline the 0.05 ms absolute threshold therefore replaces the 10% rule.
- PowerShell 5.1 gotcha (hit and fixed 2026-12-14): a local named `$Baseline`/`$base` collides
  case-insensitively with the `[string]$Baseline` parameter and assignment coerces the parsed
  baseline object to a string (`BENCH_NO_BASELINE` on an existing file). The param is
  `$BaselineFile`; locals are `$baselineObj`/`$baseObj`.

### CLI

| Command | Meaning |
|---|---|
| `AcheronStudio.exe --bench <name> [scene args] [--frames N]` | deterministic 600-frame bench, writes `Tools\logs\bench\<name>.json` |
| `Tools\dev\bench.ps1` | run 4 canonical benches vs the baseline; `BENCH_OK` or ranked regressions |
| `Tools\dev\bench.ps1 -Update` | rewrite `Tools\perf_baseline.json` with the current numbers |
| `Tools\dev\bench.ps1 -NoRun` | re-compare cached bench JSONs (no GPU lock) |
| `Tools\dev\bench.ps1 -BaselineFile <path>` | compare against a different baseline (regression self-test) |

Canonical benches (same views as the golden images): `phase3_default` (`--phase3-demo`),
`phase3_horizon` (`--phase3-demo --camera 0,3,0,0.62,0.05`), `objects10k_csm`
(`--objects 10000 --csm --binning`), `forward` (`--forward --phase3-demo`).

### Baseline (`Tools/perf_baseline.json`, RTX 4070 Laptop, 2026-12-14, 600 frames / 570 samples each)

| Bench | Frame span mean/p95 ms | Gfx busy ms | Async ms | Passes | Meshlets drawn | VRAM MiB |
|---|---|---|---|---|---|---|
| phase3_default | 1.494 / 1.628 | 1.454 | 0.437 | 44 | 654 | 741 |
| phase3_horizon | 1.391 / 1.527 | 1.352 | 0.444 | 44 | 533 | 741 |
| objects10k_csm | 1.773 / 1.898 | 1.745 | 0.385 | 37 | 251 | 562 |
| forward | 1.384 / 1.521 | 0.945 | 0.250 | 28 | 0 (forward path) | 553 |

Heaviest passes: Material Resolve 0.32 ms (phase3), Shadow Cascades 0.64 ms (objects10k_csm),
Clouds Trace 0.19 ms, Volumetric Fog Inject 0.16–0.24 ms, RT AS build 0.14 ms.

### Code map

- `Editor/main.cpp` — parses `--bench <name>` (sets `deterministic`, default 600 frames).
- `Editor/EditorApp.h` — `EditorOptions::bench`, `writeBenchReport()`, bench sample vectors.
- `Editor/EditorApp.cpp` — steady-state sampling (frame >= 30) of the GPU profiler scopes into
  `m_benchPasses`/`m_benchSpan`/…, camera-path pinning, `writeBenchReport()` (JSON via
  `json::write`), `BENCH <name> -> …` log line.
- `Tools/dev/bench.ps1` — canonical runs, baseline compare, `-Update` / `-NoRun` /
  `-BaselineFile`. Saved UTF-8 **with BOM** (PS 5.1 reads BOM-less UTF-8 as ANSI and the
  em-dashes break parsing).
- `Tools/perf_baseline.json` — the baseline (update it in the same step that
  intentionally changes cost, and log why in the phase doc).
- `README.md`, `Docs/Studio/AcheronStudio.md` — CLI/docs links.

### Verification (2026-12-14, RTX 4070 Laptop)

- `Tools\dev\run_build.ps1 -ShowWarnings` → `BUILD_OK`, no new warnings in touched files.
- Smoke: `--bench smoketest --phase3-demo --frames 90` → rc=0, `BENCH smoketest -> … (44
  passes, 60 steady-state frames)`, JSON parses, 0 D3D12 validation errors.
- `Tools\dev\bench.ps1` full run (4 benches under the GPU lock): **BENCH_OK, 4 benches in
  10.5 s** (budget 180 s; the lock wait is reported separately and excluded — it was 432 s
  once while another run held the shared lock). `bench.ps1 -NoRun`
  re-compares the cached JSONs in 0.4 s.
- `Tools\dev\run_validate.ps1` full matrix: 12/13 rows green on the first pass
  (selftests, gbv_quad/forward/csm_binning/noasync, dbg_*, packaged_game, gpu_driven_demo,
  all 4 `cmp_*` at PSNR 91–999 dB); `gbv_phase3` was killed mid-startup by an external
  watchdog while another process was being torn down (log truncated, no error) and
  passed on an immediate re-run under the lock (rc=0, valErr=0, `gbv_phase3_recheck.log`).
- Deliberate-regression test: a tampered baseline copy (`Tools\logs\bench\perf_baseline_tampered.json`,
  inflated pass costs) is flagged as `BENCH_REGRESSIONS` ranked by relative slowdown, exit 1;
  an identical re-run of the untampered baseline gives `BENCH_OK` (the 0.05 ms floor absorbs
  the ±0.01 ms run noise).

### Known limitations

- The benches render at the default windowed size (798x491 here), not at the 1440p output
  target: the baseline is a *relative* regression detector per pass, not the absolute budget
  number (use `perf.ps1` A/B at 1440p for absolute cost). A fixed-size/1440p bench variant is a
  possible follow-up.
- Numbers are only comparable when the run holds the shared GPU lock; a concurrent GPU
  workload inflates passes (observed +60–140% on RT passes during an overlapping validate).
- `meshletsDrawn` is 0 in the `forward` bench (the forward path does not go through meshlet
  drawing stats) — expected, not a bug.
- Per-pass p95 is reported but only the mean is compared against the baseline (noisier on this
  GPU). Frame-span noise between identical runs is ±5%; pass-level noise is absorbed by the
  0.05 ms floor, so real regressions below that floor in a single small pass are invisible —
  acceptable, the frame span still catches overall cost.
- Passes are keyed by profiler scope name: renaming a pass looks like "new pass" (not flagged)
  plus "removed pass" (ignored). A rename should update the baseline in the same step.
- `--bench` is editor-only (like `--deterministic`); the packaged game has no bench mode yet.

### Continuation notes

- If a step intentionally changes cost, run `bench.ps1 -Update` in that same step and record
  the reason in that phase's doc (the baseline `note` field says the same).
- When GPU budgets per pass exist (Phase 15), store them next to the baseline in
  `Tools/perf_baseline.json` and flag absolute overruns too, not only regressions vs history.
- Consider gating p95 as well as mean once its run-to-run noise is characterized; consider a
  `--bench` mode in the packaged game.

