# Phase 19 - Audit round 3

## T19.3 — Stochastic anti-tiling for terrain splat layers

**Status: DONE (2026-12-23).** On by default (`RenderSettings::terrainAntiTiling`).
Both ground paths read their layers through one hex-tiling helper; off is the
previous image and cost (`--no-antitiling`).

![The smaller terrain from above: anti-tiling off (left) and on (right)](img/t19_3_splat_off_on.png)

### Technique

- **Hex tiling** (Mikkelsen, "Practical Real-Time Hex-Tiling", JCGT 2022, after Heitz &
  Neyret, "High-Performance By-Example Noise using a Histogram-Preserving Blending
  Operator", HPG 2018), `Shaders/World/HexTiling.hlsli`. The plane is cut into
  equilateral triangles; every lattice point is the centre of a hexagon and a point lies
  in three hexagons at once - the three taps. Each hexagon has a hash offset and a hash
  rotation, so the same texel of a repeating layer is never read at the same place
  twice. Weights are the barycentric shares to a power, normalized; taps under 0.4 %
  are skipped (no fetch).
- **Gradients are turned with the uv.** The taps rotate around their hexagon centre, so
  the pixel's derivatives rotate by the same angle and every tap is a `SampleGrad`
  (never an implicit derivative, which would pick the mip of the unrotated uv).
- **Per-layer options**: `kLayerOptions[20]` in `TerrainVt.hlsl` (x = how much of the
  random rotation, y = how strongly the taps mix) and `kDetailStrength` in
  `Shading.hlsli`. Organic layers turn and mix fully; paved, stratified and rippled ones
  keep their direction (cobbles 0/0.5, asphalt 0/0.5, layered cliff 0.15/0.8, sand
  ripples 0.25/0.85), or bricks and bedding would break.
- **The T8.5 height channel sharpens the blend.** In the virtual-texture bake each
  tap's weight is scaled by the layer's height (`0.85 * a` of the layer texture), so the
  highest layer keeps its own tap. In the small terrain's splat path the per-layer
  relief decides how much of the tap mix each layer keeps (`saturate(0.35 + 1.3 * lh)`).
- **Histogram preservation.** A weighted average of shifted copies has less contrast
  than the source. In the bake the mean of each layer is exactly its last mip (the
  average of the whole texture) and the variance is restored by `1 / sqrt(sum w^2)`
  around that mean - the second-moment form of the HP operator. Mean and variance, and
  so the histogram to first approximation, are those of the source again.
- **Two ground paths.**
  - Large terrain: the blend happens in the virtual-texture bake (`VtBakeCS`), so the
    per-frame cost stays near zero. The page contents change with the switch, so
    `TerrainVt::update` marks every page stale when it changes.
  - Small terrain (`--phase3-demo`): the material resolve reads the 0.4 m detail lattice
    through a hexagon (three taps, per-layer strength) and the splat map at three taps
    over two texels of the painted map, which turns its ~1 m bilinear grid into an
    irregular mosaic. The splat goes through `SampleMaterialTexture`'s streaming path
    (`StreamRequest` once, `StreamLodClamp` once, three `SampleGrad` with the clamp as
    the minimum mip).
- The hexagon lattice lives on the continuous terrain-local position, never on the
  wrapping texture uv, so nothing pops when the world wraps at 4096 m.

### Authoring, switches and CLI

- **Render Settings -> Terrain Anti-Tiling** (`RenderSettings::terrainAntiTiling`),
  `--no-antitiling` in the editor and the game. Off = the previous image and cost.
- Per-layer rotation and mix strength are compile-time tables in the two shaders (see
  above); there is no Inspector field for them yet.
- The shader sees the switch as `meshletFlags` bit 7 (`kMeshletFlagAntiTiling`) on the
  small terrain and as push constant dword 10 on the bake.
- Log: `Terrain anti-tiling: on|off` in the `--frames` summary.

### Passes and costs

No new pass. RTX 4070 Laptop, `--phase3-demo --deterministic`, 120 frames, Material
Resolve:

| Viewport | on | off | delta |
|---|---|---|---|
| 798 x 491, round 1 | 0.807 ms | 0.677 ms | +0.130 ms (warm-up outlier) |
| 798 x 491, round 2 | 0.674 ms | 0.658 ms | +0.016 ms |
| 798 x 491, round 3 | 0.673 ms | 0.658 ms | +0.015 ms |
| 2560 x 1440 at 0.67, round 1 | 1.842 ms | 1.756 ms | +0.086 ms |
| 2560 x 1440 at 0.67, round 2 | 1.793 ms | 1.724 ms | +0.069 ms |

The 798 x 491 delta is within the step's 0.04 ms; the 1440p one is within 0.15 ms.
Round 1 was measured right after the shader cache changed and is reported for honesty.
Whole frame span at 1440p: 5.719 / 5.590 vs 5.542 / 5.531 ms (+0.06 .. +0.18 ms,
inside the run-to-run noise). `perf.ps1` A/B at 798 x 491, 200 frames, 3 rounds, frame
span: on 2.748 / 2.522 / 2.604 ms, off 2.591 / 2.607 / 2.595 ms - means 2.625 vs
2.598 ms, +0.027 ms against a +-0.1 ms spread: no measurable whole-frame cost.
Terrain VT Bake with about 20 pages baked per frame: 0.212 ms on vs 0.200 ms off
(+0.012 ms); with all pages resident the bake pass does not run at all.

Review (2026-12-23): slopes were not turned back with the texture, gradients were taken after a branch and negative colours were squared; all
three are fixed. Measured again at 1440p, three rounds: near ground in `--phase3-demo` 6.29 ms on, 6.19 ms off; large terrain 10.35 ms on and off.

### Code map

- `Shaders/World/HexTiling.hlsli` - hex lattice, taps, weight shaping, HP restore.
- `Shaders/World/Shading.hlsli` - the 4-layer splat branch (small terrain).
- `Shaders/World/TerrainVt.hlsl` - `SampleLayer`, the per-layer table, the bake's
  histogram-preserving blend.
- `Shaders/World/WorldShared.hlsli` - `kMeshletFlagAntiTiling` (bit 7).
- `Engine/Source/Render/TerrainVt.{h,cpp}` - switch, push constant, page invalidation.
- `Engine/Source/Render/TerrainSystem.{h,cpp}`, `WorldRenderer.{h,cpp}` - plumbing and
  `RenderSettings::terrainAntiTiling`.
- `Editor/EditorPanels.cpp` (checkbox + tooltip), `Editor/main.cpp`,
  `EditorApp.{h,cpp}`, `Runtime/GameMain.cpp` (`--no-antitiling`).

### Verification

- `run_build.ps1 -ShowWarnings` -> BUILD_OK, no warnings in the touched files.
- Short editor runs with `--debug`: 0 D3D12 validation errors in the phase3-demo
  view (meshlet and `--forward`) and in the large-terrain scene.
- `--selftest --phase3-demo`: Self test PASSED (0 failure(s)).
- Pictures looked at: top view of the phase3 terrain (the ~1 m grid of the bilinear
  splat map is clear off and gone on), the default camera (meshlet and forward), and
  the large terrain at eye height (the mottled repeat of the 2 m layers is gone). The
  ground does get softer: that is the honest trade, no repeat is left.
- Off vs the picture before the change (same camera, 240 deterministic frames): mean
  absolute difference 0.09 of 255 - the same image.
- Not run: the full `run_validate` (the task contract leaves it to the merge), the
  interactive toggle in the editor (the page invalidation path is reasoned, not
  exercised), and the packaged game.

### Known limitations

- The small terrain's splat blend is mean-preserving only: it normalizes the weights
  but does not restore variance, because a per-layer mean of the painted splat is not
  available in that path without another texture or constant. The bake path does the
  full second-moment restore.
- Rotation and mix strength per layer are shader tables, not Inspector fields.
- `PBRForward.hlsl`'s older terrain-splat material (the alpine landscape path) does not
  get the hex tiling; it does not go through `Shading.hlsli`.
- Three taps hide repetition but cannot create detail: very far or very close, the
  ground is as soft as the layers are.

## T19.2 — Black rims on reflecting surfaces: solved by later work (2026-12-23)

The hybrid reflections and their denoiser (T9.8) and the fallback to the sky replaced the code that made the rims. Checked with the numbers the step asks
for, on the golden horizon picture: a ring of 4 pixels just inside the chrome sphere has 59 % of the brightness of its interior (at least 50 %
wanted), and none of its 800 pixels is below 0.02. Nothing was changed for this step.

## T19.4 - Remove the graphics-queue bubble in the forward path

**Status: DONE (2026-12-23).** No new switch or Inspector field: the existing
`RenderSettings::adaptiveCloudQueue` (T7.5) now also resolves to the graphics queue in the
forward path. `--no-adaptive-clouds` keeps the old always-async schedule.

### Technique

- **The bubble, seen in the batch/fence dump.** `--forward --phase3-demo` compiled to 7
  batches: `#0 graphics` (Cloud Shadow Map), `#1 compute` (Aerial Perspective),
  `#2 graphics` (skinning, RT AS, DDGI, culling, clusters, fog media, shadow cascades,
  Forward Opaque), `#3 compute` (Clouds Trace/Temporal), `#4 compute` (Fog
  Inject/Integrate) and `#5 graphics` (Apply, particles, TAA, bloom, composite, UI) plus
  the epilogue `#6`. Both compute batches wait for the whole of `#2` (they consume its
  depth, shadow atlas and fog media), and `#5` waits for both of them. `Barriers #5` -
  the graphics queue's wait between the end of `#2` and the start of `#5` - was
  **0.39-0.41 ms** (mean of the forward bench), about a quarter of the 1.8 ms frame.
  `Barriers #3` (1.2-1.5 ms) is the compute queue waiting for graphics, not a loss.
  After this change the forward frame is **1 batch, 0 async passes, graphics barriers
  0.006 ms** - there is no cross-queue wait left on the graphics queue.
- **Why the async schedule cannot pay in the forward path.** The atmosphere passes are
  declared at the very end of the forward path (fog and clouds just before Apply), so
  their compute batches can only start after every graphics pass - including Forward
  Opaque - has finished, and the Apply batch that consumes them immediately waits for
  that compute work. Nothing is left to overlap it with. This is a property of the
  declaration order, not of this scene: no graphics pass that could hide the async work
  is declared after the atmosphere passes, and Apply consumes all of it.
- **The "move the join after independent graphics work" option was tried and measured
  worse.** The fog does not need the opaque pass (it needs the shadow atlas, media,
  clusters and particle fog), so it was declared right after the shadow atlas, before
  Forward Opaque: `#2 graphics` -> `#3 compute` fog -> `#4 graphics` Forward Opaque.
  It backfired: the fog reads `ShadowAtlas` on the compute queue, so the graph transitions
  it there and back, and Forward Opaque then waited **0.29 ms** for the compute read
  (`Barriers #4`, node ShadowAtlas) - more than the 0.14 ms of fog it hid. In that probe
  session (120 frames each, contended GPU): fog-early 2.239 ms, old async 2.322 ms,
  all-graphics 2.066 ms - the atlas wait ate most of the fog overlap and all-graphics
  stayed the best. The change was reverted.
- **The fix uses T7.5 as designed.** The adaptive rule's signal is geometry coverage,
  which only the meshlet path produces (its visibility pass counts it); forward has no
  visibility pass, and T7.5 documented "unknown coverage -> async". Since the forward path
  can never hide the join (above), it now resolves to the graphics queue:
  `m_atmosphere->setAsync(!(adaptiveCloudQueue && (m_cloudsOnGraphics || !useMeshlets)))`
  in `WorldRenderer::render`. The meshlet path keeps the coverage rule unchanged. The
  choice is per frame and still one switch: `--no-adaptive-clouds` = always async.

### Passes and costs

No new pass, no shader change. Forward bench, RTX 4070 Laptop (mean over 570 frames,
`Tools/logs/bench/forward.json` of the current tree): Forward Opaque 0.544 ms, Shadow
Cascades 0.185, RT AS 0.148, Volumetric Fog Media 0.150, Clouds Trace 0.118, Fog Inject
0.111, Fog Integrate 0.025, Clouds Temporal 0.012, Aerial Perspective 0.025, Apply 0.044;
graphics join wait (`Barriers #5`) 0.395 -> 0.

A/B, alternating runs, same binary, `A = --phase3-demo --forward` (graphics) vs
`B = --phase3-demo --forward --no-adaptive-clouds` (old async). `perf.ps1` itself could not
run: another run held the GPU-validation lock for hours, so the same alternating
scheme ran through `Tools/logs/ab.ps1` (identical 3/5-round loop, no gbv exclusivity).

| Rounds | A graphics (ms) | B async (ms) |
|---|---|---|
| 3 x 240 frames | 1.926 / 1.769 / 1.710 | 1.814 / 1.868 / 1.818 |
| 5 x 400 frames | 1.880 / 1.707 / 1.750 / 1.711 / 1.703 | 1.865 / 1.809 / 1.819 / 1.857 / 1.816 |

- Default size: A mean 1.750, B mean 1.833; without the first (clock ramp) round of each
  set, A = 1.718 vs B = 1.825, i.e. **-0.11 ms (-5.9 %)** for the graphics schedule.
- `--viewport-size 2560,1440 --render-scale 0.67`, 5 x 240 frames:
  A 4.264 / 3.858 / 3.859 / 3.891 / 3.913, B 3.865 / 3.941 / 3.767 / 3.902 / 3.826;
  without round 1, A = 3.880 vs B = 3.859 - **a wash (+0.02 ms, inside the +-5 % noise)**,
  but A's rounds vary by 0.055 ms and B's by 0.17 ms: the graphics schedule is the
  predictable one. At this size the async work is large enough to just pay for its join.

### Verification (RTX 4070 Laptop, 2026-12-23)

- `run_build.ps1 -ShowWarnings` -> `BUILD_OK`, no warnings.
- `--debug` runs (60 frames), 0 D3D12 validation errors each: `--forward`, default, and
  `--forward --no-async`.
- `--gpu-validation --frames 40`: `--forward` 0 errors, default path 0 errors, `--no-async`
  0 errors.
- `--selftest --phase3-demo` (120 frames, debug): `Self test PASSED (0 failure(s))`,
  0 validation errors.
- Image: forward screenshot with the new schedule vs `--no-adaptive-clouds` on the same
  binary is identical - `bad 0.000% (0/1646400), max err 0.011, PSNR 91.77 dB`. The golden
  compare (`gold_forward.bmp`) is FLAGGED on this tree (PSNR 44.20 dB, bad 0.029 %) with
  exactly the same numbers in both schedules, i.e. pre-existing and untouched by this step;
  no golden picture was overwritten.
- `phase3_default` does not regress: the change is guarded by `!useMeshlets`, so the
  meshlet path's graph is unchanged by construction; a default-path probe shows the same
  9 batches / 6 async passes as before (`Barriers` on graphics 0.01-0.08 ms).

### Known limitations / continuation

1. Forward span is now 1.70-1.75 ms at the default size, not the step's 1.45 ms target.
   The 1.38 ms baseline predates the current frame cost (Forward Opaque alone grew
   0.147 -> 0.544 ms); even perfect hiding of the whole async work (0.27 ms) would only
   reach ~1.48 ms. The bubble itself is gone.
2. The cloud passes still cannot overlap the forward opaque pass, because they read its
   scene depth. A separate forward depth-prepass pass (T17.1's depth-only pipeline, today
   inside the opaque pass) would let them run under the colour pass; that is the next
   ~0.08-0.1 ms.
3. The forward path has no geometry-coverage signal, so the adaptive rule cannot tell a
   forward scene with useful post-atmosphere graphics work from this one; it always
   resolves to graphics. `WorldRenderStats::cloudsAsync` and the editor's "Cloud queue"
   line now report that correctly.

## T19.1 — Material Resolve: pay only for what a view uses (2026-12-23)

The step was written against 0.32 ms at 798x491. Since then the pass has taken on skin, eyes, fur, wetness, layers, light probes, decals, contact
shadows and reflections, and in the forest at 1440p (render scale 0.67) it was the largest pass of the frame: 4.2 of 14.2 ms.

### Where the time went (forest with the hero, one part switched off at a time)

| Part | ms |
|---|---|
| Light probes (DDGI): eight probes, three reads each | 1.06 |
| Rebuilding the surface (triangle, grass blade, impostor, terrain) | 0.64 |
| Code for things that are not in the picture (debug views, eyes, fur, hair, cloth, wet surfaces) | about 1 |
| Fine surface grain (`detailStrength`) | 0.4 |
| Sun shadow, 9 taps | 0.33 |
| Thickness of leaves, 4 taps | 0.30 |
| Decals 0.16, local lights 0.11, sky lookup 0.10, cloud shadow 0.08 | 0.45 |

The surprise is the third line. A compute shader reserves registers for its worst path, so a branch nobody takes still makes every pixel slower.

### What changed

1. **Lean shading** (`RenderSettings::leanShading`, "Lean Shading", `--no-lean-shading`). `SHADE_FEATURES` (Shading.hlsli) leaves code out at compile
   time: debug views, weather layers and parallax, wet surfaces, rare shading models, skin under fur. The renderer knows per view which of them it
   needs and asks for that variant (`WorldRenderer::shadePipeline`). Variants compile in the background; the full shader shades until one is ready,
   so nothing waits, and only the variants a scene really uses are ever made. MaterialGraph shaders get the same treatment
   (`leanCustomMaterialPso`). The statistics line "shading code: ..." says what is compiled in.
2. **Sorting by material switches itself on** when a scene has skin, eyes, hair, fur, cloth, clear coat or brushed metal, so that only their own
   pixels pay for them (the bins of T8.6, `--binning`).
3. **One page lookup per shadow kernel.** The 3x3 texels of the sun shadow and the 2x2 of the leaf thickness lie in one 128x128 page 97 times out of 100.
   Its table entry is read once and the depths come from four (one) `GatherRed`; the rest take the old path. The same texels, the same result.
4. **Four probes for leaves and grass** (`fastFoliageGi`, "Fast Foliage GI", `--no-fast-foliage-gi`; off in *Cinematic*). The probe cell is cut into six
   tetrahedra and the four corners of the one around the point are blended, as in colour lookup tables. Continuous like the eight, half the reads.
   Solid surfaces keep all eight: near the ground some probes are switched off inside it, and four would then be too few.

**Tried and left out:** the slope of the fine surface grain from the derivative of the noise (16 lattice values instead of 64). The exact slope is
rougher than the differences over almost a whole cell it would replace: neighbouring pixels differed twice as much (0.68 to 1.46 of 255 on the
floor of the creature scene), a visibly scratchier surface. The old grain stays.

### Measurements

RTX 4070 Laptop, 2560x1440 at render scale 0.67 unless noted, 300 frames, the tree before the step and the one after it in turn, medians of three
rounds (seven for the hero: the GPU's clock jumped between two speeds, both trees had rounds at each). Sorting is Material Classify + Scatter.

| Scene | Material Resolve before | after | Sorting before | after | Frame span before | after |
|---|---|---|---|---|---|---|
| Forest with hero (`--hero-demo`) | 4.25 ms | **3.78 ms** | – | 0.08 | 14.43 ms | 14.11 ms |
| Forest on real terrain | 3.55 | **2.85** | – | 0.09 | 10.87 | 10.28 |
| Creature (`--creature-demo`) | 4.74 | **2.36** | – | 0.07 | 12.28 | 10.06 |
| Combat (`--combat-demo`) | 1.28 | **0.93** | – | 0.07 | 9.88 | 9.46 |
| `--phase3-demo` | 1.49 | **1.12** | 0.07 | 0.07 | 5.54 | 5.12 |
| `--phase3-demo`, 798x491 | 0.72 | **0.66** | 0.04 | 0.04 | 2.53 | 2.46 |
| horizon view, 798x491 | 0.55 | **0.51** | 0.06 | 0.05 | 2.36 | 2.32 (noise) |

**Targets.** At most 1.2 ms at 1440p: met in the phase3 scene (1.12 ms), not in the forest or the creature scene. 0.32 ms at 798x491: not met (0.66 ms).
Those numbers date from before skin, wet surfaces, layers, light cascades and reflections; what is left is work those pixels ask for. The hero
scene stays 0.1 ms above the 14 ms budget.

### Checks

- `--deterministic`, 200 frames, lean against `--no-lean-shading`: 0.05 to 0.16 of 255 root mean square in the hero, creature, phase3, material-lab, storm
  and combat scenes, no 8x8 block over 6. `--debug`: 0 errors in all of them.
- Against the tree before the step: creature 0.11, hero 0.36, forest 0.26 of 255; four probes for leaves and grass are part of that.
- Validation has a row for the full shader now (`dbg_full_shading`).
- **Golden pictures renewed.** They differed since T19.3 (hex-tiled ground) and, much less, T15.4 (shading rate); with both switched off the old ones are
  matched. New: `phase3_sun`, the scene without clouds. In the others a cloud covers the sun and all shadows come from the fires, so none of them would
  have noticed a broken sun shadow.

### Known limitations

- The forest pays for the surface grain (0.4 ms) and the light probes (1 ms) on every pixel.
- After a change of features (rain starts, a debug view opens) the full shader runs for the moment until the new variant is compiled.
- `--binning` now only forces the sorting by every single material; scenes with special models sort by themselves.
