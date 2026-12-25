# Acheron Engine — Phase 5 (Volumetric Clouds)

Phase 5 adds a raymarched cumulus layer on top of the Phase 4 atmosphere. It is the sky
feature that sells open worlds. Clouds:
- cast shadows on the ground, in the volumetric fog, in DDGI and in RT reflections;
- show up in reflections and in the sky light;
- drift with the wind;
- fade into the aerial perspective towards the horizon.

Everything is written from scratch: the noise generators, the density model, the lighting
and the temporal reconstruction. The design follows Schneider's Horizon Zero Dawn cloud talk
(SIGGRAPH 2015) and Hillaire's Frostbite sky/cloud course (SIGGRAPH 2016).

![Cumulus over the Phase 3 demo; the darker ground is in cloud shadow](img/phase5_clouds_ground.png)
![From 30 m up: layering and haze towards the horizon](img/phase5_clouds_horizon.png)
![Overhead](img/phase5_clouds_overhead.png)

Continuation notes are at the bottom.

## Passes

| Pass | Queue | Rate | Cost (RTX 4070 Laptop) |
|---|---|---|---|
| Cloud Noise: shape 128^3, detail 32^3, weather 256^2 (RGBA8) | graphics | once, at start-up | one-off |
| Cloud Shadow Map (256^2 R16F over 16 km) | graphics, before DDGI | every frame (wind) | 0.026 ms |
| Clouds Trace (quarter resolution, one pixel of each 2x2 half-res block per frame) | **async compute** | per view, every frame | 0.066-0.125 ms at 798x491 |
| Clouds Temporal (half resolution) | **async compute** | per view, every frame | 0.010-0.018 ms |
| Sky Capture + SH, now with clouds | graphics | twice a second while the wind blows | amortised |
| Composite in Atmosphere + Fog Apply | graphics | per view | (part of apply) |

The trace starts as soon as the visibility depth is final. It overlaps the shadow pages,
GTAO, RT reflections and the material resolve. Its only consumer is the apply pass.

### Density
- Units are metres. The layer is a curved shell: altitude is
  `h = y + |xz - camera.xz|^2 / 2R`, so the layer bends below the horizon like on a planet.
  Ray-to-shell distances solve that parabola in a cancellation-free form, so they stay
  precise to the horizon in 32-bit floats.
- Weather map (tiles every 40 km), two channels:
  - coverage: large Perlin systems broken into Worley cumulus cells, contrast-stretched to
    roughly uniform, so the Coverage slider means "share of the sky";
  - cloud type, which picks the height profile: stratus, cumulus or towering cumulus.
- Shape (5 km tile):
  - Perlin-Worley in r, Worley fBm at 4/8/16 cells in gba;
  - `remap(r, lowFbm - 1, 1, 0, 1)` sets the base shape;
  - the base shape is multiplied by the height profile, then eroded by the local coverage.
- Detail (625 m tile): Worley at 2/4/8 cells erodes the edges. Bases are wispy and tops
  billowy (the erosion is inverted with height).
- The wind scrolls the weather and the shape. Detail scrolls 1.6x faster, so clouds appear
  to churn. Tops lean downwind.
- Every noise tile divides the weather tile, so the wind offset wraps at 40 km without a
  seam. That keeps float precision for hours of play.

### Lighting (per sample)
- **Sun.** The atmosphere's transmittance LUT gives the sun at mid-layer altitude, so clouds
  turn orange at sunset. Optical depth comes from 5 taps towards the sun (60 m up to about
  1.3 km); only the first two use detail.
- **Phase function.** Dual-lobe Henyey-Greenstein (g = 0.8 and -0.2), which gives the
  silver lining and soft back scatter.
- **Multiple scattering.** Three octaves (Hillaire 2016): energy 0.5^i, extinction 0.5^i,
  eccentricity 0.5^i. This is what keeps thick clouds from turning black inside.
- **Powder term.** Edges facing the sun darken slightly (Schneider 2015).
- **Ambient.** Sky radiance from the sky SH, blended from the ground-bounce term at the base
  to the zenith term at the top.
- **Integration.** Energy conserving (Hillaire 2015). The depth is transmittance-weighted,
  and the march stops at T < 0.01.

### Cost control
These came from measurements on this GPU:
- **Fewer pixels did not help on their own.** Going from half to quarter resolution moved
  the trace from 0.30 to 0.30 ms, because 25k threads don't fill the GPU and the time is the
  longest ray.
  - Grazing rays near the horizon cross up to 20 km of layer.
  - What helped was level of detail by distance: past 10 km there's no erosion and only 3
    sun taps. Steps are about 120 m, capped at 64.
  - The march also strides faster through empty weather.
  - Result: 0.30 → 0.125 ms looking towards the sun, 0.066 ms looking up.
- **Checkerboard + temporal reconstruction.** Each frame traces one pixel of every 2x2
  half-res block, rotating (0,0) (1,1) (1,0) (0,1). The temporal pass:
  - reprojects history by the cloud's own depth, using the previous view-projection;
  - clamps it to the 3x3 neighbourhood of this frame's samples;
  - blends a traced pixel 30/70 with history, and carries the other three pixels on
    clamped history.

  Ray starts are jittered per pixel (interleaved gradient noise plus a golden-ratio
  sequence per frame).
- **Depth-aware skip.** A half-res pixel covered only by geometry nearer than the clouds
  skips the march.

### Compositing
The apply pass upsamples the half-res clouds bilinearly. They're applied in front of the sky
and in front of geometry farther than the cloud depth. The air in front of the cloud dims it
and scatters light into the part of the view it hides:

```
c = c * T_cloud + L_cloud * T_air(d) + L_air(d) * (1 - T_cloud)
```

Here `T_air(d)` and `L_air(d)` come from the aerial perspective volume at the cloud depth.
The volumetric fog is applied after the clouds.

### Cloud shadows
- The shadow map stores sun transmittance through the layer, for rays that start on the
  cloud base plane. It's 256^2 over 16 km (about 62 m texels), centred where the camera's
  sun ray crosses the base, and snapped to texels so it doesn't swim.
- `CloudShadow(p)` (in `WorldShared.hlsli`) projects a receiver along the sun to that plane.
  It fades out near the map edges and as the sun approaches the horizon.
- It's applied in `ShadeSurface` (resolve and forward), fog inject, DDGI probe rays (GI sees
  the shadows) and RT reflection hits. `AtmosphereFrame::readSky` declares the read, so
  every pass that shades the sun gets the right barriers.

### Sky capture
- The octahedral sky capture marches the clouds too: 32 steps, no detail, 3 sun taps. So
  reflections, the SH sky light and DDGI miss rays see them, and overcast skies darken the
  ambient light.
- Cloud ambient inside the capture comes from the previous capture's SH, read through its
  UAV. A non-finite guard covers the first capture.
- The capture re-runs twice a second while the wind blows, and whenever cloud parameters
  change.

## Results

Graphics frame span (ms), averaged over 370 frames, 3 runs per cell, RTX 4070 Laptop:

| View (Phase 3 demo, 798x491) | No clouds | Clouds, async | Clouds, `--no-async` |
|---|---|---|---|
| Towards the sun | 1.364 | 1.482 (+0.118) | 1.508 (+0.144) |
| Straight up | 0.938 | 1.046 (+0.108) | 1.000 (+0.062) |
| From 30 m, at the horizon | 0.998 | 1.157 (+0.159) | 1.185 (+0.187) |

| Packaged game, 1600x900, 400 frames | No clouds | Clouds |
|---|---|---|
| Graphics frame span (3 runs) | 2.648-2.740 | 2.809-2.970 (about +0.18) |

Async compute saves 0.026-0.028 ms in the horizon views. It costs 0.046 ms looking straight
up: little graphics work is left after visibility to hide the trace behind, which is the
same join cost measured in Phase 4 (see Phase4.md, "Async compute"). Games mostly look at
the horizon, so the trace stays on async.

## Authoring

`EnvironmentComponent` (Inspector and `.achscene` JSON). Clouds need the physical sky.

| Field | Key | Default | Meaning |
|---|---|---|---|
| `volumetricClouds` | `clouds` | true | Cloud layer on/off |
| `cloudCoverage` | `cloudCoverage` | 0.45 | Share of the sky with clouds (0 clear .. 1 overcast) |
| `cloudType` | `cloudType` | 0.5 | 0 stratus, 0.5 cumulus, 1 towering cumulus (the weather map varies it locally) |
| `cloudDensity` | `cloudDensity` | 0.03 | Extinction (1/m) in the densest part |
| `cloudBase`, `cloudThickness` | `cloudBase`, `cloudThickness` | 1500, 3000 | Layer altitude and depth (m) |
| `cloudDetail` | `cloudDetail` | 0.35 | Edge erosion (0 smooth .. 1 wispy) |
| `cloudWindSpeed`, `cloudWindHeading` | `cloudWind`, `cloudHeading` | 12 m/s, 30° | Drift (0° = +x, 90° = +z) |
| `cloudShadowStrength` | `cloudShadow` | 1 | How much clouds dim the sun on the ground |
| `cloudAmbient` | `cloudAmbient` | 1 | Sky light on the clouds |

- `RenderSettings::volumetricClouds` switches the technique globally. It's the "Volumetric
  Clouds" checkbox under Render Settings → Lighting & Atmosphere, which also shows a
  telemetry line with the trace size.
- CLI switches:
  - `--no-clouds` (Studio and AcheronGame), for A/B;
  - `--camera-spin <rad per frame>` (Studio), which turns the camera to test temporal
    stability.
- AcheronGame's summary now prints the averaged graphics busy time and frame span, measured
  from frame 30 on. The old last-frame number was too noisy for A/B.

## Code map

| File | Role |
|---|---|
| `Shaders/World/Clouds.hlsli` | Shell geometry, density (weather, height profile, shape, erosion), lighting, `MarchClouds` |
| `Shaders/World/Clouds.hlsl` | Tiling Perlin / Worley generators, weather, shadow map, trace, temporal |
| `Shaders/World/Atmosphere.hlsl` | Clouds in `SkyEnvCS` (capture) and in `AtmosphereApplyCS` (composite, `SampleAerialAt`) |
| `Shaders/World/WorldShared.hlsli` | Cloud view constants, `kAtmoClouds`, `CloudShadow()` |
| `Engine/Source/Render/AtmosphereRenderer.h/.cpp` | Cloud textures and pipelines, `addCloudFramePasses` (noise + shadow map, once per frame for all views), `addCloudPasses` (per view, async), shadow map placement, capture hash |
| `Engine/Source/Render/WorldRenderer.cpp` | `declareClouds` right after visibility (forward path: after the opaque pass); the composite input to `addApplyPasses` |
| `Engine/Source/Render/WorldViewConstants.h` | `WorldViewCB` grows to 1376 bytes (cloud block at the end) |

## Verification (debug layer on unless noted)

| Run | Result |
|---|---|
| Self-test, default scene and Phase 3 demo | PASSED, 0 errors |
| GPU-based validation: Phase 3 demo, quad viewports, `--forward`, `--csm --binning --objects 10000`, `--no-async` | 0 errors each |
| `--no-clouds`, `--no-atmo` (clouds off with the physical sky), `--view 14` | 0 errors |
| Packaged game, `--gpu-validation` | 0 errors |
| `GpuDrivenDemo --debug` | 0 errors |
| `--camera-spin 0.01` mid-turn vs a static frame at the same yaw | No visible smearing or ghosting |

## Continuation notes (next session)

1. **Cloud quality:**
   - A second, high-altitude cirrus layer (a 2D noise sheet, cheap).
   - Sharper cloud edges: upsample with the cloud depth instead of plain bilinear, or trace at
     full half resolution near the screen centre.
   - Lightning / local light in clouds (optional).
2. **Time of day:** with a moving sun the capture re-runs every frame, and now it marches
   clouds too. Spread the capture over frames, or capture clouds at lower resolution.
3. **Camera inside or above the layer:** inside works (the march starts at t = 0); above the
   layer the clouds aren't drawn. Flying through clouds needs a march that starts at the top
   shell, plus fog-like near-camera density.
4. **Shadow map cascade:** the 16 km map covers what the camera sees in shadow, but distant
   terrain past 8 km has no cloud shadows. A second, coarser map would fix that. **Done in T7.4**
   (64 km far cascade, `Phase7.md#t74`).
5. **Async scheduling:** the trace hurts when the view is mostly sky (see Results). An
   adaptive switch (graphics queue when the visibility pass covers less than about 20% of
   the screen) or splitting the trace in two dispatches would remove the bubble.
6. Phase 4 follow-ups still open: local fog volumes, VSM for local lights, a
   cluster DAG, DDGI probe relocation, bent normals.

## T26.16 Better clouds
Some clouds were drawn out and looked like brush strokes. Two layers were at
fault, the high thin one (T7.3) and, less so, the low one.

![Before on the left, after on the right: afternoon, towers, sunset](img/t2616_clouds_before_after.png)

**High clouds** (`CirrusNoiseCS`, `CirrusLayer`). The old texture was one noise pulled long and bent, so it could only
give long bent bands. Now the texture is made the way the clouds are: small cells from which ice falls and is drawn out
on one side by a wind that turns from place to place (56 steps along that wind, after line integral convolution, Cabral
and Leedom 1993). 1024², 8 mips, once at start. The layer takes it at three sizes (×1, ×3, ×5), chooses the mip from the
pixel's reach, so it holds down to the horizon, and towards full cover turns into a milky sheet in which the single tails
are lost.

**Low clouds** (`Clouds.hlsli`). Flat bases, tops that thin out slowly, the middle of a cloud higher than its rim. The rim
is eaten away by two sizes of detail noise while the core stays dense (cauliflower instead of cotton wool), also beyond
10 km. Light: five scattering octaves (after Wrenninge 2013 and Hillaire 2016) instead of a grey fade, white in the sun
and dark below. The noise is pushed about gently over kilometres so that from above fewer rows repeat.

**The march** takes long strides through empty air and goes back for short steps where a cloud begins (Schneider and Vos
2015), growing with the distance and with what already hides them.

**Repaired on the way.** Rays were taken from a point next to the lens; some kilometres above the ground the digits ran out
and clouds seen from above were blocks. They are taken from a point far away now. While the picture turns, thin clouds
showed the pattern of their samples: neighbouring samples are averaged then.

**Cost** (2560x1440, 67 %, three rounds, old against new; GPU ms):
| Sky | Clouds Trace | whole frame (span) |
|---|---|---|
| ordinary (cover 0.45) | 0.146 → 0.353 | 3.20 → 3.39 |
| heavy (cover 0.75) | 0.316 → 0.693 (async) | 3.71 → 3.99 |
| Cove | 0.126 → 0.242 (async) | 6.33 → 6.32 (noise) |

So 0.1 to 0.4 ms more in the pass, up to 0.3 ms in a frame. `--no-clouds` and `--no-cirrus` as before; there is no switch
back to the old look.

**Checked:** twelve skies (cover, type, hour), turning and moving, inside the layer and from 6 km, presets low and
cinematic, `--forward`, four views, Gameplay, Crowd, MotionMatching, Cove and Valley; 0 debug-layer errors. The reference
images were the same as before without this step, and are renewed with it.

**Limits:** same cover, slightly more cloud than before in most scenes (what the rim loses is given back); from very high up
a faint repetition remains; clouds aren't sculpted by hand (no voxel clouds); the high layer has no shadow on itself and no
halo, and isn't seen from above it. While turning fast, clouds are a little softer.

Also repaired: the stars (T7.1) stood in straight rows in places, because their random numbers came from a sine; integer
ones now, and slight star colours.
