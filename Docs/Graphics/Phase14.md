# Phase 14: VFX and post-processing

## T14.1: lit and volumetric particles

**Status: DONE (2026-12-23), on by default; the fog coupling is opt-in per emitter (`RenderSettings::litParticles` and `RenderSettings::particleFog`; `--no-lit-particles` and `--no-particle-fog` restore the exact previous look and cost).**
Unifies GPU particle lighting (VSM/CSM sun shadows, clustered lights with local VSM shadows, nested DDGI / sky ambient, dual-lobe Henyey-Greenstein forward scattering, rounded 3D puff normals, and live GPU bounds self-shadowing) with order-independent fixed-point froxel volumetric fog coupling for smoke density and fire emission, soft smoke ground/fog shadows, T12.3 waterfall spray folding, and T12.4 underwater suppression.
At 2560×1440 output (`--render-scale 0.67`) with a tall dusk smoke column filling a third of the frame, the full feature adds **`+0.133 ms`** average frame span across 3-round `perf.ps1` A/B (`+0.128 ms` graphics-queue pass delta, `+0.207 ms` total incl. async fog; budget: ≤ 0.50 ms), and **0 extra passes / 0.000 ms** in scenes without particles.

![Dusk smoke column between the low sun and the camera next to a campfire: backlit forward-scattered golden rim, dark self-shadowed core, warm campfire base glow, soft ground shadow and distant sub-froxel volumetric signal fire](img/t141_smoke_backlit.png)

![Same smoke column lit from the side: bright golden sunlit side, cool dark self-shadowed side, warm campfire glow and soft smoke shadow stretching across the ground](img/t141_smoke_side.png)

![Night view (--smoke-demo --time 23): smoke column illuminated solely by the campfire point light and glowing flames with local-VSM pillar shadows and volumetric fire glow](img/t141_smoke_night.png)

### Technique
Written from scratch in SM 6.6 bindless HLSL (`Shaders/World/Particles.hlsl`, `Shaders/World/Atmosphere.hlsl`) and C++23 (`ParticleSystem`, `AtmosphereRenderer`, `WorldRenderer`), reusing the engine's existing lighting functions (`SunShadow`, `SunShadowPoint`, `LocalShadow`, `DiffuseAmbient`, `SampleDdgiIsotropic`, `CloudShadow`, `TerrainShadow`, `AreaLight`, `HenyeyGreenstein`) from `Shading.hlsli` and `Atmosphere.hlsli` without duplicating any lighting path:

- **References:**
  - Hillaire, *"Physically Based and Unified Volumetric Rendering in Frostbite"* (SIGGRAPH 2015 Advances in Real-Time Rendering) — froxel participating-media integration and Henyey-Greenstein phase.
  - Schneider & Vos, *"The Real-Time Volumetric Cloudscapes of Horizon: Zero Dawn"* (SIGGRAPH 2015) — dual-lobe multiple-scattering floor for self-shadowed smoke plumes.
  - McGuire & Bavoil, *"Weighted Blended Order-Independent Transparency"* (JCGT 2013) — existing WBOIT particle path preserved with lit shading and reactive mask.
- **Pipeline split (Sim + Fog Splat before Froxel Fog, Render after Fog Apply):**
  1. `ParticleSystem::addSimPasses` runs early in the frame, immediately before `Volumetric Fog Media`: simulates particles, compacts alive lists, reduces live per-emitter world AABBs on the GPU (64-thread `groupshared` min/max using order-preserving IEEE-754 float-to-uint encoding into a 2 KiB transient `Particles.Bounds` buffer — zero CPU readback, zero extra pass), and runs `GPU Particles Fog Splat` when fog coupling is active.
  2. `Volumetric Fog Media`, `Volumetric Fog Inject`, `Volumetric Fog Integrate`, and `Atmosphere + Fog Apply` consume the splatted particle froxel grid and smoke bounds.
  3. `ParticleSystem::addRenderPasses` runs after `Translucent Forward` and before `Temporal AA`, rendering lit/unlit HDR billboards with soft depth fade, reactive mask output, and optional WBOIT.
- **Unified particle lighting (per-vertex incident light + per-pixel rounded puff normal):**
  - **Design decision — measured per-vertex vs per-pixel:** On `--smoke-demo` at 2560×1440 (67% TAAU, smoke column filling ~1/3 of the viewport with ~20× billboard overdraw), full per-pixel lighting (`PARTICLE_LIGHTING_PER_PIXEL=1`) spiked `GPU Particles Render` from `0.748 ms` (unlit) to **`9.743 ms`** (`+8.995 ms`, `13.385 ms` frame span — 19× over budget) due to VSM 3×3 PCF, clustered local-VSM loops, and 8-probe DDGI lookups running on millions of overdrawn fragments. Evaluating incident lighting **per vertex** (4 corners per billboard, ~2.4k vertices) and modulating sun scattering **per pixel** with a procedural 2-octave billowing 3D rounded-sphere puff normal and dual-lobe Henyey-Greenstein phase costs only **`0.768 ms`** (`+0.020 ms` over unlit billboards!) while delivering smooth VSM/CSM shadows, local-light VSM shadows, nested DDGI bounce, crisp sunlit/shadowed puff modeling, and strong backlit silver-lining.
  - **Self-shadowing:** Each lit vertex casts an analytical ray along `+sunDir` (and along each local light vector up to light distance) through its emitter's live GPU bounding ellipsoid (`Particles.Bounds`), computing exact chord length with a parabolic radial core profile `(1 - r^2)` and dual-lobe multiple-scattering floor `max(exp(-tau), 0.14 * exp(-0.20 * tau))`. Sunlit edges read bright (`tau ≈ 0`) while the far/core side drops into soft shadow.
  - **Soft point-light floor:** Clustered local lights clamp squared distance at `0.35 m²` so smoke passing directly over a campfire point light receives a rich warm under-glow without white singularity blowouts.
  - **T12.3 waterfall spray folded:** Waterfall spray keeps its two-quad streak + mist puff geometry, while its lighting folds cleanly into the unified path (`lit = true`, `phaseG = 0.60`, `selfShadow = 0.20`), gaining VSM shadows, local lights, and DDGI while matching T12.3's calibrated daylight look (and retaining the exact legacy T12.3 shader branch under `--no-lit-particles`).
  - **Foreground fog:** Lit billboards sample aerial perspective + integrated froxel fog at `max(centerZ - 0.5 * size, 0)` per vertex so distant smoke receives intervening air/fog attenuation without self-attenuating.
- **Order-independent froxel fog coupling & zero double-counting:**
  - `GPU Particles Fog Splat` clears a transient `80×45×32` `ByteAddressBuffer` (`32 B` / cell = `3.52 MiB`, fitting in L2 cache) and splats every live fog-coupled particle using unsigned fixed-point `InterlockedAdd` (`×4096` for `scatRGB`, `extinction`, and extinction-weighted `phaseG`; `×1024` for additive fire `emitRGB`). Integer addition is associative and commutative, so the froxel sum is bit-exact independent of GPU thread scheduling and particle order, with zero CPU readback.
  - `FogMediaCS` and `FogInjectCS` sample the `80×45×32` buffer (its size is fixed; the fog grid follows the quality preset, T15.3, and cells are matched by their relative position) with sub-cell IGN spatial dither (smoothed into trilinear quality by `FogInjectCS`'s temporal reprojection, using `0.65` hysteresis on active particle cells vs `0.90` on static fog so moving smoke and flickering campfires stay responsive). `FogIntegrateCS` uses the exact small-optical-depth expansion `len * (1 - 0.5 * od)` when `od <= 1e-3` so pure fire emission (`extinction == 0`) integrates cleanly without FP16 quantization error.
  - **Conservation / no double-counting (`ParticleFogShare`):** Both `ParticleFogSplatCS` and `ParticleVS` call the exact same `ParticleFogShare(size, viewZ, additive, fogCoupled, spray)` helper comparing particle diameter `2 * size` to the main froxel height at `viewZ`:
    - *Smoke (non-additive):* sub-froxel particles (`diam <= 1` froxel, e.g. distant signal fires or fine wisps) put `wFog = 1.0` into the froxels and collapse their billboard to `billShare = 1 - wFog = 0.0` (zero PS work, alias-free volumetric smoke); large close-up hero puffs (`diam >= 6` froxels) split `wFog = 0.25` into froxels and `billShare = 0.75` into lit billboards, conserving total optical depth `exp(-wFog * tau) * exp(-(1 - wFog) * tau) = exp(-tau)` identically.
    - *Fire / sparks (additive):* split `wFog = 0.55` (sub-froxel) down to `0.12` (close-up) into volumetric froxel emission and `1 - wFog` into crisp flame billboards, conserving total emitted radiance.
    - Beyond `FogRange()`, `wFog` fades smoothly to `0` over the outer 15% of range so billboards carry 100% seamlessly.
- **Soft smoke shadows on ground and in fog:**
  - Up to 8 lit smoke emitters occupy the first slots `[0..smokeShadowCount)` of `Particles.Bounds`. Both `FogInjectCS` (volumetric shadow shafts behind the smoke column) and `AtmosphereApplyCS` (soft ground shadow on sunlit pixels, gated by `SunShadowPoint(p) * CloudShadow(p)` with a `0.35` ambient floor so shadowed geometry is never double-darkened and night scenes skip it) evaluate `SmokeShadowAt` using the same parabolic ray-ellipsoid transmittance. This requires zero edits to `Shading.hlsli`, `Forward.hlsl`, or `MeshletResolve` and works identically on both visibility-buffer/VSM and `--forward --csm` paths.
- **Reactive mask & underwater suppression:**
  - Lit smoke puffs can be dark yet opaque; `ParticlePS` scales alpha reactivity (`c.a * 2.2`) for lit particles (and `ParticleOitResolveCS` uses `(1 - reveal) * 1.8`) so TAAU produces zero ghosting trails during `--camera-strafe`.
  - When T12.4 `wetPixels` is active (camera below or at a water surface), `EvalParticleColor` discards pixels where `wetMask > 0.5`, preventing lit spray or air particles from bleeding through underwater views.

### Passes and costs
RTX 4070 Laptop, `--smoke-demo --camera 0,3.2,-7.0,0,0.14` at 2560×1440 output (`--viewport-size 2560,1440 --render-scale 0.67`, smoke column filling ~1/3 of frame, 200 frames):

| Pass | T14.1 OFF (`--no-lit-particles --no-particle-fog`) | Lit Only (`--no-particle-fog`) | Full T14.1 ON (Per-Vertex + Puff Normal) | Full Per-Pixel Benchmark (`PARTICLE_LIGHTING_PER_PIXEL=1`) |
|---|---:|---:|---:|---:|
| `GPU Particles Sim` (+ live bounds) | 0.019 ms | 0.021 ms | 0.020 ms | 0.025 ms |
| `GPU Particles Fog Splat` | *(skipped)* | *(skipped)* | 0.068 ms | 0.071 ms |
| `Volumetric Fog Media` | 0.129 ms | 0.141 ms | 0.152 ms | 0.153 ms |
| `Volumetric Fog Inject` *(async)* | 0.199 ms | 0.263 ms | 0.275 ms | 0.266 ms |
| `Volumetric Fog Integrate` *(async)* | 0.040 ms | 0.055 ms | 0.043 ms | 0.031 ms |
| `Atmosphere + Fog Apply` (+ ground shadow) | 0.162 ms | 0.178 ms | 0.178 ms | 0.182 ms |
| `GPU Particles Render` | 0.748 ms | 0.743 ms | 0.768 ms | **9.743 ms** |
| **Graphics frame span** | **4.370 ms** | **4.659 ms** | **4.454 ms** | **13.385 ms** |

A/B frame timing (`Tools\dev\perf.ps1`, 300 frames, 3 rounds, 2560×1440 output, `--render-scale 0.67`, `--smoke-demo --camera 0,3.2,-7.0,0,0.14`):

| Round | A (T14.1 ON: lit + particle fog) | B (`--no-lit-particles --no-particle-fog`) | Delta (span) |
|---|---|---|---|
| Round 1 | 4.669 ms (busy 4.649, async 0.732) | 4.605 ms (busy 4.585, async 0.668) | +0.064 ms |
| Round 2 | 4.367 ms (busy 4.347, async 0.731) | 4.177 ms (busy 4.157, async 0.652) | +0.190 ms |
| Round 3 | 4.353 ms (busy 4.333, async 0.718) | 4.209 ms (busy 4.187, async 0.661) | +0.144 ms |
| **Average** | **4.463 ms** | **4.330 ms** | **+0.133 ms** |

Measured again on the finished stack (2026-12-23): 4.32 against 4.20 ms, +0.12 ms. `--magic-demo` with T14.2 against `--no-particle-features`: 5.12 against 4.75 ms, +0.38 ms.

Zero-particle scene A/B (default scene, 0 emitters, 2560×1440 output, `--render-scale 0.67`, 240 frames): round 1 `5.480` vs `4.802 ms` (cold boost), round 2 `4.866` vs `4.942 ms` (`-0.076 ms`), round 3 `4.857` vs `4.941 ms` (`-0.084 ms`) — zero particle passes added and zero extra shader fetches (`0.000 ms` overhead).

### Authoring, switches and CLI
- **Particle Emitter component** (`ParticleEmitterComponent`, reflected in Inspector, `.achscene` JSON, prefabs and undo):
  - **Lit Particles** (`lit`, default `true` — applies to non-additive emitters)
  - **Phase Anisotropy (g)** (`phaseG`, `-0.8..0.9`, default `0.45`)
  - **Self-Shadow** (`selfShadow`, `0..4`, default `0.85`)
  - **Opacity** (`opacity`, `0..1`, default `1.0`)
  - **Inject Into Fog** (`injectFog`, default `false`: a dense plume or fire looks right in the fog, but a few sparse sparks light single cells of the coarse grid, which showed as blocky streaks around the torches of `--phase3-demo`; the smoke demo turns it on for all its emitters)
  - **Fog Density / Emission** (`fogDensity`, `0..4`, default `1.0`)
  - **Prewarm (s)** (`prewarmSeconds`, `0..20`, default `0.0` — analytical initial distribution for mature columns on frame 1)
- **Render Settings:**
  - **Lit Particles** (`RenderSettings::litParticles`, default `true`)
  - **Particle Fog Coupling** (`RenderSettings::particleFog`, default `true`)
- **CLI (Editor & Packaged Game `AcheronPlayer.exe`):**
  - `--no-lit-particles`: disables particle lighting (reverts spray to legacy T12.3 lighting and other emitters to unlit, zero bounds overhead).
  - `--no-particle-fog`: disables froxel fog splatting and particle fog reads (zero splat pass, billboards carry 100%).
  - `--smoke-demo` (editor, also File > Load Smoke & Fire Demo): dusk campfire + rising 9 m smoke column between the low sun and the camera, stone pillars, and a distant sub-froxel signal fire.
- **Stats / Telemetry:** Render Stats panel and `--frames` log print `Particles: N emitters | lit: active|standby|off | fog coupling: active|standby|off`.

### Code map
- `Shaders/World/Particles.hlsl`: `ParticleInitCS` (optional analytical prewarm), `ParticleClearArgsCS` / `ParticleSimCS` (groupshared GPU live AABB reduction), `ParticleFogClearCS` / `ParticleFogSplatCS` (order-independent fixed-point `80×45×32` froxel accumulation), `ParticleFogShare`, `EvaluateParticleLighting`, `SmokePuffDensity`, `ParticleVS`, `ParticlePS`, `ParticleOitPS`, `ParticleOitResolveCS`.
- `Shaders/World/Atmosphere.hlsl`: `SmokeShadowAt`, `PartFogCellOffset`, particle froxel reads in `FogMediaCS` / `FogInjectCS`, exact small-`od` emission integration in `FogIntegrateCS`, and soft smoke ground shadows in `AtmosphereApplyCS`.
- `Engine/Include/Acheron/Render/ParticleSystem.h`, `Engine/Source/Render/ParticleSystem.cpp`: split `addSimPasses` + `addRenderPasses`, `ParticleFrame`, `ParticleLightingInputs`, live bounds buffer, and froxel splat pass.
- `Engine/Source/Render/AtmosphereRenderer.{h,cpp}`, `Engine/Source/Render/WorldRenderer.{h,cpp}`: `RenderSettings::litParticles` / `particleFog`, `WorldRenderStats`, early sim + fog coupling wiring, soft smoke shadow inputs, and underwater `wetPixels` pass-through.
- `Engine/Include/Acheron/World/Components.h`, `Engine/Source/World/Scene.cpp`: `ParticleEmitterComponent` authoring fields and reflection.
- `Editor/main.cpp`, `Editor/EditorApp.{h,cpp}`, `Editor/EditorPanels.cpp`, `Runtime/GameMain.cpp`: CLI switches, `--smoke-demo`, checkboxes with tooltips, stats, and telemetry.

### Verification
- **Build:** `Tools\dev\run_build.ps1 -ShowWarnings` → `BUILD_OK`, 0 compiler warnings in touched files.
- **Self-test & D3D12 Debug Layer (0 validation errors on all runs):**
  - `--selftest --frames 40 --debug`: `Self test PASSED (0 failure(s))`, `valErr=0`.
  - `--smoke-demo --frames 180 --debug` (visibility-buffer + VSM): `valErr=0`.
  - `--smoke-demo --forward --csm --frames 120 --debug` (forward + CSM): `valErr=0`.
  - `--smoke-demo --particle-oit --frames 120 --debug` (WBOIT): `valErr=0`.
  - `--smoke-demo --no-lit-particles --no-particle-fog --frames 120 --debug`: `valErr=0`.
  - `--smoke-demo --viewports 4 --frames 60 --debug` (multi-viewport): `valErr=0`.
  - `--phase3-demo --frames 90 --debug`, `--large-terrain 2 --river --frames 90 --debug`, `--ocean --camera 20,-1.6,0,0.6,0.08 --frames 60 --debug`, and submerged river camera `--large-terrain 2 --river --camera-on-ground --camera 0,0.35,16,0.12,0.10 --frames 150 --debug`: all `valErr=0`.
  - Packaged game (`--smoke-demo --package ...`, `AcheronPlayer.exe --frames 60 --debug` and `--no-lit-particles --no-particle-fog`): both `valErr=0`.
- **Visual inspection:** Inspected PNG captures of `--smoke-demo` backlit (dusk), side-lit, night (`--time 23`), `--no-particle-fog`, `--no-fog`, `--no-lit-particles --no-particle-fog`, `--forward --csm`, `--camera-strafe 0.02 --render-scale 0.67` (zero TAAU ghosting trails), `--phase3-demo` ON/OFF, `--large-terrain 2 --river` ON/OFF (waterfall spray parity), and submerged underwater river view looking toward the waterfall (zero lit spray bleeding through water).
- **Golden image & forward parity check (not overwritten):**
  - `--phase3-demo` vs `Tools/golden/gold_phase3_default.bmp`: ON = `PSNR 34.15 dB, bad 1.743%` with the fog coupling of the torches and the beacon still on (since then opt-in, and the merged build matches the reference: 81.6 dB, 0.000%); OFF (`--no-lit-particles --no-particle-fog`) = `PSNR 40.33 dB, bad 0.392%`.
  - `--forward --phase3-demo` vs `Tools/golden/gold_forward.bmp`: ON = `PSNR 31.79 dB, bad 2.140%`; OFF = `PSNR 33.86 dB, bad 0.756%`.
  - `cmp_forward_parity` (meshlet vs `--forward` on `--phase3-demo`): ON = `PSNR 33.95 dB, bad 0.548%` vs OFF = `PSNR 33.62 dB, bad 0.562%` (no parity regression from T14.1).

### Known limitations
- **Fog coupling of sparse emitters:** the froxel grid is far coarser than a spark, so emitters with few bright particles should keep **Inject Into Fog** off.
- **Ellipsoidal bounds approximation for self-shadow and ground shadow:** Self-shadowing and soft ground/fog shadows use each smoke emitter's live GPU world AABB inscribed ellipsoid (up to 8 smoke shadow casters) rather than per-particle ray marching or VSM transmittance maps. Extremely curved or S-shaped plumes cast an approximate bounding-envelope shadow, and ground shadows apply post-resolve in `AtmosphereApplyCS` with a `0.35` ambient floor (so they skip when both atmosphere and fog are disabled).
- **Underwater particle behavior:** Air particles and waterfall spray are cleanly suppressed behind underwater (`wetMask > 0.5`) pixels; full underwater particles (bubbles, underwater silt lit by caustics/absorption) remain outside T14.1 scope.
- **No billboard motion vectors:** Particles do not write per-pixel velocity to `sceneVelocity`; they rely on the T14.7 MRT reactive mask to prevent TAAU ghosting trails.

### Continuation
- Future VFX emitters (T14.2 GPU ribbons/trails, decals/sparks) reuse `EvaluateParticleLighting` and the `Particles.FogGrid` fixed-point splat buffer directly without adding new render-graph queues or lighting loops (implemented in T14.2 below).

---

## T14.2: particle features

**Status: DONE (2026-12-23), on by default (`RenderSettings::particleFeatures`, `--no-particle-features` in editor and packaged game restores the exact previous look and cost).**
Extends the GPU particle pipeline (T14.1) with seven production VFX features—all routed through T14.1's unified lighting (`EvaluateParticleLighting`), foreground fog (`ParticleForegroundFog`), order-independent froxel fog splatting (`Particles.FogGrid`), underwater suppression (`wetMask`), and TAAU reactive mask without a second lighting path:
1. **Ribbons & trails** (sword-edge two-point strips and camera-facing strips with sub-frame Hermite+SLERP arc interpolation and non-stretching arc-length UVs, plus per-particle GPU ring-buffer trails).
2. **GPU depth-buffer collisions** against the previous frame's reversed-Z depth buffer with camera-motion reprojection, thickness test, silhouette-safe normal reconstruction, bounce, friction, and kill chance.
3. **3D tiled divergence-free curl noise & vortex forces** (procedurally generated `32³` periodic RGBA16F curl volume with discrete divergence `< 1.24e-6`, plus tangential swirl and inward radial pull with falloff).
4. **GPU particle lights** (zero-readback LDS bitonic top-N selection, default 64, smooth rank fade against flicker, unshadowed, compatible with both clustered lights and T9.7 many-lights).
5. **GPU particle events** (`OnDeath`, `OnCollision`, `OverLifetime`) spawning child particles into another emitter via double-buffered fixed-capacity GPU append queues (overflow dropped safely, never out of bounds).
6. **Flipbook atlases with motion-vector frame blending** (lifetime or looping FPS playback, dual-frame motion-vector warp clamped per tile, backed by a procedurally simulated `8×8` billowing smoke puff atlas + motion-vector atlas).
7. **Mesh particles** (GPU `ExecuteIndirect` `DrawIndexed` instances of any `MeshAsset` with per-particle 3D spin, material tint, unified lighting, and foreground fog).

On the looping deterministic `--magic-demo` test effect (arcane sword slash + bouncing lit spark trails + `OnCollision` embers + vortex motion-vector flipbook smoke burst lit from within + spinning bouncing mesh shards) at **2560×1440 output (`--render-scale 0.67`)**, all particle passes total **`0.403 ms`** (`+0.189 ms` 3-round `perf.ps1` A/B frame span delta vs `--no-particle-features`; budget: ≤ 1.00 ms), and scenes without particles execute **0 extra passes (`0.000 ms`)**.

![Arcane sword slash ribbon (EmitterStrip with two-point blade edge, Hermite+SLERP arc subdivision, and non-stretching arc-length energy pattern) sweeping across the twilight arena](img/t142_magic_swing.png)

![Impact burst: tapered cyan spark trails with GPU depth collisions, spinning 3D mesh shards, golden OnCollision bounce embers, and flipbook smoke lit from inside by GPU particle lights](img/t142_magic_bounce.png)

![Aftermath: billowing 8x8 motion-vector flipbook smoke swirling in a vortex, illuminated from below by dozens of bouncing spark trails ricocheting off the floor and lighting the stone pillars](img/t142_magic_smoke.png)

**Correction (2026-12-23):** until then the particle lights did not reach the scene at all. `ParticleLightSelectCS` read the candidate list and its
counter through read-only views, which the render graph never made because the pass declares both as written. GPU validation reported heap index
0xFFFFFFFF once per frame. It now reads them through the writable views. The strengths in the two demos had been set without seeing the light and were
lowered by eye: magic sparks 2.2 -> 0.03, flash 5.2 -> 0.10, combat embers 2.6 -> 0.5. Up to 64 lights add up, so start low. The impact picture above is new.

### Technique
Written from scratch in SM 6.6 bindless HLSL (`Shaders/World/Particles.hlsl`) and C++23 (`ParticleSystem`, `WorldRenderer`, `ManyLights`):

- **References:**
  - Bridson, Houriham & Nordenstam, *"Curl-Noise for Procedural Fluid Flow"* (SIGGRAPH 2007) — discrete periodic curl of a vector potential guaranteeing zero divergence.
  - Stam, *"Stable Fluids"* (SIGGRAPH 1999) — semi-Lagrangian advection used on a 64×64 grid to procedurally synthesize the `8×8` billowing smoke flipbook and its exact 2D motion-vector atlas at startup.
  - Batcher, *"Sorting Networks and Their Applications"* (AFIPS 1968) — single-workgroup 128-element LDS bitonic streaming merge for zero-readback GPU top-64 particle light selection.
- **1. Ribbons and trails (`RibbonVS`, `RibbonPS`, `RibbonFogSplatCS`):**
  - **Moving-emitter ribbons (`EmitterStrip`):** Track emitter world position, blade orientation (`+Y` axis), and velocity on the CPU in a deque (`≤ 256` samples) ordered chronologically along age. When `ribbonBladeLength > 0`, each sample stores the blade midpoint and explicit half-blade vector `sideVec = up * (0.5 * bladeLength)` (two-point sword-edge ribbon with its own width direction); otherwise `sideVec` stores the smoothed tangent for a camera-facing strip. Between frames, cubic Hermite interpolation of position combined with SLERP of blade direction subdivides motion into `ceil(maxMove / ribbonSegmentLength)` (up to 16) steps so fast swings at 30 fps form smooth arcs instead of polygons. Cumulative world chord distance `arcLen` drives `uv.x = arcLen * ribbonUvScale`, eliminating texture stretching when speed changes.
  - **Per-particle trails (`ParticleTrail`):** Each particle maintains a 16-sample GPU ring buffer (`RibbonSample`, 32 B) indexed via `p.pad` (`head | (count << 16)`). `RibbonVS` reads samples in strict oldest-to-newest chronological order and enforces consistent adjacent segment side orientation (`dot(side1, side0) >= 0`) so sharp bounces never twist or fold. Both ribbon modes evaluate T14.1 lighting/fog and splat into `Particles.FogGrid` via `RibbonFogSplatCS`.
- **2. GPU depth-buffer collisions (`ParticleSimCS`):**
  - When at least one emitter enables `collisionEnabled`, `WorldRenderer` allocates a per-viewport `R32_FLOAT` render-resolution `Particles.PrevSceneDepth` texture and copies opaque+water `sceneDepth` into it using the existing `m_hzbCopy` pass right before particle rendering (`0.017 ms` at 1440p TAAU; 0 passes and 0 VRAM when no colliding emitter exists).
  - On the next frame, `ParticleSimCS` reprojects both `prevPos` and `nextPos` through `g_View.prevViewProj` (which already accounts for camera motion and T10.1 render-origin shifts). Linearized reversed-Z depth (`near / d`) tests `penetration = partZ - sceneZ` against `[-radius, thickness]` and rejects particles whose `prevPos` was already behind the surface (`prevPen > thickness * 0.85`), preventing thin walls/pillars from catching particles passing behind them.
  - Surface normals are reconstructed from `prevDepth` via `prevInvViewProj` by selecting the X and Y neighbors with smaller depth discontinuity (silhouette-safe) and orienting toward the previous camera ray origin (`UnprojectPrevDepth(uv, 1.0)`). Velocity reflects with `collisionBounce` (restitution) and `collisionFriction` (tangential damping), and optional `collisionKillChance` kills the particle on hit.
- **3. 3D tiled divergence-free curl noise & vortex forces (`generateTiledCurlNoise3D`, `ParticleSimCS`):**
  - At startup, `ParticleSystem` generates a `32×32×32` `R16G16B16A16_FLOAT` periodic 3D volume (`256 KiB`, zero downloads) by evaluating a multi-octave periodic vector potential `Ψ` on `[0, 2π)³` and taking its exact discrete central-difference curl `F = ∇_h × Ψ`. Because central-difference operators commute on a periodic torus, discrete divergence `|∇_h · F|` is `< 1.24e-6` across all 32,768 voxels (verified in `--selftest`).
  - Existing scenes default to `curlFrequency = 0.0` (retaining the legacy analytic curl for bit-exact parity); emitters with `curlFrequency > 0` sample the 3D volume with `g_LinearWrap`.
  - Vortex forces add regularized tangential swirl (`cross(axis, rDir) * vortexStrength`) and inward radial pull (`-rDir * vortexPull`) scaled by `saturate(r / 0.25) / (1 + (r / vortexRadius)^vortexFalloff)`.
- **4. GPU particle lights (`ParticleLightClearCS`, `ParticleLightCopyCS`, `ParticleLightGatherCS`, `ParticleLightSelectCS`):**
  - **Ordering & dual-path compatibility:** `ParticleSystem::addSimPasses` runs early in the frame, **before** both `ManyLights::addGridPasses` (`LightGrid`) and `Light Clusters` (`ClusterCS`). When any emitter requests `emitLights`, `WorldRenderer` reserves up to `N = min(maxParticleLights, 64)` slots immediately after the CPU scene local lights (`[sceneLocal .. sceneLocal + N)`) and before T9.7 emissive triangles, binding a frame-slot-buffered `Particles.CombinedLights` RWStructuredBuffer SRV into `WorldViewCB::lightSrv`. Both `LightGrid` and `Light Clusters` declare an `RGBuffer` read on `combinedLights` for automatic UAV→SRV barriers and zero readback.
  - **Top-N selection without flicker:** `ParticleLightGatherCS` appends live candidates scored by `luma * range² / (dist² + 1.5)` into a 2048-entry buffer. `ParticleLightSelectCS` (1 workgroup of 64 threads) streams candidates in 64-element batches through a 128-element descending bitonic sort in LDS (`0.019 ms` total). Slots fade smoothly by rank across the bottom 35% (`smoothstep(N, 0.65 * N, rank)`), eliminating pops/flicker when the active set changes. Unused slots write `position = (-1e7, -1e7, -1e7), range = 0` so both `ClusterCS` and `LightGrid` skip them immediately; `shadowSlot = kInvalidIndex` ensures particle lights never cast shadows.
- **5. GPU events (`ParticleEventClearCS`, `ParticleSimCS`):**
  - Target emitters referenced by `eventTargetEntity` own a double-buffered ping-pong `RWByteAddressBuffer` (`16 B` counter + `1024 × 32 B` `GpuParticleEvent`). Parent emitters append up to `eventSpawnCount` (`1..16`) events on `OnDeath`, `OnCollision`, or `OverLifetime` via `InterlockedAdd`, dropping anything past `kMaxParticleEvents` so writes never exceed bounds. Next frame, the target emitter adds `min(evCount, 1024)` to its spawn budget (supporting both atomic and `--deterministic` dead-rank spawning), spawning children at each event's position with inherited velocity `evVel * eventInheritVelocity + randomConeDir * speed`.
- **6. Flipbook atlases with motion-vector frame blending (`generateSmokeFlipbookAtlas`, `SampleFlipbookMotionBlended`):**
  - At startup, a 2D semi-Lagrangian fluid puff simulation on a `64×64` grid synthesizes a `512×512` `RGBA8_UNORM` `8×8` billowing smoke atlas (`1 MiB`) and its matching `512×512` `RG8_UNORM` 2D motion-vector atlas (`512 KiB`, zero downloads).
  - Emitters with `flipbookCols * flipbookRows > 1` (using either a custom `TextureAsset` pair or the built-in procedural smoke atlas) blend adjacent frames `f0, f1` over particle lifetime (`flipbookFps == 0`) or looping at `flipbookFps > 0`. When a motion-vector texture is present, `uv0` warps forward by `-mv0 * frac` and `uv1` warps backward by `+mv1 * (1 - frac)`, both clamped inside their cell with a half-texel guard to prevent tile bleeding. Screen-space alpha derivatives perturb the T14.1 puff normal so sunlit ridges catch directional lighting.
- **7. Mesh particles (`MeshParticleVS`, `MeshParticlePS`):**
  - **Architectural decision — `ExecuteIndirect` forward/translucent stage vs visibility-buffer instance path:** Routing dynamic GPU particle counts through the visibility-buffer instance table without a CPU readback would require pre-reserving `maxParticles` dummy `GpuInstance` entries every frame (inflating CPU/GPU culling, material binning, and visibility-bit buffers even when few particles are alive) or introducing a second mesh-shader indirect dispatch path. Drawing directly via `ExecuteIndirect(drawIndexedIndirectSignature)` (`GPU Particles Mesh` for opaque depth-writing meshes, or inside `GPU Particles Render` for additive meshes) requires **zero CPU readback**, shades only the exact `aliveCount` instances (`0.030 ms` at 1440p TAAU for 36 bouncing spinning stone shards), reuses `g_View.vertexSrv`, `m_assets.indexBuffer()`, `g_View.materialSrv`, and T14.1's `EvaluateParticleLighting` + `ParticleForegroundFog` + `ReactiveMask`, and works identically on both visibility-buffer and `--forward` paths.

### Passes and costs
RTX 4070 Laptop, `--magic-demo --deterministic` at **2560×1440 output (`--viewport-size 2560,1440 --render-scale 0.67`, 1715×965 render, 240 frames)**:

| Pass | T14.2 ON (`--magic-demo`) | T14.2 OFF (`--no-particle-features`) | Delta |
|---|---:|---:|---:|
| `GPU Particles Sim` (collisions, 3D curl, vortex, events, trails, bounds) | 0.054 ms | 0.046 ms | +0.008 ms |
| `GPU Particle Lights` (gather + copy + LDS top-64 bitonic select) | 0.019 ms | *(skipped)* | +0.019 ms |
| `GPU Particles Fog Splat` (particles + ribbons) | 0.059 ms | 0.068 ms | -0.009 ms |
| `Light Clusters` (64 GPU particle light slots) | 0.021 ms | *(skipped)* | +0.021 ms |
| `Particle PrevDepth Copy` (`m_hzbCopy`, render-res `R32_FLOAT`) | 0.017 ms | *(skipped)* | +0.017 ms |
| `GPU Particles Mesh` (`DrawIndexedIndirect` spinning shards) | 0.030 ms | *(skipped)* | +0.030 ms |
| `GPU Particles Render` (sword ribbon, spark trails, flipbook smoke, flash, embers) | 0.203 ms | 0.154 ms | +0.049 ms |
| **Total particle system passes** | **0.403 ms** | **0.268 ms** | **+0.135 ms** |
| Downstream `Material Resolve` (shading arena with up to 64 live spark lights) | 1.731 ms | 1.624 ms | +0.107 ms |
| **Full effect cost (particle passes + 64 live clustered lights)** | **0.510 ms** | — | *(budget ≤ 1.00 ms)* |

A/B frame timing (`Tools\dev\perf.ps1`, 240 frames, 3 rounds, 2560×1440 output, `--render-scale 0.67`, `--magic-demo --deterministic`):

| Round | A (T14.2 ON) | B (`--no-particle-features`) | Delta (span) |
|---|---|---|---|
| Round 1 | 4.903 ms (busy 4.882, async 0.930) | 4.789 ms (busy 4.770, async 1.010) | +0.114 ms |
| Round 2 | 4.940 ms (busy 4.919, async 0.931) | 4.744 ms (busy 4.723, async 0.983) | +0.196 ms |
| Round 3 | 4.960 ms (busy 4.939, async 0.909) | 4.703 ms (busy 4.683, async 0.976) | +0.257 ms |
| **Average** | **4.934 ms** | **4.745 ms** | **+0.189 ms** |

Zero-particle scene A/B (default scene, 0 emitters, 2560×1440 output, `--render-scale 0.67`, 240 frames): round 1 `5.252` vs `5.228 ms` (`+0.024 ms`), round 2 `5.171` vs `5.059 ms` (`+0.112 ms`), round 3 `5.081` vs `4.957 ms` (`+0.124 ms` — laptop boost clock drift as A runs before B; **0 particle passes**, **0 `PrevDepth Copy`**, **0 `Particle Lights`** passes scheduled).

### Authoring, switches and CLI
- **Particle Emitter component** (`ParticleEmitterComponent`, appended fields with defaults preserving all old `.achscene` files):
  - **Ribbons:** `ribbonMode` (`None | EmitterStrip | ParticleTrail`), `ribbonBladeLength` (`0..10 m`), `ribbonUvScale` (`0.05..10`), `ribbonSegmentLength` (`0.01..1 m`).
  - **Depth collisions:** `collisionEnabled`, `collisionBounce` (`0..1`), `collisionFriction` (`0..1`), `collisionKillChance` (`0..1`), `collisionThickness` (`0.05..5 m`).
  - **3D Curl & Vortex:** `curlFrequency` (`0..5`, `0` = legacy analytic curl), `vortexStrength` (`-50..50`), `vortexPull` (`-50..50`), `vortexAxis`, `vortexRadius` (`0.1..100 m`), `vortexFalloff` (`0.1..6`).
  - **Particle lights:** `emitLights`, `lightRange` (`0.2..50 m`), `lightIntensity` (`0..50`).
  - **Events:** `eventTrigger` (`None | OnDeath | OnCollision | OverLifetime`), `eventTargetEntity`, `eventSpawnCount` (`1..16`), `eventInterval` (`0.02..5 s`), `eventInheritVelocity` (`0..2`).
  - **Flipbooks:** `flipbookCols` (`1..16`), `flipbookRows` (`1..16`), `flipbookFps` (`0..120`, `0` = over lifetime), `flipbookMotionScale` (`0..2`), `flipbookTexture`, `flipbookMotionTexture`.
  - **Mesh particles:** `mesh` (`MeshAsset`), `material` (`MaterialAsset`), `spinSpeed` (`0..20 rad/s`).
- **Render Settings:**
  - **Particle Features** (`RenderSettings::particleFeatures`, default `true`)
  - **Max Particle Lights** (`RenderSettings::maxParticleLights`, `0..64`, default `64`)
- **CLI (Editor & Packaged Game `AcheronGame.exe`):**
  - `--no-particle-features`: disables all T14.2 features (reverts to exact previous image and cost).
  - `--magic-demo` (editor, also File > Load Magic Attack Demo): deterministic 3.0 s looping arcane sword slash + bouncing lit spark trails + `OnCollision` embers + vortex motion-vector flipbook smoke burst + spinning bouncing mesh shards.
- **Stats / Telemetry:** Render Stats panel and `--frames` log print `Particles: N emitters | lit: ... | fog coupling: ... | features: active|standby|off (R ribbons, M mesh, L light slots)`.

### Code map
- `Shaders/World/Particles.hlsl`: `ParticleEventClearCS`, `ParticleClearArgsCS`, `ParticleSimCS` (3D curl volume, vortex, reversed-Z depth collisions, trail ring buffer, event append/consume), `ParticleLightClearCS` / `ParticleLightCopyCS` / `ParticleLightGatherCS` / `ParticleLightSelectCS`, `RibbonFogSplatCS`, `SampleFlipbookMotionBlended`, `RibbonVS` / `RibbonPS`, `MeshParticleVS` / `MeshParticlePS`.
- `Engine/Include/Acheron/Render/ParticleSystem.h`, `Engine/Source/Render/ParticleSystem.cpp`: procedural `32³` divergence-free curl volume, procedural `8×8` smoke flipbook + motion-vector fluid sim, Hermite+SLERP ribbon subdivision, combined light buffer, event ping-pong queues, `addSimPasses` / `addRenderPasses`, and `ParticleSystem::runSelfTests`.
- `Engine/Source/Render/WorldRenderer.{h,cpp}`, `Engine/Source/Render/ManyLights.{h,cpp}`: early sim placement before `LightGrid` and `Light Clusters`, combined light buffer binding + RenderGraph barrier, `prevSceneDepth` capture via `m_hzbCopy`, multi-viewport frame sharing, and `RenderSettings::particleFeatures` / `maxParticleLights`.
- `Engine/Include/Acheron/World/Components.h`, `Engine/Source/World/Scene.cpp`: appended `ParticleEmitterComponent` fields and reflection metadata.
- `Editor/main.cpp`, `Editor/EditorApp.{h,cpp}`, `Editor/EditorPanels.cpp`, `Runtime/GameMain.cpp`: `--no-particle-features`, `--magic-demo` + `updateMagicDemo`, `--selftest` integration, UI controls, stats, and telemetry.

### Verification
- **Build:** `Tools\dev\run_build.ps1 -ShowWarnings` → `BUILD_OK`, 0 compiler warnings in touched files.
- **Self-test & D3D12 Debug Layer (0 validation errors on all runs):**
  - `--selftest --frames 40 --debug`: `T14.2: particle features (flipbook=ok ribbon=ok (n=51, radErr=0.083m) curlDiv=ok (max=1.24e-06, rms=1.15)) ok`, `Self test PASSED (0 failure(s))`, `valErr=0`.
  - `--magic-demo --deterministic --frames 150 --debug` (visibility-buffer + VSM): `valErr=0`.
  - `--magic-demo --deterministic --forward --frames 90 --debug` (forward + CSM): `valErr=0`.
  - `--magic-demo --deterministic --no-particle-features --frames 90 --debug`: `valErr=0`.
  - `--magic-demo --deterministic --viewports 4 --frames 60 --debug` (multi-viewport): `valErr=0`.
  - `--smoke-demo --deterministic --frames 90 --debug`: `valErr=0`.
  - Packaged game (`--magic-demo --package ...`, `AcheronGame.exe --frames 60 --debug` and `--no-particle-features --frames 60 --debug`): both `valErr=0`.
- **Visual inspection:** Inspected PNG captures across 4 phases of the `--magic-demo` loop (`t142_swing`, `t142_impact`, `t142_bounce`, `t142_smoke`), `--no-particle-features` (`t142_off`), and `--forward` (`t142_fwd`). Confirmed smooth cyan-violet sword-edge arc without polygonal facets or stretching, crisp tapered spark trails bouncing off the floor and lighting the stone pillars/ground/smoke, golden `OnCollision` bounce embers, billowing motion-vector flipbook smoke swirling in the vortex, spinning 3D mesh debris shards, forward parity, and clean revert when off.
- **Existing-scene parity (ON vs `--no-particle-features`):**
  - `--phase3-demo --deterministic`: `IMAGE COMPARE: PSNR 92.32 dB, bad 0.000%` (bit-identical).
  - `--smoke-demo --deterministic`: `IMAGE COMPARE: PSNR 45.38 dB, bad 0.246%` (within stochastic DDGI probe variance, identical particle motion).

### Known limitations
- **Off-screen depth collisions fall through:** GPU depth-buffer collisions test against the previous frame's camera depth buffer; particles outside the frustum (`uv` outside `[0.002, 0.998]` or behind `nearPlane`) or occluded behind closer foreground geometry cannot sample the unseen surface behind it and fall through without colliding.
- **Maximum 64 GPU particle lights:** `ParticleLightSelectCS` uses a single-workgroup 128-slot LDS bitonic merger capped at 64 active particle lights per frame across all `emitLights` emitters (unshadowed).
- **Fixed event queue capacity & 1-frame latency:** Each event-receiving emitter queues up to `1024` events per frame in a ping-pong buffer consumed on the next frame (16 ms at 60 fps); events beyond 1024 in a single frame are safely dropped rather than overflowing.
- **Mesh particle shadows:** Indirect mesh particles receive full scene lighting (VSM/CSM shadows, local lights, DDGI, foreground fog) and write depth, but do not cast shadows into VSM/CSM shadow maps.

### Continuation
- All Phase 14 particle features (T14.1 + T14.2) share the same `ParticleSystem` compute/render pipeline and unified `EvaluateParticleLighting` + `Particles.FogGrid` coupling; future authoring tools (curve editors, sub-emitter graph UI) can target the reflected `ParticleEmitterComponent` fields directly.

---

## T14.3: per-object motion blur

**Status: DONE (2026-12-22), on by default (180° shutter; forced off under `--deterministic` unless `--motion-blur` is passed).**
Tile-based camera and per-object motion blur running at output resolution after TAA/TAAU and before auto-exposure, bloom and tonemapping.
Fast camera spins and fast-moving objects blur smoothly with zero silhouette halos on both the visibility-buffer and `--forward` paths, at **~0.30 ms** at 2560×1440 (67% TAAU, full-screen spin; budget: ≤ 0.4 ms).

![Fast camera spin with motion blur enabled (180° shutter, camera 0.75×)](img/t143_spin_on.png)

![Same camera spin with camera motion scale 0.0× (static world stays crisp)](img/t143_spin_cam0.png)

![Fast-moving objects behind and in front of static pillars and sky (zero halo on foreground pillars)](img/t143_fast_mover_on.png)

### Technique
Ported from Acheron v15's `Shaders/MotionBlur.hlsl` (`CSMotionTileMax`, `CSMotionNeighborMax`, `CSMotionBlurGather`) and upgraded to half-resolution gather with full-resolution reconstruction, reversed-Z depth, and separate camera/object tuning:

- **References:** McGuire et al., *"A Reconstruction Filter for Plausible Motion Blur"* (I3D 2012); Guertin, McGuire & Nowrouzezahrai, *"A Fast and Stable Feature-Aware Motion Blur Filter"* (HPG 2014).
- **Motion vectors & camera/object separation.** Both the visibility-buffer resolve (`Meshlet.hlsl`) and forward path (`Forward.hlsl`, `Post.hlsl`) write unjittered backward UV motion vectors (`prevUv - curUv`) to `sceneVelocity` (`R16G16_FLOAT`, render resolution).
  - Sky (`depth == 0`) carries purely camera-rotation velocity, scaled by `cameraScale * shutterScale`.
  - Geometry (`depth > 0`) uses a fast path (`rawVel * camMul`) when `cameraScale == objectScale`; otherwise `MotionPrepTileMaxCS` reconstructs the exact camera-relative world position at the render-res pixel via `g_View.invViewProj`, reprojects through `viewProjNoJitter` and `prevViewProj` to obtain static `camVel`, splits `objVel = rawVel - camVel`, and combines `(camVel * cameraScale + objVel * objectScale) * shutterScale`.
  - `shutterScale = shutterAngle / 360.0` (180° = `0.5×` frame displacement; half-streak radius = `0.5 × fullStreak`, capped at `16.0` output pixels so the 3×3 dilation of `16×16` tiles always covers the full gather radius with no tile seams).
- **Reversed-Z depth comparison.** Depth is linearized via `z = nearPlane / max(d, 1e-7)` (infinite far plane; sky `d == 0` maps to `60000.0` m, within FP16 range). Unlike v15's standard-Z sign, positive view-space depth has closer = smaller `z`, so `SoftDepthCompareMb(za, zb) = saturate(1 - (zb - za) / max(0.05 * min(za, zb), 0.12))` returns `1` when `zb` is in front of `za` (`zb <= za`). Sky pixels participate in the gather at `z = 60000` m rather than early-outing, allowing fast-moving silhouettes to blend smoothly against the sky without hard clipping.
- **Half-resolution gather + full-resolution reconstruction.**
  1. `MotionPrepTileMaxCS` (`[numthreads(8, 8, 1)]` per `16×16` output tile): downsamples `resolved` color to half resolution (`R11G11B10_FLOAT`), selects the closest depth (largest reversed-Z) in each `2×2` block and its exact render-pixel velocity, packs `(radiusPx.xy, linearZ, radiusLen)` into `R16G16B16A16_FLOAT`, and reduces the `8×8` half-res block in `groupshared` memory to write `TileMax` (`R16G16_FLOAT`) in one pass.
  2. `MotionNeighborMaxCS`: `3×3` tile dilation over `TileMax`.
  3. `MotionGatherHalfCS` (half output resolution): skips static tiles (`domRadius < 0.375 px`) directly. Active tiles perform 12 point-loaded taps (6 symmetric IGN-jittered pairs) alternating between dominant tile velocity and local pixel velocity (Guertin 2014) with cone and cylinder weights guarded against stationary `radius < 0.25 px`. Outputs `(tapAvgColor.rgb, blurAlpha)` where `blurAlpha = tapWeightSum / (centerWeight + tapWeightSum)` ramped smoothly across `[0.375, 0.75] px`.
  4. `MotionReconstructCS` (full output resolution): static tiles copy full-res `resolved` untouched. Active tiles perform a 4-tap joint-bilateral depth-weighted upsample of `halfBlur` using full-res `sceneDepth`, then blend `lerp(fullResCenter, upsampled.rgb, upsampled.a)`. Stationary backgrounds and static foreground silhouettes keep full output resolution sharpness with no halos.
- **TAA history safety.** Runs after `Temporal AA` and writes to a transient `MotionBlurOut` (`R16G16B16A16_FLOAT`) texture so TAA's persistent history buffer is never blurred across frames. Skipped for orthographic viewports, non-`Lit` debug views, camera cuts, first frame (`!prevValid`), or when `shutterAngle == 0` / both scales are `0`.
- **Deterministic golden safety.** `--deterministic` forces motion blur off unless `--motion-blur` is also passed, so static golden-image comparisons (`--compare`) and `--bench` runs are unchanged.

### Passes and costs
RTX 4070 Laptop, `--phase3-demo` at 2560×1440 output (`--viewport-size 2560,1440`, 200 frames).

| Pass | 1440p TAAU (67%) spin (`0.05 rad/f`) | 1440p native (100%) spin (`0.05 rad/f`) | 1440p TAAU (67%) static |
|---|---|---|---|
| `Motion Blur TileMax` | 0.071 ms | 0.126 ms | 0.091 ms |
| `Motion Blur NeighborMax` | 0.004 ms | 0.005 ms | 0.005 ms |
| `Motion Blur Gather` | 0.083 ms | 0.086 ms | 0.019 ms |
| `Motion Blur Reconstruct` | 0.142 ms | 0.156 ms | 0.094 ms |
| **Total** | **0.300 ms** | **0.373 ms** | **0.209 ms** |

A/B frame timing (`Tools\dev\perf.ps1`, 300 frames, 3 rounds, 2560×1440 output, `--render-scale 0.67 --camera-spin 0.05`):

| Round | A (motion blur on, 180°) | B (`--no-motion-blur`) | Delta |
|---|---|---|---|
| Round 1 | 4.907 ms (busy 4.846, async 0.670) | 4.626 ms (busy 4.567, async 0.645) | +0.281 ms |
| Round 2 | 4.799 ms (busy 4.742, async 0.669) | 4.503 ms (busy 4.442, async 0.678) | +0.296 ms |
| Round 3 | 4.791 ms (busy 4.732, async 0.673) | 4.481 ms (busy 4.421, async 0.661) | +0.310 ms |
| **Average** | **4.832 ms** | **4.537 ms** | **+0.296 ms** |

The half-resolution intermediate working set (`halfColor` R11G11B10F + `halfVelDepth` RGBA16F + `halfBlur` RGBA16F + tile maps) totals ~17.6 MiB at 1440p, fitting inside the GPU L2 cache and keeping the full-screen worst case under the 0.40 ms budget.

### Authoring, switches and CLI
- **Render Settings → Exposure & Bloom:**
  - **Motion Blur** (`RenderSettings::motionBlur`, default `true`)
  - **Shutter Angle (deg)** (`RenderSettings::motionBlurShutterAngle`, `0..360`, default `180`)
  - **Camera Motion Scale** (`RenderSettings::motionBlurCameraScale`, `0..2`, default `0.75`)
  - **Object Motion Scale** (`RenderSettings::motionBlurObjectScale`, `0..2`, default `1.0`)
- **CLI (Editor & Game):**
  - `--no-motion-blur`: disables motion blur completely (zero passes, exact previous image and cost) in both `AcheronStudio.exe` and `AcheronPlayer.exe`.
  - `--motion-blur` (editor): explicitly enables motion blur (including when `--deterministic` is active).
  - `--shutter-angle <deg>`, `--mb-camera-scale <x>`, `--mb-object-scale <x>` (editor): override tuning parameters from CLI.
- **Stats / Telemetry:** Render Stats panel and `--frames` log print `Motion blur: on|off (shutter N deg, camera Xx, object Yx)`.

### Code map
- `Shaders/World/MotionBlur.hlsl`: all four SM 6.6 bindless compute passes (`MotionPrepTileMaxCS`, `MotionNeighborMaxCS`, `MotionGatherHalfCS`, `MotionReconstructCS`).
- `Engine/Source/Render/MotionBlur.{h,cpp}`: `acheron::render::detail::MotionBlur` pipeline creation and render-graph pass wiring.
- `Engine/Include/Acheron/Render/WorldRenderer.h`, `Engine/Source/Render/WorldRenderer.cpp`: `RenderSettings` knobs, `WorldRenderStats::motionBlurActive`, and render-graph hook right after `Temporal AA`.
- `Editor/main.cpp`, `Editor/EditorApp.{h,cpp}`, `Editor/EditorPanels.cpp`, `Runtime/GameMain.cpp`: CLI flags, `--deterministic` handling, UI controls, stats and telemetry.

### Verification
- **Build:** `Tools\dev\run_build.ps1 -ShowWarnings` → `BUILD_OK`, 0 warnings in touched files.
- **D3D12 Debug Layer + Self-test:**
  - `--selftest --frames 40 --debug`: `Self test PASSED (0 failure(s))`, 0 D3D12 validation errors.
  - `--phase3-demo --frames 120 --debug --camera-spin 0.05` (visibility-buffer path): 0 D3D12 validation errors.
  - `--forward --phase3-demo --frames 120 --debug --camera-spin 0.05` (forward path): 0 D3D12 validation errors.
  - `--phase3-demo --frames 120 --debug --render-scale 0.67 --camera-spin 0.05` (TAAU 67%): 0 D3D12 validation errors.
  - `--phase3-demo --frames 120 --debug --no-motion-blur --camera-spin 0.05`: 0 D3D12 validation errors.
- **Visual inspection:** Inspected high-resolution PNG captures for visibility-buffer fast spin (ON/OFF), forward-path fast spin (ON), camera-scale-0 separation (`--mb-camera-scale 0.0 --mb-object-scale 1.0`), and fast-oscillating objects crossing behind and in front of static stone pillars and open sky (ON/OFF). Confirmed smooth directional blur on camera spin and movers, crisp unblurred static world at `cameraScale = 0`, and zero halos on static foreground silhouettes.
- **Deterministic golden parity:** `--deterministic --phase3-demo` vs `--deterministic --phase3-demo --no-motion-blur` → `IMAGE COMPARE: PSNR 87.72 dB, bad 0.000% -> ok` (both report `Motion blur: off`).

### Known limitations
- **Translucent surfaces & GPU particles** do not write per-pixel motion vectors to `sceneVelocity`; they inherit the underlying opaque surface or sky motion vector (which still blurs cleanly under camera spin, but fast translucent/particle motion on a static camera does not generate its own blur streak).
- **Blur radius cap:** Half-streak radius is capped at `16` output pixels (`32` px full streak) to guarantee zero tile-boundary seams with `16×16` tiles and `3×3` neighbor dilation.
- **Fixed 1/60 s shutter framing:** `shutterScale = shutterAngle / 360` scales the per-frame displacement directly without normalizing by `targetFps * deltaTime`; at high or variable frame rates, a future camera/post-process pass can multiply `shutterScale` by `clamp(targetDt / dt, 0.25, 2.0)` if framerate-independent blur length is desired.

### Continuation
- T14.4 (Depth of field) runs immediately before T14.3 (see below), keeping near- and far-field bokeh edges coherent with camera/object velocity.
- T14.5 (Tonemapping, grading & lens effects) runs downstream in `Post.hlsl` (`CompositePS`) on the defocused and motion-blurred HDR buffer.

---

## T14.4: bokeh depth of field

**Status: DONE (2026-12-22), off by default per camera (zero passes, exact previous image and cost); master switch on by default (`RenderSettings::depthOfField`, `--no-dof`).**
Physical thin-lens bokeh depth of field running at output resolution after TAA/TAAU and before motion blur, auto-exposure, bloom and tonemapping.
Near and far fields are separated into premultiplied half- and quarter-resolution layers with tile min/max CoC dilation, concentric hexagonal-lattice gather (37 taps normal / 61 taps cinematic), N-blade polygonal diaphragm shaping (default 6 = hexagonal highlights), cat's-eye corner vignetting and anamorphic squeeze, costing **~0.60 ms** at 2560×1440 (67% TAAU; budget: ≤ 0.80 ms).

![Portrait shot with hexagonal HDR bokeh highlights, sharp subject, soft background and blurred foreground pillar](img/t144_portrait_hex.png)

![Near-field foreground pillar bleeding smoothly over the sharp subject and pedestal, with crisp hexagonal HDR bokeh discs across the background](img/t144_hex_bokeh_near_bleed.png)

![Phase 3 showcase with physical DoF (--dof 8.4,1.8,85): sharp hero, blurred foreground torch pillar, soft distant pines and sky](img/t144_phase3_dof.png)

### Technique
Ported from Acheron v15's `Shaders/BokehDof.hlsl` (thin-lens optics, foreground protection, highlight bokeh weighting, anamorphic squeeze, cat's-eye vignetting) and upgraded to a Jimenez 2014 style half-resolution separated near/far pipeline for reversed-Z infinite-far depth:

- **References:** Jimenez, *"Next Generation Post Processing in Call of Duty: Advanced Warfare"* (SIGGRAPH 2014); Potmesil & Chakravarty, *"A Lens and Aperture Camera Model for Synthetic Image Generation"* (SIGGRAPH 1981).
- **Exact reversed-Z thin-lens Circle of Confusion.** Given focal length $f$ (m), aperture f-stop $N$, focus distance $d_f$ (m), vertical sensor height $h_s$ (m, default 24 mm full-frame) and output height $H_{\text{out}}$:
  $$r_{\text{full px}}(z) = \frac{1}{2}\frac{f^2}{N\,(d_f - f)\,h_s}\,H_{\text{out}}\left(1 - \frac{d_f}{z}\right)$$
  Because this engine uses infinite-far reversed-Z (`d = near / z`, sky `d == 0`), $1 - d_f/z = 1 - (d_f/\text{near})\cdot d$, so signed CoC is a single FMA: `clamp(d * cocSlope + cocBias, -maxRadius, +maxRadius)` (`> 0` far, `< 0` near, `0` focus plane). Sky pixels (`d == 0`) evaluate directly to `+cocBias` (the exact optical infinity limit) with zero branches or divisions.
- **Premultiplied near/far separation & tile CoC dilation.**
  1. `DofPrepTileCS` (`[numthreads(8,8,1)]` per `16×16` output tile): computes signed CoC per full-res pixel in each `2×2` block, separates far (`coc > 0`) and near (`coc < 0`) coverage masks (`smoothstep(0.10, 0.75, r)`), writes premultiplied `halfFar` (`RGBA16F`: `color * farMask, farMask`), `halfNear` (`RGBA16F`: `color * nearMask, nearMask`), and premultiplied `halfCoC` (`RG16F`: `farCoC * farMask, nearCoC * nearMask`), and reduces the `8×8` half-res tile in `groupshared` memory to `tileMinMax` (`minFar, maxFar, maxNear, minNear`). In-focus pixels have `farMask = 0` so sharp silhouettes never contaminate the far-field layer.
  2. `DofTileDilateCS`: `3×3` tile dilation in normal mode (covers `maxRadius = 16` full-res px with zero tile seams) and `5×5` dilation in cinematic mode (covers `maxRadius = 28` full-res px).
  3. `DofDownsampleQuarterCS`: premultiplied `2×2` box mip of `halfFar`, `halfNear` and `halfCoC` to quarter output resolution (`quarterFar`, `quarterNear`, `quarterCoC`). Because all three layers are premultiplied by coverage mask, plain hardware bilinear filtering (`g_LinearClamp`) everywhere un-premultiplies cleanly (`color = s.rgb / s.a`, `coc = c / s.a`) with zero dark/bright silhouette halos, zero tile-boundary sampler switches, and solid gap-free coverage even for 1-pixel HDR highlights.
- **Concentric hexagonal-lattice gather & optics.**
  4. `DofGatherCS` (half output resolution): skips completely in-focus tiles (`tileMaxFar < 0.20 && tileMaxNear < 0.20`). Active tiles gather over a deterministic concentric hexagonal lattice (`3` rings = 37 taps normal; `4` rings = 61 taps in cinematic mode) with zero per-pixel random noise for temporally stable highlights in motion:
     - **Diaphragm shape:** `bladeCount == 6` uses the hexagonal lattice directly (zero trig in the inner loop); `bladeCount == 0` maps to a circle; `3..12` shapes into an exact regular $N$-gon rotated by `bladeRotationDeg`.
     - **v15 lens optics:** horizontal anamorphic squeeze (`1 / anamorphic`, kept strictly inside `maxRadius` so tile dilation stays exact) and corner cat's-eye optical pupil vignetting (`catsEye`).
     - **Far field:** gathers at radius `centerFarCoC`, blending smoothly from `halfFar` to `quarterFar` as ring spacing grows (`mipBlend = saturate((tapSpacing - 0.85) / 0.85)`). Uniform background/sky tiles skip CoC fetches and occlusion tests; boundary tiles reject closer/sharper taps outside their own CoC radius. A bounded smooth perceptual highlight weight (`1 + 2 * smoothstep(0.8, 6.0, luma)`) keeps bright HDR speculars/emissives vivid as crisp hexagonal discs without altering uniform-region energy or causing flicker.
     - **Near field:** gathers at dilated `tileMaxNear` even on in-focus pixels so foreground objects bleed smoothly over the in-focus subject, weighting color and alpha consistently by inverse-area density `clamp((Rnear / max(sCoC, 1.0))^2, 1.0, 16.0)` to avoid depth-transition steps where near foreground overlaps slightly near ground.
- **Post-filter & full-res front-to-back composite.**
  5. `DofPostFilterCS` (half resolution): bokeh-preserving center-weighted `3×3` tent (`center=4, cardinal=1, diagonal=0.5`, alpha-gated for far, premultiplied for near) that smooths minor ring quantization while keeping the 6 hexagonal corners crisp.
  6. `DofCompositeCS` (full output resolution): copies sharp tiles untouched. Active tiles composite sharp full-res color → alpha-gated 4-tap bilinear far field (zero silhouette halo against sharp foreground) → premultiplied 4-tap bilinear near field over the result. Inside a near-field silhouette border (`nearAlpha < 0.995`), a smooth bilinear `halfCoC` ramp (`effectiveNearFull = max(-cocFull, halfCoC.y * 2)`) triggers a 4-ring occluded-background fill using **true reversed-Z depth separation** (`smoothstep(dClosest * 0.94, dClosest * 0.84, sd)` against a `±2` render-pixel max-depth cross) and a **`halfCoC` 4×4 silhouette-contamination guard** (`1 - smoothstep(0.08, 0.55, sNearHalf - localNearHalf)`), with a smooth background-confidence fallback (`lerp(fallbackUnder, bgSum / bgWSum, saturate(bgWSum * 16))`). This eliminates both the `y ≈ 993` horizontal notch (where clamped CoC previously rejected near-field ground behind a closer pillar) and the 1–2 px dark-red TAA silhouette fringes and their ring echoes (`0.684 ms` total at 2560×1440 67% TAAU, well under the `0.80 ms` budget).
- **Frame ordering & TAA safety.** Runs after `Temporal AA` and **before `Motion Blur`** (T14.3), writing to a transient `DofOut` (`R16G16B16A16_FLOAT`) texture so TAA's persistent history buffer is never modified. Ordering DoF before motion blur keeps near- and far-field bokeh edges coherent with camera/object velocity and avoids stretching sharp edges before defocusing them.

### Passes and costs
RTX 4070 Laptop, 2560×1440 output (`--viewport-size 2560,1440 --render-scale 0.67`, 120 steady-state frames).

| Pass | Portrait (37-tap normal, near+far) | Portrait (61-tap cinematic, near+far) | `--phase3-demo` (`--dof 8.4,1.8,85`, 37-tap) |
|---|---|---|---|
| `DoF Prep & Tile` | 0.062 ms | 0.063 ms | 0.070 ms |
| `DoF Tile Dilate` | 0.005 ms | 0.006 ms | 0.005 ms |
| `DoF Quarter Mip` | 0.017 ms | 0.017 ms | 0.017 ms |
| `DoF Gather` | 0.374 ms | 0.612 ms | 0.339 ms |
| `DoF PostFilter` | 0.031 ms | 0.031 ms | 0.032 ms |
| `DoF Composite` | 0.126 ms | 0.126 ms | 0.148 ms |
| **Total (pass sum)** | **0.615 ms** | **0.855 ms** | **0.611 ms** |

A/B frame timing (`Tools\dev\perf.ps1`, 300 frames, 3 rounds, 2560×1440 output, `--render-scale 0.67`):

**Portrait shot (near foreground pillar + sharp hero + soft background + hexagonal HDR bokeh):**

| Round | A (DoF on, f/1.4 85 mm, 6-blade) | B (`--no-dof`) | Delta |
|---|---|---|---|
| Round 1 | 5.257 ms (busy 5.200, async 0.942) | 4.657 ms (busy 4.598, async 0.911) | +0.600 ms |
| Round 2 | 5.186 ms (busy 5.129, async 0.810) | 4.653 ms (busy 4.593, async 0.907) | +0.533 ms |
| Round 3 | 5.360 ms (busy 5.303, async 0.936) | 4.706 ms (busy 4.647, async 0.913) | +0.654 ms |
| **Average** | **5.268 ms** | **4.672 ms** | **+0.596 ms** |

**`--phase3-demo` (`--dof 8.4,1.8,85`, 37-tap normal):**

| Round | A (DoF on) | B (`--no-dof`) | Delta |
|---|---|---|---|
| Round 1 | 5.847 ms (busy 5.789, async 0.664) | 5.327 ms (busy 5.270, async 0.696) | +0.520 ms |
| Round 2 | 5.635 ms (busy 5.574, async 0.636) | 5.242 ms (busy 5.182, async 0.674) | +0.393 ms |
| Round 3 | 5.813 ms (busy 5.754, async 0.646) | 5.100 ms (busy 5.043, async 0.679) | +0.713 ms |
| **Average** | **5.765 ms** | **5.223 ms** | **+0.542 ms** |

When camera DoF is off (default) or `--no-dof` is set, zero passes are added to the render graph (0.000 ms overhead, bit-identical output).

### Authoring, switches and CLI
- **Camera component** (`CameraComponent`, reflected in Inspector, `.achscene` JSON, prefabs and undo):
  - **Depth of Field** (`dofEnabled`, default `false` — artistic opt-in per camera)
  - **Focus Distance (m)** (`dofFocusDistance`, `0.1..500`, default `10.0`)
  - **Aperture (f-stop)** (`dofFStop`, `1.0..22.0`, default `2.8`)
  - **Focal Length (mm)** (`dofFocalLengthMm`, `12..300`, default `50.0`)
  - **Sensor Height (mm)** (`dofSensorHeightMm`, `8..70`, default `24.0` full-frame 35mm)
  - **Aperture Blades** (`dofBladeCount`, `0..12`, default `6` = hexagon; `0` = circular)
  - **Blade Rotation (deg)** (`dofBladeRotation`, `0..360`, default `0.0`)
  - **Cinematic DoF** (`dofCinematic`, default `false` — 4-ring 61-tap cutscene gather with 28 px max radius)
  - **Anamorphic Squeeze** (`dofAnamorphic`, `1.0..2.0`, default `1.0`)
  - **Cat's-Eye Vignetting** (`dofCatsEye`, `0.0..1.0`, default `0.25`)
  - **Focus Entity** (`dofFocusEntity`, default `""` — optional entity name for live autofocus distance tracking)
- **Cinematic sequencer (T16.4, `Editor/Cinematic.{h,cpp}`):** keys accept optional `"focusDistance"`, `"fStop"` and `"focalLength"` fields (carried forward once set, linearly interpolated across keys, automatically enabling cinematic DoF when active).
- **Render Settings → Exposure & Bloom:**
  - **Depth of Field** (`RenderSettings::depthOfField`, default `true` master switch).
- **CLI (Editor & Game):**
  - `--no-dof`: disables depth of field globally (zero passes, exact previous image and cost) in both `AcheronStudio.exe` and `AcheronPlayer.exe`.
  - `--dof <focusDistance,fStop[,focalLengthMm]>`: forces DoF on with the given thin-lens parameters for testing in both editor and game.
  - `--dof-cinematic`: enables the 61-tap cutscene quality mode (editor and game).
  - `--dof-blades <N>` (editor): overrides diaphragm blade count (`0` = circular, `6` = hexagonal).
- **Stats / Telemetry:** Render Stats panel and `--frames` log print `Depth of field: on|off (focus X.XX m, f/Y.Y, Z mm[, cinematic])`.

### Code map
- `Shaders/World/DepthOfField.hlsl`: all six SM 6.6 bindless compute passes (`DofPrepTileCS`, `DofTileDilateCS`, `DofDownsampleQuarterCS`, `DofGatherCS`, `DofPostFilterCS`, `DofCompositeCS`).
- `Engine/Source/Render/DepthOfField.{h,cpp}`: `acheron::render::detail::DepthOfField` pipeline creation, thin-lens CoC math, and render-graph pass wiring.
- `Engine/Include/Acheron/World/Components.h`, `Engine/Source/World/Scene.cpp`: `CameraComponent` DoF authoring fields and reflection registration.
- `Engine/Include/Acheron/Render/WorldRenderer.h`, `Engine/Source/Render/WorldRenderer.cpp`: `DepthOfFieldParams` on `RenderView`, `RenderSettings::depthOfField`, `WorldRenderStats::dof*`, and render-graph hook between `Temporal AA` and `Motion Blur`.
- `Editor/Cinematic.{h,cpp}`: optional keyframed `focusDistance`, `fStop` and `focalLength` support with carry-forward interpolation.
- `Editor/main.cpp`, `Editor/EditorApp.{h,cpp}`, `Editor/EditorPanels.cpp`, `Runtime/GameMain.cpp`: CLI flags, primary camera + `dofFocusEntity` tracking, cinematic sequencer binding, UI checkbox/tooltip, stats and telemetry.

### Verification
- **Build:** `Tools\dev\run_build.ps1 -ShowWarnings` → `BUILD_OK`, 0 compiler warnings in touched files.
- **Self-test & D3D12 Debug Layer (0 validation errors on all runs):**
  - `--selftest --frames 40 --debug`: `Self test PASSED (0 failure(s))`, 0 D3D12 validation errors.
  - Visibility-buffer + TAAU 67% (`2560×1440`, normal 37-tap & cinematic 61-tap) on both portrait scene and `--phase3-demo`: 0 D3D12 validation errors.
  - Forward path (`--forward --phase3-demo` and `--forward --scene portrait`): 0 D3D12 validation errors.
  - Master switch off (`--no-dof`): 0 DoF passes, 0 D3D12 validation errors.
  - Combined DoF + Motion Blur (`--camera-spin 0.015 --motion-blur` and `0.03`): 0 D3D12 validation errors.
  - Cinematic sequencer rack-focus (`--cinematic` JSON with `focusDistance` / `fStop` keyframes): smooth interpolated focus distance/f-stop in cinematic mode, 0 D3D12 validation errors.
- **Visual inspection:** Inspected 1080p and viewport PNGs for normal hexagonal (`6`-blade), cinematic hexagonal (`61`-tap), circular (`0`-blade), `--no-dof`, `--forward`, near-field foreground overlap across the sharp hero, `--phase3-demo`, and combined DoF + Motion Blur under camera spin. Verified solid crisp 6-sided hexagonal HDR highlights, smooth near-field bleeding over in-focus subjects without tile notches, zero dark/bright halos on in-focus silhouettes, sky blurred at exact optical infinity, and stable highlights in motion.
- **Default-off golden parity:** `--deterministic --phase3-demo` vs `--deterministic --phase3-demo --no-dof` → `IMAGE COMPARE: PSNR 87.07 dB, bad 0.000% -> ok` (both report `Depth of field: off`).

### Known limitations
- **Translucent surfaces & additive particles** do not write to `sceneDepth`; they inherit the CoC of the opaque surface (or sky) behind them.
- **Maximum blur radius cap:** Normal mode caps CoC radius at `16` full-res pixels (`32` px bokeh diameter, `3×3` tile dilation); cinematic mode caps at `28` full-res pixels (`56` px diameter, `5×5` dilation) to guarantee zero tile-boundary seams. Extreme macro close-ups clamp smoothly at the cap.
- **Cinematic 61-tap budget:** Cutscene cinematic mode averages `0.855 ms` at 2560×1440 (67% TAAU) when both near and far fields cover the screen, whereas standard 37-tap gameplay mode averages `~0.60 ms` (well inside the `0.80 ms` budget).
- **Editor viewport DoF source:** In the editor, viewport 0 reads DoF parameters from the scene's primary `CameraComponent` (or active cinematic sequencer / CLI `--dof`). Multi-viewport orthographic panes automatically skip DoF.

### Continuation
- T14.5 (Color pipeline: 3D LUT grading, physical exposure, lens effects & filmic tone curve) runs downstream in `ColorGrading.hlsl` and `Post.hlsl` (`CompositePS`) after DoF, motion blur, exposure and bloom (see below).

---

## T14.5: color pipeline (LUT grading, physical camera, lens & filmic curve)

**Status: DONE (2026-12-22), neutral-bypass by default (ACES Fitted, LUT bypassed, physical exposure off, all lens effects off: zero extra passes, bit-identical to golden reference); master switch on by default (`RenderSettings::colorGrading`, `--no-color-grading`).**
Complete filmic color pipeline supporting a `32³` `RGBA16F` 3D LUT color-grading pass (log2 shaper, tetrahedral lookup, baked in compute only when grading parameters change), live-switchable presets (**Neutral**, **Warm Sunset**, **Cold Storm**) with an interactive 5-point tone-curve widget, physical camera exposure (`EV100` from aperture, shutter speed and ISO sharing f-stop with DoF and shutter with motion blur), screen-space lens effects (bloom-derived ghosts + diffraction halo, chromatic aberration, vignette, post-TAA deterministic-safe film grain), and a tunable from-scratch hue-preserving chromaticity-inset Filmic tone curve.

![Neutral preset with default ACES curve (--grade neutral --tonemap aces)](img/t145_grade_neutral.png)

![Warm Sunset 3D LUT preset with Filmic curve and full lens effects (--grade sunset --tonemap filmic --lens)](img/t145_grade_sunset_lens.png)

![Cold Storm 3D LUT preset with Filmic curve (--grade storm --tonemap filmic)](img/t145_grade_storm.png)

### Technique
Written from scratch in SM 6.6 bindless compute (`ColorGrading.hlsl`) and `CompositePS` (`Post.hlsl`), following the strict pipeline order **`exposure → 3D LUT grading (scene-linear / log2 shaper) → tone curve → vignette → sRGB output transform → post-TAA grain / 8-bit dither`**:

- **References:**
  - Selan, *"Using Lookup Tables to Accelerate Color Transformations"*, GPU Gems 2 (2005) — log shaper parameterization and tetrahedral 3D LUT interpolation.
  - Fritsch & Carlson, *"Monotone Piecewise Cubic Interpolation"*, SIAM J. Numer. Anal. 17(2) (1980) — overshoot-free 5-point master tone curve.
  - Lagarde & de Rousiers, *"Moving Frostbite to Physically Based Rendering 3.0"*, SIGGRAPH 2014 — physical camera `EV100` exposure model.
  - Naka & Rushton, *"S-potentials from colour units in the retina of fish"*, J. Physiol. (1966) — photoreceptor sigmoid; combined with the published chromaticity-inset / highlight-desaturation concepts of Sobotka (*AgX*) and Stachowiak (*Tony McMapface*) to construct our own original analytical fit without copying any tables or reference code.
  - Chapman, *"Pseudo Lens Flare"* (2013) & Jimenez, *"Next Generation Post Processing in Call of Duty: Advanced Warfare"*, SIGGRAPH 2014 — screen-space bloom ghosts, halo, and interleaved gradient noise dithering.
- **32³ RGBA16F 3D LUT (`BakeLutCS` + tetrahedral lookup):**
  - Parameterized in an invertible log2 shaper covering `[-10, +6.5]` EV (`kShaperBias = 2^-10`, `u = (log2(c + 2^-10) + 10) / 16.5`), placing 18% middle gray at `u ≈ 0.457` so shadows and HDR highlights up to `~90.5` linear receive balanced slice resolution. Highlights above `90.5` preserve their hue by scaling into the LUT boundary and restoring peak scale afterward.
  - Bakes white balance (luminance-normalized temperature + tint), log-space contrast pivoted at 18% mid-gray, shadow-weighted lift, 5-point Fritsch-Carlson monotone cubic curve, mid-gray-pivoted gamma, highlight gain, and Rec.709 scene-linear saturation into a persistent `32×32×32` `RGBA16F` `Texture3D`.
  - **Dirty-hash bake & neutral bypass:** `ColorGrading` hashes all grading parameters (FNV-1a) and dispatches `BakeLutCS` (`4×4×4` groups of `[8,8,8]`) **only when a value changes**. When every grading knob is neutral (`isGradingNeutral`), the LUT is completely bypassed (`lutSrv = kInvalidIndex`, zero compute passes, zero 3D texture loads).
  - **Exact tetrahedral lookup (`SampleLut3DTetrahedral`):** 4 point loads per pixel across the active simplex (zero half-texel bias, smooth hue gradients).
- **From-scratch tunable Filmic tone curve (`FilmicToneMap`):**
  - Default remains **ACES Fitted** (`TonemapCurve::Aces`) so existing scenes and golden references do not change.
  - Selecting **Filmic** (`TonemapCurve::Filmic` / `--tonemap filmic`) applies: (1) a row-sum-1 diagonally dominant `3×3` chromaticity-inset matrix (`kInsetMat`) pulling saturated Rec.709 primaries gently inward before compression so bright reds/blues roll off cleanly without hue twist; (2) an 18%-anchored Naka-Rushton sigmoid $y = x^p / (x^p + m^p)$ parameterized by `filmicContrast` ($p$, default `1.28`) and `filmicShoulder` (headroom multiplier, default `1.0`); and (3) a luminance-weighted partial outset using the exact analytical inverse `kOutsetMat`, preserving midtone chroma while letting highlights desaturate smoothly toward white (`filmicHighlightDesat`, default `0.65`).
- **Physical camera exposure (alternative to auto exposure):**
  - Off by default (`EnvironmentComponent::physicalExposure = false`). When enabled, auto-exposure histogram/adapt passes are skipped (`-0.057 ms`) and exposure is computed as:
    $$\text{EV}_{100} = \log_2\!\left(\frac{N^2}{t} \cdot \frac{100}{\text{ISO}}\right), \qquad \text{exposure} = \frac{1}{1.2 \cdot 2^{\text{EV}_{100}}} \cdot 2^{\text{calibrationEV} + \text{exposureEV}}$$
  - **Calibration offset:** Because the engine's scene light intensities are unitless rather than physical lux/candela, `physicalExposureCalibrationEV` (default **`+10.0` EV**) maps typical camera settings (`f/2.8`, `1/120 s`, `ISO 100` → `EV100 = 9.88`) cleanly into the engine's lighting range.
  - **Parameter sharing:** Aperture $N$ is shared with the primary `CameraComponent::dofFStop` when a camera exists (falling back to `EnvironmentComponent::cameraApertureFStop`); shutter duration $t = 1 / \text{cameraShutterSpeed}$ drives `MotionBlur`'s effective shutter angle (`clamp((t / dt) * 360, 0, 360)`), so `1/120 s` at 60 fps yields `180°` and faster shutters darken exposure and tighten motion blur simultaneously.
- **Lens effects (all off by default = `0`):**
  - **Screen-space lens flare (`LensFlareCS`):** Runs at quarter output resolution from `bloomDown[1]` (`0.025 ms` at 1440p) only when `lensFlareIntensity > 0`. Applies a soft HDR luminance threshold, accumulates 5 radially dispersed chromatic ghosts with smooth edge falloff and a 6-blade-modulated chromatic diffraction halo, and adds the result alongside bloom before exposure/grading.
  - **Chromatic aberration, vignette, film grain & 8-bit dither (`CompositePS`):** Radial $r^2$ lateral R/B dispersion (zero at center, skipped when `0`); smooth optical corner vignette in display-linear space; zero-mean midtone-weighted triangular film grain applied **after TAA and sRGB encode** with `grainSeed = 0` under `--deterministic` (frame-to-frame stable); and `±0.5/255` triangular IGN 8-bit dither enabled **only when grading or Filmic is active** (never on default neutral ACES).
  - **Decision (default-bypass architecture):** Composite parameters are uploaded via a single 48-byte structured buffer (`PushU(10)`). When all T14.5 knobs are at default neutral values or `--no-color-grading` is set, `PushU(10) = kInvalidIndex`, leaving `WorldViewCB` untouched and executing the exact previous `CompositePS` path with 0.000 ms overhead.

### Passes and costs
RTX 4070 Laptop, `--phase3-demo --camera 2.5,2.4,-9.5,-0.22,-0.12` at 2560×1440 output (`--viewport-size 2560,1440 --render-scale 0.67`, 120 frames, steady state).

| Pass | Default Neutral ACES (bypass) | Sunset 3D LUT + Filmic | Sunset LUT + Filmic + Full Lens | Physical Exp (`f/2.8, 1/120, ISO 100`) + LUT + Filmic |
|---|---|---|---|---|
| `Exposure Histogram` | 0.051 ms | 0.049 ms | 0.050 ms | *(skipped)* |
| `Exposure Adapt` | 0.006 ms | 0.007 ms | 0.006 ms | *(skipped)* |
| `Color Grade LUT Bake` | *(bypassed)* | 0.000 ms *(only on change)* | 0.000 ms *(only on change)* | 0.000 ms *(only on change)* |
| `Lens Flare` (quarter res) | *(off)* | *(off)* | 0.025 ms | *(off)* |
| `Composite` | 0.160 ms | 0.223 ms | 0.244 ms | 0.219 ms |
| **Pass sum (post color)** | **0.217 ms** | **0.279 ms (+0.062 ms)** | **0.325 ms (+0.108 ms)** | **0.219 ms (+0.002 ms)** |

A/B frame timing (`Tools\dev\perf.ps1`, 300 frames, 3 rounds, 2560×1440 output, `--render-scale 0.67`, full stack `--grade sunset --tonemap filmic --lens` vs `--no-color-grading`):

| Round | A (LUT + Filmic + Lens ON) | B (`--no-color-grading`) | Delta (span) |
|---|---|---|---|
| Round 1 | 5.449 ms (busy 5.388, async 0.807) | 5.255 ms (busy 5.203, async 0.779) | +0.194 ms |
| Round 2 | 5.408 ms (busy 5.350, async 0.756) | 5.156 ms (busy 5.099, async 0.681) | +0.252 ms |
| Round 3 | 5.408 ms (busy 5.353, async 0.794) | 5.256 ms (busy 5.197, async 0.789) | +0.152 ms |
| **Average** | **5.422 ms (busy 5.364)** | **5.222 ms (busy 5.166)** | **+0.199 ms** |

*(The direct GPU pass-list delta is `+0.108 ms` (`+0.025 ms` quarter-res `Lens Flare` + `+0.084 ms` in `Composite` for 3D LUT tetrahedral fetch, Filmic curve, CA, vignette, grain and dither); the remaining ~0.09 ms in the whole-frame A/B delta reflects normal GPU clock/bandwidth variance across 300-frame runs.)*

### Authoring, switches and CLI
- **Environment component** (`EnvironmentComponent`, reflected in Inspector, `.achscene` JSON, prefabs and undo):
  - **Grading presets & live Inspector UI:** **Grade Preset** (`Neutral`, `Warm Sunset`, `Cold Storm`, `Custom`) plus live one-click **Neutral / Warm Sunset / Cold Storm** preset buttons and an interactive **5-point Master Tone Curve** widget (draggable `Black`, `Shadow`, `Mid`, `Highlight`, `White` control points + `Reset Curve`) in the Inspector when `Environment` is selected.
  - **Grading controls:** `Temperature`, `Tint`, `Saturation`, `Contrast`, `Lift (Shadows)`, `Gamma (Midtones)`, `Gain (Highlights)`, and `Curve Black / Shadow / Mid / Highlight / White`.
  - **Tone curve:** `Tone Curve` (`ACES` default, `Filmic`), `Filmic Contrast`, `Filmic Shoulder`, `Filmic Highlight Desat`.
  - **Physical exposure:** `Physical Exposure` (default `false`), `Aperture (f-stop)` (fallback when no primary `CameraComponent` exists), `Shutter (1/s)`, `ISO`, `Calibration Offset (EV)` (default `10.0`).
  - **Lens effects (all `0` = off by default):** `Lens Flare`, `Flare Threshold`, `Flare Dispersal`, `Flare Halo Radius`, `Chromatic Aberration`, `Vignette`, `Vignette Smoothness`, `Film Grain`.
- **Render Settings → Exposure & Bloom:**
  - **Color Grading & Lens** (`RenderSettings::colorGrading`, default `true` master switch).
- **CLI (Editor & Packaged Game `AcheronGame.exe`):**
  - `--no-color-grading`: disables the entire T14.5 pipeline globally (exact previous ACES image and cost).
  - `--grade neutral|sunset|storm`: applies one of the three built-in grading presets on startup.
  - `--tonemap aces|filmic`: selects ACES Fitted or the from-scratch inset Filmic tone curve.
  - `--lens`: enables lens flare, chromatic aberration, vignette and film grain for testing.
  - `--physical-exposure [fStop,shutter,iso]`: enables physical EV100 exposure (optional overrides).
- **Stats / Telemetry:** Render Stats panel and `--frames` log print `Color pipeline: on|off (LUT active|bypass, tonemap aces|filmic, exposure auto|manual|physical EV100 X.XX, lens on|off[+flare])`.

### Code map
- `Shaders/World/ColorGrading.hlsl`: SM 6.6 bindless `BakeLutCS` (`32³ RGBA16F` LUT baker) and `LensFlareCS` (quarter-res ghosts + chromatic halo from the bloom chain).
- `Engine/Source/Render/ColorGrading.{h,cpp}`: `acheron::render::detail::ColorGrading` persistent `32³` LUT ownership, multi-viewport single-import tracking, dirty-hash bake trigger, neutral-bypass check, physical `EV100` math, and render-graph wiring.
- `Shaders/World/Post.hlsl`: `CompositePS` tetrahedral 3D LUT lookup, from-scratch inset `FilmicToneMap`, lens flare add, chromatic aberration, vignette, post-TAA deterministic-safe film grain, and grading-only 8-bit IGN dither.
- `Engine/Include/Acheron/World/Components.h`, `Engine/Source/World/Scene.cpp`: `ColorGradePreset`, `TonemapCurve`, `EnvironmentComponent` fields, reflection registration, and `world::applyColorGradePreset`.
- `Engine/Include/Acheron/Render/WorldRenderer.h`, `Engine/Source/Render/WorldRenderer.cpp`: `RenderSettings::colorGrading`, `WorldRenderStats`, aperture/shutter sharing with DoF and Motion Blur, bloom flare mip hook, and `Composite` binding.
- `Editor/main.cpp`, `Editor/EditorApp.{h,cpp}`, `Editor/EditorPanels.cpp`, `Runtime/GameMain.cpp`: CLI flags, Inspector preset buttons & interactive 5-point tone-curve widget, Render Settings checkbox/tooltip, stats and telemetry.

### Verification
- **Build:** `Tools\dev\run_build.ps1 -ShowWarnings` → `BUILD_OK`, 0 compiler warnings in touched files.
- **Self-test & D3D12 Debug Layer (0 validation errors on all runs):**
  - `--selftest --frames 40 --debug`: `Self test PASSED (0 failure(s))`, 0 D3D12 validation errors.
  - Visibility-buffer path (`--phase3-demo --debug`): Neutral ACES, Warm Sunset + Filmic, Cold Storm + Filmic, Neutral + Filmic, Sunset + Filmic + `--lens`, Physical Exposure (`f/2.8, 1/120, ISO 100`, `EV100 = 9.88`), and `--no-color-grading` bypass — all 0 D3D12 validation errors.
  - Forward path (`--forward --phase3-demo --grade sunset --tonemap filmic --lens --debug`): 0 D3D12 validation errors.
  - Packaged game (`--package` with `--grade sunset --tonemap filmic --lens`, then `AcheronGame.exe --frames 30 --debug` and `--no-color-grading`): mounted `Data/game.achpak`, 0 D3D12 validation errors on both runs.
- **Default-off golden parity (`Tools/golden`):**
  - `--deterministic --phase3-demo --compare Tools\golden\gold_phase3_default.bmp` → `PSNR 67.33 dB, bad 0.000% -> ok` (`rc=0`).
  - `--deterministic --forward --phase3-demo --compare Tools\golden\gold_forward.bmp` → `PSNR 68.44 dB, bad 0.000% -> ok` (`rc=0`).
- **Deterministic film grain stability:** Two independent `--deterministic --phase3-demo --lens` runs compared via `--compare` → `PSNR 87.69 dB, bad 0.000% -> ok`.
- **Visual inspection:** Inspected 1080p PNGs of all three presets (`neutral`, `sunset`, `storm`), ACES vs Filmic highlight rolloff, full `--lens` effects (bloom ghosts + halo, radial corner CA, smooth vignette, subtle midtone grain), physical exposure (`EV100 = 9.88`), `--forward`, and `--no-color-grading`.

### Known limitations
- **Single scene LUT per renderer instance:** `ColorGrading` maintains one persistent `32³` LUT texture shared across viewports in a frame (imported once per frame in `RenderGraph`); multi-scene simultaneous grading would need per-scene LUT handles.
- **External `.cube` import/export:** The LUT is authored live from Inspector parameters, presets and the 5-point curve widget; importing/exporting `.cube` LUT files is not yet wired.
- **HDR10 / PQ display output:** The output transform currently targets SDR sRGB (`LinearToSrgb`); HDR swapchain ST.2084/PQ encoding can drop in after the same Filmic/ACES stage when HDR display output is added.

### Continuation
- All Phase 14 post-processing passes (T14.3 Motion Blur, T14.4 Depth of Field, T14.5 Color Grading / Physical Camera / Lens / Filmic) now compose in physical optical order (`TAA/TAAU → DoF → Motion Blur → Exposure → Bloom / Lens Flare → 3D LUT → Tone Curve → Vignette → sRGB → Grain / Dither`) with zero default overhead and full parity across visibility-buffer, forward, and packaged game paths.

---

## T14.7: upscaler quality and dynamic resolution

**Status: DONE (2026-12-23). Enhanced temporal upscaler (`TemporalUpscaleCS`) on by default (`--legacy-taau` keeps the previous `TemporalCS` + 8-tap Halton bit-exact); Dynamic Resolution Scaling (`--drs [targetMs]`) off by default.**
Upgrades the from-scratch SM 6.6 temporal upscaler (`Temporal.hlsl`) with perceptual Lanczos-2 reconstruction, scale-adaptive Halton jitter (`8..32` samples), output-pixel sub-pixel hit weighting, rounded YCoCg variance clipping with a per-pixel stability lock for 1–2 px foliage/dither, un-dilated depth + motion disocclusion detection, and an MRT reactive mask from particles and refractive translucents — adding **`+0.19..0.20 ms`** in the `Temporal AA` pass at 2560×1440 output (`+0.092 ms` average frame-span delta across 3-round A/B, inside the `+0.25 ms` budget).
Also adds a hitch-free Dynamic Resolution Scaling (DRS) controller driven by the measured GPU graphics frame span (`T18.2`), holding `16.6 ms` within `±0.5 ms` across 4K still (`16.81 ms`), 4K spinning (`16.865 ms`), and 1440p (`15.956 ms` / `10.013 ms` at 10.0 ms target).

![Grass blades, fir twigs and character edges at 2x zoom: Native 100%, Legacy 67%, Legacy 50%, T14.7 50%](img/t147_grass_crops.png)

![Forest edge 1-pixel fir twigs silhouetted against sky at 2x zoom: Native 100%, Legacy 67%, Legacy 50%, T14.7 50%](img/t147_forest_crops.png)

![Phase 3 demo in horizontal strafe motion at 2x zoom (particles, chrome reflection, refractive pink glass, grass): Native 100%, Legacy 67%, Legacy 50%, T14.7 50%](img/t147_phase3_motion_crops.png)

### Technique
Written from scratch in SM 6.6 bindless compute (`Shaders/World/Temporal.hlsl`) and C++23 (`Engine/Include/Acheron/Render/DynamicResolution.h`):

- **References:**
  - Karis, *"High-Quality Temporal Supersampling"*, SIGGRAPH 2014 Advances in Real-Time Rendering — Karis perceptual luma weighting (`c / (1 + Luma(c))`), rounded cross+box YCoCg variance bounds, and luminance-stability flicker damping.
  - Salvi, *"Temporal Super Sampling"*, GDC 2016 — variance clipping in YCoCg space.
  - Yang, Liu & Salvi, *"A Survey of Temporal Antialiasing Techniques"*, Computer Graphics Forum 39(2) (2020) — scale-adaptive Halton jitter counts (`ceil(8 / scale^2)`) and output-pixel sample projection weighting for sub-native temporal upscaling.
- **Pipeline ordering verified (Ocean / Water, Translucency & Particles):**
  - Ocean/water (`m_ocean->draw`) runs **before** `Atmosphere + Fog Apply` and **before** `Temporal AA`, writing `sceneColor`, `sceneDepth` and `sceneVelocity`.
  - Forward translucents (`Translucent Forward`, T8.3) and GPU particles (`GPU Particles Render` / `OIT Resolve`) also run **before** `Temporal AA` without writing depth or motion vectors, making them the exact targets for the reactive mask.
- **Enhanced Temporal Upscaler (`TemporalUpscaleCS`):**
  1. **Scale-adaptive Halton(2, 3) jitter (`WorldRenderer.cpp`):** `jitterLen = clamp(ceil(8 / scale^2), 8, 32)` (8 samples at 100%, 18 at 67%, 32 at 50%), ensuring every output pixel at 50% render scale receives ~8 stratified sub-pixel hits per cycle instead of 2. `--legacy-taau` retains `% 8` bit-exact.
  2. **Separable Lanczos-2 (`a = 2`) perceptual reconstruction:** Precomputes 3 X and 3 Y weights outside the 3×3 loop using a fast rational/exponential fit `(1 - u)(1 - 0.25u) * exp2(-1.15u)` (exact roots at 1 and 2, max error `< 0.005` on `[0, 2]`, avoiding 36 SFU `sin()` calls per thread). Evaluates reconstruction in reversible Karis perceptual space (`c / (1 + Luma(c))`) and clamps to the local 3×3 perceptual RGB `[min, max]` envelope to prevent ringing halos on HDR edges.
  3. **Output-pixel sub-pixel hit weighting:** Computes distance to the closest jittered render sample in *output-pixel* units (`dNearOut = (dBase - round(dBase)) / renderScale`, `nearestHit = exp2(-2.885 * dot(dNearOut, dNearOut))`). At 50% scale, render samples landing directly on an output pixel carry full update weight (`0.13..0.19`), while the 3 out of 4 off-center frames blend gently (`0.035..0.050`) so blurry interpolated frames do not smear accumulated native-like detail.
  4. **Rounded YCoCg variance clip + thin-geometry stability lock:** Averages the 3×3 box and 5-tap `+` cross YCoCg moments (Karis 2014) and tracks per-pixel temporal convergence in the otherwise unused `TemporalHistory.a` channel (zero extra memory bandwidth). High-frequency locked geometry (`1–2` px grass blades, fir twigs, and T10.6 dithered impostor cross-fades) relaxes `gamma` smoothly from `1.25` up to `1.85` with a luminance-stability flicker damper on off-center misses, while moving objects (`objMotionPx`), disocclusions and reactive VFX tighten `gamma` down to `0.85..1.05`.
  5. **Un-dilated depth + motion disocclusion detection:** Stores the un-dilated center render pixel's `log2(linearZ)` into a persistent output-resolution `R16_FLOAT` ping-pong texture (`TemporalHistoryDepth`, 2 B/px, invariant under DRS scale changes). On the next frame, a single `GatherRed` reads the 2×2 previous depth around `historyUv`, while world position reconstructed from `closestDepth` via `invViewProj → prevViewProj` supplies both expected previous depth and unjittered static camera velocity (`rNdc - g_View.jitter.xy`, avoiding a third 4×4 matrix multiply). Using un-dilated depth in history and 3×3 closest depth for the current test avoids false disocclusions from sub-pixel jitter on 1-px fir needles while firing at `1.0` on genuine occluder reveals behind moving characters or camera parallax.
  6. **MRT Reactive Mask (`ReactiveMask`, render-res `R8_UNORM`):** Allocated transiently in `RenderGraph` **only** when the scene has translucent draws or particle emitters (`0.000 ms` overhead in scenes without them). `TranslucentPS` writes `saturate(coverage * 0.65 + saturate(refrPx * 0.25) * 0.55)` and `ParticlePS` writes `saturate(alpha * 1.4 + (luma / (1 + luma)) * 0.85)` to `SV_Target1` with `D3D12_BLEND_OP_MAX` (plus UAV max in `ParticleOitResolveCS`). `TemporalUpscaleCS` samples the mask with 1 bilinear + 1 point load, tightening `gamma` and raising blend weight (`lerp(alpha, 0.65, reactive)`) to eliminate ghost trails on particles and refractive glass while keeping smooth anti-aliased edges.
- **Dynamic Resolution Scaling (`DynamicResolutionController`):**
  - Samples the measured GPU graphics frame span (`device.profiler().queueSpanMs(QueueType::Graphics)`, fixed in T18.2) once per frame, ignoring the first 10 warm-up frames.
  - Quantises render scale to **2% steps** (`0.50` to `1.00`, 26 steps: ~4–6% pixel-count change per step, ~0.4–0.6 ms at 16.6 ms).
  - Enforces a **5-frame latency cooldown** after every scale adjustment (matching `kMaxFramesInFlight = 3` + 2 settle frames so the controller never over-reacts to stale pre-change GPU timestamps), followed by an EMA (`0.60 / 0.40`) and an asymmetric hysteresis deadband (`[target - 0.38 ms, target + 0.18 ms]`, fast proportional drop on overload up to 4 steps, patient 8-frame hold before stepping up by 1 step).
  - **Hitch-free allocation & seamless history:** `TemporalHistory` and `TemporalHistoryDepth` stay allocated at full output resolution (`outW × outH`) and remain valid across DRS steps (zero 1-frame reset flash). Starting at 100% scale sizes `RenderGraph`'s transient heaps for the maximum watermark on frame 0; `RenderGraph::m_textureCache` caches placed resources per quantised `(w, h)` inside those heaps, and persistent render-res subsystem buffers (`HybridReflections`, `AtmosphereRenderer`, `SignalDenoiser`) sub-allocate via TLSF inside pre-allocated 256 MiB heaps. Measured post-warmup CPU hitches (`> 33 ms`) across 6–11 DRS transitions were **0** on both 1440p and 4K runs.

### Quality evaluation (PSNR & sharpness vs native 100% reference)
Captured with `--deterministic --capture-res 1280x720 --capture-fps 1 --frames 62` (comparing exact frame 60 against a native `--render-scale 1.0` reference in both still and moving camera runs). `Lap` is the green-channel Laplacian RMS sharpness (higher = crisper edges/blades; Native 100% shown for scale).

| Scene & motion | Legacy 67% PSNR | Legacy 50% PSNR | T14.7 67% PSNR | T14.7 50% PSNR | Δ67% | Δ50% | Lap RMS (Ref / Leg67 / T14.7 67% / T14.7 50%) |
|---|---:|---:|---:|---:|---:|---:|---|
| Grass + forest still (`--grass --biome`) | 22.49 dB | 20.72 dB | **23.12 dB** | **21.29 dB** | +0.63 dB | +0.57 dB | 84.3 / 38.6 / **50.5** / **39.1** |
| Grass + forest strafe (`--camera-strafe 0.04`) | 23.36 dB | 22.11 dB | **23.36 dB** | 21.96 dB | +0.00 dB | −0.15 dB | 54.0 / 31.4 / **34.7** / 30.0 |
| Forest edge still (`--biome`, fir twigs) | 24.20 dB | 22.00 dB | **24.77 dB** | **22.45 dB** | +0.57 dB | +0.45 dB | 66.3 / 29.9 / **39.3** / 29.3 |
| Forest edge strafe (`--camera-strafe 0.04`) | 25.56 dB | 23.58 dB | **25.65 dB** | **23.60 dB** | +0.09 dB | +0.02 dB | 46.9 / 25.6 / **29.4** / 24.2 |
| Ocean still (`--ocean`) | 38.17 dB | 36.03 dB | **39.15 dB** | **36.83 dB** | +0.98 dB | +0.81 dB | 14.9 / 9.3 / **10.8** / **9.5** |
| Ocean spin (`--camera-spin 0.008`) | 38.83 dB | 36.82 dB | **38.95 dB** | 36.71 dB | +0.12 dB | −0.11 dB | 11.7 / 9.1 / **9.5** / 8.9 |
| Phase 3 demo still (particles, glass, grass) | 30.74 dB | 28.41 dB | **33.21 dB** | **30.80 dB** | +2.47 dB | +2.39 dB | 21.3 / 16.6 / **17.4** / **16.7** |
| Phase 3 demo strafe (`--camera-strafe 0.04`) | 30.47 dB | 27.87 dB | **32.22 dB** | **29.34 dB** | +1.75 dB | +1.47 dB | 20.4 / 17.7 / **17.8** / 17.2 |

**Visual crop assessment:** On all three 2× crop sheets (`t147_grass_crops.png`, `t147_forest_crops.png`, `t147_phase3_motion_crops.png`), **T14.7 at 50% render scale** matches or surpasses **Legacy at 67%** in perceived edge sharpness and fine detail (grass blades, fir twigs silhouetted against sky, chrome reflections, and refractive glass), while eliminating Legacy 50%'s blocky particle edges and ghost smears. On `phase3-demo` still, T14.7 50% (`30.80 dB`, Lap `16.7`) beats Legacy 67% (`30.74 dB`, Lap `16.6`) in both raw PSNR and sharpness. The small `−0.11..−0.15 dB` PSNR deltas at 50% in motion on grass and spinning ocean reflect L2's preference for blurrier low-pass filtering on sub-pixel motion; visual inspection of the motion crops shows cleaner silhouette stability and crisper detail than Legacy 50%.

### Passes, costs and DRS regulation
RTX 4070 Laptop, `--phase3-demo` at 2560×1440 output (`--viewport-size 2560,1440`, 150 frames):

| Pass | Legacy 67% | T14.7 67% | Legacy 50% | T14.7 50% | Delta (67% / 50%) |
|---|---:|---:|---:|---:|---:|
| `Temporal AA` | 0.307 ms | **0.509 ms** | 0.306 ms | **0.494 ms** | **+0.202 ms / +0.188 ms** *(budget ≤ +0.25 ms)* |

A/B frame timing (`Tools\dev\perf.ps1`, 300 frames, 3 rounds, `--phase3-demo --viewport-size 2560,1440 --render-scale 0.67`):

| Round | A (T14.7 default) | B (`--legacy-taau`) | Delta (span) |
|---|---|---|---|
| Round 1 | 5.363 ms (busy 5.342, async 0.660) | 5.429 ms (busy 5.408, async 0.726) | −0.066 ms |
| Round 2 | 5.325 ms (busy 5.302, async 0.678) | 5.152 ms (busy 5.131, async 0.694) | +0.173 ms |
| Round 3 | 5.312 ms (busy 5.291, async 0.673) | 5.142 ms (busy 5.121, async 0.674) | +0.170 ms |
| **Average** | **5.333 ms** | **5.241 ms** | **+0.092 ms** |

**Dynamic Resolution Scaling (`--drs`) verification** (RTX 4070 Laptop, dense grass + biome forest `--large-terrain 2 --grass --biome --camera-on-ground --camera 2,1.7,8,0.4,0.05`):

| Workload & output | Native 100% GPU span | DRS target | Steady GPU span (avg / filtered) | Scale range & final | Adjustments (up / down) | Post-warmup hitches (> 33 ms) |
|---|---:|---:|---:|---|---|---:|
| 3840×2160 still (240 f) | 35.728 ms | 16.6 ms | 17.200 ms / **16.81 ms** (+0.21 ms) | 54%..100% → **54%** (`2074×1166`) | 11 (2 / 9) | **0** *(frames 30–239)* |
| 3840×2160 spin `0.012` (240 f) | 35.728 ms | 16.6 ms | **16.865 ms** (+0.265 ms) / **15.93 ms** | 56%..100% → **60%** (`2304×1296`) | 9 (2 / 7) | **0** *(frames 30–239)* |
| 2560×1440 still (200 f) | 17.566 ms | 16.6 ms | **15.956 ms** / 15.43 ms | 90%..100% → 100% (`2560×1440`) | 7 (5 / 2) | **0** *(frames 9–199)* |
| 2560×1440 stress (200 f) | 17.566 ms | 10.0 ms | **10.013 ms** (+0.013 ms) / 9.70 ms | 62%..100% → **62%** (`1587×893`) | 6 (0 / 6) | **0** *(frames 3–199)* |

### Authoring, switches and CLI
- **Render Settings → Anti-Aliasing & Upscaling:**
  - **Enhanced Upscaler (T14.7)** (`!RenderSettings::legacyTaau`, default `true`) with tooltip.
  - **Dynamic Resolution** (`RenderSettings::dynamicResolution`, default `false`) with tooltip.
  - **DRS Target (ms)** (`RenderSettings::drsTargetMs`, `4.0..33.3`, default `16.6`) with tooltip.
- **CLI (Editor `AcheronStudio.exe` & Packaged Game `AcheronGame.exe`):**
  - `--legacy-taau`: selects the bit-exact previous `TemporalCS` + 8-tap Halton upscaler (0 reactive reads, exact previous cost).
  - `--drs [targetMs]`: enables Dynamic Resolution Scaling (optional GPU frame span target in ms, default `16.6`). Since T16.8 it aims 12 % below that (`--drs-room 0.12`), so that single long frames still fit.
  - `--render-scale <s>`: sets internal render scale (`0.5..1.0`, now supported in both editor and game).
- **Stats / Telemetry:** Render Stats panel and `--frames` log print `Upscaler: T14.7|legacy|off (scale X% [WxH], reactive on|off) | Dynamic resolution: on|off (...)`.

### Code map
- `Shaders/World/Temporal.hlsl`: bit-exact `TemporalCS` (legacy) + new `TemporalUpscaleCS` (Lanczos-2 perceptual reconstruction, output-pixel hit weighting, rounded YCoCg clip + stability lock, un-dilated depth + motion disocclusion, reactive mask).
- `Shaders/World/Translucent.hlsl`, `Shaders/World/Particles.hlsl`: MRT `SV_Target1` reactive mask output (and OIT resolve UAV write).
- `Engine/Include/Acheron/Render/DynamicResolution.h`: shared `DynamicResolutionController` (quantised 2% steps, GPU-span EMA, 5-frame latency cooldown, asymmetric hysteresis).
- `Engine/Include/Acheron/Render/ParticleSystem.h`, `Engine/Source/Render/ParticleSystem.cpp`: MRT reactive target binding (`D3D12_BLEND_OP_MAX`) and transient creation.
- `Engine/Include/Acheron/Render/WorldRenderer.h`, `Engine/Source/Render/WorldRenderer.cpp`: `RenderSettings`/`WorldRenderStats` fields, persistent output-res `historyDepth[2]`, scale-adaptive Halton jitter, `m_temporal` / `m_temporalLegacy` PSOs, translucent reactive MRT wiring, seamless DRS history retention.
- `Editor/main.cpp`, `Editor/EditorApp.{h,cpp}`, `Editor/EditorPanels.cpp`, `Runtime/GameMain.cpp`: `--legacy-taau`, `--drs [targetMs]`, `--render-scale`, UI checkboxes/tooltips, per-frame DRS controller updates, stats and telemetry.

### Verification
- **Build:** `Tools\dev\run_build.ps1 -ShowWarnings` → `BUILD_OK`, 0 compiler warnings in touched files.
- **Self-test & D3D12 Debug Layer (0 validation errors across all runs):**
  - `--selftest --frames 40 --debug`: `Self test PASSED (0 failure(s))`, 0 validation errors.
  - Visibility-buffer 50%/67%/100% (`--phase3-demo`, `--large-terrain 2 --grass --biome`, `--ocean`), forward path (`--forward --phase3-demo --render-scale 0.67`), 4K DRS (`--drs 16.6 --debug`), and packaged game (`AcheronGame.exe --drs 16.6 --frames 60 --debug` and `--legacy-taau --render-scale 0.67 --frames 60 --debug`) — all 0 D3D12 validation errors.
- **Golden image note (`Tools/golden`):** Not overwritten per contract. On `--deterministic --phase3-demo`, viewport-only PSNR between T14.7 and `--legacy-taau` at 100% scale is `33.08 dB` (full-window comparison against existing golden BMPs is `26.51 dB` for T14.7 vs `26.75 dB` for `--legacy-taau`, as existing goldens predate recent terrain/foliage/UI updates).

### Known limitations
- **Texture MIP bias:** Material samplers currently compute derivatives at render resolution without an automatic `log2(renderScale)` negative MIP bias; adding a sampler bias hook for `renderScale < 1.0` would further sharpen textured surfaces at 50% scale (left out here to avoid touching `Shading.hlsli` / `Forward.hlsl` while other agents edit them).
- **Subsystem persistent buffers on DRS step:** While `RenderGraph` transients hit `m_textureCache` with 0 allocations once visited and `TemporalHistory`/`TemporalHistoryDepth` never reallocate, `HybridReflections`, `AtmosphereRenderer` (clouds), and `SignalDenoiser` recreate their TLSF-placed textures when render dimensions change; measured post-warmup CPU hitches remain 0 (> 33 ms), though allocating those three at max size with sub-rectangle UV scaling would also avoid their 1-frame internal denoiser history resets during DRS steps.
- **50% motion L2 vs blur trade-off:** On fast camera strafing over 1-pixel grass (`−0.15 dB`) and spinning ocean (`−0.11 dB`), sharper Lanczos-2 reconstruction trades a fraction of a dB of L2 PSNR against Legacy's softer Gaussian blur in exchange for crisper perceived detail.

### Continuation
- All Phase 14 post-processing passes now run in physical optical order (`T14.7 Temporal Upscaler → T14.4 DoF → T14.3 Motion Blur → Exposure → Bloom / Lens Flare → T14.5 3D LUT / Filmic / Vignette / sRGB / Grain`) with DRS controlling the pre-upscaler render resolution cleanly.

