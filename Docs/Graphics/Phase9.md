# Phase 9 — Lighting and global illumination

## T9.1 — Virtual shadow maps for local lights

**Status: DONE (2026-12-18), on by default.** Up to 64 spot and point lights with
`Cast Shadows` get a stable slot in the sun's virtual shadow map: the same 2048-page physical pool,
free stack and LRU. Their pages are marked by visible receivers, rendered only when dirty (cached per
light), and sampled by the deferred resolve, forward+ hit shading (RT reflections) and the
volumetric fog. Pool-HZB caster culling (part 2 of the step's Do list) moved to **T9.10** (see
Continuation): the moving case already meets its gate with about 1 ms to spare.

![torch shadows on](img/t91_torch_night_on.png) ![off](img/t91_torch_night_off.png)

`--phase3-demo --time 21.5` with the default settings vs. `--no-local-shadows`. The four torches
now cast radial shadows from the grass, the character, the cubes and the spheres, and keep their
warm ground pools. Each pillar shades a small square at its own base, which is its top face
blocking its own fire.

### Technique
- **Virtual shadow maps** in the spirit of adaptive / resolution-matched shadow maps (Fernando et
  al., "Adaptive Shadow Maps", SIGGRAPH 2001; Lefohn, Sengupta, Owens, "Resolution-Matched Shadow
  Maps", ACM TOG 2007) and the page-table + physical-pool layout of virtual shadow maps
  (concept only, no code): a sparse virtual depth texture per light, backed by 128² pages that are
  mapped on demand.
- **Per-light layout**: spot = 1 perspective face (FOV = 2 × outer cone, clamped to ≤ ~89°), point
  = 6 cube faces (90°, face picked by the receiver's major axis). Each face is 2048² virtual texels
  with 4 mips (16², 8², 4², 2² pages = 340 page-table entries). The tables sit after the sun's
  entries: `kVsmLocalBase = 163 840`, 64 × 6 × 340 = 130 560 extra entries.
- **Depth** = reversed perspective `near / z` (near = 0.05 m, z along the face axis). The MS emits
  `SV_Position = (clip·z, near, z)`, which the rasterizer interpolates exactly. Cube faces meet
  without seams because every receiver uses the face its own position selects.
- **Marking** (`VsmMarkLocalCS`): one thread per 2×2 pixels, walking the pixel's light-grid
  cluster. Per slotted light in range/cone it requests the page under the pixel at the mip whose
  texels are about 2 render pixels (`kVsmLocalMipBias = 1`), with a 6-texel margin. A still
  frame skips marking and local allocation once pages have converged; every 16th still frame
  re-marks to keep the LRU fresh.
- **Allocation**: the sun first, then local mips 3 → 0, so under pool or dirty-list pressure the
  fine mips run out first and the lookup falls back to coarser ones (blurrier shadows, never
  missing ones).
- **Caching**: a slot keeps its pages while its light stays a candidate. A light that moves,
  turns or resizes re-renders all its mapped pages (per-slot reset mask). Moved casters (old and
  new bounding spheres, skinned meshes only when their palette hash changes) dirty only the pages
  whose face frustum they touch. A still scene re-renders 0 pages.
- **Lookup** (`LocalShadow`, `Shading.hlsli`): the slot's view is rebuilt in registers from the
  `Light` itself (no 48-byte view load), then 1 page-table load + 1 hardware 2×2 bilinear compare
  (`SampleCmpLevelZero`) on the finest resident mip. At a page seam the footprint is pulled ≤ 0.5
  texel back into the page. Normal offset 1.5 texels plus a 1-texel pull toward the light. Lights
  facing away (`n·l ≤ 0`, standard shading model) skip the lookup.
- **Fog**: the VSM-shadowed lights are in-scattered by `FogInjectCS` after the pages render. Their
  shadow visibility comes from `FogLocalShadowCS` on a **half-resolution froxel grid**
  (80×45×32, R16F, luminance-weighted over the cluster's lights) and is sampled trilinearly. The
  1/d² falloff stays at full froxel resolution. Froxel volumetrics: Wronski, "Volumetric Fog",
  SIGGRAPH 2014 Advances; Hillaire, "Physically Based and Unified Volumetric Rendering in
  Frostbite", SIGGRAPH 2015.

### Passes and cost
2560×1440 × 0.67 (1715×965), `--phase3-demo`, RTX 4070 Laptop. `Tools\dev\ab_bench.ps1`:
3 interleaved rounds of 400 `--bench` frames, local shadows on minus `--no-local-shadows`, median.

| Case | Graphics busy | Frame span | Async | Gate |
|---|---|---|---|---|
| `--lights 64 --pause-anim` (cached) | **+0.21 ms** (rounds +0.15 / +0.21 / +0.37) | +0.21 | +0.15 | ≤ 0.3 ✓ |
| `--lights 64` (character animating = moving) | **+0.47 ms** (+0.38 / +0.47 / +0.47) | +0.47 | +0.11 | ≤ 1.5 ✓ |
| default demo (4 torches, animating) | +0.22 ms (+0.12 / +0.22 / +0.25) | +0.22 | +0.01 | – |

Per pass (median deltas, ms):

| Pass | Queue | Cached 64 | Moving 64 | Default demo |
|---|---|---|---|---|
| Material Resolve (`LocalShadow` per shadowed cluster light) | gfx | +0.18 | +0.15 | +0.06 |
| RT Reflections Trace (hit shading) | gfx | +0.05 | ±0.01 | −0.02 |
| VSM Page Update (mark + alloc; skipped on still frames) | gfx | +0.004 | +0.11 | +0.05 |
| VSM Render Pages (dirty local pages) | gfx | 0.00 | +0.19 | +0.10 |
| VSM Page Culling | gfx | 0.00 | 0.00 | 0.00 |
| Volumetric Fog Local Shadows (new, half-res) | async | +0.14 | +0.13 | +0.07 |
| Volumetric Fog Inject | async | +0.03 | +0.10 | +0.08 |

Memory: page table + tags + requests +1.5 MiB, fog visibility 80×45×32 R16F = 225 KiB
(transient), per-slot views 3 KiB/frame upload. Pool residency with 64 lights: 889 / 2048 pages at
800×492 and ~1700 / 2048 at target res.

How the cached gate was reached on 2026-12-18 (cached, same method): +0.37 ms graphics at the start
(Resolve +0.25, RT reflections +0.05, the rest was async contention). The half-res fog visibility
took the fog's shadow work from +0.34 to +0.17 ms async, then the in-register view took the
Resolve from +0.25 to +0.17. Shader probes (a variant stubbing each part) showed that register
pressure costs nothing (a never-taken branch around the code = no change), the per-light view load
cost ~0.09 ms and the table + pool lookup ~0.11 ms.

### Switch and authoring
- `RenderSettings::localLightShadows` (default **on**). Render Settings checkbox "Local Light
  Shadows (VSM)" with tooltip. `--no-local-shadows` (editor and packaged game) = no slots, every
  local light unshadowed, previous image and cost (all T9.1 passes skipped, `Light.shadowSlot =
  ~0u`). `--local-shadows` still forces it on (kept for scripts).
- `LightComponent::castShadows` (default true) per spot/point light. Slots go first-come to
  shadow-casting lights in the primary view, 64 at most; lights 65+ stay unshadowed.
- Measurement and test flags (editor only): `--pause-anim` (skinned dt = 0, the cached case),
  `--spot-lights` (the `--lights N` grid becomes 2.5 m high spots tilted 60° down).
- Content: the built-in **Torch Pillar** prefab's light moved into a child entity "Flame Light",
  0.6 m above the emitter (0.84 m above the pillar top). At the emitter, the pillar top shadowed
  the ground within 4.7 m and the warm pool vanished. Now the shadowed square at the base reaches
  1.6 m. The particles and the audio stay on "Flame".
- Stats: `vsmLocalLights` in the Stats panel and on the `Shadows:` telemetry line.

### Code map
- `Engine/Source/Render/WorldRenderer.cpp`:
  - `assignShadowSlots()` (stable slots, `m_localShadowOwner`).
  - `GpuLocalShadowView` views and the per-slot reset mask (`m_prevLocalViews`).
  - The "VSM Page Update" local mark/alloc dispatches and the still-frame skip
    (`m_vsmLocalStillFrames`).
  - The local invalidation groups in `VsmInvalidateCS` (y ≥ 10).
- `Shaders/World/VsmCommon.hlsli`: local layout (`kVsmLocalBase`, `VsmLocalEntry`,
  `VsmLocalProject`, `VsmLocalSelectMip`, `VsmLocalSphereInPage`, `LocalShadowView`).
- `Shaders/World/Vsm.hlsl`: `VsmMarkLocalCS`, local branches of Free / Invalidate / Alloc (mip
  order, push `[11]`) / Cull / AS / MS.
- `Shaders/World/Shading.hlsli`: `VsmLocalViewOfLight`, `LocalShadow`, the call in the cluster
  light loop.
- `Shaders/World/Atmosphere.hlsl`: `FogLightUnshadowed`, `FogLocalLights`, `FogLocalVisibility`,
  `FogLocalShadowCS`, and the slotted-light block of `FogInjectCS` (push `[6]` = visibility SRV).
- `Engine/Source/Render/AtmosphereRenderer.cpp`: pass "Volumetric Fog Local Shadows"
  (`m_fogLocalShadow`, `kFogLocalX/Y/Z`).
- `Engine/Source/World/Prefab.cpp`: Torch Pillar "Flame Light".
- `Editor/EditorApp.cpp`: `--spot-lights` in `createLightGrid`, `--pause-anim`, and the
  deterministic input freeze (below). `Engine/Source/Platform/AppWindow.cpp`:
  `setInputFrozen`.
- `Tools/dev/ab_bench.ps1`: interleaved A/B with per-pass means from `--bench` JSON, under
  the GPU lock.

### Verification
- BUILD_OK with no new warnings. VALIDATE_OK with the feature on by default: self-tests, GBV and
  debug runs, packaged game, GpuDrivenDemo, 0 D3D12/GBV errors. `--gpu-validation
  --deterministic --phase3-demo --lights 64 --local-shadows --time 21.5` gave 0 errors.
- Shots I looked at:
  - Torches at night on/off (above).
  - 16 spot lights (`--lights 16 --spot-lights`): grass, character and pillar shadows inside the
    tilted spot pools, clean cone edges.

    ![spot shadows on / off](img/t91_spot_shadows.png)
  - A forced pool overflow (shader hack `kVsmLocalMipBias = -2`: 2048 / 2048 resident, 134
    pages/frame rendered) looks the same as the normal run (889 / 2048): no missing or blocky
    pages; the mip-order fallback works.
- Fog half-res visibility vs. a per-froxel full-res reference (same build, deterministic, night,
  64 lights): viewport 45.3 dB, 0.12 % of pixels > 0.05, max 0.12. Run-to-run noise is 69 dB.
  The difference is a slightly softer glow where a light sits just above the ground (half-res
  cells straddle the ground plane) and softer grass shafts.

  ![fog: half-res (left) / full-res reference (middle) / diff ×8](img/t91_fog_halfres_vs_full.png)
- In-register view vs. loaded view: 76 dB vs. the previous build (identical).
- Golden images (`Tools/golden`) re-baked, since the default image changed (local shadows on,
  torch light moved). They had already been stale on main since T8.7/T9.3: 35.8 / 34.3 / 42.6 /
  41.2 dB. Re-runs give 90–99 dB, 0 % bad. Backups of the old goldens are in
  `Tools/logs/backup/2026-12-18-t91/golden/`.
- **Fix found on the way (T6.2):** the golden compares were flaky because the real mouse cursor
  resting over the editor window hover-highlighted an Outliner row (0.8 % "bad" pixels, all in the
  UI). Offline `--deterministic --frames` / capture runs now freeze OS input
  (`AppWindow::setInputFrozen`).

### Known limitations
- Forward / CSM path (`--forward`, `--csm`): local lights stay unshadowed (local VSM lives in the
  virtual shadow path). The `vsmLocalLights` stat still counts the assigned slots there.
- Slots are first-come, not sorted by projected size. With more than 64 shadow-casting lights in
  view, the 65th+ stay unshadowed even if they are closer.
- Fog shadows are half-res: thin shafts are softer, and a light right above the ground has a
  slightly dimmer core glow in fog.
- The `LocalShadow` cost grows with shadowed lights per cluster (no luminance cutoff: without
  exposure in the resolve, an absolute cut would drop real light at distance).
- Torch-style lights still shade a square under their own mesh (physically right). In daylight
  the 28-intensity torch makes that square visible on the ground: a content-intensity matter.
- No occlusion culling of casters: a dirty page draws every caster in its frustum. T9.10 tried it, it cost more than it saved.

### Continuation
- Done in **T9.10**: static casters are cached per page; the pool HZB (decision 9 below) was tried and dropped.
- Slot priority by projected size / distance (`assignShadowSlots`, marked `shortcut`).
- Luminance-relative skip of `LocalShadow` for dim lights, once the resolve has exposure.
- Per-instance "don't shadow my own light" (torch pillar), if the content wants it.

## T9.2 — Screen-space contact shadows

### Technique
The VSM resolves shadows down to roughly its finest clipmap texel (a few cm near the camera, much
coarser further out) and needs a normal/depth bias, so thin and touching details (grass blades on
the ground, the character's limbs, plates on a pillar) lose the shadow right where they meet a
surface. A short screen-space ray march fills that gap:

- `ContactShadowCS` (`Shaders/World/Gtao.hlsl`) runs at half render resolution (one thread per 2x2 block, marching the block's centre full-res pixel) on the
  visibility depth, right after GTAO and before the material resolve (graphics queue).
- The pixel's view-space position is rebuilt from depth (same `ViewPosition` as GTAO); the sun
  direction is rotated into view space.
- 16 steps toward the sun, ray length `clamp(0.02 * viewZ, 0.2, 1.0)` m (0.2 m near the camera,
  1 m from 50 m on, so the screen-space length stays roughly constant).
- Each step is projected back to a pixel and compared with the depth there: a step that lies
  behind the depth by more than `bias = 0.0015 z + 0.01` m (self-shadow guard) and less than
  `thickness = 0.05 + 0.01 z` m (so a step behind a thin object doesn't shadow forever) is
  occluded. The occlusion fades with the hit index (soft tail) and over 60–120 m (VSM takes over).
- Start offset: interleaved gradient noise (Jimenez 2014), rotated every frame; TAA integrates it.
- Output: `R8_UNORM` "ContactShadow" at half render res (1 = lit), transient, bilinearly upsampled in the resolve, which does
  `shadow = min(VSM shadow, contact) * cloud * terrain` (`Shading.hlsli`, sun branch).

Sources: Bend Studio, "Screen Space Shadows" (Graham Aldridge, SIGGRAPH 2023 Advances in
Real-Time Rendering) for the idea and the parameters; interleaved gradient noise from Jimenez,
"Next Generation Post Processing in Call of Duty: Advanced Warfare" (SIGGRAPH 2014).

### Decisions / deviations from the plan
- **Plain per-pixel march, not Bend's wave traversal.** Bend's shared-memory wavefront traversal
  is a bandwidth optimisation for long rays on consoles; at 16 steps the depth reads hit L1/L2 and
  the pass is cheap enough (see costs). Kept as a continuation item if a profile shows it latency
  bound.
- **Local lights inline in the resolve, top 4 per cluster cell.** Rather than 4 more R8 channels in
  the compute pass, the resolve marches `LocalContactShadow` for the first 4 lights of the pixel's
  cluster cell: 8 steps toward the light *position* (ray `min(clamp(0.02 z, 0.2, 1), 0.9 · dist)` m
  so it never marches past the light), same bias / thickness / soft tail / distance fade as the sun
  pass, full-res depth (`WorldViewCB::contactDepthSrv`). Its result is min()'d with the T9.1 local
  VSM term (`LocalShadow`). "Per tile" became "per cluster cell", the light list the resolve
  already walks.
  - **Ranking in `ClusterCS`, not per pixel.** With contact shadows on (push [3] = 1), the cluster
    pass scores each of the cell's lights by `luminance · window² / d²` at the cell centre and
    moves the best 4 to the front of the cell's list (lane-0 partial selection sort; light sums
    don't depend on list order). The first version ranked per pixel in the resolve (4-slot
    insertion over the whole cell list); that alone cost ~0.17 ms of resolve time at 64 lights,
    the marches only ~0.07 ms. Per-cell ranking cut the resolve delta from +0.27 to +0.09–0.11 ms;
    the cluster pass grew by ≤ 0.006 ms. The score uses the cell centre: scoring at the cell point
    closest to each light ties every light that is inside a big cell at the d² floor, and on the
    64-light test it found half as many occluders (1.1k vs 2.2k changed pixels).
  - **Lit-side test on the true face normal.** The first enabled run darkened whole grass blades
    (`img/t92_local_grass_offon.png`, `img/t92_local_diff.png`). Cause: the visibility-buffer
    resolve hard-codes `frontFace = true`, and the grass loft's interpolated normals can point away
    from the triangle the camera actually sees, so lights *behind* the visible blade face passed
    `dot(geoN, l) > 0` and the march hit the blade's own depth straight away. `SurfaceInput` now
    carries `faceNormal`, the triangle's geometric normal turned toward the camera (meshlet resolve:
    cross product of the three world positions it already has; forward and translucent: screen
    derivatives of the world position). The march only runs when `dot(faceNormal, l) > 0`. After
    the fix the on/off difference is at blade roots and object bases only
    (`img/t92_local_contact.png`).
- **Visibility-buffer path only**, like GTAO. `--forward` has no depth pre-pass to march;
  it keeps the plain VSM term (`contactShadowSrv = kInvalidIndex`).

### Passes and cost
Measured 2026-12-18 with `Tools/dev/ab_bench.ps1` (interleaved A/B from `--bench` JSON, 400 frames,
3 rounds) at 2560x1440 x0.67 (1715x965 render, half res 858x483), A = on vs B = `--no-contact-shadows`:

| Pass | `--phase3-demo` | `--phase3-demo --lights 64` |
|---|---|---|
| Contact Shadows (sun, graphics) | 0.037 ms | 0.037 ms |
| Material Resolve delta (sun sample + local marches) | +0.077 / +0.108 / +0.101 ms | +0.087 / +0.111 / +0.074 ms |
| Light Clusters delta (top-4 ranking) | ≤ 0.002 ms | +0.001 / +0.005 / +0.006 ms |
| Graphics busy delta (median of 3) | **+0.064 ms** (0.051 / 0.129 / 0.064) | **+0.121 ms** (0.121 / 0.179 / 0.064) |

Within the 0.2 ms budget in both cases. The round spread (up to ±0.06 ms) is run-to-run noise of
the whole frame; the per-pass timers are steadier. Before the per-cell ranking the 64-light case
was +0.27 ms busy (resolve +0.27).

### Authoring / switches
- `RenderSettings::contactShadows` (default on) · editor Render Settings > "Contact Shadows"
  checkbox (tooltip) · `--no-contact-shadows` in the editor and in the packaged game.
- Off = the pass is not added and the resolve sees `contactShadowSrv = kInvalidIndex` and
  `contactDepthSrv = kInvalidIndex` (no local marches) and `ClusterCS` skips the top-4 re-ordering,
  i.e. the previous image and cost. `--white-furnace` turns it off.

### Code map
- `Shaders/World/Gtao.hlsl` — `ContactShadowCS`.
- `Shaders/World/Shading.hlsli` — min() with the VSM in the sun branch of `ShadeSurfaceEx`;
  `LocalContactShadow` for list positions 0..3 in the clustered light loop; `SurfaceInput::faceNormal`.
- `Shaders/World/Cluster.hlsl` — `ClusterCS` puts the cell's 4 brightest lights first (push [3]).
- `Shaders/World/Meshlet.hlsl`, `Forward.hlsl`, `Translucent.hlsl` — fill `faceNormal`.
- `Engine/Source/Render/AtmosphereRenderer.cpp` — `addContactShadowPass` (PSO `World.ContactShadow`).
- `Engine/Source/Render/WorldRenderer.cpp` — pass declared after GTAO (4b1b), read by the resolve.
- `WorldViewCB::contactShadowSrv` (took over T9.1's pad dword) and `contactDepthSrv` + `t92Pad[3]`
  (appended, +16 B) ↔ `WorldShared.hlsli`. Both set only inside the resolve pass.
- `Engine/Include/Acheron/Render/WorldRenderer.h` — `contactShadows`, `stats.contactShadowsActive`.
- `Editor/EditorPanels.cpp`, `Editor/EditorApp.*`, `Editor/main.cpp`, `Runtime/GameMain.cpp`.

### Verification
- Lit shots: `Docs/Graphics/img/t92_on.png` / `t92_off.png` (`--phase3-demo`, 200 frames), close-ups
  `t92_grass_on/off.png`, `t92_char_on/off.png`. In the lit image the difference is subtle (the
  term only darkens a few pixels at each contact).
- Shadow-term view (`--phase3-demo --deterministic --view 6`, on vs `--no-contact-shadows`):
  `t92_shadowterm_on.png` and the x8 amplified difference `t92_shadowterm_diff.png`. 12.6k of
  ~360k pixels change; the changes are at the grass blade roots, the character's legs, pillar and
  post edges, tree branch undersides and the sphere terminators. Those are the small details the
  VSM misses, so the term does what it should.
- 2026-12-18 (final): `img/t92_sun_contact.png` (`--phase3-demo --deterministic`, 240 frames;
  left off, middle on, right x4 diff): darker contacts at the grass roots and the character's
  feet. `img/t92_local_contact.png` (`--lights 64 --time 21.5`, night; local march replaced by a
  no-op vs real; x8 diff): changes only at blade roots and object bases, no blade darkening.
  `img/t92_objects_contact.png` (gold vs new `cmp_objects10k_csm`): the sphere, cylinder and torus
  bases.
- run_build -ShowWarnings → BUILD_OK (no warnings). Full run_validate (2026-12-18) → VALIDATE_OK,
  0 debug-layer / GBV errors; 64-light run with `--gpu-validation` → 0 errors. Golden WARNs
  cmp_phase3_default 54.96 dB, cmp_phase3_horizon 56.88 dB, cmp_objects10k_csm 50.34 dB. I checked
  each x8 diff: every change is inside the viewport at object edges and contacts. Those three
  goldens were re-baked (old ones in `Tools/logs/backup/2026-12-18-t92/golden/`); cmp_forward passed
  unchanged.

### Known limitations
- Screen-space: occluders off screen or hidden behind other geometry cast no contact shadow;
  the constant thickness can miss very thin occluders seen edge-on, or over-darken behind thick
  ones close to the camera.
- No forward path. Local-light contact shadows are full-res inline marches inside the resolve
  (their cost is part of "Material Resolve", not a separate timer), and lights ranked 5+ in a
  cell get none. The ranking is per cluster cell (cell-centre score), so the chosen 4 can change
  at cell borders; with 64 overlapping lights no seam was visible, but very dense light grids could
  show one.
- Not used by volumetric fog or translucency (they keep the VSM term).

### Continuation
1. If the local marches grow in the resolve cost (more steps, many lit pixels), move them into
   the half-res compute pass (4 R8 channels, using the same cell order) like the sun.
2. Bend-style wave traversal (group-shared depth strip along the light's screen direction) if
   the pass becomes latency bound at higher step counts.
## T9.3 — Bent normals and directional occlusion

![bent normals on](img/t93_bent_normals_on.png) ![bent normals off](img/t93_bent_normals_off.png)

(`--phase3-demo`, 200 frames; left on, right `--no-bent-normals`. The scene is mostly open ground,
so the difference is subtle: the crease ambient at pillar bases, the box stack and the character
picks up the visible sky direction instead of the flat normal.)

### Technique
- **Bent normal** (Jimenez et al. 2016, *Practical Real-Time Strategies for Accurate Indirect
  Occlusion*, SIGGRAPH course): for each GTAO slice the cosine-weighted mean direction of the
  unoccluded arc `[h0, h1]` (angles from V toward the slice direction, `n` = projected-normal
  angle) is integrated in closed form:
  `t0 = (6 sin(h0-n) - sin(3h0-n) + 6 sin(h1-n) - sin(3h1-n) + 16 sin n - 3(sin(h0+n) + sin(h1+n))) / 12`,
  `t1 = (-cos(3h0-n) - cos(3h1-n) + 8 cos n - 3(cos(h0+n) + cos(h1+n))) / 12`,
  slice vector `projLen * (t0 * T + t1 * V)` with `T` = slice direction orthogonalised to V.
  Slices are summed and normalised (view space).
- **Storage:** the GTAO raw + denoised targets become `RGBA8_UNORM` (x = AO, yzw = bent normal
  * 0.5 + 0.5). The existing 4x4 depth-aware denoise averages all four channels; the resolve
  renormalises.
- **Irradiance lookup:** the resolve rotates the bent normal to world space
  (`mul((float3x3)view, b)`) and blends `normalize(lerp(n, bent, 1 - ao))` — fully open surfaces
  keep their shading normal (the depth-derived bent normal is faceted), occluded ones bend toward
  the visible sky. Both `SkyIrradiance` and `SampleDdgiIrradiance` use it.
- **Specular occlusion:** `ConeSpecularOcclusion` (Shading.hlsli) = solid angle of the
  reflection cone that lies inside the visibility cone, divided by the reflection cone's solid
  angle. Visibility cone: axis = bent normal, `cos a = sqrt(1 - ao)` (cosine-weighted AO).
  Reflection cone: axis = `reflect(-v, n)`, `cos a = 0.1^(alpha^2)` (alpha = roughness^2, the
  usual GGX-lobe fit). Cap intersection: smoothstep approximation of Oat & Sander 2007
  ("Ambient aperture lighting"), as in Jimenez 2016. Clear-coat occlusion keeps the Lagarde
  formula (no second reflection direction is worth the ALU).

### Passes and cost
RTX 4070 Laptop, `--phase3-demo`, editor default viewport, 300-frame summary:

| Pass | off | on | delta |
|---|---|---|---|
| GTAO | 0.088 ms | 0.095 ms | +0.007 |
| GTAO Denoise | 0.030 ms | 0.031 ms | +0.001 |
| Material Resolve | 0.413 ms | 0.424 ms | +0.011 |

`perf.ps1` A/B (3 rounds, graphics frame span, A = on, B = off): 1.990/1.996/1.952 vs
1.971/1.889/1.955 ms → median +0.035 ms (round-to-round noise is ±0.05 ms). Under the +0.05 ms
budget at this resolution; at 1440p render scale the GTAO/denoise deltas scale with pixel count
(RGBA8 vs R8 bandwidth), estimate ≤ +0.05 ms — re-measure with `--viewport-size` when tuning.

### Switch
- `RenderSettings::bentNormals` (default on), editor checkbox **GTAO Bent Normals** (below the GTAO
  sliders), CLI `--no-bent-normals` in AcheronStudio and AcheronGame.
- Off: GTAO targets stay `R8_UNORM`, GtaoCS skips the bent-normal math (push constant 3 = 0),
  the resolve uses the shading normal and the Lagarde specular occlusion → the previous image.
- Telemetry: `GTAO: on | bent normals: on` line in the `--frames` summary; stats panel shows
  `GTAO on+bent`.

### Code map
- `Shaders/World/Gtao.hlsl` — `GtaoCS` bent-normal integral, float4 output; `GtaoDenoiseCS` float4.
- `Shaders/World/Shading.hlsli` — `ConeSpecularOcclusion`; AO/bent read moved before the
  irradiance lookup in `ShadeSurfaceEx`.
- `Shaders/World/WorldShared.hlsli`, `Engine/Source/Render/WorldViewConstants.h` —
  `kAtmoBentNormal = 256` atmoFlags bit (aoSrv holds the bent normal).
- `Engine/Source/Render/AtmosphereRenderer.cpp` — `addGtaoPasses(..., bentNormals)` picks the
  format and push flag.
- `Engine/Source/Render/WorldRenderer.cpp` — passes the setting, sets the flag in the resolve,
  `WorldRendererStats::bentNormalsActive`.
- Editor: `EditorPanels.cpp` checkbox/tooltip/stats, `EditorApp.cpp/.h` + `main.cpp` CLI;
  `Runtime/GameMain.cpp` CLI.

### Verification
- `run_build -ShowWarnings` BUILD_OK; `run_validate` VALIDATE_OK (0 debug-layer / GBV errors).
  Golden-image compares warn (expected: indirect lighting changed): phase3_default 42.1 dB,
  phase3_horizon 35.3 dB, objects10k_csm 44.5 dB, forward 38.9 dB. Goldens not re-baselined here.
- Screenshots above inspected.

### Known limitations
- The bent normal comes from the depth-reconstructed (faceted) normal, not the material normal;
  the `1 - ao` blend hides that on open surfaces. Normal-mapped detail does not bend it.
- 8-bit bent normal storage: ~1° quantisation, fine for diffuse irradiance.
- Forward path (`--forward`) has no GTAO, so no bent normals there (unchanged).
- The phase3 demo has few deep creases; a dedicated crease test scene (corner/room) would show
  the effect better.

### Continuation
- Feed the bent normal to DDGI probe visibility / RT reflections fallback (T9.x).
- Use the visibility cone for directional sky shadowing of the sun-less ambient (cone vs sky SH).
- Re-baseline the golden images once the Phase 9 lighting changes settle.

## T9.4 — DDGI probe relocation and classification

### Technique
The DDGI volume is a camera-following 12x6x12 grid (2.5 m spacing by default, cell-aligned).
Before T9.4 every probe sat on its grid point and traced 64 rays every update, wherever it was.
Probes under the terrain or inside objects saw back faces, so their irradiance was wrong. Rays
were also spent on empty air.

Each probe now has a float4 in `DDGI.ProbeData`: xyz = offset from its grid point, w = state.
It is indexed by storage slot, so it scrolls with the atlases; scrolled-in probes start fresh.
The state is one of:

- **Active**: 64 rays, irradiance + visibility update.
- **Sleep**: no front-face hit within the box of the 8 cells around its grid point (the
  surfaces it can light). 32 rays, irradiance only; visibility keeps its last active value.
- **Off**: stuck inside geometry. It traces 16 rays only to notice when it can wake up, and
  gets irradiance alpha 0, which is weight 0 when sampled.

A new pass, **DDGI Probe Update**, runs after the atlas updates (they need the state the rays
were traced with). It uses one thread per probe traced this frame.

- **Relocation** (Majercik et al. 2021) uses the 16 fixed rays.
  - More than 25% back-face hits: the probe is inside geometry. Step through the nearest back
    face plus 0.1 spacing, if the new offset stays within ±0.45 spacing per axis, and mark the
    probe Off until a trace from the new spot is clear. A probe too deep to get out stays put
    and stays Off.
  - Otherwise, a front face closer than 0.2 spacing pushes the probe away from it.
  - A probe leaving Off is Active + Fresh for one update. Its atlas tiles then blend with
    hysteresis 0, from a full 64-ray trace at the new position.
- **Start nudge**: new and reset probes start 2% of the spacing above their grid point. The
  grid is cell-aligned, so over a y = 0 floor a whole layer lies exactly in the floor. Its rays
  start on the plane and miss it, so those probes would never find the floor (seen in the
  10k-objects scene).
- **Sampling** (`SampleDdgiIrradiance`) uses the relocated position for the probe vector and
  the Chebyshev test; trilinear weights stay on the grid, as in RTXGI. The weight is multiplied
  by the irradiance sample's alpha, so the Off state costs nothing extra. Fog's isotropic
  lookup uses the same alpha and needs no probe-data load. If all 8 probes are Off, the sample
  falls back to sky irradiance.

Sources: Majercik, Marrs, Spjut, McGuire, "Scaling Probe-Based Real-Time Dynamic Global
Illumination for Production", JCGT 10(2), 2021 (relocation and classification); Majercik et
al., "Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields", JCGT 8(2), 2019.
Implemented from the papers; no SDK code.

### Decisions / deviations
- **Fixed rays never blend into irradiance.** Rays 0..15 use fixed directions (stable
  relocation / classification). The first version blended them with the 48 rotated rays, and
  open ground read 4–7% darker than the sky-only bound (110 → 104). A fixed set samples the same
  directions every update, so its error never averages out. Same rule as RTXGI. Visibility
  keeps the fixed rays: a depth along a fixed direction is exact, and the extra coverage helps
  the narrow pow-32 lobe.
- **Sleeping probes trace 32 rays, not 16.** With only the fixed rays, a sleeping probe's
  irradiance would have the same bias. 16 extra rotated rays (their own full Fibonacci sphere)
  keep it unbiased. That costs 50% of a probe instead of 25%, which still meets the 30% goal.
  Sleeping probes stay sampled (fog and nearby surfaces use them). They also keep updating
  irradiance, so time of day and lights still reach them.
- **Off state in irradiance alpha instead of a branch on the probe data.** The first version
  loaded the probe state and skipped Off probes with `continue`. That cost +0.08–0.09 ms in
  the resolve. Probing showed the branch and the probe loads each cost part of it. Writing
  alpha 0 into Off tiles (the irradiance update keeps their rgb) made the state free; the
  resolve delta fell to +0.016–0.06 ms (only the offset load remains).
- **Gate scene.** The Phase 3 demo's walls (pillars, crates) are thinner than a probe cell,
  and no probe ends up inside one. Its dark leaks come from the probe layer under the terrain
  (126 of 144 bottom-layer probes are Off). I also checked the streaming gallery (0.3 m panels)
  and the 10k-objects scene (big wall, ground plane).

### Passes and cost
2560x1440 x0.67, `Tools/dev/ab_bench.ps1`, 400 frames x 3 rounds, A = on vs
B = `--no-probe-relocation` (median, rounds in brackets):

| Pass | `--phase3-demo` | `--objects 10000 --csm` |
|---|---|---|
| DDGI Ray Trace | +0.002 ms (0.026–0.028 ms) | +0.002 ms |
| DDGI Atlas Update | −0.018 ms (0.040 → 0.022) | −0.018 ms |
| DDGI Probe Update (new) | 0.014 ms | 0.013 ms |
| DDGI Probe Readback (new, 13.8 KB copy) | 0.004 ms | 0.003 ms |
| Material Resolve | +0.060 ms (0.022 / 0.060 / 0.063) | +0.016 ms (0.016 / 0.006 / 0.017) |
| Volumetric Fog Media | ±0.000 | +0.001 |
| **Graphics busy** | **+0.032 ms** (0.001 / 0.034 / 0.032) | **+0.015 ms** (0.028 / −0.001 / 0.015) |

**Rays per frame** (from the telemetry line; 216 of 864 probes per frame, round robin):

| Scene | Rays per frame | Change | Probe states |
|---|---|---|---|
| `--phase3-demo` | 8,052 of 13,824 | −42% | 207 active / 528 sleeping / 129 off |
| `--objects 10000 --csm` | 8,792 of 13,824 | −36% | |
| `--streaming-gallery` | 7,664 of 13,824 | −45% | |

The top three layers of the demo volume (open air) are all sleeping: −50% there. The goal was
−30% in open areas.

In these scenes the trace itself is cheap (0.026 ms for 216 probes), so the saved rays do not
show up as time yet. Sleeping probes skip a whole 32-lane warp of their 64-thread group, so
the saving scales with trace cost in heavier scenes.

### Switch and authoring
- `RenderSettings::ddgiProbeRelocation` (default on). Editor: Render Settings > "DDGI Probe
  Relocation" checkbox (tooltip). `--no-probe-relocation` in the editor and the packaged game.
- Off = probe data unbound (`ddgiProbeSrv = kInvalidIndex`): 64 rotated rays per probe, no
  probe pass, irradiance alpha 1. That is the previous image and cost. Toggling either way
  re-traces every probe for 30 frames; turning it on restarts all probes at their start point.
- Debug view: "Show DDGI Probes" (`--ddgi-probes`) now colours every probe within 60 m by state:
  green active, blue sleeping (smaller), red off (small, drawn on top because they sit inside
  geometry). A line joins a moved probe to its grid point. States come from a readback a few
  frames old.
- Stats panel line "DDGI probes  a active / s sleeping / o off / m moved, r of R rays".
  Telemetry: `DDGI probe relocation: on | probes ... | rays this frame r of R`.

### Code map
- `Shaders/World/DdgiCommon.hlsli`: states, `DdgiStorageIndex`, `DdgiProbeData`,
  `DdgiInitialProbeData`, relocated sampling, alpha weight, sky fallback.
- `Shaders/World/Ddgi.hlsl`: `DdgiRayDir` / `DdgiRayCount`, `DdgiTracedProbeData`,
  `DdgiProbeIsNew(coord, delta)`, state-aware trace / irradiance / visibility updates,
  `DdgiProbeUpdateCS` (pass 4).
- `Engine/Source/Render/WorldRenderer.cpp`: `ensureDdgi` (probe buffer + readbacks), the DDGI
  block (probe reset / toggle, push constants, "DDGI Probe Update" + "DDGI Probe Readback"),
  probe-state readback → stats + `ddgiProbeDebug()`, `ddgiProbeSrv` in the RT reflection /
  resolve / forward / translucent passes.
- `Engine/Source/Render/AtmosphereRenderer.*`: `FogInputs::ddgiProbe` → fog media pass.
- `WorldViewCB::ddgiProbeSrv` (took a `t92Pad` dword) ↔ `WorldShared.hlsli`; size unchanged.
- `Engine/Include/Acheron/Render/WorldRenderer.h`: setting, stats, `DdgiProbeDebug`.
- Editor: `EditorPanels.cpp` (checkbox, stats), `EditorApp.*` (CLI, overlay, telemetry),
  `main.cpp`; `Runtime/GameMain.cpp`.

### Verification
- `img/t94_probe_states.png`: probe debug view in the Phase 3 demo (left) and the 10k-objects
  scene (right; the floor layer moved up out of the ground plane, red Off probes below it).
- `img/t94_irradiance_off_on_sky.png`: DDGI irradiance view (`--view 12`), off | on |
  `--no-rt` (sky-only ambient, the upper bound for open ground). Ground patches (luma):

  | Ground patch | Off | On | Sky only |
  |---|---|---|---|
  | Right foreground | 108.6 | 110.0 | 110.8 |
  | Middle | 118.3 | 108.4 | 110.8 |
  | Left | 110.5 | 108.3 | 111.7 |

  The middle patch was brighter than the sky itself with relocation off: sky leaking up from
  under the terrain sheet. With relocation on, the big sphere's underside and the animated hero
  get brighter, because the probes under the terrain no longer pull them dark. Shadowed ground
  in the lit image: sky-only 104.3, off 99.4, on 98.1.
- Streaming gallery (0.3 m panels, no floor): wall irradiance within 1 luma between on and off.
  No leak there to fix; 48 probes inside panels are Off.
- `--phase3-demo --streaming-gallery` puts the gallery inside a terrain hill (the camera is
  underground). 601 of 864 probes are correctly Off there.
- 0 debug-layer / GBV errors: `--gpu-validation` runs of the demo, the flythrough and the
  64-light scene. run_build -ShowWarnings: BUILD_OK, no warnings.

### Known limitations
- The state is read back a few frames late for stats and the debug view only; the GPU uses
  its own state immediately.
- Probes that cannot get out within ±0.45 spacing stay Off; a thick wall can leave a gap with
  fewer probes (the remaining ones are renormalised; all 8 Off → sky irradiance).
- Relocation only pushes probes away; it never pulls them back once the geometry is gone
  (offsets reset when the probe scrolls out or DDGI resets).
- Sleeping probes keep their last active visibility. If geometry appears near one without
  being hit by its 32 rays, its visibility is stale until it wakes up.
- Classification uses the probe's own rays: a thin object hit by none of them leaves the probe
  asleep, with 32 rays instead of 64.

### Continuation
- T9.5 cascades: run the same classification per cascade. Far cascades are mostly sleeping, so
  the saving grows.
- Pack the probe data to 8 bytes (3x f16 offset + state) if the resolve's offset load shows up
  in a heavier scene.
- Use the bent normal (T9.3) for the probe lookup direction.

## T9.5 — DDGI cascades for distance

### Technique
Before T9.5, probe GI ended about 14 m from the camera; everything further out got plain sky light.
Now there are **4 nested camera-following volumes** with the same 12x6x12 probe layout. Each one has
3x the spacing of the previous one: 2.5 / 7.5 / 22.5 / 67.5 m, reaching 14 / 41 / 124 / 371 m.

- **Storage:** the cascades are stacked in the existing irradiance and visibility atlases, the
  probe-data buffer and the ray buffer. All of them use the same toroidal scrolling, relocation and
  classification as before (T9.4), scaled by their own spacing.
- **Sampling** (`SampleDdgi`): the finest cascade that contains the point, cross-faded into the next
  one over its outermost cell. If all 8 probes around a point are Off, the coarser cascade takes
  over. The resolve, forward, translucent, fog, RT reflection and probe-bounce paths all use it, so
  light also bounces between distant surfaces.
- **Update rate:** probes refresh every 4 / 8 / 16 / 32 frames by cascade. Far cascades use hysteresis
  0.9 instead of 0.95, so their response time stays bounded. After a reset every probe is traced for 30
  frames. When the instance set changes, the far cascades run at the base rate for 60 frames.
- **Past the last cascade:** sky light occluded by the terrain (`SkyIrradianceAt`). A 128x128 map over
  the largest terrain stores the share of the sky dome that stays visible, relative to the open
  slope. The blocked share sees the sky capture below the horizon (sunlit ground) instead.
  The map uses 16 azimuths of the T7.4 horizon march and the sky view factor of Dozier & Frew.

Sources: Majercik et al., JCGT 8(2) 2019 and JCGT 10(2) 2021 (multiple/nested DDGI volumes);
Dozier & Frew, "Rapid calculation of terrain parameters for radiation modeling from digital
elevation data", IEEE TGRS 28(5), 1990. Implemented from the papers; no SDK code.

### Decisions / deviations
- **3x steps and 4 volumes instead of 1 / 4 / 16 m.** With 12 probes per side, a 16 m volume reaches
  only 88 m, and the step asks for bounce light at 300 m. The base volume is unchanged, so
  "off" is the previous image.
- **A separate, sun-independent map instead of the T7.4 texture.** That one stores the horizon only
  along the sun's azimuth, which says nothing about the rest of the sky. The two share the march
  code (`TerrainHeights`).
- **CPU march in bands:** 4 rows per frame (about 1 ms per frame for 32 frames, 30 ms in total), once per
  terrain change. The old map stays in use meanwhile, so sculpting does not hitch.
- **Probe readback every 8th frame** (every frame with the probe view open): it only feeds stats.

### Passes and cost
2560x1440 x0.67, `ab_bench.ps1`, 3 rounds, on vs `--no-ddgi-cascades` (median):

| Pass | `--phase3-demo` | `--phase3-demo --gi-hills` | `--objects 10000 --csm` |
|---|---|---|---|
| DDGI Ray Trace | +0.009 ms (0.034) | +0.017 (0.052) | +0.008 (0.030) |
| DDGI Atlas Update | +0.011 (0.037) | +0.024 (0.039) | +0.012 (0.037) |
| DDGI Probe Update | +0.002 | +0.004 | +0.001 |
| DDGI Probe Readback (on the 1 in 8 frames it runs) | +0.008 | +0.007 | +0.006 |
| Material Resolve | +0.140 | +0.121 | +0.125 |
| Volumetric Fog Media | +0.043 | +0.048 | +0.041 |
| **Graphics busy** | **+0.198** (0.198 / 0.197 / 0.204) | **+0.218** (0.218 / 0.221 / 0.162) | **+0.171** (0.171 / 0.142 / 0.223) |

Most of the cost is sampling: pixels past 14 m used to read only the sky SH, now they read 8 probes.


- **Total DDGI, sampling included: about 0.3 ms** (DDGI passes 0.10, resolve 0.13, fog 0.06), measured in
  the demo against a run with DDGI sampling compiled out. Budget: 1.0 ms. RT reflection hits not included.
- **Worst case** (all 3,456 probes traced, the first 30 frames after a reset): 0.45 trace + 0.28 atlas
  + 0.03 probe update = 0.76 ms in the DDGI passes. Adding the sampling cost gives about 0.95 ms.
- Rays: 14,519 per frame in the demo (8,052 with the base volume only).
- Memory: the atlases grow from about 1.8 to 7.3 MB, the transient ray buffer from 0.9 to 3.5 MB.

### Switch and authoring
- `RenderSettings::ddgiCascades` (default on), "DDGI Cascades" checkbox, `--no-ddgi-cascades` in the
  editor and the packaged game. Off re-creates the single-volume atlases: previous image and cost.
- "DDGI Probe Spacing" scales every cascade.
- "Show DDGI Probes" draws all cascades: circle size follows the spacing. Coarse probes that lie inside
  a finer cascade are hidden.
- `--gi-hills`: test geometry, a 1 km hill terrain around the scene.
- Stats line "DDGI cascades n (reach m), terrain sky visibility"; same in the telemetry.

### Code map
- `Shaders/World/DdgiCommon.hlsli`: all addressing takes a cascade index; `SampleDdgiCascade`,
  `SampleDdgi`, `SampleDdgiIsotropic` (fog), `DiffuseAmbient`.
- `Shaders/World/Ddgi.hlsl`: push [10] = cascade, `DdgiRayBase`, `DdgiHysteresis`.
- `Shaders/World/WorldShared.hlsli`: `SkyIrradianceAt`. `WorldViewCB` grew by 144 bytes
  (`ddgiCascadeOrigin`, `ddgiCascadeScroll`, `terrainSkyVis`).
- `Engine/Source/Render/WorldRenderer.cpp`: `TerrainHeights`, the T9.5 sky-visibility block, cascade
  placement, `ensureDdgi(cascades)`, per-cascade dispatches.

### Verification
- `img/t95_hills_off_on.png`: hills 100–500 m out, lit (top) and irradiance (bottom), off | on. With
  cascades the slopes pick up grass and rock bounce instead of uniform blue sky light.
- **Hillside 300 m out**, point (210, 215): cascade 3 against cascade 0 measured from 5 m away
  (irradiance view, RGB): 102/113/123 vs 115/118/128. Brightness is within about 5%. Cascade 3
  is greener because it averages the grass around the local rock.
- `img/t95_cascade_consistency.png`: the demo sampled from cascade 0, 1, 2 and 3 upwards. The ground
  agrees; coarser cascades average colour over a wider area.
- Ground under the streaming gallery (occluded by the panels and the ground plane): cascades 0 / 1 / 2 read
  68/79/90, 67/76/90, 64/76/93 at the same spot. In a flythrough shot nearby, where the ground is below
  cascade 0, it reads 68/79/90 with cascades on and 78/92/114 with them off (sky light, too bright).
- `img/t95_terrain_sky_visibility.png`: past the last cascade, without | with the terrain map |
  difference x8. Only valleys and gullies beyond the cascades change.
- Off vs the build before this step: max difference 3 of 255, 0.00% of pixels over 2.
- `run_validate`: VALIDATE_OK, 0 errors. All 4 goldens re-baked: trees, pillars and crates past the old 14 m volume
  changed. The forward path changes most (35.7 dB): without GTAO its specular occlusion fallback is off
  wherever DDGI covers the surface, which now includes distant objects.
- 0 GPU validation errors (demo, and a flythrough over the hills).

### Known limitations
- Coarse cascades smear small occluders: a wall thinner than a cell darkens or tints a wide area.
- Probes that scroll into a far cascade start from a single 48-ray trace and then refresh only every
  8–32 frames, so they stay noisier for a few seconds after fast travel.
- Lighting changes take a few seconds to settle in the last cascade (32 frames per refresh).
- The sky-visibility map covers only the largest terrain and ignores meshes on it.
- Probe rays end at 1 km; beyond that they see the sky.

### Continuation
- Start scrolled-in probes from the coarser cascade's irradiance instead of a single trace.
- T9.6 (short-range GI) adds the detail below the 2.5 m base spacing.

## T9.6 — Short-range diffuse GI (screen-space + rays)

### Technique
The finest probes sit 2.5 m apart, so bounce light between objects closer than that was missing or
smeared. This step adds the first 3 metres at half resolution. Each texel answers two questions about
its hemisphere: which part is blocked by nearby surfaces and what light comes from them (`rgb`), and
which part stays open to the far field (`a`). The resolve then uses

    indirect diffuse = far field (DDGI / sky) * a + rgb

This replaces the GTAO multi-bounce colour, which guessed the bounce from the receiver's own albedo.
GTAO still provides specular occlusion and the bent normal.

1. **GI Prepare:** half-res guide (depth normal, depth), last frame's lit colour (the TAA history)
   reprojected per pixel, and motion. Moving instances use the triangle's previous transform.
2. **GI Trace:** one view-space slice per texel, 8 steps per side, into a 32-sector **visibility
   bitmask**. Sectors have equal cosine-weighted solid angle, so energy is a popcount. A sample blocks
   only the sectors between its front and an assumed 0.3 m thickness, so thin things do not shadow everything
   behind them.
3. **Ray fallback** (same pass): one ray, at most 3 m long, into a random sector the screen left open. That
   is 1/4 ray per pixel. It finds what is off screen or hidden. Hits are lit with a shadowed sun, up to 16 local
   lights and DDGI (`ShadeRayHit`, shared with the probe rays).
4. **Denoiser** (`SignalDenoiser`, reusable for T9.7 / T9.8): temporal accumulation up to 32 frames with depth
   and normal checks, history clamped to the 5x5 mean +- 1.5 sigma, a luminance variance estimate, 3 a-trous
   levels steered by it (the first is next frame's history), then a plane-aware upsample.

Sources: Therrien, Levesque, Gilet, "Screen Space Indirect Lighting with Visibility Bitmask" (2023);
Jimenez et al., "Practical Realtime Strategies for Accurate Indirect Occlusion" (2016) for the slice
integral; Schied et al., "Spatiotemporal Variance-Guided Filtering" (HPG 2017). The variance clamp idea comes
from Acheron v15's `RaytracedGIDenoise.hlsl`; the code is new.

### Decisions / deviations
- **Occlusion is estimated as "1 - blocked"** instead of summing open sectors: open ground gives exactly 1 every
  frame and carries no noise.
- **The ray goes only into open sectors**, so screen and ray results never count the same direction twice.
- **Ray hits include direct light, not only DDGI:** a sunlit wall just off screen is the main case, and DDGI alone
  would light it with bounce only.
- **History is capped at 8 frames on moving objects.** With 32, the faces of a turning block lagged by
  10–15 of 255 levels.
- **Needs TAA** (its history is the light source) and the meshlet path. `--forward` and orthographic views
  keep the previous result.

### Passes and cost
2560x1440 x0.67, `ab_bench.ps1`, 3 rounds, on vs `--no-ssgi` (median, ms):

| Pass | `--phase3-demo` | `--gi-room` | `--objects 10000 --csm` |
|---|---|---|---|
| GI Prepare | 0.081 | 0.063 | 0.077 |
| GI Trace (screen + ray) | 0.192 | 0.208 | 0.190 |
| GI Denoise Temporal | 0.057 | 0.058 | 0.066 |
| GI Denoise Spatial (3 passes, each) | 0.082 | 0.085 | 0.091 |
| GI Upsample | 0.062 | 0.058 | 0.068 |
| Material Resolve | +0.060 | -0.014 | +0.052 |
| **Graphics busy** | **+0.653** (0.657 / 0.653 / 0.638) | **+0.602** (0.602 / 0.587 / 0.695) | **+0.745** (0.745 / 0.672 / 0.749) |

Budget: 1.2 ms. Memory at that size: 16.5 MB of history per view.

### Switch and authoring
- `RenderSettings::shortRangeGi` (default on), "Short-Range GI" checkbox, `--no-ssgi` in the editor and the game.
- `shortRangeGiRadius` (3 m). `shortRangeGiRays`, "Short-Range GI Rays", `--no-ssgi-rays`: screen only. `--no-rt`
  implies it.
- Debug view 15 "Indirect Diffuse". It shows the ray result only: debug views overwrite the history that the
  screen trace reads.
- `--gi-room`: test scene, white floor between a red and a green wall with a turning block. `--play N`: play N
  frames, then pause, to compare a moving frame with the same pose settled.

### Code map
- `Shaders/World/Ssgi.hlsl` (prepare, trace), `Denoise.hlsl` (temporal, a-trous, upsample), `GiCommon.hlsli` (guide
  layout, positions), `RtHit.hlsli` (`ShadeRayHit`, moved unchanged out of `Ddgi.hlsl`).
- `Engine/Source/Render/ShortRangeGi.*`, `SignalDenoiser.*`; declared in `WorldRenderer.cpp` step 4b3.
- `Shading.hlsli`: `nearIrr`, `indirectDiffuse`. `WorldViewCB::giSrv` took a padding slot (same size).

### Verification
- `img/t96_room_off_on.png` (off | on, lit above, indirect light below): the red wall bleeds onto the floor beside
  it, the back wall and the sphere; the green wall onto the shadowed floor.
- **Screen vs rays:** with the screen trace disabled the lit room changes by 1.3 of 255 on average. At five
  checked spots the two agree within 5 levels per channel. Screen only (`--no-ssgi-rays`) is up to 9 levels off at them.
- **Still camera:** frame 200 vs 208 differs by 0.20 on average, 0.21 with the feature off.
- **Turning camera** (0.3 rad/s) vs the same pose settled: 8.5 on, 8.7 off. Both are dominated by auto exposure;
  only a strip at the incoming screen edge shows extra noise.
- **Turning block** (40 deg/s) vs the same pose settled: 1.18 on, 1.09 off (`img/t96_moving_block.png`, top right).
- Variance clamping changes the settled image by 0.37 on average, 6 at most.
- Off vs the build before this step: mean 0.001, 0.00% of pixels over 2.
- `run_validate`: VALIDATE_OK, 0 debug-layer and GBV errors. 3 goldens re-baked (grass bases, pillars, contact areas
  changed; 45.5 / 45.5 / 53.4 dB); the forward golden is unchanged.
- 0 debug-layer errors with `--no-rt`, `--forward`, `--binning` and 4 viewports.

### Known limitations
- Half resolution: creases thinner than about 2 pixels lose some of the full-resolution GTAO darkening.
- The light source is last frame's final image, so highlights and particles in front of a surface count as light it
  emits (clamped to luminance 10).
- Freshly revealed areas are noisier for a few frames. Light moved by another object settles over up to 32 frames.
- Ray hits see 16 local lights at most, without shadows (as the probe rays do).
- Rays stop 80 m from the camera; farther out the result is screen only.
- Skinned meshes have no per-vertex motion in this engine, so their history relies on the depth and normal checks.

### Continuation
- T9.7 (ReSTIR DI) and T9.8 (reflections) can reuse `SignalDenoiser`: one `DenoiserHistory` per signal, guide
  and motion from GI Prepare.

## T9.7 — Many-lights sampling (ReSTIR DI)

### Technique
The clustered path loops over every light near a pixel and has 64 shadow-map slots. With thousands of lights
most of them cast no shadow. From 1000 local lights on, each pixel instead picks one light by importance and traces
its shadow. Reuse over time and between neighbours makes that pick a good one.

1. **Light grid** (`LightGrid.hlsl`, per view): four nested camera-centred levels of 32x12x32 cells (8 / 16 / 32 /
   64 m cells). Each light is written into every cell it reaches (clear, count, allocate, fill).
2. **Emissive triangles** are lights too. Untextured, opaque emissive meshes with at most 256 triangles are listed on the
   CPU each frame, up to 16384 triangles.
3. **Material resolve** skips the clustered loop and writes normals, roughness, albedo and metallic for the next passes.
4. **ReSTIR Temporal:** 8 candidates from the pixel's cell, then last frame's reservoir (its history counts for at most 10 frames).
5. **ReSTIR Spatial + Rays:** 2 neighbours within 3-24 px, then the shadow ray for the chosen light.
6. **Denoiser** (`DenoiseDual.hlsl`): diffuse and specular without albedo, up to 40 / 32 frames of history, history
   clamped to 1.5 sigma of the neighbourhood, three 3x3 a-trous levels. The composite puts the albedo back.
7. **Ray hits** (DDGI, short-range GI, RT reflections) use the same grid: 8 candidates, 1 light, 1 shadow ray. Before, they
   looped over the first 16 lights without shadows.

Sources: Bitterli et al., "Spatiotemporal Reservoir Resampling for Real-Time Ray Tracing with Dynamic Direct Lighting"
(SIGGRAPH 2020); Schied et al., "Spatiotemporal Variance-Guided Filtering" (HPG 2017); Boksansky et al., "Rendering Many
Lights with Grid-Based Reservoirs" (Ray Tracing Gems II, 2021) for the world-space grid; Jarzynski and Olano, "Hash
Functions for GPU Rendering" (JCGT 2020).

### Decisions / deviations
- **Up to 3 shadow rays per pixel, not 1.** The step asked for one. With one, the lit side of every shadow edge went dark,
  because a neighbour in shadow was counted as if it could have picked the light. One extra ray per neighbour removes
  that: mean error against the reference 7.8 -> 4.9 of 255, for 0.03 ms in the small editor viewport.
  `ManyLightsInputs::unbiased = false` goes back to one ray.
- **The denoiser history is the image before the spatial filter.** Feeding the filtered image back, as SVGF does, carved
  rings into smooth falloffs around lights and flattened normal maps.
- **Probes average about three times longer** while the grid is active, and no probe ray may exceed 6x the probe's mean.
  Otherwise the bounce light pulsed. The cost is that bounce light reacts more slowly to a change.
- **Fireflies:** in GI, reflections and the direct light, a lone texel brighter than its neighbours is cut down to them.
- **No shadow maps for local lights while ReSTIR is on.** All 64 slots stay free for the sun.
- **Emission is counted once:** GI rays and the short-range GI skip the emission of meshes that are in the light list. On
  smooth surfaces their highlight fades out where RT reflections already show the emitter.

### Passes and cost
`--night-city 10000` (10,000 local lights + 4,800 emissive triangles), 2560x1440 x0.67, `ab_bench.ps1`, 3 rounds, against
`--no-restir` (median, ms):

| Pass | Street | Above the roofs |
|---|---|---|
| Light Grid | 0.320 | 0.289 |
| ReSTIR Temporal | 0.418 | 0.343 |
| ReSTIR Spatial + Rays | 0.585 | 0.403 |
| ReSTIR Denoise Temporal | 0.442 | 0.303 |
| ReSTIR Denoise Spatial (3 passes, each) | 0.215 | 0.167 |
| ReSTIR Composite | 0.177 | 0.092 |
| **Sum of the light passes** | **2.59** | **1.93** |
| Material Resolve | -0.500 | -0.756 |
| RT Reflections Trace | +0.132 | +0.152 |
| **Graphics busy** | **+2.419** (2.507 / 2.379 / 2.419) | **+1.346** (1.388 / 1.346 / 1.292) |

Goal: 3 ms. Whole frame at the street: 7.75 ms. `--no-restir` is cheaper but not equivalent: only 64 of its lights can cast
shadows, and its signs light nothing directly. Memory: 109 MB of history per view at this size (computed from the formats),
allocated only while ReSTIR runs.

**Off:** the demo without the switch, against the previous build, 3 rounds: busy +0.034 / +0.018 / +0.057 ms. The new build always ran
second, so part of that may be heat.

### Switch and authoring
- `RenderSettings::manyLights` (default on), "Many Lights (ReSTIR)" checkbox, `--no-restir` in the editor and the game.
- `manyLightsThreshold` (1000), "Many Lights From": local lights in the scene from which it takes over. `--restir` sets it to 0.
- `emissiveLights`, "Emissive Area Lights", `--no-emissive-lights` (editor and game).
- Needs ray tracing, the meshlet path, a perspective view and the Lit view. Otherwise the clustered path runs.
- `--night-city N`: test city with N lights, a turning searchlight and a turning crate (`--play N` to move them).
  `--restir-reference`: every light in the cell, one shadow ray each, no reuse. That is the ground truth used below.
- A scene can now hold 16384 local lights (was 4096).

### Code map
- `Shaders/World/ManyLights.hlsli` (grid lookup, light sampling), `LightGrid.hlsl`, `ReStirCommon.hlsli` (packing),
  `ReStir.hlsl` (temporal, spatial, reference, composite), `DenoiseDual.hlsl`; `GridLightAtHit` in `RtHit.hlsli`.
- `Engine/Source/Render/ManyLights.*`. In `WorldRenderer.cpp`: `appendEmissiveTriangles`, `declareLightGrid`, and the lighting
  passes after the resolve. `WorldViewCB` grew by 32 bytes.

### Verification
- `img/t97_night_city.png`: clustered | ReSTIR, reference | view from above. The lamp post, crate, cars and building corners cast
  shadows as in the reference; in the clustered image most of them are missing.
- **Mean difference to the reference** (street, of 255): ReSTIR 4.4, clustered 14.2. ReSTIR without emissive triangles, where the
  reference has no random sampling of its own: 3.5.
- **Moving light and crate** (`--play 100`): 5.1 against the reference at the same instant.
- **Still camera,** frame 200 vs 208: 1.8, the reference 1.2, clustered 0.3. So a slow residual shimmer remains (see limitations).
- **Turning camera** (0.3 rad/s) vs the same pose settled: 3.9; the reference 2.8, clustered 2.0.
- Off vs the build before this step (demo, GI room, 2000 lights): mean at most 0.005, 0.00% of pixels over 2.
- 0 debug-layer errors in the city with GPU validation, 4 viewports, `--binning`, `--forward` and `--no-rt`.
- `run_validate` (full): VALIDATE_OK, 0 debug-layer and GBV errors, all 4 goldens unchanged (83 dB or more). They contain no scene with
  1000 lights, so no golden covers ReSTIR yet.

### Known limitations
- **Shimmer:** about half of it comes from the bounce light, the rest from the sampling itself. It is strongest on distant facades with many
  overlapping lights.
- A few coloured specks remain on dark, distant facades.
- Normal-map detail and shadow edges are softer than in the reference.
- **Grass and other foliage components cast no local-light shadows** under ReSTIR: they are not in the ray tracing scene.
  Screen-space contact shadows (T9.2) are not applied to these lights either.
- Local lights use the standard diffuse + GGX model only: cloth, clear coat, anisotropy, foliage transmission and skin
  scattering ignore them under ReSTIR.
- Volumetric fog still gets the lights from the clusters, but without shadows.
- Textured, transparent, skinned or dense emissive meshes light the scene through GI only.
- The switch depends on the light count of the scene, so spawning lights across the threshold changes the look at once.

### Continuation
- T9.8 (reflections) can use `GridLightAtHit` for its hits, and `DenoiseDual` shows how to denoise two signals in one pass.
- T9.9 (area lights) can use the emissive triangle list as its reference.
- Less shimmer: resampled light at probe hits (ReGIR-style reuse per cell) instead of longer probe history.

## T9.8 — Hybrid reflections (screen space + rays, denoised)

### Technique
The old pass traced one ray per pixel before shading. It knew neither normal maps nor roughness maps, so puddles painted into a
texture reflected nothing. Reflections now run after the material resolve and use the final normal and roughness.

1. **Material resolve** writes the reflecting surface (normal, depth, roughness) and the factor the reflection is multiplied by.
   Traced share: all of it up to roughness 0.5, none from 0.65; the sky / DDGI lookup fills the rest.
2. **Pyramid:** nearest depth per 2 to 64 pixels. (The occlusion Hi-Z keeps the farthest depth, which a ray march cannot use.)
3. **Classify:** 8x8 tiles. Every pixel up to roughness 0.12 gets a ray, above that one pixel of each 2x2 quad, in turn.
4. **Screen Trace:** direction from the visible GGX normals, then a grid walk through the pyramid in pixel / depth space, at most 72
   steps. A hit takes last frame's final colour at that point. Near the screen border hits fade over to rays.
5. **Rays:** only the misses trace a DXR ray. If the screen shows the hit point, its colour is used, else the hit is shaded with sun,
   lights and DDGI.
6. **Resolve:** up to 12 rays of the neighbours, weighted by how well they fit this pixel's lobe.
7. **Temporal:** 3 to 24 frames. The history is read where the reflected image was, or where the surface was, whichever fits better.
   On curved surfaces the mirror equation gives the distance of the image.
8. **Spatial:** two a-trous levels, stronger with roughness. The composite then adds radiance x factor to the image.

Without ray tracing, misses fall back to the sky and DDGI.

Sources: Uludag, "Hi-Z Screen-Space Cone-Traced Reflections" (GPU Pro 5); McGuire and Mara, "Efficient GPU Screen-Space Ray
Tracing" (JCGT 2014); Stachowiak, "Stochastic Screen-Space Reflections" (SIGGRAPH Advances 2015); Dupuy and Benyoub, "Sampling
Visible GGX Normals with Spherical Caps" (HPG 2023); Schied et al., SVGF (HPG 2017). The confidence test between screen and ray
follows Acheron v15's `Ssr.hlsl`; its world-space march was replaced by the pyramid walk.

### Decisions / deviations
- **Strict screen hits when rays are available.** A ray that passes behind something ends the screen search and goes to DXR. Without
  ray tracing the search goes on and accepts thicker surfaces.
- **Hit shading got an ambient highlight** from the probes, and metals a diffuse stand-in. Otherwise the same wall was darker where a ray
  shaded it than where the screen did. Only reflections use this; GI rays are unchanged.
- **The weather layer's fine grain (T8.7) fades out below roughness 0.35** while this pass runs. It rippled mirrors and puddles, which
  the old pass could not show because it ignored shading normals.
- **No ambient occlusion on the traced part:** the ray finds the occluder itself.
- **Emitters in the light list** (T9.7) are dimmed in glossy reflections by the share ReSTIR already adds as a highlight.
- Debug view "RT Reflections" shows the traced radiance alone, before the factor.

### Passes and cost
2560x1440 x0.67, `ab_bench.ps1`, 3 rounds, against `--no-hybrid-reflections` (ms):

| Pass | Reflection lab | Night city, street | Phase 3 demo |
|---|---|---|---|
| Pyramid | 0.028 | 0.019 | 0.023 |
| Classify | 0.072 | 0.067 | 0.057 |
| Screen Trace | 0.184 | 0.233 | 0.046 |
| Rays | 0.067 | 0.169 | 0.032 |
| Resolve | 0.214 | 0.253 | 0.035 |
| Temporal | 0.241 | 0.261 | 0.032 |
| Spatial (2 passes, each) | 0.081 | 0.096 | 0.016 |
| Composite | 0.044 | 0.048 | 0.007 |
| **Sum** | **1.01** | **1.24** | **0.26** |
| Old trace + denoise | 0.205 | 0.461 | 0.176 |
| **Graphics busy, median** | **+0.809** (0.809 / 0.754 / 0.815) | **+0.762** (0.709 / 0.805 / 0.762) | **+0.046** (0.063 / 0.028 / 0.046) |

Budget: 1.5 ms. Memory: about 56 MB of history per view at this size (computed from the formats), allocated only while the pass runs.

### Switch and authoring
- `RenderSettings::hybridReflections` (default on), "Hybrid Reflections" checkbox, `--no-hybrid-reflections` (editor and game).
  Off = the ray-only pass from before.
- `screenReflections`, "Screen-Space Reflections", `--no-screen-reflections`: every ray goes to DXR. For comparisons.
- "RT Specular Reflections" off or `--no-rt`: screen only. "RT Reflection Strength" scales the traced share.
- Meshlet path, perspective views, Lit and RT Reflections views. `--forward` has no traced reflections, as before.
- `--reflection-lab`: puddles, eight metal balls (roughness 0.02 to 0.7), a mirror, a sign, a turning block (`--play N`).
  `--camera-strafe m` moves the camera sideways every frame.

### Code map
- `Shaders/World/Reflections.hlsl` (all passes), `ReflectCommon.hlsli` (surface packing, `RfShare`), `ShadeReflectionHit` in
  `RtHit.hlsli`, the outputs at the end of `ShadeSurfaceEx`.
- `Engine/Source/Render/HybridReflections.*`; in `WorldRenderer.cpp` `beginView` before the resolve and `addPasses` after the ReSTIR passes.
- `WorldViewCB`: `reflSurfaceUav` and `reflFactorUav` use the former padding, so its size is unchanged.

### Verification
- `img/t98_reflections.png`: old pass, new pass, reference (every pixel its own ray, averaged over 250 frames).
- **Mean difference to the reference** (of 255): wide view 1.6 (old pass 10.6), close to the balls 2.5 (old 9.7).
- **Still camera,** frame 260 vs 265: 0.44 to 0.48 (old 0.65 to 0.76).
- **Camera moving sideways** (0.02 m per frame): 5.0 to the still reference (old 11.4). Against its own settled image: 4.0, the old pass 3.8, so
  the new one changes slightly more in motion. 3.7 of that remains without any reflection history (TAA softness and the edges).
- **Off = before:** demo and material lab against the previous build: mean at most 0.001. The night city differs by 2.2, but two runs of
  the same build differ by 2.1 to 2.3 too, because ReSTIR is not repeatable. With `--no-restir` it is 0.001.
- 0 debug-layer errors with `--no-rt`, `--forward`, `--binning`, `--no-atmo`, 4 viewports; 0 with GPU validation in the lab with `--restir`
  and with 4 viewports. The packaged game is clean with both switches.
- `run_validate` (full): VALIDATE_OK, 0 debug-layer and GBV errors. Three goldens were re-baked because reflective objects changed (black rims and
  specks gone, the rest of the image equal); the forward one is unchanged. The final build matches all four at 70 dB or more.

### Known limitations
- **Wetness (T7.7) is not merged yet,** so wet surfaces were tested with puddles from a roughness map. The pass reads the final
  roughness and normal, so weather wetness should work without changes; that is untested.
- Bright glints that bounce between metals come out dimmer than in the reference: the firefly filter removes them.
- A thin outline can show where a screen hit and a ray-shaded hit meet (hidden part of the red wall in the lab's mirror).
- Reflected surfaces hit by a ray have no normal maps, decals or weather layers; foliage and terrain grass are not in the ray scene.
- Transparent surfaces do not trace; they keep the sky lookup. Cloth keeps it too.
- Clear coat uses one lobe, the smoother of coat and base.

### Continuation
- When T7.7 lands: check rain puddles, then the share for thin water films.
- T9.9 (area lights) should fade its analytic highlight the way `RfEmitterScale` does for emissive meshes.
- More quality for 0.1 ms in the small editor viewport: a ray for every pixel (`kRfFullRate = 1.0`), error 2.5 -> 2.3.

---


## T9.9 — Area lights (LTC) and emissive meshes

![Area lights](img/t99_area_lights.png)

### Technique
Light types **Rectangle** and **Disk** (an ellipse if width and height differ), one- or two-sided.

1. **Tables:** the engine's GGX lobe is fitted with a clamped cosine under a 3x3 matrix for 64 x 64 pairs of roughness and view angle.
   `AcheronStudio --cook-ltc <file>` runs the fit (5 s on all cores: importance-sampled cubed error, Nelder-Mead simplex, every cell starts
   at its neighbour's result). The result is committed as `LtcTables.inl`, so nothing is fitted at run time.
2. **Highlight:** the light's outline goes through the inverse matrix. The cosine integral over the transformed shape has a closed form,
   which gives the stretched highlight without samples or noise. **Diffuse** is the same integral without the matrix.
3. **Rectangle:** Lambert's edge sum. `acos(x) / sqrt(1 - x^2)` uses an own rational fit (error 6e-7).
4. **Disk:** the cone through an ellipse is a quadric. Its form factor follows from one eigenvalue of the dual quadric
   `c c^T - x x^T - y y^T`. The direct quadric has the needed axis at its smallest eigenvalue and gave noise in long, thin highlights.
5. **Horizon:** a sphere light of the same form factor is clipped instead of the shape. The table for that is integrated by the same tool.
6. **Soft shadows:** the light uses a local shadow map slot (T9.1) seen from its centre. 5 taps look for blockers, 8 taps average the light's
   points through the mean blocker distance. Taps are moved onto the receiver's plane, so a floor never shadows itself.

Also covered: ReSTIR and the GI / reflection rays (random point on the light, or the diffuse integral), fog (solid angle), clear coat (second
highlight with its own roughness). Sheen, wrapped diffuse and transmission treat the light as one direction of the same solid angle.

Sources: Heitz, Dupuy, Hill, Neubelt, "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines" (SIGGRAPH 2016); Hill and
Heitz, "Real-Time Area Lighting: a Journey from Research to Production" (SIGGRAPH Advances 2016); Heitz and Hill, "Real-Time Line- and
Disk-Light Shading" (SIGGRAPH 2017 course); Fernando, "Percentage-Closer Soft Shadows" (2005). Written from the papers: no code or tables
were taken over.

### Emissive meshes
- **DDGI:** a probe ray that hits an emissive mesh takes its glow, as before.
- **ReSTIR (T9.7):** untextured emissive meshes are lights of their own, one per triangle.
- **A mesh that shows an area light:** put the emissive mesh on the light's entity or make it a direct child. Its glow is then left out of
  GI and probe rays, because the light already delivers it. Turn off its Cast Shadows. Set the emission yourself: intensity divided by area.
- **Highlight and reflection share the work,** so the source does not show twice: up to roughness 0.08 the reflection shows the mesh, from 0.2
  on the light's highlight does. With ReSTIR the hand-over stays at 0.28 to 0.55, because its highlight is sampled and noisier.

### Decisions / deviations
- **Intensity is candela along the normal.** Resizing a light changes how soft it is, not how bright a distant wall gets.
- **Separate resolve shaders** (`AREA_LIGHTS=1`) are used only when the scene has area lights. In one shader the extra code cost every other
  scene 0.2 ms (64 point lights).
- **Fixed, from T9.1:** without a shadow-casting sun the shadow maps were off, so night and indoor scenes had no local-light shadows on the
  clustered path. The local pages now run alone. Such scenes change and pay for their shadows; `--no-local-shadows` gives the old image.
- **Fixed, from T9.7:** ReSTIR and grid shadow rays start slightly off the surface but were not shortened by that. Straight below a light with
  a surface they hit the light itself and the spot went dark.

### Passes and cost
No new passes, the work is in Material Resolve. 2560x1440 x0.67, `ab_bench.ps1`, 3 rounds, median (ms). The lab has six lights whose ranges
cover the whole floor:

| Lab, against `--no-area-lights` | Material Resolve | Graphics busy |
|---|---|---|
| Soft shadows on | +2.13 (1.02 -> 3.17) | +2.11 |
| `--no-local-shadows` on both | +0.06 | +0.11 |

So a light that covers the screen costs about 0.35 ms, nearly all of it the soft shadow.

Scenes without area lights, new build against the previous one: demo with 64 lights, resolve +0.008 (0.008 / -0.010 / 0.024); `--forward`,
busy +0.006 / +0.032; night city with ReSTIR, busy -0.069 / -0.062. Memory: two 64 x 64 RGBA16F tables, 64 KiB.

### Switch and authoring
- Create > Rectangle Light / Disk Light. Fields: Width, Height (metres, times the scale), Two Sided, Color, Intensity, Range, Cast Shadows.
- `RenderSettings::areaLights` (default on), "Rectangle / Disk Lights" checkbox, `--no-area-lights` (editor and game). Off = they shade as an
  80 degree spot light of the same intensity.
- `--area-light-lab`: five panels over floor strips of roughness 0.06, 0.15, 0.3, 0.5 and 0.8, a ceiling panel, a ball per shading model.

### Code map
- `Engine/Source/Content/LtcFit.cpp`, `LtcTables.inl`, `Engine/Include/Acheron/Content/LtcFit.h`: fit and tables.
- `Shaders/World/AreaLights.hlsli`: light layout, form factors, table lookups, `EmitterSpecular` / `EmitterReflection`.
- `Shading.hlsli`: `AddAreaLight`, `LocalShadowArea`. `ManyLights.hlsli`: `SampleLight`, `SampledEmitter`, `EmitterScale`.
- `WorldRenderer.cpp`: `packAreaLight`, `m_resolve[2]`, `m_matShade[2][]`. GPU light types 4 and 5 (3 is the emissive triangle). `WorldViewCB` + 16 bytes.

### Verification
- `img/t99_ltc.png`: LTC against brute force (1024 samples per light and pixel, a test-only shader). Mean difference 4.1 of 255 looking
  down the floor strips, 2.5 for the balls; the shapes and stretch of the highlights match.
- **Where it differs:** averaged over blocks of 124 x 45 pixels, mostly below 10 %; up to 18 % too dark on the roughest strip (0.8) and up to
  14 % too bright at the far end of the floor, both at grazing angles. That is the limit of one transformed cosine: restarting the
  optimiser moved only 125 of 16 384 table entries by more than 0.005, and the error stays with a constant Fresnel term.
- **Shadows** were compared by eye with the ray-traced reference (`--restir --restir-reference`): same shape and softness, slightly brighter
  cores.
- **Unchanged scenes** against the previous build: material lab, reflection lab and night city (400 lights, `--no-restir`) differ by at most
  1 of 255; the demo by a mean of 0.003, the same as two runs of the old build.
- **No double counting:** with the source flag ignored in the shaders, the lab floor gets 10 % brighter through GI (108.7 instead of 98.7 of
  255; 97.7 without any GI).
- 0 debug-layer errors with `--forward`, `--binning`, `--no-rt`, `--csm`, `--no-hybrid-reflections`, 4 viewports. 0 with GPU validation in the
  lab, also with `--restir` and with 4 viewports. The packaged game runs clean with and without the switch.
- Self-test "area light tables match the GGX lobe".
- `run_validate` (full): VALIDATE_OK, 0 debug-layer and GBV errors. No golden was re-baked, all four match at 70 dB or more.

### Known limitations
- One transformed cosine per lobe: see the grazing-angle error above.
- **Packages drop `generated://` materials,** so a packaged lab shows default white surfaces. The build before T9.9 does the same with the
  reflection lab. Materials of a project are not affected by this rule.
- The shadow comes from the light's centre. Blockers closer to the light than a third of the way get too little softness.
- `--forward` and `--csm` have no local shadow maps, so area lights cast no shadow there (as point and spot lights).
- Anisotropic metals get a round highlight instead of a stretched one.
- With ReSTIR, highlights below roughness 0.55 come partly from the reflection pass and look cloudy next to very bright panels.
- No textured area lights (screens, stained glass) yet. An emissive texture on the source mesh is visible but does not colour the light.
- The source mesh does not follow Width / Height. Scale the light's entity instead: light and child mesh follow together.

### Continuation
- Textured lights: prefiltered light texture, looked up in the transformed plane.
- Half-resolution soft shadows, if scenes with many overlapping area lights need them.

---

## T9.10 — Static shadow cache (planned as VSM pool HZB caster culling)

> **Since T16.8** plants that only sway are in the static layer too, a journey no longer resets all pages, and changed levels of detail redraw nothing: see [Phase 16](Phase16.md), "Speed of the flight".

### What was planned, and why it was dropped
The plan was a small depth pyramid per shadow page (8x8 tiles, two-phase) so that meshlets behind the page's content are skipped. It was
built, worked, and lost: commit "T9.10 (experiment, not finished)" on `agent/T9.10`. Demo with 64 lights, 2560x1440 x0.67, 3 rounds:

| | ms |
|---|---|
| VSM Render Pages | +0.002 |
| Building the tiles + second test | +0.055 |
| Graphics busy, median | +0.118 |

Only 2.6 % of the shadow meshlets were hidden (0.1 % for the sun). With 4-texel tiles it was 3 %, with skinned meshlets tested too 6 %. The
measurement showed the real cost: when a character moves, every static caster in its pages is drawn again. So those are cached.

### Technique
A second depth pool with the same page layout keeps only the casters that stand still. A dirty page is rendered in one of three ways:

- **Direct:** its static casters changed, or the page is new. Clear and draw everything, exactly as before.
- **Build:** only movers touched it and its layer is empty. Draw the static casters into the layer, then reuse it.
- **Reuse:** copy the layer into the page (a quad that writes the stored depth), then draw the movers.

So pages of moving lights or a turning sun never pay for a layer that would not live long enough to help.

**Movers** are casters whose transform or pose changed in the last 60 frames. When one starts or stops, the pages under it become "direct"
once. **Foliage with wind** is never in the layer: it sways in the vertex shader whenever its page is drawn.

Idea: static / dynamic page caching in the shadow pages; own implementation on the T9.1 page tables.

### Fixed on the way
- **Shadows drifted with a moving sun** (since time of day, T7.1). The renderer compared the sun with the previous frame, never saw enough
  change, and used the new direction on pages rendered with an old one. After 10 s a large false shadow covered part of the demo
  (`img/t910_moving_sun.png`).
  The shadow maps now keep one direction until the sun is 0.08 degrees off, then only the sun's pages are drawn again. Mean difference
  to `--csm`: 2.8 of 255, before 29.3. Cost while the sun moves: about 0.02 ms (0.222 -> 0.243, cache off).
- **Turning Cast Shadows on or off** on an object now refreshes the shadow pages.

![Moving sun](img/t910_moving_sun.png)

### Passes and cost
2560x1440 x0.67, `ab_bench.ps1`, 3 rounds, median against `--no-shadow-cache` (ms):

| Scene | VSM Render Pages | VSM Static Layer (new) | Graphics busy |
|---|---|---|---|
| Demo, 64 lights | 0.233 -> 0.113 | 0.010 | +0.002 (noise: 0.146 / -0.070 / 0.002) |
| Demo | 0.137 -> 0.049 | 0.015 | -0.003 |
| Demo, 64 lights, playing | 0.441 -> 0.261 | 0.013 | -0.108 |
| Demo + 10k objects, 64 lights | 0.193 -> 0.077 | 0.009 | -0.179 |
| Night city, nothing moves | 0.009 -> 0.012 | 0.010 | +0.003 |
| Demo, playing, sun at normal speed | 0.243 -> 0.125 | 0.017 | -0.056 |
| Demo, playing, sun 20x faster | 0.398 -> 0.296 | 0.028 | -0.069 |

In the first two scenes the saving is real per pass but too small to show in the total. With the cache off, the cost is the same as before this step.

Memory: 128 MiB for the second pool, allocated only while the cache is on and virtual shadows run.

### Switch and authoring
- `RenderSettings::shadowStaticCache` (default on), "Static Shadow Cache" checkbox, `--no-shadow-cache` (editor and game).
- The stats panel and the "Shadows:" log line show how many pages were reused and built.

### Code map
- `Vsm.hlsl`: modes in `VsmAllocCS` (page bits 28 / 29 in `VsmCommon.hlsli`), layer choice in `VsmCullCS`, `VsmCopyPS`.
- `WorldRenderer.cpp`: mover tracking (`PrevInstance`, `casterChanged`, instance flag bit 12), "VSM Static Layer" pass, `vsmSunTurned`.

### Verification
- **Same image:** nine cases (64 lights, objects starting, just stopped, settled, camera turning and strafing, sun, reflection lab, ...)
  compared with `--no-shadow-cache`: at most 0.08 % of the pixels differ by more than 2 of 255. Two runs of the same build differ in up to 0.02 %.
- **One visible exception:** grass shadows are frozen at the moment their page was last drawn, with and without the cache. The cache redraws
  a page once more when an object comes to rest, so grass next to it can be frozen in another position (0.3 % of the pixels). With the
  wind switched off in the shader, the three play-mode cases tested match (at most 8 of 255, 0.00 % above 2).
- **The test catches errors:** ignoring "static casters changed" on purpose gives differences up to 117 of 255 when objects stop.
- `run_validate.ps1`: `VALIDATE_OK` (forward, CSM, 4 viewports, GPU-based validation, packaged game, demo); goldens unchanged.

### Known limitations
- Shadows of trees stand still in the wind (since 2026-12-25 always as the tree stands at rest, Phase16.md). Older than this step; a fix would have to redraw those pages
  on purpose and pay for it.
- Moving lights gain nothing: all their pages are direct every frame.
- The sun's shadows move in steps of 0.08 degrees (1.4 cm for the shadow of a 10 m object).

### Continuation
- With 10 000 objects "VSM Page Culling" (0.17 ms) is now as large as "VSM Page Update": every dirty page tests every instance.
- If memory gets tight: a smaller layer pool with its own page table, since only pages near movers use it.
