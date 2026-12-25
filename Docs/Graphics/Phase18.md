# Phase 18 — Audit round 2

Doc for the steps proposed by the second self-audit from the screenshots and per-pass GPU
timings in the round-2 audit. The audit's central complaint was that some per-pass numbers
are physically implausible (Geometry Coverage 0.193 ms for a wave-reduced 64x32 dispatch,
0.004 ms in the next view; Aerial Perspective 0.017–0.120 ms for a resolution-independent
LUT), so every perf decision that reads them rests on sand.

## T18.2 — Separate barrier and queue-wait time from per-pass GPU timer attribution

### Technique

A pass timer is a `[begin, end]` timestamp pair around the pass. Everything the GPU does
between two passes that is not the pass itself used to land inside one of the neighbours:

- the barriers recorded before a pass (state transitions, aliasing, UAV flushes) and the
  barriers a pass leaves pending when it returns (the render graph flushes them after the
  pass),
- the epilogue barriers at the end of a batch,
- the queue-level fence wait before a batch (`ID3D12CommandQueue::Wait`) that makes a
  graphics batch wait for async compute, or the compute batch wait for graphics.

The last one is what makes an async pass swing: the wait is spent on the async queue
between two batches, and before T18.2 it was invisible (a gap between pass timestamps) or,
when a barrier drain landed inside a pass's timestamp pair, charged to that pass. The first
two were charged to the pass that precedes or follows them.

T18.2 adds a third kind of profiler scope next to the pass scopes, and the render graph
attributes all barrier and wait time of a batch to it:

- `GpuProfiler` scopes now have a kind (`GpuScopeKind::Work` / `Barrier`). A work scope is one
  timestamp pair, as before. A barrier scope is **multi-segment**: each segment is its own
  timestamp pair and the reported duration is the sum of the segments (`GpuProfiler.h`).
  One named result per batch (`Barriers <batch>`) can therefore hold many drains without
  turning into many log lines, and the result still fits one bench JSON key.
- In `RenderGraph::record` every recorded batch reserves one barrier scope, then brackets
  its barrier sets with segments: after the previous pass, before/after the next pass's
  barriers, and around the epilogue. The pass timer now ends *before* the trailing
  `flushBarriers()` and starts *after* the pass's own barriers, so a pass reports its work
  only.
- The wait between two batches on the same queue is timed across command lists: the first
  segment of a batch's barrier scope begins at the end of the previous same-queue batch's
  list (before the GPU fence wait) and ends at the start of the waiting batch's list. The
  segment is reserved serially before the parallel recording of the batches, so the two
  timestamps can be written by two different recording threads without ordering problems.
- `GpuProfiler` reports three totals per queue: `queueTimeMs` (all accounted depth-0 time,
  passes + barriers), `queueWorkMs` (passes only) and `queueBarrierMs` (barrier/wait). The
  `--frames` summary keeps its existing fields and appends `barriers: graphics A ms,
  async wait B ms`; the async number is the overlap-aware busy time (pass work), with its
  waits reported separately because they are spent waiting for graphics. The bench JSON's
  `asyncComputeMs` stores the same busy time. The per-pass list marks barrier lines with
  `(barrier/wait)`.
- The bench JSON gets the barrier scopes as ordinary pass entries (`Barriers 3|gfx`), so
  `bench.ps1` and the `BENCH_REGRESSIONS` ranking use the corrected pass numbers without a
  new code path.

### Measurements

RTX 4070 Laptop, one machine and day. The audit views run `--frames 240 --deterministic`
(the four `audit_*` rows of the audit); the per-pass means come from
`--bench` runs (600 frames, 30 warm-up) via the JSON. "Before" = the pre-change build of
this checkout (cached bench JSONs, same HEAD), "after" = this change. The image is
unchanged (see Verification), so a pass delta is timing attribution only.

Per-pass means, mean/p95 in ms:

| view | Geometry Coverage | Aerial Perspective | Forward Opaque | frame span |
|---|---|---|---|---|
| phase3_default | 0.0060/0.0061 → 0.0066/0.0061 | 0.0269/0.0328 → 0.0262/0.0317 | – | 2.458 → 2.473 |
| phase3_horizon | 0.0048/0.0061 → 0.0046/0.0051 | 0.0239/0.0317 → 0.0234/0.0307 | – | 2.217 → 2.151 |
| objects10k_csm | 0.0046/0.0061 → 0.0045/0.0051 | 0.0255/0.0604 → 0.0241/0.0256 | – | 2.383 → 2.345 |
| forward | – | 0.0231/0.0328 → 0.0222/0.0328 | 0.4603/0.5775 → 0.4570/0.5704 | 1.778 → 1.751 |

Geometry Coverage reports 0.004–0.007 ms in every audit view that has it (acceptance: below
0.02 ms; the forward view has no Geometry Coverage pass), so the audit's 0.193 ms outlier
does not reproduce on this build, before or after the change; it can no longer pick up
barrier time either. Aerial Perspective's p95 in the objects view drops from 0.060 to
0.026 ms: the 7x swing lived in the tail, not the mean.

Barrier/wait totals per batch (bench mean, ms), after the change:

| view | graphics barriers | async wait (overlapped) | async pass work |
|---|---|---|---|
| phase3_default | 0.054 | 0.648 | 0.491 |
| phase3_horizon | 0.040 | 0.523 | 0.462 |
| objects10k_csm | 0.026 | 1.140 | 0.325 |
| forward | 0.383 | 1.040 | 0.270 |

The async wait is the compute queue waiting for graphics (`Barriers #3`, 0.5–1.1 ms per
frame): overlap, not cost, which is why it is reported next to the async busy time instead
of inside it. The largest graphics-side wait is the forward view's `Barriers #5`
(0.373 ms): graphics waiting for the cloud/fog compute batch.

Pass-sum check (`bench.ps1` means, barrier scopes included in the pass sum):

| view | graphics pass sum | graphics busy | mismatch |
|---|---|---|---|
| phase3_default | 2.384 | 2.452 | 2.8% |
| phase3_horizon | 2.030 | 2.131 | 4.8% |
| objects10k_csm | 2.239 | 2.329 | 3.9% |
| forward | 1.765 | 1.743 | 1.3% |

(acceptance: within 5%.) The remaining mismatch is the pre-existing mean-of-passes vs
mean-of-frames difference (a pass that is absent in some frames contributes less to the sum
of means than to the frame average); per frame the barrier scopes are the only depth-0
scopes between passes, so the accounting is exact up to dropped scopes.

Forward Opaque: 0.4603 → 0.4570 ms, unchanged within noise (committed baseline 0.1465 from
2026-12-14). The timer split did not move the pass, so the regression is real, not an
attribution artifact.

### CLI / switch

No `RenderSettings` flag and no CLI option: this changes what the GPU timer measures, not
what is rendered. The image is identical (verified with `--deterministic --compare` against
the committed golden BMPs). The barrier scopes cost timestamp queries only, and
`GpuProfiler` fails safe when a frame's query budget is spent (the timing is skipped, the
pass still runs).

### Cost

Budget 0.05 ms. `perf.ps1` (3 rounds, 400 frames) after the change: A `--phase3-demo
--deterministic` span 2.487 / 2.463 / 2.495 ms, B `--objects 10000 --csm --binning
--deterministic` 2.404 / 2.416 / 2.429 ms. The pre-change bench spans of the same views
were 2.458 ms (A) and 2.383 ms (B): +0.024 / +0.034 ms, inside the ±5% run-to-run noise
`perf.ps1` documents and under the 0.05 ms budget. The extra work is one timestamp pair
per barrier set plus one per batch on top of the pass timers.

### Code map

- `Engine/Include/Acheron/Gfx/GpuProfiler.h`, `Engine/Source/Gfx/GpuProfiler.cpp` — scope
  kinds, multi-segment barrier scopes, work/barrier totals.
- `Engine/Include/Acheron/Gfx/RenderGraph.h`, `Engine/Source/Gfx/RenderGraph.cpp` — barrier
  scope reservation, segments around barriers/epilogue, cross-batch wait segments, pass
  timer ends before the trailing flush.
- `Editor/EditorApp.h`, `Editor/EditorApp.cpp` — summary line, async busy from
  `queueWorkMs`, barrier list marker.
- `Editor/EditorPanels.cpp` — profiler panel shows async work + wait.

### Verification

- `run_build.ps1 -ShowWarnings` → `BUILD_OK`, no warnings.
- Debug-layer runs (`--debug`), 0 D3D12 validation errors each: `--phase3-demo` (60),
  `--no-async --phase3-demo` (60), `--viewports 4 --phase3-demo` (40), `--forward
  --phase3-demo` (60), `--csm --binning --objects 10000` (60).
- `--frames 120 --debug --selftest --phase3-demo` → `Self test PASSED (0 failure(s))`, rc 0.
- Image identical: the four golden compares of `validate.ps1` (240 deterministic frames,
  `--screenshot` + `--compare Tools/golden/gold_<view>.bmp`) pass with rc 0 and 0 validation
  errors: PSNR 67.32 dB (default), 69.06 dB (horizon), 64.94 dB (objects10k_csm), 68.44 dB
  (forward), bad pixels 0.000% each.
- Bench rerun of the four GPU benches followed by `bench.ps1 -NoRun`: the barrier scopes
  appear as new pass entries, which `bench.ps1` treats as "new pass: not a regression". The
  listed `BENCH_REGRESSIONS` are all pre-existing against the 2026-12-14 baseline (frame
  span +50–66% on most views, Forward Opaque +212%, Material Resolve +98%, and the
  pre-change cold-start time-to-first-frame). The cold-start bench was not rerun (its JSON
  is pre-change); this change does not touch the cold-start path.

### Known limitations

- A queue's first batch in a frame has nothing before it, so its initial fence wait is not
  timed (there is no earlier timestamp on that queue to subtract). Later batches do.
- The barrier scope sums the segments of one batch; a timeline view (which segment was
  long) is not preserved, only the total.
- Multi-viewport runs allocate several scopes per pass; with the 256-scope default query
  budget the profiler drops the later timings of very large frames (fail-safe, documented
  by `GpuProfiler`).
- The graphics busy total now includes barrier/wait time and so approaches the frame span;
  `queueWorkMs` is the pure pass cost.

### Continuation notes

- The async wait (`Barriers #3`, 0.5–1.1 ms) is the visible driver of the async split: the
  compute queue is idle while graphics finishes visibility and shadows, so async work only
  overlaps the tail of the frame. Shortening that dependency is the next perf lever, not
  the LUT passes.
- A per-segment breakdown (which barrier set was expensive) would need the segment list in
  the bench JSON; today only the per-batch sum is reported.

## T18.3 First start: compiling on all cores, shipping compiled shaders

A start that finds no compiled shaders took 83 s, 70 s of it compiling 235 pipelines one after another on the main thread. It now takes 11 to 14 s, and there is no long frame after it.

### What changed

- **Start-up pipelines go to workers.** Until the first frame is submitted, `PipelineCache::create*` puts the pipeline in a queue that all cores but two work on, and returns. `get()` waits for the one pipeline that is asked for, and moves it to the front if nobody has begun it. After the first frame everything is as before.
- **Known pipelines too.** What `pso_cache.bin` lists is made by the warm-up (T6.4), now on all cores but two. The main thread no longer waits for it while the renderer is constructed.
- **Material graphs together.** `WorldRenderer::prepareGraphMaterials` starts all graphs of the loaded materials before the first frame. They used to be compiled one by one inside it, 3 s each.
- **A shader is compiled once.** If two pipelines want the same shader at the same time, the second waits for the first. Source files are hashed once per start and not once per shader.
- **The cache can move.** Dependencies are stored relative to the shader folder. *Package Standalone Game* writes the pipeline list and the compiled shaders of all its pipelines (10 MiB) into the game's `ShaderCache`, and the game reads its cache from there, wherever it is started from.
- **The window stays alive.** The title counts ("preparing shaders 120 of 235") in the editor and in the game.
- **The pipeline library forgets.** Entries of old shader versions were never removed and the file had grown to 600 MB, which cost half a second at every start. It is now written from the pipelines of the current run (17 MB).

### Measured

`--phase3-demo`, 235 pipelines, RTX 4070 Laptop, 28 threads. Other programs were using the machine, so read these as rough numbers.

| Start | Before | Now |
|---|---:|---:|
| Editor, no compiled shaders, driver cache filled | 83.2 s | 13.8 s |
| Editor, everything cached | 0.9 s | 0.9 to 1.9 s |
| Packaged game, first start on a machine | not measured | 22.3 s |
| Packaged game, second start | not measured | 0.9 s |

The packaged game's first start compiles no HLSL. All of that time is the graphics driver translating the shaders for the GPU: 231 s of processor time over all threads, up to 15 s for one pipeline (`TerrainVt.Layers`), with the resolve variants following at 8 to 10 s each. The driver keeps its result per program, so this happens once per installation and once more after a driver update. A file we ship cannot replace it.

### Limits

- The goal of the step, a first frame in under 2 s without any cache, is not met and is not realistic with this many large shaders. It holds for every start after the first.
- T16.6 changed two limits that stood here: the first frame now waits only for the pipelines the scene needs, and a packaged game shows a picture while it waits ([Phase 16](Phase16.md)). The editor still shows its progress in the title bar.

### Code

`Gfx/PipelineCache` (`startupWorker`, `waitFor`, `endStartup`, `startupProgress`, `exportTo`), `Gfx/ShaderCompiler` (`compile`, `contentHash`, `portablePath`, `exportCompiled`), `GamePackager`, the loops before the first frame in `EditorApp::run` and `GameMain.cpp`.

## T18.1 — Sun shadows on the terrain: solved by later work (2026-12-23)

`--phase3-demo --no-clouds` shows clear sun shadows under pillars, boxes and grass on both render paths, and so does `--view 6`. (The golden pictures
named here at first are no proof: a cloud covers the sun in them and the shadows are those of the fires.) One fault was left:
under a low sun flat ground showed marks of false shadow; that has its own commit ("no shadow marks on flat ground under a low sun").

## T18.4 — Incremental RT acceleration-structure upkeep: dirty TLAS, compacted static BLAS, sparse GPU descriptors

### Baseline investigation

Before changing any code, the pre-T18.4 tree was measured at `2560x1440` with `--render-scale 0.67`
(RTX 4070 Laptop). Two things differed from the earlier round-2 audit:

- T13.7 had already added in-place skinned BLAS refit (with a staggered periodic rebuild every
  120–183 frames) and basic TLAS skip/update (`kRebuildInterval = 240`), bringing `--phase3-demo`
  down from `0.171 ms` (`--no-character-lod`, matching the old 0.14–0.16 ms audit) to `0.043 ms`.
- `--objects 10000` already ran with RT **on** (`10,016` TLAS instances, `6` BLASes), but because
  all 10,016 objects are static when not in play mode, the TLAS pass was skipped after frame 0
  (`1` build / `199` skips), hiding both the per-frame GPU update cost and the CPU overhead.
  Enabling motion (`--objects 10000 --play 200` or `--phase3-demo --objects 10000`) exposed the
  real bottlenecks:
  - `RT Acceleration Structures` rose to `0.139–0.162 ms` (up to `0.268 ms` over 300 frames with a
    full TLAS rebuild), because `tlasInputs.InstanceDescs` (`640 KiB`) was uploaded via CPU upload
    memory and read over PCIe every frame.
  - `CPU Render: passes` spent `~0.19–0.30 ms` per frame in `RaytracingWorld::buildPasses` doing
    20,000+ hash-table lookups (`AssetDatabase::mesh` + `m_blas.find`), building a fresh `640 KiB`
    `std::vector<D3D12_RAYTRACING_INSTANCE_DESC>`, and running `memcmp` over all 10k descriptors
    even on skipped static frames.
  - Static BLASes were built without `ALLOW_COMPACTION` or compaction.
  - TLAS updates ran in-place on a single buffer (`m_tlas`) without displacement-based rebuild
    triggers or multi-buffered frame-in-flight protection.

### Technique & decisions

1. **Static BLAS compaction (`PREFER_FAST_TRACE | ALLOW_COMPACTION`).**
   Every static BLAS is built with `ALLOW_COMPACTION` and emits
   `D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE` into a per-frame-slot
   UAV buffer (`RT.CompactionQuery`), copied to a `MemoryType::Readback` ring buffer
   (`RT.CompactionReadback`). After `kMaxFramesInFlight` frames (zero CPU/GPU waits:
   `GfxDevice::beginFrame()` has already waited on that slot's fence), `processCompletedCompactions`
   reads the compacted size, allocates a tightly sized `RT.BLAS.<name>` buffer (tracked by
   `GpuMemoryAllocator` / T15.5 VRAM budgets), records
   `CopyRaytracingAccelerationStructure(..., COMPACT)`, updates the flat table cache and forces a
   TLAS rebuild with the new GPU addresses, and defers destruction of the uncompacted buffer via
   `GfxDevice::destroy()` (`kMaxFramesInFlight` frames).
   - **Measured VRAM saved:** `2763.2 -> 1043.5 KiB` (**-62.2%**, 19 BLASes) in `--phase3-demo`,
     `462.2 -> 196.0 KiB` (**-57.6%**, 6 BLASes) in `--objects 10000`,
     `286.8 -> 121.2 KiB` (**-57.7%**, 6 BLASes) in `--combat-demo`,
     `13.5 -> 5.0 KiB` (**-63.0%**, 2 BLASes) in `--creature-demo`.
2. **Ring-buffered incremental TLAS + displacement/origin rebuild triggers.**
   - `m_tlasSlots[kMaxFramesInFlight]` tracks `m_tlasSlotLastRead[slot]` against
     `GfxDevice::frameIndex()`. When nothing is dirty (same layout, no moved transforms, no BLAS
     work), the active slot is reused directly with zero passes added (`RT Acceleration Structures`
     = `0.000 ms`).
   - When an update is needed, a free slot whose `lastRead + kMaxFramesInFlight <= gpuFrame` is
     selected (guaranteed unread by any frame in flight, graphics or async compute) and updated
     out-of-place (`PERFORM_UPDATE` with `Source = activeSlot`, `Dest = dstSlot`).
   - Full rebuilds trigger on: instance count/order/flags/static-BLAS address change (add, hide,
     show, delete, mesh swap, BLAS compaction), camera-relative origin shift (`T10.1`), any moved
     instance exceeding `4.0 m` from its position at the last full rebuild (preserving BVH quality),
     or every `240` updates.
   - TLAS builds use `PREFER_FAST_BUILD | ALLOW_UPDATE` (following NVIDIA DXR best practices for
     frequently updated TLASes), while static BLASes stay `PREFER_FAST_TRACE | ALLOW_COMPACTION`.
     Measured trace times (`DDGI Ray Trace` and `Reflections Rays`) stayed equal or faster.
   - The TLAS gets its own scratch offset after any BLAS scratch when it fits within the 48 MiB
     scratch budget, avoiding a scratch UAV barrier between BLAS and TLAS.
3. **Dynamic BLAS refit (design trade-off measured).**
   - Only skinned/cloth/morphed BLASes whose vertices changed (`poseMoved`) are refitted, with
     staggered full rebuilds every `120–183` frames.
   - **Decision: keep dynamic BLAS refit in-place (not out-of-place).** An out-of-place
     ring-buffered dynamic BLAS refit was implemented and measured on Ada Lovelace: it regressed
     `phase3` (`0.042 -> 0.067 ms`), `combat` (`0.065 -> 0.195 ms`), and `creature`
     (`0.064 -> 0.176 ms`) and tripled dynamic BLAS VRAM (`3.0 -> 9.0 MiB` in `creature-demo`) due
     to copying the full BLAS tree on every refit. Because all RT trace passes run on the graphics
     queue and read `vertices`, and `GPU Skinning` transitions `vertices` from
     `NON_PIXEL_SHADER_RESOURCE -> UNORDERED_ACCESS` before writing each frame's pose, prior-frame
     ray reads of dynamic BLASes are already synchronized before the in-place refit without an
     extra pipeline-draining UAV barrier inside the RT AS pass.
4. **Persistent VRAM instance descriptors with sparse GPU compute patching (`Shaders/World/RtInstances.hlsl`).**
   - **Decision: sparse patching instead of full per-frame compute rebuild.** A full-scene
     `RtInstanceDescsCS` dispatch over 10,016 instances was measured at `0.143 ms` GPU because
     `WorldRenderer`'s `StructuredBuffer<Instance>` (`176 B` stride, `1.76 MiB`) lives in CPU
     upload memory (PCIe bandwidth bound). Replacing per-frame full rebuilds with a persistent
     VRAM buffer `RT.InstanceDescs` (`64 B * N`) built once on layout change (`RtInstanceDescsCS`)
     and sparsely patched (`RtPatchDescsCS`, `20 B` per moved instance) for only the `K` moved
     instances dropped `"RT Instance Descs"` from `0.143 ms` to `0.007–0.010 ms` in
     `objects10k_play` (`K = 1`) and `0.000 ms` (skipped entirely!) in `phase3` and `phase3_10k`
     (`K = 0` transform moves), while letting the TLAS refit read descriptors from VRAM instead of
     PCIe (`0.154 -> 0.044 ms`).
   - On CPU, `WorldRenderer` passes pre-resolved `MeshAsset*` pointers and parallel-computed
     `worldMoved` flags, and `RaytracingWorld` uses an O(1) `m_staticCache` indexed by
     `mesh->tableIndex` plus reused scratch vectors, cutting `CPU Render: passes` by ~0.20–0.30 ms
     at 10k instances.
5. **Rain occlusion wetness filter (T16.3 follow-up).**
   - `RainExposure()` in `Shaders/World/Weather.hlsli` replaced its single `SampleLevel(g_PointClamp)`
     tap on the 512² top-down rain occlusion depth map with a 3x3 tent-filtered PCF comparison
     (4 center-snapped `GatherRed` 2x2 bilinear quads), removing hard texel stair-stepping under
     characters and overhangs with zero cost in dry weather.

### Measurements

RTX 4070 Laptop, `--viewport-size 2560,1440 --render-scale 0.67`, 3 alternating rounds of 300
frames (`200` for `objects10k_static`, `creature`, `combat`), comparing default (`on`) vs
`--no-incremental-rt` (`off`, exact pre-T18.4 behaviour). Medians in bold; all 3 rounds shown.

| Scene | Mode | RT AS + Descs (ms) | Median (ms) | DDGI / Refl (ms, med) | CPU `Render: passes` (ms, med) | Frame span (ms, med) |
|---|---|---|---:|---|---:|---:|
| `--phase3-demo` (29 inst, 1 anim) | **on** | 0.038 / 0.039 / 0.037 (+0.000) | **0.038** | 0.046 / 0.035 | 0.147 | 5.446 |
| `--phase3-demo` | off | 0.043 / 0.039 / 0.038 | 0.039 | 0.043 / 0.035 | 0.137 | 5.412 |
| `--phase3-demo --objects 10000` (10,030 inst, 1 anim) | **on** | 0.121 / 0.087 / 0.064 (+0.000) | **0.087** | 0.047 / 0.037 | **0.361** | **6.128** |
| `--phase3-demo --objects 10000` | off | 0.181 / 0.161 / 0.162 | 0.162 | 0.044 / 0.038 | 0.664 | 6.271 |
| `--objects 10000 --play 300` (10,016 inst, 1 moving) | **on** | 0.044+0.009 / 0.044+0.007 / 0.050+0.010 | **0.053** | 0.044 / 0.033 | **0.298** | **6.084** |
| `--objects 10000 --play 300` | off | 0.166 / 0.154 / 0.148 | 0.154 | 0.046 / 0.034 | 0.569 | 6.313 |
| `--objects 10000` (10,016 inst, static) | **on** | 0.000 / 0.000 / 0.000 | **0.000** | 0.047 / 0.035 | **0.211** | **5.666** |
| `--objects 10000` (static) | off | 0.000 / 0.000 / 0.000 | 0.000 | 0.045 / 0.035 | 0.414 | 5.724 |
| `--combat-demo` (54 inst, 5 dyn BLAS) | **on** | 0.064+0.005 / 0.065+0.005 / 0.062+0.006 | **0.069** | **0.032** / 0.138 | 0.244 | 10.346 |
| `--combat-demo` | off | 0.067 / 0.072 / 0.117 | 0.072 | 0.043 / 0.137 | 0.229 | 10.505 |
| `--creature-demo` (10 inst, 8 dyn BLAS) | **on** | 0.355\* / 0.056 / 0.066 (+0.000) | **0.066** | 0.032 / 0.031 | 0.139 | 11.666 |
| `--creature-demo` | off | 0.063 / 0.071 / 0.065 | 0.065 | 0.032 / 0.031 | 0.140 | 12.378 |

\*`creature` r1 on included a background fur-finish dynamic vertex-pool reallocation spike (also
seen in baseline runs).

Canonical `--bench objects10k_rt --objects 10000 --phase3-demo` (600 frames, deterministic, added
to `Tools/dev/bench.ps1`): `RT Acceleration Structures` mean **`0.0549 ms`**, p95 **`0.0696 ms`**,
frame span `2.834 ms` (p95 `3.082 ms`).

Acceptance targets:
- `--phase3-demo` RT AS `< 0.04 ms` when only the character animates: **`0.038 ms`** (all 3 rounds
  `0.037–0.039 ms`).
- `--objects 10000` with RT on `< 0.3 ms`: **`0.053 ms`** (1 moving object), **`0.087 ms`** (10k +
  animated character at 1440p), **`0.0549 ms`** (`bench objects10k_rt`), **`0.000 ms`** (static).

### Authoring, CLI & switch

- `RenderSettings::incrementalRt` (default `true`), Editor Render Settings checkbox **"Incremental
  RT AS"** with tooltip under `Raytracing & GI (DXR 1.1)`, and `--no-incremental-rt` CLI flag in
  both `AcheronStudio.exe` and `AcheronGame.exe`. Off restores the exact pre-T18.4 code path.
- Telemetry line `Incremental RT AS (T18.4)` in `--frames` logs reports compaction count/bytes
  saved, dynamic BLAS builds/refits, and GPU descriptor status.

### Code map

- `Shaders/World/RtInstances.hlsl` — `RtInstanceDescsCS` (full build) and `RtPatchDescsCS` (sparse
  dirty patch) writing `D3D12_RAYTRACING_INSTANCE_DESC` into persistent VRAM.
- `Engine/Include/Acheron/Render/RaytracingWorld.h`, `Engine/Source/Render/RaytracingWorld.cpp` —
  static BLAS compaction + async postbuild readback, `m_staticCache`, ring-buffered TLAS slots,
  displacement/origin rebuild triggers, sparse GPU descriptor patching, `buildPassesLegacy`.
- `Engine/Include/Acheron/Render/WorldRenderer.h`, `Engine/Source/Render/WorldRenderer.cpp` —
  `RenderSettings::incrementalRt`, `RtBuildOptions`, `m_prevRtOrigin` tracking, pre-resolved
  `MeshAsset*` and `worldMoved` propagation, RT compaction stats.
- `Editor/EditorApp.h`, `Editor/main.cpp`, `Editor/EditorApp.cpp`, `Editor/EditorPanels.cpp`,
  `Runtime/GameMain.cpp` — `--no-incremental-rt`, checkbox/tooltip, telemetry, extended `--selftest`.
- `Tools/dev/bench.ps1` — added `objects10k_rt` (`--objects 10000 --phase3-demo`) stress bench.
- `Shaders/World/Weather.hlsli` — 3x3 tent-filtered PCF `RainExposure` (`4x GatherRed`).

### Verification

- `run_build.ps1 -ShowWarnings`: `BUILD_OK`, 0 warnings.
- `--selftest` (`--phase3-demo` and default scene, `--debug`): `PASSED (0 failure(s))`, 0 D3D12
  validation errors; verifies GPU descriptor binary layout (`verifyGpuDescLayout`), static BLAS
  compaction savings, and live add -> hide -> show -> small move -> far move -> delete across
  rendered frames.
- D3D12 `--debug` (`--frames 40`), 0 validation errors each: `--phase3-demo`, `--creature-demo`,
  `--combat-demo`, `--objects 10000 --play 40`, `--viewports 4 --phase3-demo`,
  `--no-async --phase3-demo`, `--phase3-demo --no-incremental-rt`.
- D3D12 `--gpu-validation` (`--frames 40`): 0 errors for `creature` and `--objects 10000 --play 40`. `combat` showed 40 errors of an older
  bug in the particle lights (T14.2, fixed separately). `phase3` did not finish in the time there was; the full validation of the merged tree covers it.
- Image parity (ON vs `--no-incremental-rt`, `--deterministic`):
  - RT Reflections (`--view 13`): PSNR `77.02 dB`, `0.000%` bad pixels.
  - DDGI Irradiance (`--view 12`): `0.000%` bad pixels (PSNR `56.15 dB` full-window due to HUD text).
  - Lit `--phase3-demo`: `0.000%` bad pixels; vs committed golden BMP: `0.032%` bad pixels both on
    and off (identical to pre-existing baseline drift; goldens untouched).
  - `--objects 10000 --play 120`: PSNR `62.55 dB`, `0.000%` bad pixels.
- Visually inspected `t184_refl_on.png` vs `off`, `t184_ddgi_on.png` vs `off`, `t184_10k_on.png`,
  and `t184_combat_aftermath.png` (confirming smooth rain-occlusion dry/wet edge under the creature).

![RT Reflections with incremental RT AS and compacted static BLASes](img/t184_refl_on.png)
![10,000-object dynamic RT stress view with sparse GPU descriptors](img/t184_10k_on.png)
![Combat demo aftermath showing 3x3 tent-filtered rain occlusion edge under the creature](img/t184_combat_aftermath.png)

### Review (2026-12-23)

Found in the review and fixed: movement was reported per object but compared per place in the instance list. When one object went and another of
the same mesh came in the same frame, the objects between moved up one place without having "moved", and rays met them where their neighbour had
been, for good. The same after ray tracing had been off while something moved. Every instance now carries its owner (`RtInstanceDesc::owner`), and
after missed frames all places are compared. `--selftest` deletes one cube and adds another in one frame to check it.

### Known limitations & continuation notes

- Dynamic BLASes still refit in-place on the graphics queue; if a future step moves any raytracing
  consumer onto `RGQueue::AsyncCompute`, dynamic BLASes will need either a cross-queue fence before
  `GPU Skinning` (which already synchronizes `vertices`) or double-buffered dynamic BLAS slots.
- Static BLASes are compacted once after `kMaxFramesInFlight` frames and stay resident for the
  lifetime of the `RaytracingWorld`; streaming eviction of cold static BLASes is left to a future
  memory pass.
- `objects10k_rt` has been added to `Tools/dev/bench.ps1`; its baseline can be recorded in
  `Tools/perf_baseline.json` on the next `bench.ps1 -Update`.
