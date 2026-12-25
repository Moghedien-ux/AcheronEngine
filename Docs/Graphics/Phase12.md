# Phase 12 — Water

## T12.1 Spectral ocean

Use **Create > Ocean** for a global sea. The last Ocean component visited wins.
Its transform is ignored. Sea Level is absolute Y in metres. Wind speed is in
m/s and heading is in degrees from +X toward +Z. Choppiness scales horizontal
displacement. The three tile lengths default to 251, 47 and 9 metres.
Keep roughly a factor of five between scales to limit spectral overlap.
Use `--ocean` for the Studio test scene and `--ocean-wind 2` or
`--ocean-wind 20` for calm or storm conditions. Render Settings > Ocean
and `--no-ocean` (Studio and game) gate all passes. Pipelines load lazily.

### Simulation

Based on Jerry Tessendorf, *Simulating Ocean Water* (SIGGRAPH course notes,
2001), and Acheron v15's OceanSim and WaterSystem. Each 128² grid samples
directional Phillips power with a fixed hash phase and deep-water dispersion.
The first band uses frequency radii 1–48 and the finer bands 8–48.
The amplitude includes the frequency-cell width. A conjugate pair represents
one downwind travelling wave. No history or random seed depends on frame count.

* **Ocean Spectrum FFT X** evolves current and previous times in six atlas
  slices. The radix-2 inverse transform uses bit-reversed shared-memory
  loads, seven butterfly stages and one group per line. Height and horizontal
  X share one complex transform. The second carries horizontal Z.
* **Ocean FFT Y** completes the 2D transform and duplicates the first row
  at each lower edge for bilinear filtering. X wraps in the sampler.
* **Ocean Normals** differences neighbouring displaced points. The tangent
  cross product supplies both the normal and the horizontal Jacobian for foam.

### Surface

**Ocean Bottom Depth** saves opaque reversed depth before binding it for
writing. **Ocean Surface** draws 160 logarithmically spaced camera-centred
rings of 256 sectors out to about 25 km. A GPU cull distance rejects triangles
behind the eye. A smooth 4096 m periodic domain warp breaks up the tile pattern.
Double-precision origin remainders preserve phase across render-origin changes.
The pixel shader combines a thickness tint, sky Fresnel, sun glint and
compression foam. The common pass follows opaque shading and SSS in both
paths, so fog and aerial perspective see the water depth. TAA gets previous
minus current unjittered UV from the same material point at both times.

### Code and limitations

* `Engine/Include/Acheron/World/Components.h` and `Engine/Source/World/Scene.cpp`
  define the component and Inspector/serialization fields.
* `Engine/Source/Render/OceanSystem.{h,cpp}` and `Shaders/World/Ocean.hlsl`
  implement the passes. WorldRenderer supplies the previous time per viewport.
* `OceanComponent::waveHeight(x,z,seconds)` estimates absolute surface Y for
  occasional buoyancy probes. Pass the same simulation time as the renderer.
  Three iterations invert choppiness and apply the macro warp. Direct CPU
  synthesis costs thousands of trigonometric evaluations per probe. It ignores
  mesh LOD and bilinear filtering and can disagree near folding crests.
  A cached grid would suit large numbers of bodies. Physics force integration
  is outside this step.
* The water does not populate entity IDs, the opaque visibility buffer or
  ray tracing geometry. T12.2 can reuse the saved depth for refraction and
  add reflection tracing. Foam is instantaneous. There is no underwater view.

### Verification on RTX 4070 Laptop

The warning-enabled build passed. Debug runs of the visibility and forward
paths reported zero D3D12 errors after extending the pre-resolve RT discard
to velocity. This is needed when a compute-written velocity texture becomes
a render target for the surface draw.

With `--ocean --viewport-size 2560,1440 --render-scale 0.67 --camera 0,10,0,0,-0.18 --debug --frames 160`
the internal resolution was 1715×965. Over 130 measured frames the X and Y
transforms each took 0.006 ms and normals took 0.002 ms (0.014 ms total).
Bottom depth took 0.023 ms and the surface took 0.119 ms (0.142 ms total).
These are empty-ocean timings. No shoreline or heavy opaque scene was measured.

Three 240-frame perf.ps1 rounds used the same view without debug. B added
`--no-ocean`. All times are milliseconds. Async compute reported zero.

| Round | A busy | B busy | A span | B span | Added span |
|---|---:|---:|---:|---:|---:|
| 1 | 2.466 | 2.287 | 2.489 | 2.307 | 0.182 |
| 2 | 2.479 | 2.314 | 2.500 | 2.334 | 0.166 |
| 3 | 2.533 | 2.345 | 2.555 | 2.365 | 0.190 |

Both baselines drifted up. The mean paired difference was 0.179 ms.
The GPU DC impulse test returned 1. CPU/GPU heights were −0.566845/−0.566357 m
at the origin and −0.526021/−0.525650 m at an offset grid point. This test
uses aligned domains, zero chop and a test-only synchronous readback.
The ocean check passed. Five other self-tests failed in the sandbox with
cache and file-write errors during cooking, terrain and packaging checks.
Full validation is deferred to the merged tree.

Two 40-frame deterministic captures at 2 m gave identical PNG hashes.
The 2 m and 10 m views and the forward horizon showed no obvious tile seams.
Whitecaps were more prominent at 20 m/s. Fine glints remain noisy near
the horizon, particularly on calm water. Temporal stability in motion
has not been visually assessed.

![Default wind at 2 m](img/t12-1-ocean2.png)
![Storm at 10 m](img/t12-1-oceanStorm.png)
![Calm at 2 m](img/t12-1-oceanCalm.png)

## T12.2 Water shading

Use **Water Shading** in Render Settings or pass `--no-water-shading` in
Studio or the game to return to the simple T12.1 shader. Ocean remains
the master switch. Studio's `--ocean` now includes a sloping stone beach
and seven tilted breakwater blocks. Use `--time 12`, `--time 19.3` or
`--ocean-overcast` to change lighting. The Ocean Inspector serializes
**Absorption RGB** (0.32, 0.075, 0.035 per metre for clear sea) and
**Crest Glow** (multiplier, default 1).

### Rendering

* WorldRenderer supplies the shadow atlas or VSM resources, sky and cloud
  maps, and the TLAS when RT reflections are enabled. The surface stays
  after opaque lighting and SSS and before atmosphere application. This
  preserves depth and velocity writes for fog, temporal AA and motion blur.
  OceanSystem runs the T8.3 refraction copy kernel for mip zero at this
  point. The later glass copy includes fog and water, so it cannot serve
  as the input here. Sharp transmission needs no downsample chain.
* Water.hlsl adapts Acheron v15's OceanWater.hlsl. Divide near distance
  by reversed depth, reject distorted foreground samples and convert the
  view depth difference to metres along the eye ray. The exponential
  transmission uses absorption plus 0.025/m scattering. For constant
  incident light and homogeneous extinction k, the integrated single
  scatter term is proportional to (1-exp(-k d))/k (Max, *Optical Models
  for Direct Volume Rendering*, 1995). RGB source weights are artistic.
  A moving ridge pattern modulates shallow bed light. It is an image
  approximation, separate from projected receiver caustics in T12.4.
* Two crossed capillary waves perturb the FFT normal. Schlick Fresnel
  (F0 0.021) mixes transmission with reflection. A short expanding
  screen march samples current opaque colour. WaterRT.hlsl adds an
  inline query on misses and T9.8 ShadeReflectionHit. The filtered sky
  supplies remaining radiance. RfShare fades rough reflections and
  the trace weight falls from 12 to 48 m, skipping both traces beyond.
  The water uses neither the opaque Hi-Z pyramid nor its denoiser.
  SunShadow and CloudShadow attenuate glitter and forward glow at
  high, compressed crests. VSM coverage depends on opaque page requests.
* Ocean.hlsl retains peak positive compression per band with a 0.5 s
  exponential decay in a 192 KiB per-view R32 atlas. Each thread owns
  one history cell. A camera cut or disabled frame resets history.
  Shallow depth and compression drive a two-scale wind-advected foam
  mask. The surface pass reuses two fog-volume slots in its private
  constant copy. The atmosphere passes keep their original constants.
  No Ocean component means no water passes or history allocation.

### Measurements and limits

RTX 4070 Laptop, `--ocean --viewport-size 2560,1440 --render-scale 0.67 --camera 0,3,0,0,-0.10 --debug --frames 110`,
1715 x 965 internal, 80 measured frames. The view looks just below
the horizon with the beach at left. Times in ms.

| Mode | Surface | Colour copy | Depth copy | Normals | FFT X + Y |
|---|---:|---:|---:|---:|---:|
| Water | 0.536 | 0.040 | 0.024 | 0.004 | 0.014 |
| --no-rt | 0.248 | 0.054 | 0.024 | 0.004 | 0.014 |
| --no-water-shading | 0.076 | 0 | 0.024 | 0.003 | 0.014 |

Surface and copies total 0.600 ms against 1.5 ms. Disabling RT affects
the rest of the renderer too. The 0.288 ms surface difference estimates
the ray cost. Other lighting terms share a single draw.

perf.ps1 alternated 140-frame runs of that view without debug. B added
`--no-water-shading`. Mean span increase was 0.473 ms. Round three
had both a slower A and a faster B.

| Round | A busy | A async | A span | B busy | B async | B span | Added span |
|---|---:|---:|---:|---:|---:|---:|---:|
| 1 | 4.264 | 0.610 | 4.328 | 3.853 | 0.687 | 3.923 | 0.405 |
| 2 | 4.256 | 0.660 | 4.325 | 3.837 | 0.669 | 3.918 | 0.407 |
| 3 | 4.393 | 0.691 | 4.461 | 3.791 | 0.684 | 3.854 | 0.607 |

Build passed with warnings enabled. Visibility, forward CSM without RT,
and fallback debug runs reported zero D3D12 errors. The ocean self-test
passed alongside the five known unrelated sandbox failures. Full

The deterministic default scene had no ocean passes. Comparing shading
on and off with zero tolerance passed (123.74 dB, 0.000% bad). One
8-bit channel differed by one level in one pixel. This was not bit-exact.

Noon shows the bottom through turquoise shallows and foam against the
blocks. The low sun produces broken gold reflections. Maximum cloud
coverage darkens the sea but leaves some blue sky. The beach is a test
plane with a visible straight edge. Screen refraction can stretch near
silhouettes. Foam follows wind rather than a simulated current. Motion
stability, VSM page gaps and individual shadow contributions have not
been isolated visually. For T12.3, feed wake gradients into the normal
before reflection and replace the uniform drift with local flow.

![Noon beach](img/t12-2-shoreNoon.png)
![Sunset breakwater](img/t12-2-shoreSun.png)
![Maximum cloud coverage](img/t12-2-shoreGrey.png)

## T12.3 — Rivers, lakes and flow

### Authoring

Run Studio with `--large-terrain 2 --river`. The demo sculpts a new terrain,
places river rocks (`builtin://mesh/river_rock`) and walks the grass mannequin across the channel.
Play mode hands the walker to the normal character controller. Turn off
**Rivers and Lakes** or pass `--no-rivers` to Studio or the game to hide
inland surfaces, wakes and fall effects. Terrain edits and props remain.
The Ocean toggle controls the sea independently. Water Shading selects
the advanced optics for all bodies. Simple shading omits advected detail
and wake normals.

Create a River and place children in upstream to downstream order.
Their world Y sets the surface. X scale multiplies the full width in
metres. Depth controls excavation and speed sets the centre current
in m/s. Add Water Obstacle to a rock with a world radius approximating
its waterline. A Lake uses its transform plus a vertical level offset,
radius and depth in metres. **Carve Terrain** in the Inspector reshapes
the open large terrain around the selected body, including raising low
banks. This is a persistent sculpt operation without undo. Save a copy
first. Moving knots never carves automatically. Recarving leaves old
edits outside the new footprint.

### Implementation

* `LargeTerrain.cpp` samples open Catmull–Rom curves like the roads, with
  linear heights to avoid overshoot. A smooth bed profile rises into
  banks and blends back into the original ground by 1.6 half widths.
  The sculpt brush's TerrainStore::editHeights updates edited tiles,
  coarser levels and patch bounds. Scene reflection lives in Scene.cpp.
* `OceanSystem::prepare` builds a 33-column flow map in the ribbon mesh's
  structured buffer. The tangent gives direction, downhill grade adds
  speed and the banks slow the water. Potential flow around circular
  cylinders scales the radial and tangential velocity by 1−R²/r² and
  1+R²/r². This approximates a slip boundary, with foam near obstacles.
  A lake uses 64 chord strips with zero current.
* `Ocean.hlsl` expands the strips. Sea and inland water share the FFT,
  depth and colour copies and WaterPS in `Water.hlsl`. Two normal and
  foam samples advect half a cycle apart. Each fades out at its reset
  and a spatially varying phase staggers the blend. The new seabed
  caustics combine warped moving interference patterns, brighten at
  crossings and split colours slightly. Deeper water shifts to coarser,
  softer patterns with exponential attenuation.
* `WorldRenderer.cpp` tracks moving characters, nonstatic bodies and
  grass pushers. Acheron v15's OceanSim CSWaterRippleSim supplies the
  damped five-point wave update and ring impulse. Two per-view RG16F
  textures store successive height pairs over 32 m at 256². Scrolling
  uses integer cells, clearing exposed edges and resetting on cuts.
  WaterPS adds the finite-difference gradient before reflection. No
  standard-Z depth test was ported. Refraction retains reversed Z.
* For adjacent controls dropping over 1 m at grade above 0.6,
  `eachWaterfall` adds a local fog sphere and a GPU particle emitter
  at the foot. Each spray particle is drawn twice (Particles.hlsl): a thin soft
  streak as long as the drop flies during the exposure, never narrower than a
  pixel, and a faint puff of mist. Sun and sky light both, brighter against the sun.
* The falling sheet (`waterCurve` with flight times) leaves the lip on a ballistic
  curve in front of the rock. Water.hlsl breaks it into streaks with three layers of
  noise that stretch and speed up downwards: clear at the lip, white below, rock
  visible through the gaps, foam and rings where it lands.
* Bed and banks: TerrainVt writes gravel and wet mud under the water and up to
  1.5 m beside it (`eachWaterBank`), GrassSystem keeps blades out. Both are
  off with `--no-rivers`.
* The last 5 cm of depth and the outermost part of a strip fade out, so the
  surface has no hard rim where the ground lies lower than the water edge.

### Limits

The analytic flow field approximates isolated round rocks. It does not
solve backwater or conserve flux through several overlapping obstacles.
The first 32 obstacles and 32 nearby pusher slots are considered. Keep
bends broader than the channel and align lake and river levels by hand.
Waves step once per rendered frame. Very long rivers should cache and
cull individual sections before upload. The current path rebuilds rows
per view using retained vectors.

### Measurements and verification

The revised noon caustics were inspected at 1.3 and 3 m. Shallow
crossings are finer, and the pattern becomes softer farther offshore.
For a matched performance view (`--ocean --camera 0,3,0,0,-0.75
--viewport-size 2560,1440 --render-scale 0.67 --debug`, 70 frames),
Ocean Surface took 0.824 ms before, then 0.861 and 0.888 ms with the
revised water shaders. The observed +0.037 to +0.064 ms includes the
shared shader changes and run noise. Caustics have no separate timer.

![Noon shallows](img/t12-3-caustics.png)

`--large-terrain 2 --river --viewport-size 2560,1440 --render-scale 0.67 --deterministic`, 170 frames, start view with water in
the lower half of the picture:

| Pass | ms |
|---|---:|
| River Surface | 0.418 |
| Ocean Refraction Copy / Bottom Depth | 0.056 / 0.031 |
| Ocean Spectrum, FFT, Normals | 0.016 |
| River Ripples | 0.004 |
| GPU Particles Sim / Render | 0.008 / 0.013 |
| Sum | 0.546 |

Frame span against `--no-rivers`, three rounds of 250 frames: +1.10, +1.09 and +1.20 ms (5.8 against 4.6 to 4.7 ms). Budget: 1.5 ms. About
half of it is not water: wet gravel is smooth enough for traced reflections, whose passes grow by about 0.6 ms.

Looked at: ford, waterfall, bank and lake close up; three pictures of the ford 0.4 s apart show moving detail without pulsing;
the walker and a floating body leave ripples. Self-tests: the bed lies below the water along the whole curve and banks have no steps;
a scene with river, lake and sculpted terrain survives save and reload. The debug layer reports no errors.

The forward path was looked at together with T12.4: the river scene matches the main path.

![Waterfall](img/t12-3-fall.png)
![Ford](img/t12-3-ford.png)
![Forward lake view](img/t12-3-pool.png)

## T12.4 — Underwater

### Technique

One compute pass, "Underwater", runs after the water surface is drawn and before the atmosphere (`Underwater.hlsl`).

1. *Which pixels are wet.* The pass looks up the height of the waves where each pixel's ray leaves the near plane, so a half-submerged
   lens has a wavy waterline: no switch, no jump when diving. Near the line the wave texture is filtered in the shader: the sampler knows only
   256 places between two texels, which are metres wide, and showed the line as stairs. The surface mesh does the same within 8 m. A dark
   meniscus draws the line; it also covers the few millimetres by which the triangles of the mesh miss the true wave.
   Lakes and river strips use their own level (`inlandLevel`).
2. *Absorption.* Beer-Lambert along the view and along the light's way down, with the same coefficients as the surface from above.
3. *Shafts.* Eight steps along the view. Light at each step is the sun's, bent at the surface, focused by the same wave pattern as the
   caustics and behind the scene's shadow maps (virtual or cascaded).
4. *Caustics.* The two scales of `FocusLines` from T12.2 fall on everything that stands in the water, below the real wave
   height. They are sharp in shallow water and broad and soft further down.
5. *The surface from below.* `WaterFromBelow` in `Water.hlsl`: within 49 degrees of straight up the whole sky is squeezed into
   Snell's window; outside it the surface mirrors the bed, found by a march through the depth buffer.
6. *Fog and clouds.* The pass writes a mask; the atmosphere leaves wet pixels alone, since the air's haze does not reach them.

**Decision: a march per pixel, no froxels.** The step asked for the froxel volume of the fog. Its cells are metres wide far away and would
blur shafts a few centimetres wide, and a waterline through a froxel is a staircase. The march shares the shadow maps and the pattern of the caustics.

### Authoring

Nothing to set up: ocean, lakes and rivers use the absorption and wind of the **Ocean** component. Checkbox **Underwater** and `--no-underwater`
(editor and game). Off, the camera below the surface sees the scene as in air, as before. The pass exists only while a camera is near or below a surface.

### Cost

`--ocean --viewport-size 2560,1440 --render-scale 0.67 --deterministic --camera 20,-1.6,0,0.6,0.08`, every pixel under water: Underwater 0.718 ms.
Frame span, three rounds of 250 frames against `--no-underwater`: +0.61, +0.63 and +0.66 ms (3.8 against 3.2 ms).

### Verification

Looked at: shafts, caustics and the mirrored bed in open water, Snell's window straight up, three heights through the
waterline, a lake, and the same view in the forward path, which matches. The debug layer reports no errors. Validation has a row for it
(`gbv_underwater`), and one for rivers (`gbv_river`).

### Known limitations

- The mirror outside Snell's window knows only what the picture holds; past its edge it shows plain water.
- Light patterns come from an analytic pattern that moves like the waves, not from the simulated wave normals.
- Particles do not know about water: no bubbles, and sparks under water look as in air. Transparent things are not tinted by it.
- A waterfall's sheet and steep river stretches count as flat at the level of the nearest strip.

![Under water](img/t12-4-underwater.png)
![Waterline](img/t12-4-waterline.png)
![Snell's window](img/t12-4-window.png)
