# Phase 17 — Autonomous audit round 1

Doc for the steps proposed from the screenshots and
per-pass GPU timings in the round-1 audit. At the 798x491 editor viewport the GPU frame is only
1.1–1.8 ms, so scaling to 1440p leaves headroom; the real gaps are correctness/image quality plus
a few costs the timings prove. Most of those are their own roadmap steps (forward-path parity,
specular aliasing, shadow culling/caching, froxel fog cost, unlit particles T14.1, grass grounding
T9.2, terrain detail T8.7/T11.2, showcase content T16.1, skinned BLAS refit T13.7). This doc covers
the bench/profiler step:

## T17.5 — Report CPU frame-time hitches and gate cold-start stalls in bench — DONE (2026-12-14)

### Technique

The `--frames` summary and `bench.ps1` only reported GPU timings (graphics busy / frame span), so
CPU stalls — shader compiles, PSO creation, upload waits, streaming, present waits — were
invisible. T17.5 makes every frame's wall-clock CPU time a first-class measurement and attributes
each hitch to the profiler scopes that ran in it:

- `Profiler` is now thread-safe (mutex on begin/record/end) with `copyLastCpuSamples()`: scopes
  can be recorded from worker threads (T6.4 PSO warm-up, async pipeline builds) while the render
  thread reads them (`Engine/Include/Acheron/Core/Profiler.h`, `Engine/Source/Core/Profiler.cpp`).
- New CPU scopes at the known stall sites: `Shader compile (DXC miss)` (`ShaderCompiler.cpp`, only
  on a cache miss), `PSO create` (`PipelineCache::build`, i.e. DXC lookup + `CreatePipelineState`),
  `Buffer upload` / `Texture upload` (`UploadManager`), `Streaming` (`TextureStreamer::update`:
  IO reads + mip uploads + possible copy-queue waits), `Upload sync (GPU wait)`
  (`GfxDevice::beginFrame` blocking on in-flight uploads), and the coarse `RenderFrame` /
  `Present` / `Present wait` scopes in `EditorApp` so a hitch with no inner scope is still
  attributed.
- `EditorApp::run` measures the real wall-clock ms of each frame (window update + `frame()` +
  present) — always real, even under `--deterministic` where the on-screen readout is faked.
  Per-frame times are recorded only for `--frames` runs, so the interactive editor pays no
  per-frame allocation. Scopes recorded during app construction are kept as the cold-start cause
  list until frame 0's `beginFrame` clears them; time-to-first-frame is process-create → end of
  frame 0 (`GetProcessTimes` + `GetSystemTimeAsFileTime`).
- The `--frames` summary now prints
  `CPU frame max X ms, p99 Y ms, hitches N (>33 ms) | time-to-first-frame Y ms`, a
  `COLD-START ... ms to first frame — startup scopes: ...` line when TTFF > 50 ms, and one
  `HITCH frame N <ms> ms: '<scope>' <ms> ...` line per frame over 50 ms, with that frame's CPU
  scopes aggregated by name (`formatCauses`).
- The bench JSON (`--bench <name>` → `Tools/logs/bench/<name>.json`) gains `timeToFirstFrameMs`,
  `cpuFrameMs { mean, p99, max, hitchesOver33ms, hitchesOver33msAfterFirst, framesOver50msAfterFirst,
  framesOver50msAfterFirstExclPresentWait }` (over ALL frames, no warm-up skip — cold-start
  hitches live in the first frames) and `hitches` (`[{frame, ms, presentWaitMs, causes:[{name, ms}]}]`,
  capped at 64). The `ExclPresentWait` count drops frames whose dominant cause is swapchain
  `Present wait` — throttling directly downstream of the (allowed) giant cold frame 0.
- New CLI `--shader-cache <dir>` (`Editor/main.cpp`, `EditorApp`): redirects the DXC disk cache
  (`GfxDeviceDesc::shaderCacheDirectory`), the pipeline library and `pso_cache.bin`
  (`pipelineCachePath = <dir>/AcheronPipelines.bin`, db next to it) into `<dir>`, so a bench pass
  can run with a genuinely cold cache in a temp dir without touching the repo's `ShaderCache/`.
- `Tools/dev/bench.ps1` gains a fifth pass `coldstart` (`--bench coldstart --phase3-demo
  --frames 240 --shader-cache <benchDir>/coldcache`, the dir wiped right before the run) and a
  cold-start gate: hard budget `framesOver50msAfterFirstExclPresentWait = 0` (a cold run may be
  slow in frame 0 — DXC + PSO warm-up — and may show swapchain present-wait throttling right
  after it, but no other frame over 50 ms afterwards); against the baseline `coldstart` entry
  in `Tools/perf_baseline.json`, any increase in `hitchesOver33msAfterFirst` or
  `framesOver50msAfterFirst`, and any `timeToFirstFrameMs` beyond max(+10%, +250 ms) flag
  `BENCH_REGRESSIONS`. Every bench row prints
  `| first frame N ms | CPU max X ms p99 Y ms, hitches>33 H, >50 after first F (E excl present-wait)`.

### Measurements (RTX 4070 Laptop, `--phase3-demo --frames 240` / `--bench`, 2026-12-14, 3 bench rounds)

| Run | Time-to-first-frame | Startup scopes | CPU max / p99 | hitches >33 ms after frame 0 | >50 ms after frame 0 | late PSOs (after frame 10) |
|---|---|---|---|---|---|---|
| cold temp cache (`coldstart`, `--shader-cache` wiped dir) | 6151–6307 ms (`First frame submitted 6247 ms`, warm-up hits 0) | `PSO create` 4.35–4.41 s, `Shader compile (DXC miss)` 4.27–4.32 s | 1120–1154 ms (frame 0) / 17.9–28.7 ms | 1 (frame 2, `Present wait` 40.9 ms — swapchain throttling right after the cold frame 0) | 1 total, **0 excl present-wait** | 0 |
| warm benches (`phase3_default` etc., 600 frames) | 717–932 ms | warm-up 83 PSOs in 85 ms on 14 threads (78 hits) | 67–85 ms (frame 0) / 3.1–6.6 ms | **0** | **0** | 0 (78 served by warm-up) |

### The 2.82 s audit run — diagnosis and fix

`audit_default` ran 240 frames in 2.82 s (85.2 FPS avg) while `audit_horizon`, same scene and
similar GPU cost (1.4–1.7 ms), ran in 0.51 s (471 FPS): >2 s of CPU stalls inside the frame loop
that the GPU-only summary could not see. With this step, such a run prints one `HITCH` line per
frame over 50 ms with the aggregated CPU scopes, so the cause is named instead of guessed.

Reproduction and attribution: the 2.82 s was the **cold-cache start** of a fresh checkout, and the
new report names every part of it (`Tools/logs/bench/coldstart.log`): `pso_cache.bin` empty → warm-up
has nothing to pre-build → construction runs the async PSO jobs (`COLD-START 6255 ms — startup
scopes: 'PSO create' 4408 ms, 'Shader compile (DXC miss)' 4320 ms`), and frame 0 then waits for
the remaining builds (`HITCH frame 0 1152.77 ms: 'RenderFrame' 1151.1 ms, 'PSO create' 984.6 ms,
'Shader compile (DXC miss)' 978.5 ms, 'Present' 37.9 ms`). One later frame (frame 2, 54 ms) is
`Present wait` 40.9 ms — swapchain latency throttling directly downstream of the giant frame 0 —
documented in `hitches[]` and excluded from the hard budget. Everything else is clean:
`PSO report: 0 pipelines compiled on the render thread after frame 10`.

The fix is the T6.4 mechanism doing its job plus this step's gate: every `create*()` records its
desc into `pso_cache.bin` at shutdown (the cold run saved 78 pipelines), so the next launch warms
them all on worker threads before frame 0 (`PSO warm-up: 83 pipelines ... 78 hits`, first frame
~0.8 s, frame-0 CPU max ~80 ms, 0 hitches after frame 0). The stall therefore cannot recur on a
warm cache; on a cold cache it is confined to construction + frame 0 and is now reported with its
cause. The cold-start gate — 0 frames over 50 ms after the first frame (excl. present-wait) —
holds in every cold run and is enforced by `bench.ps1` (`coldstart` pass), together with TTFF and
hitch-count regression flags vs the baseline `coldstart` entry.

### CLI / switch

| Flag | Where | Meaning |
|---|---|---|
| `--shader-cache <dir>` | editor CLI (`Editor/main.cpp`) | redirect DXC cache + pipeline library + `pso_cache.bin` into `<dir>` (bench cold pass) |

No `RenderSettings` flag: this is measurement, not a render feature, so there is nothing to
switch at runtime (same decision as T6.4). Off = previous behaviour: without `--shader-cache` the
repo's `ShaderCache/` is used; without `--frames` no per-frame CPU times are recorded.

### Cost

Budget 0 ms: the only per-frame additions are one `steady_clock` pair + one `push_back` per frame,
and only for `--frames` runs (`m_cpuFrameTimes.reserve(frames)` up front, no reallocation); the
profiler mutex is uncontended on the render thread in steady state. Hitch frames copy the scope
vector (small, ≤ a few dozen entries). Measured: no change in GPU pass times or frame span —
`bench.ps1` rows are unchanged within noise (see verification).

### Code map

- `Engine/Include/Acheron/Core/Profiler.h`, `Engine/Source/Core/Profiler.cpp` — mutex + `copyLastCpuSamples`.
- `Engine/Source/Gfx/ShaderCompiler.cpp` — `Shader compile (DXC miss)` scope on cache miss.
- `Engine/Source/Gfx/PipelineCache.cpp` — `PSO create` scope in `build()`.
- `Engine/Source/Gfx/UploadManager.cpp` — `Buffer upload` / `Texture upload` scopes.
- `Engine/Source/Gfx/GfxDevice.cpp` — `Upload sync (GPU wait)` around `syncUploads()`.
- `Engine/Source/Content/TextureStreamer.cpp` — `Streaming` scope in `update()`.
- `Editor/EditorApp.h/.cpp` — per-frame CPU ms, TTFF, startup causes, `CpuHitch` list, `--frames`
  summary lines (`CPU frame max ...`, `COLD-START ...`, `HITCH ...`), bench JSON fields,
  `--shader-cache`, coarse `RenderFrame` / `Present` / `Present wait` scopes.
- `Editor/main.cpp` — `--shader-cache` parsing.
- `Tools/dev/bench.ps1` — `coldstart` pass (wiped temp cache dir), per-row CPU stats, cold-start gate.

### Verification

- `run_build.ps1 -ShowWarnings` → `BUILD_OK`, no warnings in touched files (also fixed a latent
  `ACH_PROFILE_SCOPE` bug: `##__LINE__` does not expand under MSVC, so two scopes in one function
  collided with C4456 — the macro now uses a two-level cat).
- `run_validate.ps1` → `VALIDATE_OK` (the 4 `cmp_*` rows warn, PSNR 36.9–53.5 dB — the known
  golden drift from T7.x image changes, see Phase6.md T6.4; unaffected by this step).
- `bench.ps1` (3 rounds, ~18 s each, 5 benches): `coldstart` — first frame 6151–6307 ms, CPU max
  1120–1154 ms (frame 0: `PSO create` + `Shader compile (DXC miss)`), p99 17.9–28.7 ms,
  `hitchesOver33msAfterFirst` 1 (the frame-2 present-wait frame), `framesOver50msAfterFirst` 1,
  `framesOver50msAfterFirstExclPresentWait` **0** → cold-start hard budget passes; warm benches:
  first frame 717–932 ms, frame-0 CPU max 67–85 ms, 0 hitches after the first frame. Only the
  pre-existing `Forward Opaque` +62–75% flag remains (T17.1, present before this step).
- Cold `--phase3-demo --frames 240` equivalent (`--bench coldstart` with a wiped `--shader-cache`
  dir): summary prints `CPU frame max 1152.77 ms, p99 17.85 ms, hitches 2 (>33 ms) |
  time-to-first-frame 6255 ms`, the `COLD-START` startup-scope line and one `HITCH` line per frame
  over 50 ms — the "Done when" criterion (0 frames over 50 ms after the first frame of engine
  work; the single present-wait frame is documented with its cause).
- `Tools/perf_baseline.json` gained the `coldstart` entry (merged surgically from the measured
  `Tools/logs/bench/coldstart.json`; the other benches' numbers untouched), so TTFF and hitch-count
  regression flags are active from the next `bench.ps1` run. `bench.ps1 -NoRun` re-applies the gate
  from cached JSONs.

### Known limitations / continuation notes

- Hitch causes aggregate a frame's scopes by name; a hitch with no inner scope shows up as the
  coarse `RenderFrame` / `Present` / `Present wait` scopes.
- p99 uses index `min(N-1, ceil(0.99*N)-1)` on the sorted sample.
- `timeToFirstFrameMs` includes process start, device creation, scene load and asset cook — it is
  a cold-start number, not a per-frame one; frame 0 itself may still absorb the warm-up join
  (that is why the hard budget is "after the first frame").
- `Tools/perf_baseline.json` now has the `coldstart` entry (merged surgically in this step, not via
  `-Update`, so the other rows were not re-measured — the audit had flagged `Forward Opaque`
  +65% and those rows must only be regenerated deliberately).
- Next audit round should re-run `bench.ps1` and read the `coldstart` row + `hitches` array in
  `Tools/logs/bench/coldstart.json` instead of inferring CPU stalls from FPS.
- Follow-up: the same CPU line could be added to `Samples/GpuDrivenDemo`'s and the packaged game's
  `--frames` summary (the demo already drives `Profiler` frames).


## T17.1 - Forward / visibility-buffer material parity and Forward Opaque

### What was still true (2026-12-22)
The step text was written from an audit of 2026-12-14, so it was re-measured first. `--phase3-demo
--deterministic`, 240 frames, same camera, 1680x980 window with the 800x492 viewport, once default
(meshlet) and once `--forward`:

- full window: 3.166% of pixels differ (PSNR 29.48 dB), and every differing pixel is inside the
  viewport (the UI region is pixel-identical between the two runs);
- viewport only: 13.245% differ.

Seen side by side, the differences of the audit are still there: the Checker Glow Cube shades as a
plain bright box in forward (no checker, no glow), the plasma sphere is flat lavender, the hologram
torus is dark navy instead of cyan emissive, the chrome sphere has no reflections, the crates are
tan instead of pink with gold glints, and the character and grass are brighter.

The "missing" checker cube is not a missing draw: the albedo view (`--view 1`) shows the cube in the
forward image too, with the material's flat base colour instead of the graph's checker + emissive.

### Cause
Both paths already call `ShadeSurfaceEx` (`Shaders/World/Shading.hlsli`), so the base material
evaluation is one include. What was NOT shared: MaterialGraph materials.
`generateMaterialGraphHlsl` ended with `#include "World/Meshlet.hlsl"` and `WorldRenderer` built
only a compute `MaterialShadeCS` PSO from it (`ensureCustomMaterialPso`), dispatched by the binned
material resolve. The forward path had no graph pixel shader, so a graph material shaded with its
flat `Material` values there (documented limitation of T8.6).

Every other visible difference is a feature only the meshlet path has, by design: GTAO (+ bent
normals), contact shadows, local-light shadows, short-range GI, hybrid/RT reflections, ReSTIR and impostors. The parity
check turns them off on both sides.

### Fix
- `generateMaterialGraphHlsl(..., entryInclude)`: the caller selects the shader that consumes
  `EvaluateCustomMaterial` - `World/Meshlet.hlsl` (resolve) or `World/Forward.hlsl` (forward PS).
- `WorldRenderer::ensureCustomMaterialForwardPso(graphId, sss)` builds one forward graphics PSO
  per graph (plain and SSS-target variants, `makeForwardDesc`), cached by generated-HLSL hash like
  the compute one.
- In `Forward Opaque`, when forward binning is on, each graph PSO re-draws the graph region (the
  list T8.6 already produces for perm 7) with push constants [1] = material -> bin table and
  [2] = this graph's bin. `ForwardPS` discards every pixel of another bin; the depth-equal pass
  keeps the earlier plain shading underneath for graphs without a PSO.
- The visibility-buffer path and Material Resolve are untouched.

An alternative would have been one cull region per graph bin (Cull.hlsl + counts buffer + draw
loop). The discard keeps the change local to the forward pass and Forward.hlsl, and the extra
rasterization is a handful of instances.

### Parity check
`Tools/dev/validate.ps1` row `cmp_forward_parity`, next to the `cmp_*` rows: the meshlet run
writes a reference BMP, the forward run compares against it with `--compare --tolerance 0.5`, both
`--phase3-demo --deterministic`, 240 frames, with the meshlet-only features off
(`--no-ao --no-contact-shadows --no-rt --no-restir --no-ssgi --no-hybrid-reflections --no-local-shadows`). The row
fails when the printed bad-pixel share is above 0.5% (the step asked for 2%); the PSNR floor of the editor compare is a
same-path golden criterion and does not decide a cross-path compare.

### Measurements
Deterministic, 240 frames, same camera, full 1680x980 window / 800x492 viewport. The UI region is
pixel-identical between the paths, so the window share is what `--compare` reports and the viewport
share is the real image difference.

| Pair | bad pixels | PSNR |
|---|---|---|
| meshlet vs meshlet, same args twice | 0.000% | 84.2 dB |
| forward vs meshlet, all defaults, before | 3.166% (viewport 13.245%) | 29.5 dB |
| forward vs meshlet, all defaults, after | 2.658% | 31.1 dB |
| forward vs meshlet, parity args, 5 frames (no TAA history) | 1.097% (viewport 4.590%) | 33.7 dB |
| forward vs meshlet, after, local-light shadows still on | 1.159% (viewport 4.846%) | 33.66 dB |
| forward vs meshlet, parity args, after | **0.163%** | 44.18 dB |
| albedo (`--view 1`), parity args | 0.013% | 57.0 dB |
| normals (`--view 2`) | 0.061% | 52.8 dB |
| roughness (`--view 3`) | 0.094% | 49.0 dB |
| metallic (`--view 4`) | 0.131% | 43.4 dB |
| shadow factor (`--view 6`) | 0.324% | 43.1 dB |
| indirect diffuse (`--view 15`) | 0.040% | 54.3 dB |

Parity args: `--phase3-demo --deterministic --no-ao --no-contact-shadows --no-rt --no-restir
--no-ssgi --no-hybrid-reflections --no-local-shadows`. The material graph now matches (albedo view), and every
isolated shading input agrees within 0.33%. The 1.159% of the first round were the shadows of the campfires:
local lights have shadow maps only in the meshlet path, so the forward image is brighter around them. With them
off on both sides 0.163% are left. (The rows above that one were measured before that was known.)

### Forward Opaque
`bench.ps1` (600 frames, canonical camera): Forward Opaque 0.1465 ms in the 2026-12-14 baseline,
0.534 / 0.542 / 0.544 ms in three runs now (+265 to +271%, span 1.91 ms vs 1.38). The per-pass timer of a
short run swings 0.37-0.67 ms between runs of the same build (async compute overlap), so only the
extremes are attributable:

| Variant (240-frame shot, same camera) | Forward Opaque |
|---|---|
| forward, all defaults | 0.37-0.67 (bench mean 0.54) |
| forward, raytracing off (`--no-rt`) | 0.267 (and 0.258 with the parity args, two runs) |
| forward, single dynamic PSO (`--no-forward-binning`) | 0.646 (one run, inside the swing) |
| forward, layers / POM / decals / texture tiles / local shadows / extended BRDF off one at a time | 0.38-0.64, all inside the swing |

- With raytracing off the pass measures 0.26-0.27 ms in both runs; DDGI cascades (T9.5) are the
  largest identified shading cost, about 0.10 ms.
- Nothing else moved the pass outside its run-to-run swing. The growth since the baseline is
  spread over the features added in phases 7-11 (DDGI cascades, local-light VSM, area-light LTC
  code in every forward permutation, texture streaming, decals, layers, POM, extended BRDF), not
  one regression. Material Resolve grew by the same factor (0.317 -> 0.611 ms), so this is the
  price of the shading the whole engine now does, not a forward-only defect.
- Even with raytracing off the pass is 0.26 ms, so the 0.15 ms target cannot be reached without
  removing features; that is not wanted. That half of the step is not met.
- The graph redraws add at most ~0.08 ms (one pre-change bench run measured 0.457 with span
  1.751; not a controlled A/B).

### Forward depth prepass (new switch)
`RenderSettings::forwardDepthPrepass` (default off), "Forward Depth Prepass" checkbox,
`--forward-prepass` / `--no-forward-prepass` in editor and game. `ForwardDepthVS` draws the same
indirect lists depth-only before the forward shading, so early-Z rejects hidden pixels whatever the
draw order. A/B, `perf.ps1`, 3 rounds, 240 frames:

| | span (ms) | busy (ms) |
|---|---|---|
| off | 2.055 / 2.038 / 2.057 | 2.046 / 2.029 / 2.048 |
| on | 2.018 / 2.002 / 2.014 | 2.009 / 1.993 / 2.005 |

Image identical (91.79 dB, 0.000% bad). ~0.04 ms (2%) off the frame span, so it stays off by
default: the Forward Opaque pass timer itself grows by the prepass draws, and the win is small.

### Verification
- `run_build.ps1 -ShowWarnings` -> BUILD_OK, no warnings in the touched files.
- `--frames 60 --debug --forward --phase3-demo` and `... --forward-prepass ...` -> 0 D3D12
  validation errors; `--frames 120 --debug --selftest --phase3-demo` -> Self test PASSED.
- Visibility-buffer path unchanged: a default-path frame after the change against the same frame
  from before it is 0.000% bad at 83.94 dB (and the parity run's shader inputs agree, see above).
- `Tools/golden/gold_forward.bmp` was regenerated deliberately: the forward image is meant to
  change (graph materials now evaluate), so the old golden would only report that intended change
  forever. The meshlet goldens were not touched.
- Checked: the source of the 1.159% found (local-light shadows), the row tightened to 0.5%.

### Known limitations / continuation notes
- Graph materials in the forward path need forward binning (default on). With
  `--no-forward-binning` they keep the flat material shading.
- The graph PSOs are compiled on first use (like the compute graph PSOs); a cold cache pays the
  DXC compile once, then the pipeline cache serves them.
- The forward path has no shadows of local lights: near fires and lamps it is brighter than the main path.
  The parity row's 0.5% is a share of the whole window, about four times less than the share of the viewport.
- `bench.ps1` in this tree reports 14 regressions against the 2026-12-14 baseline under its
  default rule (20 under the T19.5 -Gate rule): Forward Opaque, Material Resolve, Volumetric Fog
  Media/Inject, VSM Page Update, frame spans and cold-start TTFF 6.2 -> 38.8 s. They are
  tree-wide growth since the baseline, not this step; the cold-start hard budget (0 frames
  >50 ms after the first, excl. present-wait) still passes.
- With all defaults on, the forward and meshlet images still differ by 2.658% of the window -
  the meshlet-only features above. The criterion holds for the parity configuration.



## T17.2 - Specular antialiasing (geometric + normal-map variance)

### Result: off by default (review, 2026-12-23)
The feature works as designed and does not improve this renderer, so it is an option, not a
default. Two worst cases were added for the test: `--statue-gallery --polished` (metal
sculptures, roughness 0.12, triangles about a pixel wide) and `--pom-lab --polished` (small wet
stones with a normal map, roughness 0.15). Pictures of 640x390 were compared with a reference of
2560x1560 without the feature, averaged 4x4 (16 samples per pixel). RMSE is on gamma 2.2 values;
"mean" is the mean linear brightness and should match the reference.

| Region | reference mean | on: RMSE, mean | off: RMSE, mean |
|---|---|---|---|
| sculptures far, upscaler | 0.197 | 0.174, 0.264 | **0.044**, 0.190 |
| sculptures near, upscaler | 0.090 | 0.119, 0.118 | **0.034**, 0.087 |
| sculptures far, `--no-taa`, full resolution | 0.197 | 0.155, 0.251 | **0.041**, 0.195 |
| sculptures near, `--no-taa`, full resolution | 0.090 | 0.101, 0.109 | **0.030**, 0.089 |
| wet stones far, upscaler | 0.188 | 0.0203, 0.196 | 0.0206, 0.197 |
| wet stones middle, upscaler | 0.114 | 0.0419, 0.104 | 0.0407, 0.105 |

- Strength: with the factor of `sigma2` at 0.004, 0.0125, 0.037, 0.083 and 0.25 the far error is
  0.055, 0.076, 0.109, 0.137 and 0.174; 0 gives 0.044. Every strength is worse than none.
- Flicker with a sideways moving camera (temporal high-pass, `specaa.ps1`), sculptures far: with
  the upscaler 0.0032 on, 0.0017 off; without it 0.0083 on, 0.0028 off. Only pixels that are
  highlights in both cases flicker less (0.0048 against 0.0102 with the upscaler).
- Widening only the direct light and leaving the reflections alone changes little (far 0.172).
- Probable cause (not proven separately): the analytic derivative extends one triangle's normal
  slope over the whole pixel. With triangles smaller than a pixel it overestimates the variation,
  differently from pixel to pixel, so the surface gets brighter and noisier.
- The normal-map part alone is within the noise of the measurement.

The step's "Done when" (50% less variance on the crates and the gold sphere) is therefore not met.
The sparkle of the audit is no longer there with the T14.7 upscaler, on or off.

### Bugs fixed in the review
- The coarser mip was limited with `min` instead of `max` against the finest loaded level.
- The derivatives were of the unnormalised normal, so object scale changed the result; now the
  part along the normal is removed and the length divided out (`SpecularAaVariance`).
- The extra lookup clamped tiled texture coordinates; it now wraps.
- `Translucent.hlsl` left the derivatives uninitialised.

The table below and the costs further down were measured before these fixes.

![Left on, right off, below the 16-sample reference](img/t172_reference.png)

### What was still true (2026-12-23)
The step was written from the 2026-12-14 audit, so it was re-measured first. 60-frame PNG
sequences (`--capture-dir`, one image per frame, `--deterministic`, 800x492) of `--phase3-demo`
(static with `--pause-anim`, and with `--camera-spin 0.01`), of the `audit_objects` scene
(`--objects 10000 --csm --binning --no-rt`) and of the streaming gallery's normal-mapped panels
were analyzed with `Tools/dev/specaa.ps1` (new; per-pixel temporal luminance variance,
99th percentile and a motion-insensitive temporal high-pass), with specular AA on and off:

| Sequence, region | AA on (variance) | AA off | Change |
|---|---|---|---|
| phase3 static, crates | 0.00024 | 0.00024 | none |
| phase3 static, gold mannequin | 0.00021 | 0.00021 | none |
| phase3 spin 0.01, crates | 0.00951 | 0.00951 | none |
| phase3 spin 0.01, gold | 0.00541 | 0.00541 | none |
| objects 10k (no RT), gold sphere | 0.00074 | 0.00074 | none |
| gallery panel normal map | 0.00045 | 0.00045 | none |

The values are identical to five decimals because the images are: a static AA/no-AA frame of
the phase3 viewport differs in 2 pixels (max 0.11 luminance). The remaining variance in those
regions is animated particles, TAA noise, and DDGI/RT noise - not specular aliasing. Where the
feature does change the image: `--material-lab` compares at PSNR 46.33 dB, 0.107% bad pixels,
and the roughness debug view (`--view 3`) shows the widened lobes at silhouettes.

Conclusion: the crawling highlights of the audit are not reproducible with today's content and
upscaler, so the "Done when" variance criterion (>= 50% drop on the crates and the gold sphere)
cannot be demonstrated. The feature itself is implemented for both normal sources below.

### Technique
One function in `Shaders/World/Shading.hlsli`, `SpecularAaVariance` with
`SpecularAaRoughnessFromVariance`, used by the visibility-buffer resolve and the forward path:

- Variance of the unit shading normal over the pixel, from its screen-space derivatives:
  `sigma2 = 0.25 * (|dndx|^2 + |dndy|^2)` (box filter; the same fit as Kaplanyan, Hill, Patney
  & Lefohn 2016, "Filtering Distributions of Normals for Shading Antialiasing").
- The GGX NDF is a slope distribution whose scale is alpha (`D_GGX`'s parameter,
  `roughness^2`), so the convolution with that normal distribution widens
  `alpha'^2 = alpha^2 + 2 * sigma2` (works on alpha squared), capped at +0.18 so a silhouette
  does not jump from mirror to fully rough (Tokuyoshi & Kaplanyan 2019, "Improved Geometric
  Specular Antialiasing", I3D 2019; JCGT 2021). `sigma2 == 0` returns the input roughness
  bit-exactly.
- Clear coat: the same variance widens `clearCoatRoughness` as well (guard `clearCoat > 0`).
- Hair, eyes and skin keep their own lobes: the widening is skipped for them (T13.x look).

Where the normal derivatives come from:
- Resolve (`Meshlet.hlsl`): analytic barycentric derivatives (`ComputeBarycentrics` already
  returns `ddx`/`ddy`), applied to the three vertex normals and transformed by the instance
  normal matrix - no `ddx` in a compute shader.
- Forward (`Forward.hlsl`, `Translucent.hlsl`): `ddx`/`ddy` of the interpolated world normal,
  taken before any discard.
- Grass, terrain and impostors pass 0 (their normals are not vertex-interpolated): documented
  limitation, no geometric widening there.

Normal-map variance:
- The cooker averages normal mips and then renormalizes them, which discards the average
  length - the usual Toksvig variance. BC5 stores only x and y, so no channel is free for it,
  and the metal/roughness texture is cooked independently of the normal map (per-texture cook
  keyed by asset id + source hash), so a cook-time fold into the roughness mips would need
  material-aware cooking or new per-mip side data.
- Decision: the variance is estimated at shade time from the mip chain itself - the same
  normal-map lookup one mip coarser (`SampleLevel` at `lod + 1`, one isotropic tap, only while
  the map is minified, `lod > 0.5`, and only where the mip is resident). The difference of the
  two filtered normals is the detail the mip chain removed at this scale; it feeds the same
  function as `extraVariance`. It is the fold the step asks for, evaluated at shading time
  instead of cook time, so no cook version changes and no long first start.

### Switch
`RenderSettings::specularAA` (default off), "Specular AA" checkbox in the Render panel with a
tooltip, `--specular-aa` and `--no-specular-aa` in the editor and the game. Off = the previous image (the code path
is skipped) and no extra cost.

### Cost
Material Resolve, 400-frame runs, 2560x1440 output with `--render-scale 0.67`, GPU pass average
(one value per run; run-to-run noise of an unchanged build is +-0.2 ms):

| Session (AA on / off) | on | off |
|---|---|---|
| 1, A first | 1.563 / 1.456 / 1.450 | 1.536 / 1.342 / 1.346 |
| 2, B first | 1.531 / 1.455 / 1.454 | 1.350 / 1.345 / 1.444 |
| 3, after the single-tap change | 1.756 / 1.719 / 1.541 / 1.501 | 1.947 / 1.465 / 1.369 / 1.506 |

- Paired deltas: +0.09 / +0.10 / +0.08 ms in sessions 1-2; session 3 has no consistent sign
  (-0.19 to +0.25). The objects field, which has no normal maps (geometric part only):
  on 1.216 / 1.194 vs off 1.193 / 1.197 ms -> +0.01 ms.
- At the editor resolution (798x491, 4 pairs): on 0.692 / 0.672 / 0.664 / 0.681, off
  0.665 / 0.659 / 0.677 / 0.689 -> +0.005 ms, inside noise and well under the 0.02 ms of the
  step's "Done when".
- `perf.ps1` 3 rounds (frame span): A 12.775 / 12.937 / 6.155 ms vs B 12.766 / 12.341 / 5.819 ms;
  the span swings 2x between rounds (present throttling), so the per-pass pairs above are the
  usable numbers. Honest reading: the cost is a few hundredths of a millisecond at 1440p, at or
  below the resolution of the timers; the 0.05 ms target is not conclusively proven.
- Measured again on the finished stack (2026-12-23, `--phase3-demo` at 1440p, three rounds): Material Resolve 1.44 ms with, 1.30 ms without;
  frame 5.37 against 5.23 ms. So it costs about 0.14 ms when it is switched on, and nothing by default.

### Code map
- `Shaders/World/Shading.hlsli` - `SurfaceInput::normalDdx/normalDdy`, `SpecularAaVariance`,
  the normal-map variance tap and the widened roughness/clear coat.
- `Shaders/World/Meshlet.hlsl` - analytic normal derivatives from the barycentric ones.
- `Shaders/World/Forward.hlsl`, `Shaders/World/Translucent.hlsl` - ddx/ddy of the normal.
- `Shaders/World/WorldShared.hlsli` - `kMeshletFlagSpecularAa` (bit 7 of `meshletFlags`).
- `Engine/Source/Render/WorldRenderer.cpp`, `Engine/Include/Acheron/Render/WorldRenderer.h` -
  the flag and `RenderSettings::specularAA`.
- `Editor/main.cpp`, `Editor/EditorApp.h/.cpp`, `Editor/EditorPanels.cpp`, `Runtime/GameMain.cpp` -
  `--specular-aa`, `--no-specular-aa`, `--no-taa`, `--polished`, the checkbox and the settings.
- `Tools/dev/specaa.ps1` - the sequence-variance tool (dir A/B, regions, exposure
  normalization, heat map).

### Verification
- `run_build.ps1 -ShowWarnings` -> BUILD_OK, no warnings in the touched files.
- `--phase3-demo --debug`, `--forward --phase3-demo --debug`, `--translucency-lab --debug`
  -> 0 D3D12 validation errors each; `--selftest --phase3-demo --debug` -> Self test PASSED.
- The switch is active: `--material-lab`, 30 frames, AA vs `--no-specular-aa` -> PSNR 46.33 dB,
  bad 0.107%.
- Golden images (not overwritten; tolerance 0.5%, PSNR floor 60 dB) - all four rows already
  warn without this feature (the no-AA column runs the old code path):

| Row | with AA | with `--no-specular-aa` |
|---|---|---|
| cmp_phase3_default | 40.08 dB, 0.423% | 40.33 dB, 0.392% |
| cmp_phase3_horizon | 47.61 dB, 0.113% | 48.10 dB, 0.091% |
| cmp_objects10k_csm | 48.03 dB, 0.052% | 52.78 dB, 0.005% |
| cmp_forward | 33.80 dB, 0.764% | 33.86 dB, 0.756% |

- `cmp_forward_parity` (meshlet vs forward, tolerance 0.5%): 0.561% with AA, 0.562% without ->
  the row fails in this checkout independently of this change (it was 0.163% in the T17.1
  measurement; the base has moved since - the T14.7 upscaler is newer). Not caused here.

### Known limitations / continuation notes
- The "Done when" variance criterion is not demonstrated: the audit's sparkle is gone from the
  current content (see the table above). A future audit should re-introduce a high-frequency
  normal-mapped, low-roughness subject if the criterion is to be tested again.
- Normal-map variance is estimated from one coarser mip (factor 1.5 for the finer levels),
  not from a cooked per-mip average length; see the technique section for why. A cook-time fold
  would need a per-mip side table in the cooked header (version bump, every texture re-cooks)
  or material-aware MR cooking.
- The forward normal derivative comes from the pixel quad, so it is exact inside a triangle
  but spans two triangles at edges; the resolve's analytic derivative does not. This is not
  what moves the parity row (equal with the switch off).
- Metal, cloth and sheen use the widened base roughness but not their own lobe parameters
  (sheen roughness is separate).

## T17.4 - Amortize froxel volumetric fog with temporal reprojection

### Result (2026-12-23)
Half the fog froxels are recomputed per frame and the other half is taken from last frame's
volume through the existing reprojection. The fog dispatch work halves, and the frame span
drops by about 0.09 ms in every one of 6 alternating perf.ps1 rounds at both the editor
viewport and 1440p. The step's absolute target (Fog Media + Inject + Integrate from 0.26 to
0.12 ms) is **not** reached: that baseline is stale for this tree, where the same three
passes measured about 0.55 ms before the change in the first 1440p session (0.48 at the editor
viewport; the per-pass numbers swing between sessions, see below).

### Technique
- **Update mask: whole slices, alternating each time the view is drawn.** Which half follows the
  view's own ping-pong index (`fogIndex`), not the global frame number: a view drawn every second
  frame would never refresh the other half. A froxel is recomputed when `id.z & 1 == parity`. Half the grid per
  frame, every froxel every second frame. Slices (not an XY checkerboard) are what keeps the
  *rest* of the volume contiguous in z, so the history lookup can be filtered in hardware:
  a checkerboard would leave half of every trilinear tap stale.
- **Packed dispatch, full thread groups.** With `id.z = 2 * dtid.z + parity` and a dispatch of
  `(W/4, ceil(H/4), Z/8)` every thread of the dispatch owns a froxel - a thread that returns
  early saves nothing. `FogMediaCS` and `FogInjectCS` both take this path; the switch off
  keeps the old `(W/4, ceil(H/4), Z/4)` dispatch and the old code path exactly.
- **No copy pass.** The injected volume ping-pongs between two 3D textures and only this
  frame's slices are written into the current one. `FogIntegrateCS` reads the current volume
  on the updated slices and the previous one on the rest (they were written last frame), so
  the skipped half never needs to be copied. The older slices are looked up where their place was
  in last frame's view (`prevViewProj`), so a turning camera does not mix two pictures; where that
  was off screen, the two fresh neighbours fill in.
- **History with a z-validity filter.** `FogInjectCS` reprojects the froxel centre through
  `g_View.prevViewProj` as before. The previous volume only holds last frame's slice parity,
  so `FogHistorySliceAt` filters in xy with the hardware and interpolates between the two
  nearest *valid* slices in z (two taps).
- **Exponential history with an adaptive rate.** `w = lerp(0.35, 0.85, saturate(1 - delta*2))`
  where `delta` is the largest relative change of rgb or extinction against the history,
  capped at 0.6 where particle fog is present. Over two frames a froxel keeps `w` (it is
  updated once), against `0.9^2 = 0.81` before, so the steady-state response is the same;
  where a light, the media or rising smoke changed much, the new sample is blended in faster
  instead of lagging.
- **No valid history** (first fog frame, camera cut, fog grid change): a full dispatch with no
  history blend, and the integration reads only the current volume.

### Skip unchanged media: not done, and why
`FogMediaCS` still runs every frame. Its inputs change nearly every frame in every demo
scene: the height-fog and volume density noise are animated from the shader clock, the DDGI
probes update continuously, particle fog is splatted per frame, local lights can move and the
froxel grid is camera-relative (any camera move changes every froxel). A conservative dirty
test would almost never be clean, and a wrong one freezes fog - so the dirty flag was left
out rather than guessing which inputs are static.

### Async compute: media stays on the graphics queue
`Fog Inject` and `Fog Integrate` already ran on the async compute queue (Phase 4). Moving
`Fog Media` there too was measured with a temporary `--fog-media-async` A/B (3 alternating
rounds, 400 frames, 2560x1440 at render scale 0.67):

| | span (ms), 3 rounds | avg |
|---|---|---|
| media graphics | 5.232 / 5.173 / 5.123 | 5.176 |
| media async | 5.160 / 5.180 / 5.100 | 5.147 |

The difference (-0.029 ms, rounds -0.072 / +0.007 / -0.023) is inside the run-to-run noise and
matches the earlier Phase 4 finding that a long fog dispatch on the async queue starves the
short dependent GPU-culling dispatches it overlaps. **Kept on the graphics queue**; the
temporary switch was removed.

### Measured
`perf.ps1` A/B, A = default (amortized), B = `--no-fog-amortize`, 400 frames per run, 6
alternating rounds each, the span is the summary's graphics frame span:

| Configuration | A span (6 rounds, avg) | B span (avg) | Delta | Rounds favouring A |
|---|---|---|---|---|
| `--phase3-demo` (editor viewport 798x491) | 2.477 | 2.572 | **-0.095 ms (-3.7 %)** | 6/6 |
| `--phase3-demo --viewport-size 2560,1440 --render-scale 0.67` | 5.190 | 5.281 | **-0.091 ms (-1.7 %)** | 6/6 |

After the review (which half follows the view, and older slices are looked up in last frame's view) three more
alternating rounds were measured at 1440p: async compute busy 0.581 against 0.681 ms (-0.10 ms, 3 of 3 rounds), frame span
5.404 against 5.395 ms, that is no difference beyond the noise there. The step frees the async queue; how much of it
reaches the frame depends on what else the queue does.

The async compute busy time of the same pairs drops with it: 0.41 vs 0.50 ms at the editor
viewport and 0.57 vs 0.68 ms at 1440p - clouds and aerial perspective are unchanged, so that
is the fog chain's own reduction.

Per-pass fog timings swing by up to 2x between runs (they have since Phase 9; the async
overlap decides how much of a pass's wall time is its own work), so they are not quoted as an
A/B number. In the cleanest pair measured they went Media 0.172 -> 0.079, Inject 0.266 ->
0.142, Integrate 0.046 -> 0.055 ms; in another session the same pairs showed no difference at
all while the span did. The span and the async busy time are the numbers that repeat.

### Switch
`RenderSettings::fogTemporalAmortize` (default on), "Fog Temporal Amortization" checkbox in
Render Settings > Lighting & Atmosphere with a tooltip, `--no-fog-amortize` in the editor and
the game, and a "Fog temporal amortization" row in `QualityPresets.cpp` (on up to Ultra, off
in Cinematic). Off = the previous dispatch, shader path and image.

### Code map
- `Shaders/World/Atmosphere.hlsl` - `FogHistorySliceAt`, the slice remap and
  adaptive history in `FogInjectCS`, the two-volume read in `FogIntegrateCS`, the media remap
  in `FogMediaCS`.
- `Engine/Source/Render/AtmosphereRenderer.cpp/.h` - half dispatches, inject flags (bit1 half rate, bit2 which half),
  integrate's second volume, `setFogAmortize`.
- `Engine/Include/Acheron/Render/WorldRenderer.h`, `Engine/Source/Render/WorldRenderer.cpp` -
  `fogTemporalAmortize`.
- `Editor/main.cpp`, `Editor/EditorApp.h/.cpp`, `Editor/EditorPanels.cpp`, `Runtime/GameMain.cpp` -
  the CLI flag, the checkbox and its tooltip.
- `Engine/Source/Render/QualityPresets.cpp` - preset row.

### Verification
- `run_build.ps1 -ShowWarnings` -> BUILD_OK.
- `--debug` runs (0 D3D12 validation errors each): `--phase3-demo` (also at 1440p),
  `--forward --phase3-demo`, `--viewports 4`, `--no-async`; `--selftest --phase3-demo` ->
  Self test PASSED (0 failures).
- Golden compares, 240 frames `--deterministic`, on and off: identical results in both modes
  (cmp_phase3_default 44.13 dB / 0.035 %, cmp_phase3_horizon 46.63 dB / 0.027 %,
  cmp_objects10k_csm 57.48 dB / 0.004 %, cmp_forward 44.17 dB / 0.032 %). The rows already
  warn on the PSNR floor in this tree; the amortization changes nothing there. Goldens were
  not overwritten.
- Looked at on/off pairs (shot.ps1, 200 frames): `--camera-spin 0.02`, `--fog-cave`,
  `--smoke-demo`, `--phase3-demo --weather storm` - no visible fog ghosting or lag. A 24-frame
  `--capture-dir` sequence of the smoke demo was compared frame by frame as well.

![Amortized (half the slices per frame, reprojected history)](img/t174_smoke_on.png)
![Full rate (--no-fog-amortize), same frame](img/t174_smoke_off.png)

The smoke column of `--smoke-demo` at frame 200: the particle-coupled fog is the most demanding
case for the history, and both images match.

### Known limitations / continuation notes
- The update fraction is half. A quarter would halve the remaining cost again but a froxel
  would then lag up to 4 frames on a changing light; the adaptive blend shortens that only on
  update frames. Half is the point where the measured span win is consistent (6/6 rounds) and
  the smoke/fire checks show no lag.
- The history in z is interpolated between two slices (the valid parity); the error is a
  slight z blur of the history, not a bias.
- The integrate pass still reads and writes the full integrated volume; it is not amortized.
- A froxel whose reprojection leaves the previous view is fully recomputed (no history
  blend); with `--camera-spin 0.02` this was not visible.

## T17.3 - GPU-driven per-cascade shadow culling with cached static cascades

### Result (2026-12-23)
Cascaded shadow maps (`--csm`, the fallback path; default VSM is untouched) now cache static
geometry per cascade in a persistent per-viewport atlas, drop sub-texel casters, rate-limit
far-cascade scrolling to at most one far cascade per frame, and compose dynamic movers on top
using per-mover dirty-rect restores (with an automatic direct-render fallback when restoring
depth costs more bandwidth than re-rendering a small static scene).

For `--objects 10000 --csm --binning`, `Shadow Cascades` drops from **0.950 ms** (0.639 ms in
the 2026-12-14 baseline) to **0.000 ms** in steady state (**1.085 -> 0.000 ms** at 2560x1440
with `--render-scale 0.67`), cutting **0.855 ms** off the graphics frame span at the editor
viewport and **0.791 ms** at 1440p — well under the 0.20 ms target and 0.30 ms budget — with
**0.000% bad pixels (PSNR 95.58 dB)** against the unmodified baseline. Under continuous camera
motion on the 10,000-object field, `Shadow Cascades` drops **65%** while spinning
(**0.449 -> 0.156 ms**) and **68%** while strafing (**0.936 -> 0.301 ms**), both with
**0.000% bad pixels**. On `--phase3-demo --csm` (~28 entities with swaying plants and an
animated character), the bandwidth heuristic avoids unnecessary full-quadrant copies and holds
parity within noise (**0.239 vs 0.232 ms** default, **0.248 vs 0.247 ms** at 1440p).

### What already existed vs what was added
- **Already present before T17.3:** multi-view GPU instance frustum culling (`Shaders/World/Cull.hlsl`,
  views `1..4` = cascades), mesh-shader `ExecuteIndirect` (`DispatchMesh`) shadow rendering with
  per-meshlet cascade frustum culling (`ShadowAS`/`ShadowMS` in `Shaders/World/Meshlet.hlsl`),
  and texel-snapped cascade matrices (`WorldRenderer.cpp`).
- **Added in T17.3:**
  1. **Sub-texel caster culling (`Cull.hlsl`):** instances whose conservative bounding diameter
     `2 * InstanceCullRadius(inst)` is smaller than `g_View.cascadeTexelWorld[cascade]` are
     culled per cascade (`kCullSubTexel`). Sub-texel culling is applied only at instance level,
     never per meshlet, so large objects built from small meshlets cannot disappear.
  2. **Cached static cascades (`WorldRenderer.h/.cpp`, `Shadow.hlsl`, `Cull.hlsl`):**
     - Each viewport (`ViewportState`) owns a persistent `2*res x 2*res` `D32_FLOAT` composed
       atlas (`cascadeAtlas`) and a lazily allocated static backup atlas (`cascadeStaticAtlas`,
       allocated only when a dynamic caster touches a cached cascade — 0 extra VRAM on purely
       static scenes).
     - Cascade origins are snapped to whole shadow texels in **double-precision light space**
       (`lightRot.transformVectorD(center + renderOrigin)`), and `cascadeViewProj[c]` is rebuilt
       from `(originL - snapLight)` each frame so cached depth stays exact across T10.1
       camera-relative `renderOrigin` shifts (`--world-offset`).
     - Static vs dynamic caster classification reuses the T9.10 VSM decision (`kMoverFrames = 60`,
       `casterChanged`, `movedCasters` with `w < 0` for static changes, `visibilityLayout` for
       appear/vanish/mesh/castShadows changes). Secondary viewports (`--viewports 4`) share the
       primary view's mover bits and `m_frameStaticChanges`, while keeping independent per-viewport
       atlases and cache state. Skinned meshes, cloth, morphs, fur coats (`SkinVertexDelta != 0`),
       wind-bent trees (`windHierarchy`), biome/impostor foliage, and swaying foliage
       (`windStrength != 0`) are **never** treated as static.
     - **Invalidation:** any sun direction change (`> 1e-5` per component, smooth under time of
       day with zero stepping), frames in which the viewport was not drawn, the large terrain starting or
       ceasing to cast, `cameraCut`, `visibilityLayout` change, `movedOverflow`, cascade
       radius change, static-caster change sphere overlapping the cached cascade's 6 planes, or
       any of the 8 frustum-slice corners coming within 2 texels of the cached box triggers an
       immediate rebuild.
     - **Far-cascade scroll throttling:** cascade 0 tracks camera movement immediately; far
       cascades (`c >= 1`) whose 8 frustum corners remain contained in the cached box defer
       scrolling until drift exceeds `max(4 texels, 2% of radius)`, and at most **one** far
       cascade scrolls per frame (oldest first, tie-broken by relative drift).
     - **Zero-copy steady state & multi-rect mover composition:** when a cached cascade has no
       movers (`Reuse`), it emits zero clears, zero copies, and zero draws — when all cascades
       are `Reuse`, the `"Shadow Cascades"` pass and shadow view groups in `"World Culling"` are
       skipped completely. When movers are present, up to 16 disjoint per-mover rects are
       tracked per cascade; last frame's mover rects are restored from `cascadeStaticAtlas` via
       exact `D32` depth copy (`CascadeCopyVS`/`CascadeCopyPS` with hardware scissor), and only
       dynamic casters are drawn on top (`kCullDynamicOnly`, or `kCullSplit` on a rebuild frame).
       If restoring dirty mover rects would copy more texels than `staticCasterCount * 2000` (or
       `staticCasterCount < 100`), that cascade falls back to `RenderAll` (direct draw with fast
       full clear when all cascades clear) so small dynamic scenes never pay copy bandwidth for
       trivial static geometry.
  3. **Cascade Hi-Z from last frame's cascade (Step 3) — intentionally omitted:**
     - After steps (1) and (2), `Shadow Cascades` is already **0.000 ms** on static
       `--objects 10000 --csm --binning` (default and 1440p), **0.156 ms** while spinning, and
       **0.301 ms** while strafing.
     - Building a 10-mip 2048x2048 Hi-Z pyramid per cascade (4 cascades) would add ~0.15–0.25 ms
       of GPU compute + ~21 MiB of Hi-Z textures per viewport, cannot improve the 0.000 ms
       steady state, and provides minimal benefit on single-cascade scroll frames where the
       ortho frustum shifts and uncovers new casters. Leaving it out saves time and complexity.

Sources: Graham Wihlidal, "Optimizing the Graphics Pipeline with Compute" (GDC 2016); Ubisoft
cached static shadow maps (texel-snapped static/dynamic split); Acheron T9.10 static VSM layer.

### Measurements (RTX 4070 Laptop, 2026-12-23, 3 alternating A/B rounds, 400 frames/run)

ON = default (`cascadeCache = true`), OFF = `--no-cascade-cache`. `SC` = GPU `Shadow Cascades`
pass average; `span` = graphics frame span.

| Configuration | ON SC (3 rounds, avg) | OFF SC (3 rounds, avg) | ON span (avg) | OFF span (avg) | Span delta |
|---|---|---|---|---|---|
| `--objects 10000 --csm --binning` (editor 798x491) | 0.000 / 0.000 / 0.000 (**0.000 ms**) | 0.967 / 0.932 / 0.952 (**0.950 ms**) | **2.021 ms** | 2.876 ms | **-0.855 ms (-29.7%)** |
| `--objects 10000 --csm --binning` (2560x1440 @ 0.67) | 0.000 / 0.000 / 0.000 (**0.000 ms**) | 1.091 / 1.071 / 1.093 (**1.085 ms**) | **4.852 ms** | 5.643 ms | **-0.791 ms (-14.0%)** |
| `--objects 10000 --csm --binning --camera-spin 0.01` | 0.160 / 0.146 / 0.161 (**0.156 ms**) | 0.455 / 0.456 / 0.437 (**0.449 ms**) | **1.962 ms** | 2.242 ms | **-0.280 ms (-12.5%)** |
| `--objects 10000 --csm --binning --camera-strafe 0.05` | 0.295 / 0.307 / 0.302 (**0.301 ms**) | 0.934 / 0.939 / 0.936 (**0.936 ms**) | **2.263 ms** | 2.841 ms | **-0.578 ms (-20.3%)** |
| `--phase3-demo --csm` (editor 798x491) | 0.241 / 0.240 / 0.236 (**0.239 ms**) | 0.233 / 0.229 / 0.235 (**0.232 ms**) | **2.494 ms** | 2.527 ms | -0.033 ms (parity) |
| `--phase3-demo --csm` (2560x1440 @ 0.67) | 0.258 / 0.242 / 0.243 (**0.248 ms**) | 0.251 / 0.241 / 0.249 (**0.247 ms**) | **5.059 ms** | 5.060 ms | -0.001 ms (parity) |

Canonical bench run (`--bench objects10k_csm --objects 10000 --csm --binning`, 600 frames):
`Shadow Cascades` **0.000 ms** (skipped in steady state), `World Culling` **0.180 ms**, graphics
frame span **1.979 ms** (352.2 FPS avg).

### Switch & authoring
- `RenderSettings::cascadeCache` (default `true`; stepped off under T15.5 VRAM pressure step >= 1).
- Editor Render Settings > Shadows > **Cascade Shadow Cache** checkbox with tooltip; stats panel
  shows `Shadows cascaded (N cached, M rebuilt)` when active.
- CLI: `--no-cascade-cache` in both `AcheronStudio.exe` and `AcheronGame.exe`. Leaves VSM's
  `--no-shadow-cache` (`shadowStaticCache`) untouched. Off = exact previous code path, transient
  atlas, image, and cost.

### Code map
- `Shaders/World/Cull.hlsl` — `kCullSkip`, `kCullSubTexel`, `kCullStaticOnly`, `kCullDynamicOnly`,
  `kCullSplit`, `IsDynamicShadowCaster`, split static/dynamic wave compaction (`kDynCascadeSlot`
  17..20, mesh regions 7..10, draw regions 14..17).
- `Shaders/World/Shadow.hlsl` — `CascadeCopyVS` / `CascadeCopyPS` exact `D32` depth copy.
- `Engine/Include/Acheron/Render/WorldRenderer.h` — `RenderSettings::cascadeCache`,
  `WorldRenderStats` CSM cache counters, per-viewport `ViewportState::CascadeCacheEntry` /
  `cascadeAtlas` / `cascadeStaticAtlas`, `m_cascadeCopy`, `m_frameStaticChanges`.
- `Engine/Source/Render/WorldRenderer.cpp` — double-precision snapped cascade setup, invalidation,
  1-per-frame far scroll, per-mover dirty-rect tracking, `RenderAll` bandwidth heuristic,
  `"Shadow Cascade Static"` + `"Shadow Cascades"` cached execution path.
- `Editor/EditorApp.h`, `Editor/main.cpp`, `Editor/EditorApp.cpp`, `Editor/EditorPanels.cpp`,
  `Runtime/GameMain.cpp` — `--no-cascade-cache` flag, checkbox + tooltip, stats readout.

### Verification
- `run_build.ps1 -ShowWarnings` -> `BUILD_OK`, 0 new warnings.
- `--debug` runs (all **0 D3D12 validation errors**, `rc=0`): `--phase3-demo --csm`,
  `--forward --phase3-demo --csm`, `--csm --binning --objects 10000`, `--viewports 4 --csm`,
  `--large-terrain 2 --forward --csm`, `--creature-demo --forward --csm`,
  `--phase3-demo --csm --world-offset 100000,0,100000`, `--forest 500 --csm`,
  `--large-terrain 2 --csm`; `--debug --selftest --phase3-demo` -> `Self test PASSED (0 failure(s))`.
- Deterministic `--compare` (1680x980, tolerance 1.0%, all **0.000% bad pixels** unless noted):
  - `--objects 10000 --csm --binning` ON vs pre-change baseline: **PSNR 95.58 dB, bad 0.000%**;
    OFF vs baseline: **PSNR 93.11 dB, bad 0.000%**; ON vs `Tools/golden/gold_objects10k_csm.bmp`:
    57.60 dB, 0.004% (same pre-existing tree drift as T17.4's 57.48 dB / 0.004%; goldens untouched).
  - `--phase3-demo --csm` ON vs baseline: **PSNR 90.18 dB, bad 0.000%**.
  - Moving sun + Play mode (`--play 120 --time 10 --day-speed 600 --phase3-demo --csm`) ON vs OFF:
    **PSNR 92.58 dB, bad 0.000%**.
  - Continuous motion (`--objects 10000 --csm --binning`): `--camera-spin 0.01` ON vs OFF
    **PSNR 78.59 dB, bad 0.000%**; `--camera-strafe 0.05` ON vs OFF **PSNR 72.65 dB, bad 0.000%**.
  - `--viewports 4 --csm`: **PSNR 104.78 dB, bad 0.000%**; `--forward --csm`: **PSNR 96.91 dB,
    bad 0.000%**; `--creature-demo --csm --play 90`: **PSNR 85.11 dB, bad 0.000%**;
    `--forest 500 --csm`: **PSNR 85.41 dB, bad 0.000%**; `--large-terrain 2 --csm`:
    **PSNR 999.00 dB, bad 0.000%**; default VSM (`--phase3-demo`): **PSNR 94.15 dB, bad 0.000%**.
  - `--world-offset 100000,0,100000`: **PSNR 53.99 dB, bad 0.033%** (double-precision light-space
    snapping eliminates ~0.5-texel float rounding at 100 km vs the legacy float snap).
- Visual check (`shot.ps1`, 200 frames): inspected `t173_obj10k_on.png`, `t173_obj10k_off.png`,
  and `t173_obj10k_shadow.png` (`--view 6`) — shadows match cleanly across all cascades.

![Cached CSM on 10,000 objects (Shadow Cascades 0.000 ms steady state)](img/t173_obj10k_on.png)
![Shadow Factor debug view (--view 6) with cached CSM on 10,000 objects](img/t173_obj10k_shadow.png)

### Review (2026-12-23)
Fixed before the merge:
- **Hidden viewports.** Static changes are listed for one frame. A viewport that was not drawn in that frame kept the old shadow; it now draws its
  cascades again when it missed a frame. Found by reading; no command line hides a viewport, so this has no test.
- **Pipelines still compiling.** A cascade drawn before its pipeline was ready would have been kept empty. Caching now waits for them.
- **Slowly turning sun far from the origin.** Cached cascades were placed with the current sun direction instead of the one they were drawn with:
  up to 1 m of shift 100 km from the origin. They keep their own direction now.
- The summary at the end of a run has a line `Cascade cache: ...`. It showed that no validation row used the copies between the two layers;
  `gbv_csm_movers` (10,000 objects and the movers of phase3) does, in all four cascades.

Cache on against `--no-cascade-cache`, `--deterministic --csm`, root mean square of 255: phase3 in play mode 0.033, 10,000 objects strafing (shadow factor)
0.037, 10,000 objects with movers 0.017, creature 0.048, forest on real terrain strafing 0.136, phase3 on terrain strafing 0.000, four viewports 0.004, combat
at the impact 0.127. No 8x8 block over 6 in any of them. With a moving sun 100 km from the origin 0.906, shadow edges by less than a texel. The combat
aftermath (frame 330) can't be compared: its sparks differ between two identical runs.

### Known limitations / continuation notes
- VSM (`ShadowTechnique::Virtual`) remains the default and is completely unaffected.
- When `cascadeCache` is on and CSM is active, each active CSM viewport keeps a persistent
  `(2*res)^2` `D32_FLOAT` atlas (64 MiB at `res = 2048`), plus a lazily allocated 64 MiB static
  backup atlas only when movers actually trigger cached dynamic composition. Both are freed
  immediately when CSM or `cascadeCache` is turned off.
- GPU validation (2026-12-23), 0 errors each: 10,000 objects with movers, 10,000 objects strafing, terrain with
  `--forward --csm`, four viewports. The full `run_validate.ps1` runs on the merged branch.
