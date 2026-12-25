# Acheron Engine — Phase 4 (Lighting & Atmosphere)

Phase 4 adds the large-scale lighting that open-world games rely on: a physically based sky
and atmosphere, volumetric height fog lit by shadowed sun and local lights, screen-space
ambient occlusion, and global illumination that follows the camera. Everything is written from
scratch in C++23 / HLSL SM 6.6 on top of the existing render graph and bindless root signature.
Every pass is compute.

Continuation notes for the next session are at the bottom of this file.

## Bugs fixed on the way in

| Area | Problem | Fix |
|---|---|---|
| DDGI | The probe volume was fixed at the world origin (12 x 6 x 12 probes, about 30 m). Outside it, every surface clamped to the edge probes and got wrong indirect light. | The grid now follows the camera, snapped to probe spacing, and is stored toroidally (`ddgiScroll`). Only newly exposed probe planes are reset (hysteresis bypass in `Ddgi.hlsl`). A scroll forces a full-rate update that frame. Lighting fades from DDGI to sky light over the outermost probe cell (`DdgiVolumeWeight`). |
| Motion vectors | `TransformPrevPoint` (wind-swayed foliage) rebuilt the previous frame with a fixed 0.016 s step, so TAA smeared foliage at any frame rate other than 60 Hz. | Uses the real frame delta, `g_View.deltaTime`. |
| DDGI state | When DDGI was skipped for a frame (toggle, RT off), stale probes were reused later. | `m_ddgiReset` is set whenever DDGI does not run. |

## New passes (in frame order)

| Pass | Rate | Cost (798x491, RTX 4070 Laptop) |
|---|---|---|
| Atmosphere Transmittance LUT (256x64) | when atmosphere parameters change | one-off |
| Atmosphere Multi-Scattering LUT (32x32, 64 directions per texel) | when atmosphere parameters change | one-off |
| Sky Capture + SH (octahedral 128^2, 6 mips, L2 SH irradiance) | primary view, when the sun / altitude / parameters change | one-off |
| Sky-View LUT (192x108) | per view, on the same change | one-off |
| Aerial Perspective (32^3 froxels to 32 km) — **async** | per view, every frame | 0.018-0.022 ms |
| Volumetric Fog Media (density, local lights, ambient), graphics queue, before shadows | per perspective view, every frame | ~0.08 ms alone |
| GTAO + GTAO Denoise | per view, every frame | 0.053 + 0.022 ms |
| Volumetric Fog Inject (sun + shadows, temporal) — **async**, after shadows | per perspective view, every frame | ~0.08 ms alone |
| Volumetric Fog Integrate — **async** | per perspective view, every frame | 0.025-0.031 ms |
| Atmosphere + Fog Apply (the only async → graphics join) | per view, every frame | 0.019 ms |

The cost table below was measured before async compute (all passes on the graphics queue,
inject as one 0.115 ms pass). Async results are in "Async compute" further down.

Steady state, the new passes cost about **0.26 ms**. The full GPU frame moves from about
0.52-0.69 ms to 0.89-1.06 ms in the default scene. The laptop GPU's clocks make totals under
1 ms swing by about 0.1 ms between runs, so compare per-pass numbers.

| Scene (400 frames) | Phase 4 off (`--no-atmo --no-fog --no-ao`) | Phase 4 on |
|---|---|---|
| Default scene | 0.52-0.69 | 0.89-1.06 |
| 10k objects | 0.735 | 1.041 |
| Phase 3 demo | 0.924 | 1.191 |
| Phase 3 demo, quad viewports | - | 1.635 |

### Atmosphere (`AtmosphereRenderer`, `Atmosphere.hlsl/.hlsli`)
- Hillaire 2020 model: Rayleigh, Mie (Cornette-Shanks phase) and an ozone tent layer, Earth
  constants (planet 6360 km, top 6460 km), km units.
- Transmittance LUT uses the Bruneton (r, mu) mapping. Multiple scattering uses the
  isotropic infinite-order approximation (`L2 / (1 - fms)`).
- Sky-view LUT: horizon-concentrated latitude mapping plus a sqrt azimuth mapping relative to
  the sun. Directions below the horizon see sunlit planet ground (`groundLit`).
- The sun disk has limb darkening and is attenuated by the transmittance at the camera. The
  sun colour used for shading is the CPU-integrated transmittance times the illuminance.
- The sky capture feeds two consumers. Rough reflections sample the octahedral mips
  (`SkyColorLod`). Diffuse sky light evaluates the L2 SH (`SkyIrradiance`), and DDGI rays
  that miss use it too, so the sky drives GI.
- Aerial perspective is a 32^3 in-scatter/transmittance volume with squared slice spacing.
  It is applied to opaque pixels by distance.
- The legacy gradient sky is still there (`physicalSky = false` or `--no-atmo`), and so is the
  legacy distance fog when no Phase 4 flag is set.

### Volumetric fog
- Froxel grid 160x90x64 with quadratic depth slices (`viewZ = range * t^2`, default range 96 m).
- Density is exponential height fog plus two octaves of animated value noise (`fogNoise`).
- Lighting per froxel:
  - the sun with Henyey-Greenstein phase, shadowed by a **single tap** of the VSM, or the CSM
    with `--csm` (`SunShadowPoint`);
  - clustered local lights (point and spot), using the same cluster grid as surface shading;
  - isotropic ambient from the sky SH, or DDGI inside the probe volume
    (`SampleDdgiIrradianceIsotropic`: up and down texels of 8 probes, no visibility test).
- Temporal reprojection: jittered slice positions (IGN plus a golden-ratio sequence) and a 0.9
  history blend, which replace PCF and extra depth samples.
- Integration is energy conserving (Hillaire 2015). Past the froxel range, an analytic
  height-fog integral runs up to the surface or the sky.
- Optimisation in this phase: the inject pass went from 0.198 to 0.115 ms. The single-tap
  shadow replaced a 9-tap VSM PCF (27 buffer loads), and the isotropic DDGI lookup replaced
  two full lookups with Chebyshev visibility. No visible change.
- Inject is split in two. Only the part that needs the shadow maps waits for them; the rest
  runs as early as clusters and DDGI allow. `FogMediaCS` does
  density, noise, local lights and ambient into a transient volume, and `FogInjectCS` adds the
  shadowed sun and does the temporal blend. Both compute the same jittered sample position
  (`FogFroxelAt`). The split cost about 0.03 ms of extra bandwidth for the media volume
  (7.4 MB RGBA16F); the image is unchanged (mean difference under 1/765 per pixel).

### Async compute
Fog inject + integrate and aerial perspective run on the async compute queue. Everything else
stays on the graphics queue, including fog media and GTAO (reasons below). The frame, as printed
by the summary's `Render graph batches` line (Phase 3 demo):

```
#1 compute   Aerial Perspective                         (waits on frame start only)
#2 graphics  skinning, DDGI, culling, clusters, Fog Media, visibility, Hi-Z, VSM
#3 compute   Volumetric Fog Inject + Integrate          (waits #2: shadow maps, fog media)
#4 graphics  GTAO, RT reflections, material binning + resolve   (overlaps #3)
#5 graphics  Apply, particles, TAA, post, UI            (waits #3, #1: the only join)
```

Graphics frame span in ms, averaged over 370 frames, 3 alternating runs per cell, no debug
layer. Each cell is async minus `--no-async` (negative is faster). Runs vary by ±0.03-0.05 ms,
and the 10k-object sync runs by up to ±0.15 ms.

| Fog media placement | Default | 10k objects | Phase 3 | Quad | 10k + `--csm` |
|---|---|---|---|---|---|
| First try: whole fog chain + GTAO async, no media split | +0.03 to +0.10 | noisy | -0.045 | - | - |
| Async, before cascades / visibility | -0.015 | **+0.03 to +0.14** | -0.029 | -0.025 | +0.026 |
| Async, right after VSM (whole fog chain late) | +0.022 | -0.058 (noisy) | +0.008 | -0.052 | +0.062 |
| **Graphics queue (shipped)** | +0.006 | -0.022 | +0.005 | -0.006 | -0.050 |

What the measurements showed on this GPU (RTX 4070 Laptop, Windows 11, HAGS off):
- **A mid-frame join costs about 0.1 ms when the graphics queue drains first.** The graphics
  queue idles until the scheduler sees the compute fence. GTAO on async, consumed by the
  resolve right after it, left a 0.12 ms bubble, so GTAO stays on the graphics queue. Only work
  whose consumer is far away belongs on async.
- **A long async dispatch starves short, dependent graphics dispatches.** Next to fog media
  (921k threads), Instance Occlusion went from 0.011 to 0.115 ms and Hi-Z from 0.034 to
  0.054 ms. The GPU-culling chain is a series of small dispatches that each wait for free SM
  slots. Dense open worlds lean on that chain hardest, so fog media stays on the graphics queue.
- **Overlap is not free.** Concurrent passes slow each other: RT reflections went from 0.036 to
  0.062 ms next to fog inject. Gains come from filling idle units (rasterization, barrier
  drains, tiny dispatches), not from running two ALU-bound passes at once.
- **Net result:** these scenes are small, almost entirely compute-bound, and the VSM renders 0
  pages in steady state, so there is little to hide behind. The shipped setup is neutral within
  noise everywhere: no regressions, no real gain. What this work delivers is a correct async
  path in the render graph (below), the tooling to measure it, and a frame layout ready for
  heavier async work (clouds, DDGI) that has distant consumers.

Graph fixes this needed (all validated with GBV, see the GfxFoundation "Async compute" item):
- Batch splitting: a graphics batch splits at the first pass that consumes new async results,
  and a compute batch splits when the next pass doesn't depend on it. Before this, a consumer
  waited for unrelated async work.
- `lastWriteBatch`: read-after-write waits are tracked per queue and survive intervening reads.
- Compute-side transitions run on the graphics queue when that's ordered-safe.
- `computePass()`: dispatch-only graphics passes read with the non-pixel state, so resources
  shared with async compute don't bounce between states.

Tooling added for this:
- `--no-async` CLI switch, and an "Async Compute" checkbox under Render Settings → Lighting &
  Atmosphere, for live A/B.
- The summary log prints:
  - averaged *graphics busy / async compute / graphics frame span* (use the span for A/B);
  - the graphics queue's idle gaps ("[0.120 before 'Material Resolve' @0.423]");
  - the async timeline;
  - every batch, with the resource behind each cross-queue wait.
- The Profiler panel shows the frame span next to graphics time.

### GTAO (`Gtao.hlsl`)
- XeGTAO-style horizon search: 2 slices x 6 steps per side, Bayer 4x4 plus a per-frame
  rotation (TAA resolves it), normals reconstructed from depth, R8 output.
- 4x4 depth-aware bilateral denoise.
- In shading, multi-bounce AO (Jimenez 2016) is applied to diffuse ambient, and Lagarde
  specular occlusion to sky and RT reflections. Direct light is left alone. Orthographic
  views skip GTAO.

## Authoring

`EnvironmentComponent` (Inspector and `.achscene` JSON; missing keys keep their defaults):

| Field | Key | Default | Meaning |
|---|---|---|---|
| `physicalSky` | `physicalSky` | true | Atmosphere sky vs legacy gradient |
| `skyLightIntensity` | `skyLight` | 1 | Scale on sky diffuse/specular light |
| `rayleighScale`, `mieScale` | `rayleigh`, `mie` | 1, 1 | Scattering multipliers (haze, pollution) |
| `mieAnisotropy` | `mieG` | 0.8 | Forward scattering around the sun |
| `sunDiskDegrees` | `sunDisk` | 0.53 | Angular diameter of the sun disk |
| `volumetricFog` | `volumetricFog` | true | Froxel fog on/off |
| `heightFogDensity` | `fogDensityV` | 0.0035 | Extinction at the base height (1/m) |
| `heightFogFalloff` | `fogFalloff` | 0.1 | Exponential falloff with height (1/m) |
| `heightFogBase` | `fogBase` | 0 | Base height (m) |
| `fogAlbedo` | `fogAlbedo` | (0.9, 0.92, 0.95) | Scattering colour |
| `fogAnisotropy` | `fogG` | 0.55 | Henyey-Greenstein g (god rays toward the sun) |
| `fogNoise` | `fogNoise` | 0.45 | Density noise amount |
| `volumetricRange` | `fogRange` | 96 | Froxel range in metres (16-512) |

`RenderSettings`: `atmosphere`, `volumetricFog`, `gtao`, `gtaoRadius` (0.8 m),
`gtaoIntensity` (1). They appear in the Render Settings panel under "Lighting & Atmosphere",
with a telemetry line under them.
New debug view: `--view 14` (Ambient Occlusion).
New CLI switches: `--no-atmo`, `--no-fog`, `--no-ao`, `--no-async` (A/B timing and comparisons).
`WorldRenderer::Stats` reports `physicalSky`, `volumetricFog`, `aerialPerspective`,
`gtaoActive`, `fogFroxels`, `ddgiOrigin`, `ddgiSpacing` and `ddgiDims`. The editor's DDGI
probe overlay follows the moving grid.

## Code map

| File | Role |
|---|---|
| `Engine/Source/Render/AtmosphereRenderer.h/.cpp` | LUTs, sky capture, fog volumes (ping-pong history per view), GTAO, and the apply pass |
| `Engine/Source/Render/WorldViewConstants.h` | `WorldViewCB`, shared by `WorldRenderer` and `AtmosphereRenderer` (1296 bytes; keep it in step with `WorldShared.hlsli`) |
| `Engine/Source/Render/WorldRenderer.cpp` | Wiring: `setupView`, `addSkyPasses`, `addFogMediaPass` (before shadows), `addFogPasses` (after VSM), `addGtaoPasses`, `addApplyPasses`; DDGI scrolling; `computePass()` marks on dispatch-only passes |
| `Engine/Source/Gfx/RenderGraph.cpp` | Async batch splitting, write-batch hazard tracking, graphics-side routing of compute transitions, `describeBatches()` |
| `Shaders/World/Atmosphere.hlsli` | Medium, phase functions, LUT mappings, `IntegrateAtmosphere`, `SkyBackground` |
| `Shaders/World/Atmosphere.hlsl` | All atmosphere and fog compute shaders |
| `Shaders/World/Gtao.hlsl` | GTAO and denoise |
| `Shaders/World/WorldShared.hlsli` | View constants, `SkyColor`, `SkyColorLod`, `SkyIrradiance`, octahedral helpers |
| `Shaders/World/DdgiCommon.hlsli` | Toroidal probe storage, volume weight, `DiffuseAmbient`, isotropic DDGI |
| `Shaders/World/Shading.hlsli` | AO and specular occlusion in `ShadeSurface`, `SunShadowPoint` |

## Verification (RTX 4070 Laptop, Agility SDK, debug layer on unless noted)

| Run | Result |
|---|---|
| `--frames 240 --debug --selftest --select "Gold Sphere"` | Self test PASSED (0 failures), 0 D3D12 errors |
| `--frames 90 --gpu-validation --phase3-demo` | 0 GPU-based validation errors (3.70 ms with GBV instrumentation) |
| `--debug --viewports 4 --phase3-demo` | 0 errors; ortho panes skip aerial perspective, fog and GTAO |
| `--debug --forward`, `--debug --binning --phase3-demo`, `--debug --csm --phase3-demo`, `--debug --view 14` | 0 errors each |
| `--no-fog`, `--no-atmo --no-fog` | 0 errors; legacy path matches the pre-Phase 4 image |
| `--phase3-demo --package <dir>`, then `AcheronGame.exe --frames 120 --debug` | Mounted 29 entries, 0 errors, 2.44 ms GPU at 1600x900 |
| After async compute: self-test (default + Phase 3 demo), GBV on Phase 3 demo / quad / `--forward` / `--csm --binning` / `--no-async`, `--view 14`, legacy path, packaged game, `GpuDrivenDemo --debug` | All 0 errors, self-tests PASSED |

## Continuation notes (next session)

What is open, roughly by value for a Horizon / Black Myth class target:

1. **Volumetric clouds: done** in Phase 5, see [`Phase5.md`](Phase5.md).
2. **Async compute: done** (see "Async compute" above). Follow-ups:
   - Candidates for async, all with consumers far away: the DDGI probe update (its consumer is
     next frame's shading, if the atlas is double-buffered), the sky capture on time-of-day
     changes, particle simulation, and future cloud raymarching.
   - Enhanced barriers (the device supports them): drop queue-compatible state juggling and
     the graphics-side transitions on behalf of compute.
   - Re-measure on a raster-heavy scene (large VSM invalidation, dense foliage) and on a
     desktop GPU. With HAGS off, the cross-queue join latency may differ.
3. **Fog extras:** local fog volumes (box or sphere density shapes injected into the froxels),
   local-light shadows in fog once local-light VSMs exist, and a 3D noise texture instead of
   ALU value noise (the next-biggest cost in inject).
4. **VSM for local lights** (carried over from Phase 2), plus an HZB of the VSM pool.
5. **Cluster-level LOD DAG**, **per-tile texture residency** and
   **material graph permutations** (carried over).
6. **GI quality:** DDGI probe relocation and classification (probes inside geometry), and a
   second, coarser cascade for distant terrain. Screen-space GI or RT diffuse for contact
   bounce.
7. **Bent normals** from GTAO for specular occlusion and directional sky lighting.
8. **Time of day:** the sky capture and LUT rebuilds are hash-driven. A moving sun rebuilds
   them every frame (about 0.1 ms total), which works now. To amortise it, spread the capture
   over frames.

Known limitations:
- The sun disk shows only when the sun is in view. The fog's forward scattering (`fogG`)
  makes god rays subtle at the default density; raise `heightFogDensity` for heavy shafts.
- Orthographic views get the physical sky only: no aerial perspective, froxel fog or GTAO.
- The aerial perspective volume assumes the camera is near the ground (no space views).
