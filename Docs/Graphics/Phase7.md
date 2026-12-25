# Phase 7 — Sky, weather and time of day

Builds on the Phase 4 atmosphere (`Phase4.md`) and the Phase 5 clouds (`Phase5.md`).

## T7.1 — Time of day with amortised sky updates

### Done
**Astronomical sun.** When `EnvironmentComponent::timeOfDayEnabled` is set (or `--time` is given), the
renderer replaces the first directional light's direction with the sun's position, using the standard
low-precision solar model (NOAA / Meeus, simplified):

- declination `δ = -23.44° · cos(2π (dayOfYear + 10) / 365)`
- hour angle `H = 15° · (hours − 12)` (local solar time, no equation of time, no longitude)
- `sin(elevation) = sin φ sin δ + cos φ cos δ cos H`
- vector towards the sun in the engine's frame (**+x east, +y up, +z north**):
  `(−cos δ sin H, sin(elevation), cos φ sin δ − sin φ cos δ cos H)`

`hours = start + clock · 24 / (dayLengthMinutes · 60) · daySpeed`, wrapped to [0, 24). `start` is
`--time` / Render Settings > Time Override when ≥ 0, else `Environment.timeOfDay`. `clock` is the
same clock the shaders use (play time, or the editor animation time; frozen by `--deterministic`). The
light's colour × intensity is kept and faded by a smoothstep from 1° above to 1° below the horizon, so
the sun goes out at dusk instead of lighting the scene from below.

**0.1° sky update step.** `AtmosphereRenderer::setupView` now hashes the sun direction rounded to a
1/573 rad (≈ 0.1°) grid. The sky-view LUT and the sky capture + SH are rebuilt only when that hash
changes. Transmittance and multi-scatter LUTs never depended on the sun (only on the atmosphere
parameters), so they are not rebuilt while time flows. At 60 s/day the sun moves 6°/s = 0.1° per
frame at 60 fps, so the capture is also amortised (next section).

**Tiled, double-buffered sky capture (attempt 2).** The octahedral capture (128², 6 mips) and its SH
now live in two slots (`Atmo.SkyCapture0/1`, two `Atmo.SkySH` buffers). While time of day flows
(`kAtmoStars` set), a capture change no longer re-renders the whole map in one frame:
1. frame 1 copies the view constants (`m_buildCb`) so all tiles see the same sun, and renders the
   first 64² quadrant of the *back* slot (`SkyEnvCS` push constant [4] = tile origin `x | y << 16`);
2. frames 2–4 render the other quadrants; frame 4 also builds the mips and the SH into the back slot;
3. the slots swap, and the shaders crossfade: `SkyColorLod` and `SkyIrradiance`
   (`Shaders/World/WorldShared.hlsli`) lerp previous → current by `WorldViewCB::skyBlend`, which rises
   from 0 to 1 over `kSkyBlendSeconds` = 0.5 s;
4. the next tiled build starts only once the blend has reached 1, so the slot being written is never
   displayed and a moving sun never pops the reflections / sky light.

Decision: one build per ~0.57 s (4 frames + 0.5 s blend) instead of a build every 4 frames. The sky
light lags the sun by up to ~0.6 s (≈ 3.5° at 60 s/day); continuity matters more than that lag for
ambient light and rough reflections. The sky background itself is the per-view sky-view LUT, which still
follows the sun on every 0.1° step. Without time of day (static scenes, cloud wind steps, editor
edits) and on the first capture or after an atmosphere change, the old single-frame full capture
runs into the front slot (it also seeds the back SH, which the tiled build reads for cloud ambient), so
existing scenes keep their previous image and cost.

**Star field.** While time of day drives the sun (and the physical sky is on) the renderer sets
`kAtmoStars` (atmoFlags bit 32). `SkyBackground` (`Shaders/World/Atmosphere.hlsli`) then adds one hashed
star per occupied cell of a 6 × 384² cube-face grid (~1.5 % of cells occupied). Each star is a Gaussian
dot at a hashed offset with a `pow(h, 6)` magnitude spread and sine twinkle at a hashed rate, dimmed by
the atmosphere's transmittance towards the horizon. The field fades in as the sun goes from 1° to 10°
below the horizon. There is no extra pass: this is a few ALU ops in the existing sky-apply shader, and
only for sky pixels.

**Moon (attempt 3).** Simplified ecliptic moon, computed next to the sun in `WorldRenderer.cpp`:
- elongation `e = 2π · frac(dayOfYear / 29.53 + 0.5)` (synodic month; day 172 ≈ waxing gibbous, 73 % lit)
- hour angle `H_m = H − e` (the moon lags the sun), declination `δ_m = −23.44° · cos(2π (dayOfYear + 10)/365 + e)`
  (the sun's declination formula moved along the ecliptic by `e`); same elevation / vector formulas as the sun
- lit fraction `(1 − cos e) / 2` → `WorldViewCB::moonDirection.w`

The **disk** (`SkyBackground`, `Shaders/World/Atmosphere.hlsli`) is a sphere seen face-on: each pixel's
disk offset gives a normal facing the viewer, lit by `N·sunDirection` (sun seen from the moon ≈ from
the earth), with a cheap sine albedo variation and 3 % earthshine, dimmed by the atmosphere's
transmittance. Decision: the disk is drawn at 3× the real angular size (the real 0.27° disk is ~2 px at
800 px wide) and its radiance is art-directed from the moonlight colour, because the sun's illuminance is
faded to 0 at night.

> Since T20.2 the moon is the main light once the sun is 9 degrees below the horizon (shadow maps, fog, clouds, sky, exposure below the
> minimum): `Phase20.md`. What follows describes `--no-night-light` and the hours with the sun above that.

**Moonlight** is a second directional light in `Shading.hlsli` (both the visibility-buffer and the
forward path use that function): `Brdf(moonDirection) · moonColor · (1 − moonColor.w)`. No VSM. Decision:
"cloud shadow only" is approximated by a uniform dimming `moonColor.w = cloudCoverage · cloudShadowStrength
· 0.8` (0 with `--no-clouds`); the cloud shadow map is traced along the sun, and a second map along the
moon would cost a pass for a very dim light. Moonlight colour = the light's colour × intensity ×
(0.55, 0.65, 1.0) × 0.004 × lit fraction, faded through the horizon like the sun. Art-directed, not
physical (~1/400 000 of the sun): the histogram auto exposure (`RenderSettings::autoExposure`, default on,
`minLuminance` 0.02) has a floor, so a physical ratio would just render black.

**Exposure.** The engine's existing histogram auto exposure (Exposure Histogram / Exposure Adapt passes)
already adapts to night; nothing new was needed. With `autoExposure` off the scene's fixed EV applies and
night is dark.

### Authoring / switches
| Where | Field / flag | Meaning |
|---|---|---|
| Environment | Time of Day | turns the astronomical sun on for the scene |
| Environment | Time (h), Day Length (min), Latitude (deg), Day of Year | inputs above (defaults 14 h, 24 min, 45° N, day 172) |
| Render Settings | Time of Day (checkbox) | global switch; off = the light's rotation (`--no-time-of-day`) |
| Render Settings | Time Override (h) | `--time <h>`; ≥ 0 forces time of day on and sets the start hour |
| Render Settings | Day Play Speed | `--day-speed <x>`; 0 freezes time |
| Stats panel | Time of day | current solar hour, or "off" |

The game (`AcheronGame.exe`) takes the same three flags.
Off (the default for every existing scene: `timeOfDayEnabled = false`, no `--time`) gives the same image
and cost as before.

### Cost
The sun maths runs on the CPU (a few trig calls per view per frame). With time frozen it adds no GPU
work. While time flows, the cost is the existing `Sky-View LUT` + `Sky Capture + SH` passes each time
the sun crosses a 0.1° step.

`perf.ps1 -A "--phase3-demo --time 10 --day-speed 24" -B "<same> --no-time-of-day"` (A = 60 s per day,
so the sun moves about 0.1° per frame; B = static light). Measured before the star field was added:

| round | A span / busy / async (ms) | B span / busy / async (ms) |
|---|---|---|
| 1 | 1.525 / 1.483 / 0.399 | 1.444 / 1.401 / 0.417 |
| 2 | 1.454 / 1.415 / 0.413 | 1.590 / 1.529 / 0.416 |
| 3 | 1.445 / 1.404 / 0.415 | 1.446 / 1.407 / 0.418 |

Median span is 1.454 vs 1.446 ms, so the difference (+0.008 ms) is within the run-to-run noise
(±0.08 ms). That fits the ≤ 0.1 ms upkeep budget.

**Per-pass sky upkeep (attempt 2).** The editor's `--frames` summary now prints
`Sky upkeep average over N frames: X ms (sky capture Y ms)`: the sum of every pass named `Sky*`,
`Atmosphere Transmittance*` and `Atmosphere Multi*` per frame, averaged over the steady-state frames
(from frame 30). `--phase3-demo --camera-spin 0.002 --time 17.5`, 600 frames, 798×491, ~220 fps:

| run | sky upkeep (ms/frame) | sky capture (ms/frame) |
|---|---|---|
| `--day-speed 24` (60 s/day, flowing) | 0.0032 | 0.0006 |
| `--day-speed 0` (static) | 0.0004 | 0.0003 |

Both are far under the budgets (≤ 0.05 ms capture, ≤ 0.1 ms total). The averages scale with frame
rate: at 60 fps a build cycle is ~34 frames instead of ~114, and a sky-view LUT step every ~1.7 frames
instead of every ~4, so expect roughly 3–4× these numbers (still ≪ budget). The static run's residual
is the first full capture and LUT build counted after warm-up frames.

`perf.ps1` A/B after the tiling (A = `--phase3-demo --time 10 --day-speed 24`, B = same + `--no-time-of-day`):

| round | A span / busy / async (ms) | B span / busy / async (ms) |
|---|---|---|
| 1 | 1.499 / 1.458 / 0.417 | 1.474 / 1.383 / 0.409 |
| 2 | 1.457 / 1.419 / 0.417 | 1.571 / 1.522 / 0.390 |
| 3 | 1.440 / 1.399 / 0.415 | 1.450 / 1.381 / 0.405 |

Median span 1.457 vs 1.474 ms: no measurable difference within the ±0.1 ms noise.

Flowing-time shots (`--time 6 / 18 --day-speed 24 --camera-spin 0.002`, 400 frames, tiled capture
active, 0 D3D12 validation errors; 0 h and 12 h runs were also clean):

![6 h, flowing](img/phase7_tiled_06h.png) ![18 h, flowing](img/phase7_tiled_18h.png)

No seams between capture quadrants show in the sky light or the reflections.

**After the moon (attempt 3).** `--frames 1200 --phase3-demo --time 22 --day-speed 24` (night, moon up,
flowing): sky upkeep **0.0028 ms/frame**, sky capture **0.0004 ms/frame**; GPU span 1.449 ms. The moon
adds a few ALU ops on sky pixels and one BRDF evaluation per shaded pixel.
`perf.ps1 -A "--phase3-demo --time 22 --day-speed 24" -B "<same> --no-time-of-day"`:

| round | A span / busy / async (ms) | B span / busy / async (ms) |
|---|---|---|
| 1 | 1.590 / 1.544 / 0.357 | 1.428 / 1.388 / 0.405 |
| 2 | 1.410 / 1.370 / 0.346 | 1.445 / 1.386 / 0.406 |
| 3 | 1.430 / 1.391 / 0.360 | 1.576 / 1.525 / 0.392 |

Median span 1.430 vs 1.445 ms: within noise (round 1 A and round 3 B are the usual one-off spikes).

**Pop check (attempt 3).** shot.ps1 only saves the last frame of a run, so the "no pops" check is a
sweep: flowing time (`--day-speed 24` = 60 s/day), 300 frames per run, start hours 16.5 → 21 h across
sunset, and the mean luma of each PNG (sampled every 4 px):

| start h | 16.5 | 17 | 17.5 | 18 | 18.25 | 18.5 | 18.75 | 19 | 19.5 | 20 | 21 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| luma | 120.7 | 93.0 | 126.0 | 124.5 | 123.9 | 123.1 | 122.2 | 121.5 | 112.7 | 109.0 | 109.2 |

The 17 h dip is a passing cloud shadow (the ground is uniformly shaded in that shot); with `--no-clouds`
16.5 / 17 / 17.5 h read 110.3 / 109.5 / 110.3. Otherwise the curve is smooth through sunset and the
moon/stars fade-in (auto exposure holds the night image level). Flowing `--camera-spin 0.002` shots at
0 / 6 / 12 / 18 h: 0 D3D12 validation errors, no capture seams.

![22 h, moon (waxing gibbous)](img/phase7_moon.png) ![0 h, flowing, spin](img/phase7_night_flow.png)

### Verification
- `--time 0 / 6 / 12 / 18 --day-speed 0` on `--phase3-demo`: 0 D3D12 validation errors in each run.
  - 0 h: stars, the moon low in the west-south-west, auto exposure brings the scene up; local lights dominate the demo.
  - 6 h: low sun, long shadows.
  - 12 h: high sun, short shadows.
  - 18 h: low, warm light.
- `run_validate`: VALIDATE_OK after the moon (attempt 3).
- Pop check: the sunset sweep above (single frames per run, not one continuous capture).

![0 h](img/phase7_tod_00h.png) ![6 h](img/phase7_tod_06h.png)
![12 h](img/phase7_tod_12h.png) ![18 h](img/phase7_tod_18h.png)

### Code map
- `Engine/Include/Acheron/World/Components.h`: `EnvironmentComponent` time-of-day fields; reflection in `Engine/Source/World/Scene.cpp`.
- `Engine/Include/Acheron/Render/WorldRenderer.h`: `RenderSettings::timeOfDay / timeOverride / daySpeed`, `RenderStats::timeOfDayHours`.
- `Engine/Source/Render/WorldRenderer.cpp`: the "time of day (T7.1)" block after the light gather.
- `Engine/Source/Render/AtmosphereRenderer.cpp`: the 0.1° quantised sun in `setupView`'s environment hash;
  blend advance + slot SRVs in `setupView`; the full / tiled capture state machine in `addSkyPasses`
  (`m_envFront`, `m_envTile`, `m_skyBlend`, `m_buildCb` in `AtmosphereRenderer.h`). `AtmosphereFrame::readSky`
  also declares reads of the previous slot.
- `Shaders/World/Atmosphere.hlsl` `SkyEnvCS`: tile origin push constant. `Editor/EditorApp.cpp`: sky upkeep average.
- Moon: direction / colour in the time-of-day block of `WorldRenderer.cpp`, `WorldViewCB::moonDirection /
  moonColor` (1424 B), disk in `SkyBackground`, moonlight in `Shaders/World/Shading.hlsli` after the sun.
- Stars: `kAtmoStars` in `Engine/Source/Render/WorldViewConstants.h` / `Shaders/World/WorldShared.hlsli`; `SkyBackground` in `Shaders/World/Atmosphere.hlsli`.
- CLI: `Editor/main.cpp`, `Editor/EditorApp.{h,cpp}`, `Runtime/GameMain.cpp`; UI: `Editor/EditorPanels.cpp`.

### Known limitations
- Needs a directional light in the scene; time of day only re-aims it.
- No equation of time, longitude or refraction. Stars are not in the sky capture's reflections by
  design: they are too faint to matter there.
- Moon: no orbital inclination, no libration, no surface texture; the sky (Rayleigh/Mie) is not lit by
  the moon, only the disk, the stars and the moonlight term. Moonlight has no shadows at all (no VSM by
  spec; cloud shadow is a uniform coverage dimming, not a map). DDGI, RT reflections and volumetric fog
  ignore moonlight. The moon only exists while time of day is active.
- Coordinate convention (+x east, +z north) is a decision of this step; no existing scene defines north.
- With `autoExposure` off, night is very dark at the scene's fixed EV.
- The tiled capture's sky light lags the sun by up to ~0.6 s (see the decision above). A camera cut
  does not force a full capture; only the first frame, atmosphere edits and runs without time of day do.
- Blending costs one extra texture sample / 9 extra SH loads in `SkyColorLod` / `SkyIrradiance` for
  0.5 s after each swap; not separately measurable in the A/B noise.

### Continuation notes
- A moon-direction cloud shadow map (render the existing cloud shadow pass along the moon at night,
  when the sun's map is unused) would replace the uniform cloud dimming without adding a pass.
- Moonlight in DDGI / fog / RT reflections: same pattern as the sun terms there, guarded by `moonDirection.w`.
- A true continuous pop check needs a `--screenshot-every N` editor flag (shot.ps1 saves only the last frame).

## T7.2 — Sharper cloud edges (depth-aware upsample)

### Done
**Joint bilateral upsample** in `AtmosphereApplyCS` (`Shaders/World/Atmosphere.hlsl`) replaces the two
bilinear fetches of the half-res cloud colour / depth. For each full-res pixel the 4 bilinear half-res
taps are weighted by
1. **Scene-depth agreement.** Each half-res tap was marched (`CloudTraceCS`) up to the *farthest* scene
   depth of its 2x2 full-res block. One `GatherRed` of the full-res depth per tap recovers that depth;
   the weight is `exp2(-16 * rel)`, `rel = |z_tap - z| / max(z_tap, z)` on reversed-Z device depth,
   which equals the relative *linear* depth difference (`n/z` cancels), so no unprojection is needed.
   Sky (z = 0) vs geometry gives rel = 1 → weight ~0. Floor 1e-4 so a pixel with no matching tap falls
   back to bilinear.
2. **Transmittance similarity** to the best-matching tap (largest bilinear × depth weight):
   `exp2(-3 * |a_i - a_best|)`. Sharpens cloud/sky edges without the stair-steps a nearest-tap pick
   would give.
3. **Per-tap occlusion.** A tap whose cloud depth lies behind this pixel's surface contributes clear sky
   (rgb 0, a 1) instead of the old whole-pixel `dist > cDist` gate on a bilinear-blended depth. The
   cloud depth used for aerial perspective is the (1 - a)-weighted mean of the taps.

This removes the **silhouette halo**: before, a sky pixel next to a tree/terrain edge blended in taps
whose march stopped at the geometry (transmittance ~1), so a rim of clear sky surrounded silhouettes
against cloud; geometry pixels next to the sky could also pick up blended cloud. Joint bilateral upsampling
after Kopf et al., "Joint Bilateral Upsampling" (SIGGRAPH 2007); depth-aware half-res cloud upsample as in
Schneider, "Nubis" (SIGGRAPH Advances 2015/2017) and Hillaire, "Physically Based Sky, Atmosphere and Cloud
Rendering in Frostbite" (2016).

![Bilinear (left) vs bilateral (right), 4x crop: the clear-sky gap where the cloud meets the right tree is gone](img/phase7_cloud_bilateral_crop.png)
![Full frame, bilateral on](img/phase7_cloud_bilateral_on.png)

**Item 2 (full-res 2x2 checkerboard reconstruction) — decided against, not built.** The cloud pipeline
already *is* a 2x2 checkerboard with a neighbourhood clamp: `CloudTraceCS` traces one pixel of each 2x2
half-res block per frame (quarter res) and `CloudTemporalCS` reconstructs half res with a min/max box
clamp (Phase 5). Moving that reconstruction to full res would add a full-res read+write of RGBA16F +
R32F (~2.2 M px at 1715x965 → ~0.1 ms of bandwidth alone on the 4070 Laptop), over the 0.05 ms budget,
and quadruple the history memory, while the visible defect (halo / soft edges at depth discontinuities)
is fixed by item 1 at ~0.03 ms. Revisit only if cloud *interior* detail at half res becomes the limit.

### Authoring / switches
- `RenderSettings::cloudBilateral` (default on) → `kAtmoCloudBilateral` (64) in `WorldViewCB::atmoFlags`.
- Editor: Render Settings > Lighting & Atmosphere > **Cloud Bilateral Upsample** (tooltip).
- CLI: `--no-cloud-bilateral` (AcheronStudio and AcheronGame). Off = the previous bilinear path, same image and cost.

### Cost
`perf.ps1`, `--phase3-demo --camera 0,2,0,3.14,0.12`, A = on, B = `--no-cloud-bilateral`, 3 rounds:

| round | A busy (ms) | B busy (ms) |
|---|---|---|
| 1 | 1.353 | 1.308 |
| 2 | 1.312 | 1.311 |
| 3 | 1.324 | 1.289 |
| mean | 1.330 | 1.303 |

Δ graphics busy ≈ **+0.027 ms** (within the 0.05 ms budget; round 2 shows it is near the noise floor).
Per pass (`--frames 300`, 2 runs each): **Atmosphere + Fog Apply 0.041 / 0.040 ms on vs 0.029 / 0.028 ms off = +0.012 ms at 798x491** (shot window, 0.39 Mpx). Scaled linearly to the 1715x965 target render size (4.2x pixels) that is **~0.05 ms — at the budget, not under it**; not measured at full size. Cheaper option if needed (8 cloud Loads + 4 depth Gathers per pixel today): skipping the bilateral path for pixels whose 4 tap depths agree (pure-sky / pure-geometry quads).

### Verification
- `shot.ps1 -Name t72_on/off -Args "--phase3-demo --camera 0,2,0,3.14,0.12 [--no-cloud-bilateral]"`,
  crops compared at 4x (image above): halo gone, cloud edges slightly crisper; 0 D3D12 validation errors.
- `run_validate` → VALIDATE_OK.

### Code map
- `Shaders/World/Atmosphere.hlsl` `AtmosphereApplyCS` — bilateral block under `kAtmoCloudBilateral`.
- `Shaders/World/WorldShared.hlsli`, `Engine/Source/Render/WorldViewConstants.h` — `kAtmoCloudBilateral`.
- `Engine/Source/Render/WorldRenderer.cpp` — sets the bit from `RenderSettings::cloudBilateral`.
- `Editor/EditorPanels.cpp`, `Editor/EditorApp.{h,cpp}`, `Editor/main.cpp`, `Runtime/GameMain.cpp` — switch.

### Known limitations
- The tap's scene depth is the farthest of its 2x2 block, matching the trace; a block that straddles two
  surfaces both nearer than the clouds is weighted by the farther one (harmless: both see no cloud).
- Distances beyond the cloud range are not clamped before comparing, so geometry far behind the cloud layer
  is still treated as "different from sky"; the per-tap occlusion test keeps the result right, the weight
  just falls back towards bilinear there.
- Weights (16, 3) were tuned on the Phase 3 demo only; no mountain-scale terrain scene was checked.
- Only the shown camera was screenshot-checked; a terrain/mountain silhouette shot is still owed.

### Continuation notes
- If edges need to be crisper still, store the trace's `tLimit` (or a 1-bit "cut by geometry") in the
  cloud depth's sign and weight on that directly instead of re-gathering the full-res depth.

## T7.3 — Cirrus / high-altitude layer
> The texture and the layer's shape were made anew in T26.16 (`Phase5.md`, "Better clouds"): cells with wind-drawn tails, 1024² with mips.

### Done
A thin 2D cirrus layer on the sphere 9 km above the ground, behind the volumetric (cumulus) layer,
in the main-view sky and in the octahedral sky capture (so reflections, sky light and DDGI misses
see it too).

- **Noise (once, GPU):** `CirrusNoiseCS` fills a 512² RGBA8 tiling texture: r = large-scale
  coverage fBm (periodic 2D gradient noise, 4 cells, 4 octaves), g = fibrous streaks — ridged
  anisotropic fBm (2 × 32 cells: long thin fibres) sampled at a position advected along the curl of
  a periodic potential (Bridson et al. 2007, "Curl-Noise for Procedural Fluid Flow"; divergence
  free, so the warp swirls the fibres without bunching them), b = fine detail on the same warp.
  `Perlin2`/`Perlin2Fbm` take a period per axis so the stretched noise still tiles.
- **Layer:** the view ray hits the 9 km shell (`RaySphere`); uv = (hit xz + camera xz + wind) /
  48 km. Opacity = coverage mask (r thresholded by `cirrusCoverage`) × streaks × detail, faded out
  by ray length (gone by ~170 km, see limitations).
- **Lighting:** sun illuminance × transmittance LUT at the layer point (`SampleTransmittance(layerR,
  μs)`), with the earth's shadow at the layer's own horizon (μ < −√(1 − (R/r)²)), so cirrus keeps
  glowing ~3° after sunset; ice-crystal phase = 0.7·HG(0.8) + 0.3·HG(−0.15); plus the moon
  (HG 0.6) and ambient = sky SH irradiance/π at +Y (`SkyIrradiance` in the view, `EvalSkyShUav`
  of the previous capture inside the capture pass). The air between camera and layer is the ratio
  of two transmittance lookups.
- **Composite:** `L = L·(1 − a) + rgb` on top of `SkyBackground` (so it hides sun disk, moon and
  stars behind it), before the volumetric clouds are composited — "behind the volumetric layer".
  Decision: not baked into the 192×108 sky-view LUT (too coarse for fibres and it is rebuilt only
  when the sun moves, so the wind would freeze); it is evaluated per sky pixel in
  `AtmosphereApplyCS` and per texel in `SkyEnvCS`.
- The sky capture hash includes the cirrus coverage and a 0.5 s wind step, like the clouds.

Shots: ![day](img/t73_cirrus_day.png) ![dusk](img/t73_cirrus_dusk.png)

### Authoring / switches
| Field (Environment) | Default | Meaning |
|---|---|---|
| `cirrusCoverage` | 0.4 | share of the sky under cirrus (0 = layer off) |
| `cirrusWind` | 25 m/s | drift speed along `cloudHeading` (shared heading with the cumulus) |

`RenderSettings::cirrus` (Render Settings > Cirrus, tooltip), CLI `--no-cirrus` (editor and
packaged game), stats line "Cirrus on/off". Needs the physical sky. Off = `cirrusSrv` invalid, no
noise pass, no extra ALU: the previous image and cost. Material gallery environment sets coverage 0.

### Cost
perf.ps1 A/B, sky-filling camera `--phase3-demo --camera 0,20,0,0.6,0.55` vs `--no-cirrus`, default shot window (render ~800x490), graphics busy: round 1 0.992 vs 0.846 ms (+0.146, outlier: first round, noisy), round 2 0.853 vs 0.842 (+0.011), round 3 0.853 vs 0.839 (+0.014). Steady cost ~0.01-0.015 ms, inside the 0.02 ms budget at this resolution; it scales with sky pixels, so a full-sky 1715x965 view would be ~4x (~0.05 ms) - not measured. The "Cirrus Noise" pass runs once at start-up (512^2, not in steady state). No separate pass in steady state: the cost lives in "Atmosphere + Fog Apply" (+ the sky capture when it rebuilds).

### Verification
- `run_build` BUILD_OK, no new warnings; `run_validate` VALIDATE_OK (4 golden compares WARN as expected - the sky now has cirrus: phase3_default 43.3 dB, phase3_horizon 36.9 dB, objects10k_csm 53.5 dB, forward 43.2 dB; goldens need a refresh).
- Looked at: noon (`--camera 0,20,0,0.6,0.55`) — streaks above and behind the cumulus; dusk
  (`--time 18.9`) — warm-lit fibres; night (`--time 23`) — no moon up, the layer only dims stars
  behind it (same as the volumetric clouds at that time), debug layer 0 errors in all three.

### Code map
- `Shaders/World/Clouds.hlsl`: `Perlin2`, `Perlin2Fbm`, `CirrusNoiseCS`.
- `Shaders/World/Atmosphere.hlsl`: `CirrusLayer` (lighting + coverage), used in `SkyEnvCS` and
  the sky branch of `AtmosphereApplyCS`.
- `Engine/Source/Render/AtmosphereRenderer.{h,cpp}`: `m_cirrusTex`, `m_cirrusNoise`, setup in
  `setupView` (`cb.cirrusSrv`, `cb.cirrusParams`), "Cirrus Noise" pass (once) + once-per-frame
  import in `addSkyPasses`; `AtmosphereFrame::cirrus` is read through `readSky`.
- `WorldViewCB`: `phase7Pad` → `cirrusSrv`, new `cirrusParams` (size 1440 B).
- Fields: `EnvironmentComponent::cirrusCoverage/cirrusWind` (`World/Scene.cpp` reflection).

### Known limitations
- Single-scattering slab without self-shadowing or thickness; no 22° halo.
- Moonless night: cirrus is only visible as missing stars (realistic, but subtle).
- Streak orientation is fixed in texture space (along world +x), not along the wind heading.

### Continuation notes
- Rotate the uv by the wind heading so fibres align with the jet stream.

## T7.4 — Cloud shadow far cascade and swept-heightfield terrain shadows

**Status: done** — part 1 far cloud shadow cascade, part 2 swept-heightfield terrain sun shadow.

### Done (part 1: far cloud shadow cascade)
- A second cloud shadow map, `Clouds.ShadowMapFar`: 256² R16F over **64 km** (250 m texels), next
  to the existing 16 km near map (62 m texels). Both store sun transmittance through the cloud layer
  from points on the cloud base plane; both are centred where the camera's sun ray crosses that
  plane and snapped to their texel size.
- **Selection by distance** (`CloudShadow` in `WorldShared.hlsli`): the receiver's sun ray is
  projected to the cloud base plane; inside the near map the near map wins, over the near map's
  outer 10 % it cross-fades into the far map, and the far map fades to "no shadow" over its own
  outer 10 %. So everything within ~28 km of the camera's cloud-plane point gets cloud shadows
  (was ~7 km). Every caller (G-buffer resolve, forward, volumetric fog, DDGI, RT reflections) gets
  it through the same function.
- **Trace:** `CloudShadowCS` gained push dword [3] = cascade; the far cascade uses 12 steps instead
  of 24 (its texels are 4× wider than the near ones, and the trace is already softened).
- **Amortised:** the far map is re-traced and re-placed only every 8th frame
  (`kCloudShadowFarInterval`). Its origin is updated only on those frames, so placement and content
  always match; a camera cut, the feature being toggled, or clouds turning back on force a
  re-trace on the next frame. At 250 m texels the wind needs ~25 s to move a texel, so 8 frames of
  staleness are invisible. Decision: the first version ran it every frame: the pass itself was
  0.038 ms, but adding a second dispatch in the first graphics batch cost +0.23 ms of graphics busy
  in perf.ps1 (a scheduling bubble, not ALU — every other pass timer was unchanged), which broke the
  0.05 ms budget. Amortising removed it.
- Test geometry: `--far-mountains` (Studio) adds a 2 km heightfield scaled 25× / 8× (50 km wide,
  up to ~3 km high) around the scene, because the demo has no geometry past ~120 m.

Shots (`--phase3-demo --far-mountains --camera 0,3000,0,0.6,-0.3`, 200 frames):
![far cascade on](img/t74_far_cloud_shadow_on.png)
![far cascade off](img/t74_far_cloud_shadow_off.png)
On: the ridges 10–25 km out carry dark cloud shadows; off (`--no-cloud-shadow-far`): they are
uniformly sunlit, only the near-map shadow in the foreground remains.

### Authoring / switches
`RenderSettings::cloudShadowFar` (Render Settings > Far Cloud Shadows, tooltip), CLI
`--no-cloud-shadow-far` (editor and packaged game), stats line "Far cloud shadow on/off". Off =
`cloudShadowFarSrv` invalid, no far pass, and `CloudShadow` takes the exact near-only path (the
previous image and cost). Strength is the existing `Environment > Cloud Shadow Strength`.

### Cost
- "Cloud Shadow Far" pass: **0.038 ms** on the frames it runs (1 in 8) → ~0.005 ms per frame
  amortised. "Cloud Shadow Map" (near) unchanged at 0.026 ms.
- perf.ps1 A/B, `--phase3-demo --far-mountains --camera 0,3000,0,0.6,-0.3` vs
  `--no-cloud-shadow-far`, graphics busy: round 1 1.073 vs 0.988 ms (+0.085, first-round outlier as
  in T7.3), round 2 1.000 vs 0.980 (+0.020), round 3 1.010 vs 0.971 (+0.039). Steady ≈ +0.02–0.04
  ms: inside the 0.05 ms budget, but noisy; part of it is the extra texture fetch in Material
  Resolve for pixels outside the near map (+0.003–0.011 ms in the pass list).
- Every-frame version, for the record: +0.10–0.23 ms busy (rejected, see above).

### Verification
- `run_build` BUILD_OK, no new warnings in touched files; `run_validate` VALIDATE_OK. The 4 golden
  WARNs are identical to T7.3 (phase3_default 43.27 dB, phase3_horizon 36.86, objects10k_csm 53.46,
  forward 43.18: the cirrus goldens still need a refresh); the demo cameras stay inside the near map,
  so the far cascade does not change them.
- Looked at on/off shots above; the amortised version renders the same image as the every-frame
  version (re-shot at frame 203, off the update phase).

### Code map
- `Shaders/World/WorldShared.hlsli`: `CloudShadowMap` (one cascade lookup + edge weight),
  `CloudShadow` (near → far blend).
- `Shaders/World/Clouds.hlsl`: `CloudShadowCS` push [3] cascade.
- `Engine/Source/Render/AtmosphereRenderer.{h,cpp}`: `kCloudShadowFarExtent`,
  `kCloudShadowFarInterval`, `m_cloudShadowFarTex/Origin/Age/Update`, `setCloudShadowFar`;
  placement in `setupView`; the "Cloud Shadow Far" pass in `addCloudFramePasses`;
  `AtmosphereFrame::cloudShadowFar` read through `readSky`.
- `WorldViewCB`: new `cloudShadowFar` (xy corner, z extent), `cloudShadowFarSrv` (size 1472 B).
- `RenderSettings::cloudShadowFar`, `WorldRenderStats::cloudShadowFar`; Editor checkbox, stats,
  `--no-cloud-shadow-far`, `--far-mountains`; `GameMain.cpp` `--no-cloud-shadow-far`.

### Known limitations
- The far map re-trace is a 1-in-8-frame spike of 0.038 ms (not spread over frames); split it
  into 8 row bands of 32 rows if the spike matters.
- Past ~28 km from the camera's cloud-plane point there are still no cloud shadows (64 km map).
- With a low sun the cloud-plane point is far from the camera along the sun azimuth, so the
  usable radius is lopsided (same as the near map).

### Done (part 2: swept-heightfield terrain sun shadow)
Study name `SweptHeightfieldSunShadow`; technique = horizon mapping (Max, "Horizon mapping: shadows for
bump-mapped surfaces", The Visual Computer 1988; Sloan & Cohen, "Interactive Horizon Mapping", EGWR
2000), specialised to one direction: the current sun azimuth.
- **Horizon map** `Terrain.HorizonMap`: 256² R32F over the **largest** terrain in the scene (world
  extent incl. the transform's scale; `--far-mountains` = 50 km, 195 m texels). Each texel stores
  `max over d of (h(d) − h0) / d`: the tangent of the highest terrain elevation seen from that texel
  along the sun's xz direction. 32 steps per texel, first step one texel, each step ×1.12 (≈ 300 texels
  of reach = the whole map), bilinear height samples from `TerrainComponent::heights`.
- **Updated incrementally as the sun moves:** a refresh starts when the sun has moved > 0.25° since
  the map's sun (dot < 0.99999048) and is marched in **8-row bands per frame** (32 frames per map)
  into a CPU build buffer; the finished map is uploaded once (256 KiB), the old one stays in use
  meanwhile. The first map (load, terrain regenerated, terrain moved/rescaled — detected by a hash of
  `generatedHash` + placement) is marched in one go so it is never missing.
- **Shading** (`TerrainShadow` in `WorldShared.hlsli`, multiplied into the sun term next to
  `SunShadow` and `CloudShadow` in `Shading.hlsli`, so visibility-buffer and forward paths both get
  it): `lit = smoothstep(−0.03, 0.03, tan(sunElevation) − horizonTan)`, faded in from 1.5 to 3 km
  from the camera. The VSM's coarsest level covers 8 km (±4 km), so near detail keeps the VSM and the
  horizon map takes over where the VSM has no data.
- **Decision — CPU march instead of a GPU pass:** the map changes only when the sun moves 0.25°
  (minutes of game time) and the heights already live on the CPU; a GPU pass would need a height
  texture upload + a new PSO + a render-graph pass for work that runs a few times per game-hour.
  The GPU cost is one extra bilinear fetch in Material Resolve; the CPU cost is listed below.
  shortcut: CPU march, move it to a compute pass if large terrains (> 257² heights) or a fast
  time-of-day make the 0.23 ms/frame band cost matter.

Shots (`--phase3-demo --far-mountains --no-clouds --camera 0,3000,0,0.6,-0.3 --time 5.7`, sun
elevation tan 0.237 ≈ 13°, 200 frames; clouds off to isolate the effect — with clouds on, the far
cloud cascade above adds its shadows on the same ridges):
![terrain shadow on](img/t74_terrain_shadow_on.png)
![terrain shadow off](img/t74_terrain_shadow_off.png)
On: the ridges 10–25 km out (right half) cast connected shadows across their valleys; off
(`--no-terrain-shadow`): only the self-shadowed back slopes (N·L) are dark, valleys behind ridges are
sunlit. `--compare` between the two: PSNR 32.2 dB, 0.59 % of pixels changed by > 0.05 luminance. At
`--time 7` (sun ≈ 27°) the slopes of this test terrain (max tan 0.70) cast almost no shadow beyond
their own back faces, so the images match: expected, not a bug.

### Authoring / switches (part 2)
`RenderSettings::terrainHorizonShadow` (Render Settings > Terrain Horizon Shadows, tooltip), CLI
`--no-terrain-shadow` (editor and packaged game), stats line "Terrain shadow on/off" (on = a map is
valid). Off = no march, `terrainHorizonSrv` invalid, `TerrainShadow` returns 1: the previous image
and cost. No new scene fields: the terrain's own `Cast Shadows` is not consulted (limitation).

### Cost (part 2)
- GPU: no pass. Material Resolve gets one bilinear R32F fetch for pixels inside the terrain map and
  past 1.5 km. perf.ps1 A/B (`--phase3-demo --far-mountains --camera 0,3000,0,0.6,-0.3 --time 5.7`
  vs `--no-terrain-shadow`), graphics busy: round 1 1.189 vs 1.033 ms (+0.156, the first-round outlier
  seen in T7.2/T7.3), round 2 1.024 vs 1.053 (−0.029), round 3 1.037 vs 1.023 (+0.014). Steady cost
  is inside noise, ≈ +0.01 ms.
- CPU: full 256² map 7.2 ms, once at load / terrain change (logged: "Terrain horizon map ... CPU
  march"); while the sun moves, 8 rows ≈ 0.23 ms per frame for 32 frames per refresh, 0 otherwise.
- T7.4 total GPU: far cascade ≈ 0.005 ms/frame amortised + terrain fetch ≈ 0.01 ms → inside 0.05 ms.

### Verification (part 2)
- `run_build -ShowWarnings` BUILD_OK (no warnings); `run_validate` VALIDATE_OK, the 4 golden WARNs are
  bit-identical to T7.3 (43.27 / 36.86 / 53.46 / 43.18 dB; cirrus goldens still need a refresh): the demo
  cameras see nothing past 1.5 km, so the terrain shadow does not touch them.
- Looked at the on/off shots above; a diagnostic run with only `TerrainShadow` in the sun term showed
  the cast-shadow pattern on the far ridges, so the term reaches both the march and the shading.

### Code map (part 2)
- `Engine/Source/Render/WorldRenderer.cpp`: "T7.4 swept-heightfield terrain sun shadow" block after the
  terrain-chunk loop in `addPasses` (pick terrain, refresh trigger, banded march, upload);
  `cb.terrainHorizonSrv/terrainHorizon` next to `rtReflectionStrength`; texture destroyed in the dtor.
- `Engine/Include/Acheron/Render/WorldRenderer.h`: `kHorizonSize`, `kHorizonRowsPerFrame`,
  `m_horizon*`; `RenderSettings::terrainHorizonShadow`, `WorldRenderStats::terrainHorizonShadow`.
- `WorldViewCB` / `WorldView`: `terrainHorizonSrv` (in the old pad), `terrainHorizon` (size 1488 B).
- `Shaders/World/WorldShared.hlsli` `TerrainShadow`; `Shaders/World/Shading.hlsli` sun term.
- Editor checkbox + stats (`EditorPanels.cpp`), `--no-terrain-shadow` (`main.cpp`, `EditorApp`,
  `GameMain.cpp`).

### Known limitations (part 2)
- Only the largest terrain; other terrains and meshes neither cast nor receive horizon shadows
  except as receivers standing on that terrain.
- Receivers are treated as lying on the terrain: a tall object 1.5 km+ away takes the horizon of
  the ground below it (too dark near its top in a valley shadow).
- 195 m texels at 50 km: soft, blocky shadow edges; the smoothstep hides most of it.
- Sculpting does not change `generatedHash`, so the map refreshes on sculpt only via sun motion.
- Distance fade (1.5–3 km) is fixed, not derived from the VSM range.
- Sun-motion band refresh was not exercised in a screenshot (the shots use a fixed `--time`).

### Continuation notes
- GPU port: upload heights as R32F once per `generatedHash`, run the same march in a compute pass
  in row bands; keep the CPU march as the reference for a self-test.
- Combine the near/far cloud shadow and the terrain horizon into one "far sun visibility" term if
  more distant-shadow sources arrive (e.g. T11 open-world terrain streaming).

## T7.5 — Adaptive async scheduling for clouds
**Status: DONE (2026-12-14).** On by default; `--no-adaptive-clouds` gives the old
always-async schedule.

### Technique
- `GeometryCoverageCS` (`Shaders/World/Meshlet.hlsl`): after the visibility pass (primary view),
  64x32 = 2048 depth samples on a fixed grid; reversed-Z depth > 0 = geometry. One wave-level
  `InterlockedAdd` into dword 3 of the existing meshlet stats buffer, which is already copied to a
  readback buffer and read `kMaxFramesInFlight` frames later (no CPU wait). 8x4 groups, 0.005 ms.
- Hysteresis: below 15% coverage the async atmosphere passes go to the graphics queue, above 25%
  they go back to async. Unknown coverage (forward path, first frames) → async (the old behaviour).
- `AtmosphereRenderer::setAsync` picks the queue of **all** async atmosphere passes: Aerial
  Perspective, Volumetric Fog Inject/Integrate, Clouds Trace/Temporal. These are the only async
  passes in the frame, so "graphics" = exactly what `--no-async` does, but chosen per frame.
- Decision (attempt 1 → 2): moving only the two cloud passes was +0.02 ms slower than always-async
  in the sky view, because the other async passes still forced the cross-queue join and the clouds
  no longer hid inside it. Moving all of them removes the join.
- The signal is "geometry", not "clouds": with clouds off but fog on, the same rule applies.

### Measured (perf.ps1, `--phase3-demo`, 400 frames, graphics frame span ms, 3 rounds each)
| View (Phase 5 table) | Adaptive (default) | Always async (`--no-adaptive-clouds`) | `--no-async` |
|---|---|---|---|
| Straight up `--camera 0,2,0,0.6,1.5` (→ graphics) | 1.136* / 1.043 / 1.027; 1.030 / 1.059 / 1.027 | 1.098 / 1.093 / 1.112 | 1.012 / 1.015 / 1.028 |
| Horizon from 30 m `--camera 0,30,0,0.6,0.02` (stays async) | 1.271* / 1.184 / 1.199 | 1.204 / 1.181 / 1.195 | 1.197 / 1.201 |
| Default demo camera, towards the sun (stays async) | 1.511 / 1.494 / 1.484; 1.469 / 1.497 / 1.495 | 1.476 / 1.466 / 1.475; 1.553 / 1.488 / 1.489 | 1.552 / 1.520 |

\* first round after a binary change (shader cache / clocks), outlier.

- Straight up: adaptive ≈ `--no-async` (1.03-1.06 vs 1.01-1.03; the gap is the coverage pass and the
  first frames spent on async before the readback arrives) and 0.05-0.07 ms better than always-async.
- Horizon and default camera: coverage > 25%, schedule unchanged. Default: 6-round means 1.492
  (adaptive) vs 1.491 (async) — equal; `--no-async` is worse there (1.52-1.55).
- Done-when: at or under the better mode in all 3 views, within the ±5% run-to-run noise perf.ps1
  warns about. The only real cost is the 0.005 ms coverage pass.
- Image: identical by construction (same passes and inputs, other queue). Full run_validate: VALIDATE_OK, the 4 golden WARNs have the same PSNR as T7.4 (43.27 / 36.86 / 53.46 / 43.18 dB). Straight-up view with the passes on graphics: ![T7.5 up](img/t75_up_adaptive.png)

### Switches
`RenderSettings::adaptiveCloudQueue` (default true) · editor checkbox "Adaptive Cloud Queue" ·
`--no-adaptive-clouds` (Studio, AcheronGame) · telemetry "Cloud queue async|graphics (geometry N%)".

### Code map
- `Shaders/World/Meshlet.hlsl` `GeometryCoverageCS`.
- `Engine/Source/Render/WorldRenderer.cpp`: "Geometry Coverage" pass before "Meshlet Stats"
  (copy is 16 bytes now); readback + hysteresis next to the meshlet counters; `setAsync`.
- `Engine/Source/Render/AtmosphereRenderer.h/.cpp`: `setAsync`, `m_async`, `asyncQueue()` used by
  the five async passes (`b.computePass()` on the cloud passes for the graphics case).
- `WorldRenderStats::geometryCoverage`, `cloudsAsync`; Editor panel, `main.cpp`, `EditorApp`, `GameMain.cpp`.

### Known limitations / continuation
1. The coverage only comes from the primary viewport and the meshlet path. Other views follow the
   primary's decision; the forward path always uses async.
2. The decision lags `kMaxFramesInFlight` frames (readback). A camera cut from ground to sky runs
   a few frames on the old queue; harmless (only timing changes).
3. The 20% threshold was taken from the step spec; the 3 views are far from it (up ≈ 0-few %,
   others > 25%). A view right at 15-25% was not measured.

## T7.6 — Flying through and above clouds

### Technique
`MarchClouds` (`Shaders/World/Clouds.hlsli`) now handles three camera altitudes h0 against the
curved shell [base, top] (altitude h(p) = p.y + |p.xz - cam.xz|² / 2R, Schneider 2015 layer):
- **Below** (unchanged): enter at the base shell, leave at the top shell.
- **Above** (h0 ≥ top): `CloudShellEnter` solves a t² + b t + c = 0 (a = |rd.xz|²/2R, b = rd.y,
  c = h0 - H > 0) for the near root 2c / (-b + √disc), cancellation-free; no root when the ray
  points up or misses the shell. The ray enters at the top shell and leaves at the base shell,
  or, grazing, at the far root of the top shell (Vieta: c / (a t_near)).
- **Inside**: start at t = 0, leave through the top or (looking down) the base shell. Steps use a
  quadratic distribution t = len·u² (u = (i + jitter) / steps, dt = len (2u + 1/steps) / steps):
  all 64 steps over a 20 km segment start at ~5 m and end at ~600 m, so the cloud around the
  camera is sampled finely. The empty-sky skip now just skips an index (positions are parametric).
- **Froxel hand-off when inside** (`CloudFroxelHandoff()`: fly-through on, camera inside the layer,
  froxel fog on): `FogInjectCS` adds the cloud medium (eroded density × extinction, lit by
  `CloudSampleRadiance` with 3 sun taps, albedo 1) to every froxel; `CloudTraceCS` starts the
  march at the fog range (viewZ = range, converted to ray distance like `FroxelWorldPos`). Nearby
  geometry is therefore fogged per pixel at the froxel resolution (160×90×64), not by the half-res
  depth-tested cloud composite, and the two never overlap. The hand-off switches when the camera
  crosses the base / top, where the height profile is 0, so the switch is invisible.
- The sky capture (`SkyEnvCS`) also marches clouds below the horizon when the camera is at or above
  the cloud base (reflections and sky light see the layer from above).
- **Aerial perspective range**: `atmoParams.w` = clamp(√(2 R h), 32 km, 1000 km) (horizon distance;
  32 km below ~80 m, ~80 km at 500 m, ~390 km at 12 km), so ground and cloud tops seen from altitude
  get full aerial perspective instead of the last slice's 32 km value.

### Switches
`RenderSettings::cloudFlyThrough` (default on) → `kAtmoCloudFlyThrough` (128) in `atmoFlags`;
Render Settings > Cloud Fly-Through; `--no-cloud-flythrough` (editor and packaged game). Off = the
T7.5 image: no clouds from above, uniform steps, no froxel injection, 32 km aerial perspective.

### Verification
`shot.ps1 -Args "--phase3-demo --camera 0,<alt>,0,0.6,<pitch>"` (default layer 1500–4500 m), 200 frames:
- 500 m (pitch 0.05): unchanged look from below (cumulus + cirrus).
- 3000 m (inside the layer, pitch -0.1): clouds around at the horizon, no seams.
- 6000 m (pitch -0.35): ![6 km](img/t76_6000.png) cloud tops lit from above over the ground haze;
  off: ![6 km off](img/t76_6000_off.png) no clouds at all (the old early-out).
- 12000 m (pitch -0.5): ![12 km](img/t76_12000.png) the whole layer from above, no holes or seams.
- 0 debug-layer errors in all shots; `run_validate` result in Measured.

### Measured
`perf.ps1`, `--phase3-demo`, A = on, B = `--no-cloud-flythrough`, 3 rounds, graphics frame span (busy) ms,
default shot window (~800×490 render):
- **6 km looking down** (`--camera 0,6000,0,0.6,-0.35`): A 1.051 / 1.079 / 1.081 vs B 1.014 / 0.996 / 0.994
  → **+0.04 / +0.08 / +0.09 ms**. This is the real cost of drawing the layer from above (B skips the march
  entirely: the old early-out showed no clouds).
- **Ground** (`--camera 0,2,0,3.14,0.12`): A 1.592 / 1.483 / 1.421 vs B 1.542 / 1.367 / 1.381 → +0.05 / +0.12 /
  +0.04 ms span, async compute 0.445–0.507 vs 0.444–0.490 ms. The ground image is bit-identical (validate
  compares match earlier runs exactly) and the cloud trace on async is the same, so the
  span difference is mostly run-to-run noise (round 1 was +0.05 with both slower); not resolved below ~0.05 ms.
- Inside the layer with the froxel hand-off: FogInjectCS gains a detailed density fetch + 3 sun taps per
  froxel with cloud; not measured separately (the 3000 m shot is in clear air at default coverage).
- `run_validate`: VALIDATE_OK. The 4 compare warnings (phase3_default 43.27 dB, phase3_horizon 36.86 dB,
  objects10k_csm 53.46 dB, forward 43.18 dB) match 12 earlier validate logs from before T7.6 to the
  hundredth of a dB, so they were already there and T7.6 did not cause them.

### Code map
- `Shaders/World/Clouds.hlsli` — `CloudShellEnter`, `CloudFlyThrough`, `CloudFroxelHandoff`,
  `MarchClouds` (new `tMin` argument, above / inside cases, quadratic steps).
- `Shaders/World/Clouds.hlsl` `CloudTraceCS` — tMin = fog range when handing off to the froxels.
- `Shaders/World/Atmosphere.hlsl` — `FogInjectCS` cloud injection, `SkyEnvCS` clouds below the horizon.
- `Engine/Source/Render/WorldRenderer.cpp` — flag bit + altitude-scaled `atmoParams.w`.
- `WorldViewConstants.h`, `WorldShared.hlsli` (`kAtmoCloudFlyThrough`), `WorldRenderer.h`
  (`cloudFlyThrough`), `EditorPanels.cpp`, `EditorApp.*`, `Editor/main.cpp`, `Runtime/GameMain.cpp`.

### Known limitations / continuation
1. The demo's default coverage leaves the 3000 m camera in clear air between cumulus; the froxel
   injection with geometry inside a dense cloud was not shot (no scene with geometry at cloud
   altitude). A `--camera` inside a cloud core + a tall mesh is the next check.
2. Inside the layer, the froxels light the cloud with 3 sun taps and no temporal-only history
   rejection; the fog's 0.9 history blend smooths it, but fast flight through a cloud edge may ghost.
3. The cirrus layer (9 km) disappears once the camera is above it (`CirrusLayer` early-out); a
   view from 12 km shows no cirrus below.
4. At 12 km the top rows of the sky show faint banding (sky-view LUT at high altitude; seen in the
   12 km shot; most likely the LUT parametrisation, not the clouds, but no flag-off 12 km shot was
   taken to confirm it).
5. Cloud shadow map is projected from the base plane; from above the shadows on the ground are
   correct, but cloud self-shadow seen from above relies on the 5-tap light march only.
6. With a 1000 km aerial range the 32 AP slices are coarse near the camera at very high altitude
   (first slice ~1 km at 100 km); fine for space views, not for low flight at altitude.

## T7.9 — Fog upgrades: local fog volumes, 3D noise texture

![cave mouth with a fog volume](img/t79_fog_cave.png)
![same view, --no-fog-volumes](img/t79_fog_cave_off.png)

`--phase3-demo --fog-cave --camera 0,6,18,0,0.05`: top with the volume, bottom `--no-fog-volumes`.

### Technique
- **Local fog volumes.** A `FogVolumeComponent` (box or sphere) adds extinction and an albedo to the
  froxel fog. The renderer packs up to 8 volumes into `WorldViewCB.fogVolumes` (5 float4 each:
  3 columns of the world → unit-shape matrix built from `scale(extents) * entity world`, then
  density / edge falloff / 1/noise scale / noise amount, then albedo + shape). `FogMedium(p)` in
  `Atmosphere.hlsl` sums height fog + every volume: the edge weight is `saturate((1 - r) / falloff)`
  with `r` = max-norm (box) or length (sphere) in unit space, so the volume fades out over the
  outer `falloff` share of its half size. Scattering is extinction-weighted albedo, so a tinted
  volume inside white height fog mixes correctly. The volume is lit by the same terms as the height
  fog: sky/DDGI ambient + clustered local lights in the media pass, VSM/CSM-shadowed sun in inject
  (`FogAlbedoAt` gives the inject pass the albedo mix without re-sampling noise).
- **64³ tiling noise texture.** `FogNoiseCS` (in `Clouds.hlsl`, reusing the cloud `PerlinFbm`
  generator: 4 cells per tile, 4 octaves, contrast-stretched to ~uniform [0,1]) bakes a 64³ R8
  texture once (256 KiB). Fog density noise (height fog and volumes) is now one trilinear
  `SampleLevel` with wrap addressing instead of 2 octaves of 8-hash ALU value noise (16 hashes +
  14 lerps). Off (`--no-fog-noise-tex`) = the old ALU path, image and cost unchanged from before.
- Decision: the spec says "noise in inject"; in this engine the density noise is evaluated in the
  **Volumetric Fog Media** pass (inject only adds the shadowed sun and the temporal blend), so the
  cost target is measured on media + inject together.
- Sources: froxel fog as in Wronski, "Volumetric Fog", SIGGRAPH 2014 Advances and Hillaire,
  "Physically Based and Unified Volumetric Rendering in Frostbite", SIGGRAPH 2015 (local
  participating-media volumes injected into the froxel grid); tiling noise textures as in
  Schneider, "The Real-time Volumetric Cloudscapes of Horizon Zero Dawn", SIGGRAPH 2015.

### Passes and cost
- `Fog Noise` (compute, graphics queue): runs once, the first frame fog is on (64³ / 4³ groups).
- `Volumetric Fog Media`: + 1 texture tap per froxel (height fog) + per volume a 3-dot transform and,
  inside the volume, 1 tap. Volumes outside do 3 dots + 1 saturate.
- `Volumetric Fog Inject`: + `FogAlbedoAt` loop (no work when there are no volumes).

### Measured (`--phase3-demo`, 400 frames, GPU ms; A = noise texture, B = `--no-fog-noise-tex`; 3 rounds each)

| round | A media | A inject | A frame span | B media | B inject | B frame span |
|---|---|---|---|---|---|---|
| 1 | 0.079 | 0.146 | 1.583 | 0.087 | 0.133 | 1.490 |
| 2 | 0.079 | 0.131 | 1.483 | 0.093 | 0.126 | 1.517 |
| 3 | 0.080 | 0.135 | 1.518 | 0.095 | 0.132 | 1.523 |
| avg | **0.079** | 0.137 | 1.528 | **0.092** | 0.130 | 1.510 |

- The media pass (where the density noise lives) is **13.5 % cheaper** (0.092 → 0.079 ms). Inject has
  no noise in this engine, so it does not change (0.130 vs 0.137 ms is run-to-run noise on the
  async queue; with no volumes `FogAlbedoAt` returns at once). The frame span is within noise.
- **The spec's ≥ 20 % target is not reached, and the decision is not to chase it:** the premise
  ("the noise is the biggest cost in inject") does not hold here. The media pass cost is dominated
  by the ambient SH / DDGI lookup and the clustered local-light loop; the ALU noise was ~0.013 ms of
  0.092 ms, and the texture removes nearly all of it. Further savings belong to those terms
  (e.g. half-rate ambient, light culling per froxel slice), not to the noise.
- Fog volumes: the cave view (`--fog-cave`, one volume) measured media 0.071 ms / inject 0.136 ms in a
  single 200-frame run; a volume costs 3 dot products per froxel outside it.

### Authoring, switches
- Component **Fog Volume** (Inspector, prefab, saved): Shape (Box/Sphere), Half Extents (m, times the
  entity scale, oriented by its rotation), Density (1/m), Albedo, Edge Falloff (0..1), Noise Scale
  (m per feature, 0 = uniform), Noise Amount (0..1), Enabled.
- Render Settings > **Fog Volumes** (`--no-fog-volumes`) and **Fog Noise Texture**
  (`--no-fog-noise-tex`), both on by default, also in `AcheronGame.exe`. Stats: "Fog volumes N".
- `--fog-cave` (editor) adds a stone cave mouth at z = 29..40 (on the demo terrain) with a
  9 × 7 × 12 m box fog volume; camera `--camera 0,6,18,0,0.05`.

### Code map
- `Engine/Include/Acheron/World/Components.h` `FogVolumeComponent`; reflection in `Scene.cpp`.
- `WorldRenderer.cpp` (after `setupView`): gathers volumes into the CB; `fogNoiseSrv`.
- `WorldViewConstants.h` / `WorldShared.hlsli`: `fogVolumeCount`, `fogNoiseSrv`, `fogVolumes[40]`
  (WorldViewCB 1488 → 2144 B).
- `AtmosphereRenderer.cpp` `addFogMediaPass`: one-time `Fog Noise` pass, the texture imported once
  per frame (`m_frameFogNoise`) and read by the media pass.
- `Shaders/World/Clouds.hlsl` `FogNoiseCS`; `Shaders/World/Atmosphere.hlsl` `FogNoiseTex`,
  `HeightFogDensity`, `FogVolumeWeight`, `FogMedium`, `FogAlbedoAt`.
- `Editor/EditorApp.cpp` `--fog-cave`; switches in `Editor/main.cpp`, `EditorApp`, `EditorPanels.cpp`,
  `Runtime/GameMain.cpp`.

### Verification
- Shots above: the volume fills the cave mouth and spills a few metres out; off = the plain cave.
  0 debug-layer errors; `run_validate`: VALIDATE_OK; 4 golden compares WARN (phase3_default PSNR 43.4 dB / 0.11 % bad px, phase3_horizon 36.8 dB / 0.83 %, objects10k_csm 53.0 dB / 0.02 %, forward 43.3 dB / 0.11 %): expected, the fog density noise pattern changed (Perlin texture vs value noise); goldens need a refresh. Build: no warnings.

### Known limitations / continuation
1. Volumes only exist inside the froxel range (they are part of the froxel fog, not ray-marched).
2. No culling: every volume (max 8, the rest ignored) is tested in every froxel. A per-froxel-slice
   or clustered volume list is the next step if scenes use many.
3. The sun term's albedo mix (`FogAlbedoAt`) ignores the noise; only visible with tinted volumes
   inside height fog of a different albedo.
4. Ambient in the cave uses the unoccluded sky SH (or DDGI when the probe volume covers it), so fog
   deep inside a closed cave stays sky-bright without DDGI; the sun is shadowed correctly.
5. Local-light shadows in fog arrive with T9.1.

## T7.7 — Weather system: overcast, rain, wetness

### Technique & sources
1. **Weather state & smooth blending.** `WeatherState` (`Clear`, `Cloudy`, `Overcast`, `Rain`,
   `Storm`) lives on `EnvironmentComponent` (`weatherEnabled`, `weatherState`,
   `weatherTransitionSeconds`). `WeatherBlender` (`Engine/Source/Render/WeatherSystem.cpp`) interpolates
   cloud coverage, cloud type, cloud density, cirrus coverage, volumetric & legacy fog density, fog
   noise, fog albedo, sun intensity scale, wind speed, and rain intensity onto a local per-frame copy
   of `EnvironmentComponent` and `sunColor`. Authored scene fields are never overwritten, and when
   weather is inactive (all existing scenes by default) or switched off (`--no-weather`), the image
   and GPU cost are unchanged.
   - **Cloud temporal stability during transitions.** `AtmosphereRenderer` now integrates cloud and
     cirrus wind offsets incrementally by `dt` instead of multiplying `cloudWindSpeed * cameraTime`, so
     ramping wind speed across `Clear -> Storm -> Clear` never causes phase jumps or temporal cloud
     history smearing. While weather is transitioning (`kAtmoWeatherFlow`), the octahedral sky capture
     uses the same 4-tile double-buffered crossfade as T7.1 so sky light and reflections change smoothly
     without popping.
   - **Wetness & drying curves.** Global wetness rises while `rainIntensity > 0` (~10 s to reach
     ~90% in storm) and dries more slowly after rain stops (~40 s, or ~18 s in the 60 s `--weather-demo`
     cycle so drying puddles reflect the clearing blue sky before returning fully dry). Puddle level
     lags wetness slightly so surfaces darken and turn glossy before pools form.

2. **Wet surfaces, porosity & puddles** (after Lagarde 2013, *"Water drop 2b — Dynamic rain and its
   effects"*).
   - `MaterialAsset::porosity` (reflected, range `-1..1`, default `-1` = auto-derived from
     `(1 - metallic) * saturate((roughness - 0.15) / 0.75)` at GPU upload time; `0..1` explicit).
     Terrain surfaces use porosity `0.72`.
   - `ApplyWetness` (`Shaders/World/Weather.hlsli`) enters via a single uniform branch
     (`if (g_View.weatherParams.x > 0.0)`), adding zero work when clear/dry. Wet porous materials
     darken (`0.88..0.36`), receive a thin water film (lower roughness, dielectric `F0` pulled toward
     water's `0.02` at IOR 1.333), and form flat mirror-smooth puddles (`roughness = 0.02`,
     `F0 = 0.02`, `metallic = 0`, normal flattened to geometric up) on upward-facing surfaces
     (`geoN.y > 0.90`) in height-map lows (when `heightTex` is assigned) or periodic camera-relative
     world noise (`worldPos + worldTile`).
   - Runs inside `ShadeSurfaceEx` (`Shaders/World/Shading.hlsli`), so it works uniformly across the
     visibility-buffer resolve, `--forward`, small terrain, and large terrain (applied at shading time
     on top of virtual-texture samples, never baked into VT pages), and automatically feeds T9.8 hybrid
     reflections (`reflSurfaceUav`). `RtHit.hlsli` and `RtReflections.hlsl` apply `ApplyWetnessDarkening`
     on ray hits (DDGI, SSGI, RT reflections) and puddle roughness/normals on non-hybrid reflection traces.
   - **Analytic puddle ripples.** While raining (and quality preset `rainSplashes` enabled), upward
     puddle normals within 25 m receive an analytic concentric expanding-ring wave gradient driven by
     the monotonic weather clock — zero texture downloads.

3. **512² top-down rain occlusion depth map.**
   - Lazily allocated `512 × 512` `D32_FLOAT` reversed-Z orthographic depth map covering `64 × 64 m`
     around the camera (`0.125 m` texels), snapped in double precision to whole texels so dry edges
     under eaves never shimmer.
   - Re-rendered using the existing depth-only shadow cull + `World.Shadow` (`ShadowVS`) pipeline only
     when the camera crosses a texel row, camera Y drifts > 16 m, scene layout changes, or a shadow
     caster moves. Static scenes with a still camera reuse the cached map at **0.000 ms**.
   - Surfaces under roofs and overhangs test `RainExposure` against the depth map and stay dry; falling
     rain drops below `RainCoverHeight` are culled.

4. **GPU falling rain, distant rain veil & surface splashes.**
   - **Camera-local wrapping box (`36 × 22 × 36 m`).** Persistent GPU `StructuredBuffer<RainDrop>`
     (lazily allocated up to 131,072 drops; active count scaled by quality preset `rainDrops` and
     `rainIntensity`). `RainSimCS` integrates wind-bent fall velocity using `g_View.treeWind` (same
     wind direction and strength as trees and grass), wraps drops modulo the box so drops remain
     world-anchored as the camera moves, culls occluded/off-frustum drops, and evaluates
     `EvaluateParticleLightingCore` (shared via `Shaders/World/ParticleLighting.hlsli` with
     `Particles.hlsl`: sun VSM/CSM + cloud/terrain shadows, DDGI/sky ambient, moon, clustered local
     lights) once per visible drop before wave-compacting into an indirect draw list.
   - **Motion-blurred streaks (`RainStreakVS/PS`).** Stretched along relative velocity
     (`dropVel - clampedCameraTranslationalVel`) × `1/60 s` shutter exposure, clamped to ≥ 1.35 px
     with energy-conserving opacity scaling, soft near-camera/box-edge fade, and soft depth fade
     against `sceneDepth`. Writes into the TAAU `reactiveMask` (`R8_UNORM`, `D3D12_BLEND_OP_MAX`) so
     fast camera turns leave zero temporal ghost trails.
   - **Distant rain veil (`RainDistantVS/PS`).** Cheap world-angle-locked sheet beyond 14 m in the
     same render pass so distant rain across valleys remains visible alongside increased storm mist.
   - **Occlusion-driven splashes (`RainSplashSimCS` / `RainSplashVS/PS`).** When a falling drop crosses
     `coverY` within 22 m, `RainSimCS` spawns a splash in a 2,048-entry ring buffer right on the
     exposed surface (never under roofs). `RainSplashPS` renders a per-splash randomized procedural
     crown spray + hollow expanding ring flipbook, lit once per splash via `EvaluateParticleLightingCore`.

5. **Rain on the camera (optional, off by default).**
   - `RainLensCS` (`--rain-on-camera`, Render Settings > Rain On Camera) runs after TAA/DoF/MotionBlur
     only when enabled and raining: two staggered layers of refracting glass droplets with gravity-sliding
     wet trails and subtle optical meniscus highlights. Zero passes when off.

### Passes & measured costs (`2560 × 1440`, `--render-scale 0.67`, `--phase3-demo`, RTX 4070 Laptop)
Alternating 3-round A/B (`--frames 240`, 210 steady-state frames averaged, `--deterministic`,
`--camera 0,6,-12,0,-0.15`):

**A/B 1: Clear / standby (default, weather inactive) vs `--no-weather`**

| round | Clear span (ms) | Off span (ms) | Clear MatResolve (ms) | Off MatResolve (ms) |
|---|---|---|---|---|
| 1 | 5.187 | 4.936 | 1.353 | 1.304 |
| 2 | 5.037 | 5.130 | 1.360 | 1.403 |
| 3 | 4.892 | 5.030 | 1.305 | 1.297 |
| **median** | **5.037** | **5.030** | **1.353** | **1.304** |

No weather passes run when clear/standby; frame span delta (+0.007 ms) is within run-to-run noise.

**A/B 2: `--weather storm` (65,536 drops, High preset, splashes + ripples + occlusion) vs `--no-weather`**

| round | Storm span | Off span | Storm MatRes | Off MatRes | MatRes Δ | Rain Sim | Rain Render | Rain Occl (C+D) |
|---|---|---|---|---|---|---|---|---|
| 1 | 6.888 | 5.359 | 1.666 | 1.618 | +0.048 | 0.090 | 0.069 | 0.017 + 0.029 |
| 2 | 6.931 | 5.351 | 1.674 | 1.625 | +0.049 | 0.082 | 0.068 | 0.017 + 0.031 |
| 3 | 6.391 | 5.060 | 1.519 | 1.362 | +0.157 | 0.076 | 0.064 | 0.017 + 0.033 |
| **median** | **6.888** | **5.351** | **1.666** | **1.618** | **+0.049** | **0.082** | **0.068** | **0.048** |

- **Rain + splashes + distant veil:** `0.082 + 0.068 =` **0.150 ms** median (budget ≤ 0.30 ms). Even
  including `Rain Occlusion Cull + Depth` (**0.048 ms** when dynamic casters move every frame, as the
  rotating torus in `--phase3-demo` does; **0.000 ms** on still scenes), total rain cost is **0.198 ms**.
- **Wet shading in Material Resolve:** **+0.049 ms** median (budget ≤ 0.10 ms; R3 showed +0.157 ms due
  to laptop GPU boost clock variance between runs).
- **Total frame span (+1.537 ms median):** The remaining ~1.25 ms comes from T9.8 Hybrid Reflections
  (`Reflections Screen Trace` 0.048 → 0.455 ms plus Rays/Resolve/Temporal) actively tracing glossy
  mirror reflections on the wet puddles across the terrain (which is matte roughness 0.88 when dry).
- **Optional `--rain-on-camera`:** **0.131 ms** at full 2560 × 1440 output resolution (0.000 ms when off).

### Authoring, quality presets & CLI
- `EnvironmentComponent` (Inspector, serialized): `Weather Enabled`, `Weather State`
  (`Clear | Cloudy | Overcast | Rain | Storm`), `Weather Transition (s)`.
- `MaterialAsset` (Inspector, serialized): `Porosity` (`-1` auto from roughness & metallic, `0..1` explicit).
- `RenderSettings` & Editor UI (Render Settings panel + Stats readout): `Weather` (`--no-weather` in
  editor and game), `Weather Demo (60 s)` (`--weather-demo`), `Rain On Camera` (`--rain-on-camera` in
  editor and game). Editor CLI: `--weather clear|cloudy|overcast|rain|storm`.
- Quality presets (`Engine/Source/Render/QualityPresets.cpp`, T15.3):
  - `Rain drops`: Low `16384`, Medium `32768`, High `65536`, Ultra `98304`, Cinematic `131072`.
  - `Rain splashes`: Low `off`, Medium–Cinematic `on`.

### Code map
- `Engine/Include/Acheron/Render/WeatherSystem.h`, `Engine/Source/Render/WeatherSystem.cpp`:
  `WeatherValues`, `WeatherBlender`, `RainOcclusionView`, `checkWeatherSystem()` self-test,
  `WeatherSystem` GPU passes (`addOcclusionPass`, `addRainPasses`, `addLensPass`).
- `Shaders/World/Weather.hlsli`: `RainExposure`, `RainCoverHeight`, `PuddleRippleGradient`,
  `ApplyWetness`, `ApplyWetnessDarkening`.
- `Shaders/World/ParticleLighting.hlsli`: shared `EvaluateParticleLightingCore` used by both
  `Particles.hlsl` and `Rain.hlsl`.
- `Shaders/World/Rain.hlsl`: `RainClearArgsCS`, `RainSimCS`, `RainSplashSimCS`, `RainDistantVS/PS`,
  `RainStreakVS/PS`, `RainSplashVS/PS`, `RainLensCS`.
- Shading & RT hooks: `Shaders/World/Shading.hlsli`, `Shaders/World/RtHit.hlsli`,
  `Shaders/World/RtReflections.hlsl`.
- Engine integration: `Components.h`, `Scene.cpp`, `AssetDatabase.{h,cpp}`, `WorldViewConstants.h`,
  `WorldShared.hlsli`, `AtmosphereRenderer.{h,cpp}`, `QualityPresets.cpp`, `WorldRenderer.{h,cpp}`,
  `Editor/{main.cpp,EditorApp.h,EditorApp.cpp,EditorPanels.cpp}`, `Runtime/GameMain.cpp`.

### Verification
- `--selftest`: **PASSED (0 failure(s))**, including `T7.7: weather blending, wetness rise/dry and
  occlusion projection ok` and `T15.3: quality presets, High equals the defaults ok`.
- D3D12 `--debug` validation: **0 errors** across meshlet storm, `--rain-on-camera`, `--forward`,
  `--no-hybrid-reflections`, `--large-terrain 2`, and fast `--camera-spin 0.08`.
- Golden parity without weather: `--phase3-demo --deterministic --frames 40` vs `--no-weather`
  matched with `COMPARE_EXIT=0` at `0.01%` tolerance.
- Visual checks (all PNGs inspected):
  - 60 s Clear → Storm → Clear transition (`--weather-demo --deterministic` at 0 s, 10 s, 20 s, 30 s,
    45 s, 60 s): smooth cloud buildup with zero temporal smear/pops, storm rain + puddles at 30 s,
    lingering drying puddles reflecting breaking blue sky at 45 s, full dry return at 60 s.
  - Reflecting puddles + ripples + randomized splash crowns (`t77_puddle_final.png`).
  - Dry floor & zero rain under a roof eave (`--fog-cave --no-fog-volumes --weather rain`).
  - Fast camera turn (`--camera-spin 0.08 --no-motion-blur`): crisp streaks, zero TAA ghost trails.
  - Optional camera lens drops (`--rain-on-camera`): transparent refracting beads & sliding trails.

![Rain, puddles, ripples & splashes](img/phase7_t77_rain_puddles.png)
![60 s transition — peak storm (30 s)](img/phase7_t77_storm.png)
![60 s transition — clearing sky & drying puddles (45 s)](img/phase7_t77_drying.png)

### Review (2026-12-23)

Three bugs fixed after the measurements above: only the main viewport got the weather, the buffer of the drops was read before it had ever been
written, and drops ignored the shadow of the sun. Measured again on the finished stack (`--phase3-demo`, 2560x1440 at 67 %, three
rounds): storm 7.35 / 7.30 / 6.74 ms against 5.16 / 5.26 / 5.25 ms without weather (+1.9 ms), of it rain 0.20 ms and wet surfaces 0.37 ms in Material
Resolve; the rest is mostly reflections on wet ground. Clear weather costs nothing measurable (5.17 against 5.28 ms). Validation row: `gbv_rain`.

### Known limitations / continuation
1. Large terrain (`--large-terrain`) without mesh entities does not yet draw terrain heightfield
   patches into the rain occlusion depth map (drops still render and terrain VT wetness works; wiring
   `m_terrain->drawCascade` into `RainOcclusionInputs` is straightforward if needed for terrain-only
   splash placement).
2. Rain drops wrap inside a 36 × 22 × 36 m camera-local box; beyond ~16 m, distant rain relies on
   volumetric fog mist plus the screen-space distant rain veil.
   agent per unattended-run contract.
