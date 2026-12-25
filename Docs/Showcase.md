# Phase 16 — Showcase vertical slice

This is the proof of the mission. **T16.1** (showcase world) is not started. **T16.2** (hero character, `--hero-demo`),
**T16.3** (combat VFX moment, `--combat-demo`) and **T16.4** (spline camera sequencer and offline PNG capture,
`--cinematic` / `--capture-dir`) run on procedural scenes.

## T16.4 — Cinematic camera and capture

### Done

**1. Spline camera sequencer with keyframed time of day and weather**
(`Editor/Cinematic.h` / `Editor/Cinematic.cpp`).

A `CinematicSequence` is a sorted list of keys. Each key carries:

| Field | Meaning |
|---|---|
| `t` | seconds from sequence start |
| `pos` | camera position (world, m) |
| `lookAt` *or* `yaw`+`pitch` | aim; without `lookAt`, 100 m along yaw/pitch |
| `fov` | vertical FOV, degrees |
| `timeOfDay` | solar hours 0..24, lerped on the 24 h circle (short way around midnight); < 0 = don't drive the sun |
| `weather` | `EnvironmentComponent` fields: `cloudCoverage`, `cloudDensity`, `cloudType`, `heightFogDensity`, `fogNoise`, `cirrusCoverage`, `exposureEV`. Channels a key omits carry the previous key's value forward (first key: component defaults) |

Sampling at time `t` runs **centripetal Catmull-Rom** (Barry & Goldman 1988 parameterization)
over the key positions *and* over the resolved look targets, then derives yaw/pitch from the
sampled aim vector; scalar channels (fov, weather) lerp linearly. The centripetal
parameterization cannot overshoot or loop, so the camera stays inside the hull of its control
points — safe against terrain without manual clearance. Sources: Barry & Goldman, "A recursive
evaluation algorithm for a class of Catmull-Rom splines" (1988); the standard solar-position
model is the one from `Docs/Graphics/Phase7.md` (T7.1).

Per frame (`EditorApp::frame`), when the sequencer is on:

- viewport 0's camera is set from the sample (`position`, `yaw`, `pitch`, `fovDegrees`), with a
  camera cut on frame 0 to reset TAA history;
- the sun is keyframed exactly: `RenderSettings::daySpeed = 0` freezes the clock and
  `RenderSettings::timeOverride = sample.timeOfDay` sets the hour, so the astronomical sun
  (T7.1) sits where the key says, independent of frame pacing;
- the scene's `EnvironmentComponent` weather fields are overwritten from the sample.

Two built-in ways to get a sequence: `--cinematic default` (the built-in 60 s fly-over over the
Phase 3 demo scene: wide establishing shot in, low pass over the showcase, pull-up over the
pines, out to a dusk wide as a front rolls in — coverage/fog up, sun 9.0 h → 19.8 h) and
`--cinematic <file.json>` (see `Cinematics/flyover60.json` for the format; relative paths
resolve against the repo root, so it works from any working directory).

**2. Offline capture mode: fixed timestep, high-quality settings, PNG sequence.**

`--capture-dir <dir>` switches the editor into capture mode:

- fixed **1/60 s timestep** (the `--deterministic` frame step; the shader clock deliberately
  keeps animating so clouds/water move — the sim clock is what the sequencer keys off);
- high-quality frame: `renderScale = 1.0`, grid and selection outline off, the viewport fills
  the whole window (no editor chrome), window sized by `--capture-res WxH` (default
  1920x1080) instead of the editor layout size;
- every `60 / --capture-fps`-th rendered frame (default 30 fps) the viewport render target is
  copied into a readback buffer in a `FrameCapture` render-graph pass; after `endFrame` the app
  waits on the GPU once and encodes `frame_NNNNNN.png` through WIC (32bpp RGBA PNG);
- a bare `--capture-dir <dir> --cinematic <seq>` renders exactly one pass of the sequence
  (`--frames = ceil(duration·60) + 1`), so **a 60-second fly-over renders to a frame sequence**
  with no other arguments;
- at exit it logs `CAPTURE: N PNG frames -> <dir> (WxH, fps, s …)` and writes
  `<dir>/manifest.json` (frames, size, fps, seconds, fixed step, cinematic name).

The PNG is the final post-processed, display-encoded viewport image (8-bit), i.e. exactly what
plays back; the readback `waitIdle` only happens on captured frames, never on the interactive
hot path.

### Authoring / switches

- CLI: `--cinematic <file.json | default>`, `--no-cinematic`, `--capture-dir <dir>`,
  `--capture-fps <N>` (default 30), `--capture-res <WxH>` (default 1920x1080).
- Editor: Render Settings > **Spline Camera Sequencer** (tooltip), bound to
  `RenderSettings::cinematicSequencer` — the same switch the CLI drives. Off (default) = free
  editor camera, zero cost; the game executable never sets it, so the packaged game is
  unaffected. Decision: editor-only feature, so no `AcheronGame` flag (the switch pattern's
  game side is a no-op here); documented instead of faked.
- Authoring file: `Cinematics/flyover60.json` (same keys as `--cinematic default`).

### Cost

The sequencer itself is CPU-only: one Catmull-Rom evaluation (a few dozen flops) plus writing
~8 floats into the environment component per frame — no GPU pass, no per-frame allocation.
Capture mode adds one `FrameCapture` copy pass on captured frames plus the PNG encode and a
GPU wait after `endFrame` (offline only; never on the interactive path).

### Verification

- `run_build.ps1 -ShowWarnings` → `BUILD_OK`, no new warnings in touched files.
- `run_validate.ps1` → `VALIDATE_OK` (self-tests, GBV, packaged game, GpuDrivenDemo).
- Full capture run: `AcheronStudio.exe --phase3-demo --cinematic default --capture-dir
  Tools\logs\cine\flyover60 --capture-fps 30` (no `--frames` needed — capture mode defaults to
  one pass of the 60 s sequence) → **3601 frames in 359.9 s at the fixed 1/60 s step,
  1801 PNG frames** (`frame_000000.png` … `frame_001800.png`) + `manifest.json` (frames 1801,
  30 fps, 60.02 s, fixed step 1/60) + `CAPTURE: 1801 PNG frames -> …` summary, **0 D3D12
  validation errors**. Output size: the window is per-monitor DPI aware, so `--capture-res
  1920x1080` (logical) produced 2560x1494 physical PNGs at 133 % scaling; the manifest records
  the real footprint. GPU during capture at 2560x1494: graphics busy 26.290 ms, async compute
  3.005 ms, frame span 26.407 ms over 3571 steady-state frames (offline mode, vsync off —
  wall time is dominated by the per-captured-frame readback wait + PNG encode, not GPU).
- Frames inspected as PNGs: `Docs/Graphics/img/t164_start.png` (t = 0 s, 9.0 h, wide over the
  pines), `t164_mid.png` (t = 30 s, 14.5 h, low pass over the showcase objects),
  `t164_dusk.png` (t = 60 s, 19.8 h, dusk wide, weather front in, point lights on) — the camera
  path, sun position and weather visibly follow the keys.
- `perf.ps1 -A "--phase3-demo --cinematic default" -B "--phase3-demo --cinematic default
  --no-cinematic" -Frames 300`, 3 rounds — graphics frame span A (sequencer on)
  1.462 / 1.461 / 1.465 ms vs B (`--no-cinematic`) 1.470 / 1.469 / 1.473 ms; busy
  1.418–1.421 vs 1.429–1.433 ms. Delta ≈ −0.005…−0.008 ms, inside the ±5 % run-to-run noise:
  **the sequencer costs nothing measurable on the GPU** (CPU-only sampling, as designed).

### Code map

- `Editor/Cinematic.h` / `Editor/Cinematic.cpp` — key/sample types, JSON loader with
  carry-forward, `defaultFlyover()`, centripetal Catmull-Rom `sample()`.
- `Editor/EditorApp.h` / `.cpp` — `EditorOptions` flags; constructor blocks (capture mode
  setup, sequencer load, default `--frames`); `frame()` sequencer block (camera + sun +
  weather); `buildUi()` fullscreen viewport in capture mode; `renderFrame()` `FrameCapture`
  pass + `waitIdle` + `writeFramePng()`; `run()` `CAPTURE` summary + `manifest.json`;
  `updateCamera()` early-out; `writeImagePngWic()` (WIC PNG encoder).
- `Editor/main.cpp` — the five CLI flags.
- `Editor/EditorPanels.cpp` — Render Settings > Cinematic (T16.4) checkbox + tooltip.
- `Engine/Include/Acheron/Render/WorldRenderer.h` — `RenderSettings::cinematicSequencer`
  (default off).

### Known limitations

- The PNG sequence is the 8-bit display-encoded viewport (post-process output), not an HDR
  master; offline grading from PNGs loses highlight range. An EXR path would need a float
  readback format — noted for T16.5+.
- Capture fps is quantized to 60/N (30, 20, 15, 12, 10 …).
- The sequencer drives viewport 0 only; multi-viewport layouts render the other panes from
  their own cameras.
- Keyed weather is limited to the listed `EnvironmentComponent` fields (cloud coverage /
  density / type, height-fog density / noise, cirrus coverage, exposure EV) — no keyed
  precipitation, lightning or wind heading yet.
- One `waitIdle` per captured frame serializes CPU/GPU; fine offline, would need a fence +
  ring of readback buffers to overlap encode with rendering.
- `--deterministic` freezes the shader clock (T6.2 golden compares); capture mode uses the
  fixed timestep *without* freezing the shader clock, so captures are reproducible in camera
  and sun (both keyframed/off the clock) while ambient animation still moves.

### Continuation notes

- T16.1 (showcase world) should ship its own `Cinematics/*.json` authored against the 4×4 km
  biome; the loader already resolves repo-relative paths.
- Add keyed DoF / motion blur / camera shake and audio cues (T16.3 moment) to the same key
  format; the sample struct is the place to extend.
- Pipe `Tools\logs\cine\<name>\frame_*.png` into an encoder (ffmpeg) for a reviewable mp4.
- If capture throughput matters, replace the per-frame `waitIdle` with a fenced ring of
  readback buffers and encode on a worker thread.

---

## T16.3 — Combat VFX moment

**Status: DONE (2026-12-23), `--combat-demo` builds the repeatable 9.0 s looping
combat sequence in C++ (deterministic with `--deterministic`); switchable via
`RenderSettings::combatVfx`, Render Settings > Combat VFX checkbox, and `--no-combat-vfx` in
both editor and packaged game (off = previous image and cost; zero impact on other scenes).**

![Downswing strike: procedural creature with 1M fur strands and simulated crimson cape lunging forward as the ornate bronze staff carves a fiery golden curved ribbon across the rain-slicked twilight courtyard](Graphics/img/t163_combat_swing.png)

![Slow-motion impact burst: staff finial planted into shattering jagged molten cracks, basalt rock shards suspended mid-air, explosive sparks lighting the wet stone and billowing volumetric smoke in fog](Graphics/img/t163_combat_impact.png)

![Cooling aftermath: razor-sharp volcanic fissures cooling from white-gold to molten amber, bouncing embers resting in rain-rippled puddles, rising volumetric smoke in moonlit mist](Graphics/img/t163_combat_aftermath.png)

### Technique and scene composition

Everything is generated procedurally in C++23 and SM 6.6 HLSL with zero external assets or
third-party libraries, reusing existing engine subsystems throughout:

- **Arena and atmosphere:** Wet moonlit twilight temple courtyard (`timeOfDay = 20.45 h`,
  volumetric height fog + low-lying `Courtyard Ground Mist` `FogVolumeComponent`, T7.7 `Rain`
  wetness, puddles and rain streaks, Filmic tone curve, dark polished basalt floor, octagonal
  ritual curb, 6 carved stone pillars with 4 flickering amber braziers, and an open temple
  colonnade framing the night sky).
- **Actor, weapon and choreography:** The procedural creature (`CreatureGenerator.cpp`: 500k-tri
  SSS skin, refractive golden eyes, 1M simulated fur strands T13.3/T13.4, simulated crimson
  cloth cape T13.5, and fierce `Frown`/`Snarl`/`Blink` morph tracks T13.6) wields a procedural
  2.20 m ornate forged-bronze and glowing-crystal staff (`builtin://mesh/combat_staff` +
  `builtin://mesh/combat_staff_core`) anchored each frame to the `HandR` model-space bone matrix
  (`SkinnedMeshComponent::boneModelMatrices`). A procedural 9.0 s looping animation clip
  (`builtin://anim/creature_staff_strike`, 180 keyframes at 20 Hz) drives stance, coiled wind-up,
  towering overhead apex, accelerating downward slam directly into the ground crater, impact
  brace, and recovery.
- **Particle, lighting and decal layers (T14.1, T14.2, T8.4):**
  - **Staff trail (`Combat Staff Ribbon`):** T14.2 `EmitterStrip` two-point blade ribbon
    (`ribbonBladeLength = 0.44 m`, Hermite+SLERP sub-frame arc subdivision, arc-length UVs)
    tracing a fiery amber-to-crimson crescent behind the swinging staff head.
  - **Staff charge wisps (`Combat Charge Sparks`):** Vortex + 3D curl embers swirling around the
    staff finial during wind-up alongside a dynamic `Combat Staff Light`.
  - **Ground shockwave dust (`Combat Shockwave Dust`):** Fast radial outward burst of T14.1/T14.2
    lit 8×8 motion-vector flipbook dust skimming the wet stone and splatting into the froxel fog.
  - **Bouncing stone debris (`Combat Stone Shards`):** 44 procedural jagged faceted basalt rock
    chunks (`builtin://mesh/combat_rock_shard`) launched via GPU `ExecuteIndirect` mesh particles
    with 3D spin and previous-frame reversed-Z GPU depth-buffer collisions (`bounce = 0.46`).
  - **Sparks, particle lights & sub-emitters (`Combat Impact Sparks` → `Combat Bounce Embers`):**
    200 fine molten `ParticleTrail` sparks with GPU depth collisions, localized GPU top-N
    particle lights (`lightRange = 2.6 m` so bouncing sparks pool golden reflections on wet stone
    without flooding distant clusters or the 1M-strand fur shader), and `OnCollision` GPU event
    spawning into `Combat Bounce Embers`.
  - **Volumetric lit smoke (`Combat Impact Smoke`):** Dark-ash billowing 8×8 motion-vector
    flipbook smoke plume with vortex swirl, 3D curl turbulence, self-shadowing (`1.25`), and
    fixed-point froxel fog coupling (`fogDensity = 1.65`) catching warm under-light from the
    crater and flash.
  - **Impact flash (`Combat Impact Flash`):** Normal `Point` light budgeted by the engine's
    clustered/ReSTIR lighting surging at impact (`intensity = 46`, `range = 22 m`) and decaying
    smoothly into a warm pulsing crater ember glow.
  - **Cooling scorch crater (`Combat Scorch Decal`):** General-purpose `DecalPattern::RadialCracks`
    extension to T8.4 deferred decals (packed into bit 3 of `Decal::params.w`; zero cost and
    bit-identical when `DecalPattern::Round`, the default). Evaluates jagged domain-warped radial
    + branching + concentric fissures, ragged dark charred soot, compute-safe analytical crater
    bevel RNM normals, and a white-hot inner filament core that cools over 4.9 s from gold-orange
    through molten red to dark charred basalt. Works identically on visibility-buffer and
    `--forward`.
- **Camera, shake, slow-motion and post-processing:**
  - **Trauma camera shake (`CameraShakeComponent` / `CameraShake.{h,cpp}`):** Reusable
    deterministic trauma-based shake following Squirrel Eiserloh (*"Math for Game Programmers:
    Juicing Your Cameras With Math"*, GDC 2016). Trauma in `[0, 1]` decays linearly while shake
    scales quadratically (`trauma²`), sampling 6 independent C2 quintic 2-octave smooth noise
    channels for camera-local pitch, yaw, roll and small XYZ translation offsets.
  - **Slow-motion time scale (`Scene::timeScale`):** At impact, `timeScale` drops to `0.24×` for
    `0.42 s` real time and eases back to `1.0×` over `0.40 s`. Animation, physics, GPU particles,
    ribbons, cloth simulation and fur simulation all receive `simDt = realDt * timeScale` in
    lockstep while camera shake ticks at real time for snappy impact punch.
  - **Spline camera, DoF & motion blur:** Reuses T16.4 `CinematicSequence` (7 centripetal
    Catmull-Rom keys with keyframed `focusDistance` and `fStop` for 37-tap T14.4 bokeh DoF) and
    T14.3 180° motion blur (unless `--no-motion-blur`, `--no-combat-vfx`, or `--preset low`).
- **Warm-up / zero impact hitch:** All 7 emitters, the scorch decal (opacity 0), the impact
  flash light (intensity 0), DoF, and motion blur are created and initialized on frame 0 so
  every GPU buffer and PSO is resident before `"staff_impact"` fires.

### Gameplay triggering and reuse in games

Games and scripts reuse the exact same trigger pipeline without touching renderer code:

1. **Animation events (`AnimClipAsset::events` → `SkinnedMeshComponent::firedEvents`):**
   Author timestamped `AnimEvent{ time, name, value }` entries on any `AnimClipAsset` (the combat
   clip declares `1.65 s "charge_start"`, `2.30 s "trail_start"`, `3.55 s "staff_impact" (0.92)`,
   `3.82 s "trail_end"`). `anim::updateSceneAnimations` detects every event crossed during the
   frame (including looping wrap-around) and populates `SkinnedMeshComponent::firedEvents`.
2. **AcheronScript bindings (`ScriptRuntime.cpp`):** Any entity script in Editor Play mode or a
   packaged game (`AcheronPlayer.exe`) can react to animation events or gameplay hits directly:
   ```text
   if (hasAnimEvent("trail_start"))  { setEmitterPlaying("Combat Staff Ribbon", true); }
   if (hasAnimEvent("staff_impact")) {
       addCameraShake(0.90);
       setTimeScale(0.24);
       emitBurstAt("Combat Impact Sparks", 200);
       emitBurstAt("Combat Impact Smoke", 56);
       emitBurstAt("Combat Stone Shards", 44);
       setLightIntensity("Combat Impact Flash", 46.0);
       setDecalEmissive("Combat Scorch Decal", 12.0);
   }
   if (hasAnimEvent("trail_end"))    { setEmitterPlaying("Combat Staff Ribbon", false); }
   ```
3. **C++ / Packaged Game (`CameraShake.h`, `Runtime/GameMain.cpp`):** Attach a
   `CameraShakeComponent` to the primary camera entity; call
   `world::triggerSceneCameraShake(scene, trauma)` from C++ or `addCameraShake(trauma)` from
   script. Both `EditorApp` and `AcheronPlayer` step `world::updateSceneCameraShakes(scene, dt)`,
   apply `world::applyCameraShake` to `RenderView`, and scale simulation dt by `scene.timeScale()`.

### Passes and costs

RTX 4070 Laptop, `--combat-demo --deterministic --viewport-size 2560,1440 --render-scale 0.67`
(1715×965 render, 360 frames covering stance, ribbon swing, impact burst, slow-mo sparks/smoke/debris
and cooling cracks, 330 steady-state frames):

| Pass | Combat VFX ON | `--no-combat-vfx` | Delta |
|---|---:|---:|---:|
| `GPU Particles Sim` (7 emitters, collisions, curl, vortex, events, trails) | 0.049 ms | *(skipped)* | +0.049 ms |
| `GPU Particle Lights` (top-N selection) | 0.014 ms | *(skipped)* | +0.014 ms |
| `GPU Particles Fog Splat` (smoke + shockwave into froxels) | 0.055 ms | *(skipped)* | +0.055 ms |
| `Decal Clusters` (cracked scorch crater) | 0.042 ms | *(skipped)* | +0.042 ms |
| `Material Resolve` (cracked scorch decal + localized spark/flash lights) | 2.646 ms | 2.453 ms | +0.193 ms |
| `Particle PrevDepth Copy` (`R32_FLOAT` copy for depth collisions) | 0.016 ms | *(skipped)* | +0.016 ms |
| `GPU Particles Mesh` (`DrawIndexedIndirect` basalt shards) | 0.041 ms | *(skipped)* | +0.041 ms |
| `GPU Particles Render` (staff ribbon, spark trails, embers, dust, smoke) | 0.313 ms | *(skipped)* | +0.313 ms |
| `Depth of Field` (6 passes, 37-tap hexagonal bokeh) | 0.671 ms | *(skipped)* | +0.671 ms |
| `Motion Blur` (4 passes, 180° shutter) | 0.310 ms | *(skipped)* | +0.310 ms |
| **Direct VFX pass total** | **1.704 ms** | — | *(budget ≤ 2.00 ms)* |

A/B frame timing (`Tools\dev\perf.ps1`, 360 frames, 3 alternating rounds, 2560×1440 output,
`--render-scale 0.67`, `--combat-demo --deterministic` vs `--no-combat-vfx`):

| Round | A (Combat VFX ON) | B (`--no-combat-vfx`) | Delta (span) |
|---|---|---|---|
| Round 1 | 11.806 ms (busy 11.768, async 0.890) | 9.830 ms (busy 9.800, async 0.799) | +1.976 ms |
| Round 2 | 11.125 ms (busy 11.087, async 0.779) | 9.648 ms (busy 9.614, async 0.820) | +1.477 ms |
| Round 3 | 11.091 ms (busy 11.051, async 0.792) | 9.109 ms (busy 9.076, async 0.776) | +1.982 ms |
| **Average** | **11.341 ms** | **9.529 ms** | **+1.812 ms** |

Measured again on the finished stack (2026-12-23, `--deterministic`): 10.30 against 8.94 ms, +1.37 ms.

*(Optimization note: initial profiling measured `+2.22 ms` due to `5.8 m` spark light ranges
flooding every light cluster across the 1M-strand fur shader and 3× redundant fBm calls in
`ApplyDecalList`; tightening spark `lightRange` to `2.6 m`, early-outing zero-opacity decals,
and switching cracked decal normals to an analytical compute-safe bevel cut `Material Resolve`
overhead by `1.20 ms` and brought all 3 rounds under the `2.0 ms` budget.)*

### Authoring, switches and CLI

- **Editor:** File > **Load Combat VFX Demo** (`--combat-demo`); Render Settings > **Combat VFX**
  checkbox with tooltip (`RenderSettings::combatVfx`, default `true`).
- **Components (Inspector, `.achscene` JSON, prefabs, undo):**
  - **Camera Shake** (`CameraShakeComponent`): `trauma`, `decayRate`, `maxPitchDeg`, `maxYawDeg`,
    `maxRollDeg`, `maxOffset`, `frequency`, `seed`, `enabled`.
  - **Deferred Decal** (`DecalComponent`): appended `pattern` (`Round` default | `Radial Cracks`).
- **CLI (Editor & Packaged Game `AcheronPlayer.exe`):**
  - `--combat-demo` (editor): loads the deterministic 9.0 s looping combat VFX showcase.
  - `--no-combat-vfx` (editor & packaged game): disables combat VFX showcase layers, cracked
    scorch decal shading and trauma camera shake (off = previous image and cost).

### Code map

- `Engine/Include/Acheron/World/CameraShake.h`, `Engine/Source/World/CameraShake.cpp`: reusable
  trauma-based deterministic camera shake + `checkCameraShake()` self-test.
- `Engine/Include/Acheron/World/Components.h`, `Engine/Source/World/Scene.cpp`,
  `Engine/Include/Acheron/World/Scene.h`: `CameraShakeComponent`, `DecalPattern::RadialCracks`,
  `SkinnedMeshComponent::boneModelMatrices` / `firedEvents`, `Scene::timeScale`.
- `Engine/Include/Acheron/Content/Phase3Assets.h`, `Engine/Source/Anim/AnimSystem.cpp`:
  `AnimEvent` on `AnimClipAsset`, event crossing detection (including looping clips) and
  `boneModelMatrices` output.
- `Engine/Source/Script/ScriptRuntime.cpp`: `addCameraShake`, `setTimeScale`, `emitBurstAt`,
  `setEmitterPlaying`, `setLightIntensity`, `setDecalEmissive`, `hasAnimEvent`.
- `Shaders/World/Shading.hlsli`, `Engine/Source/Render/WorldRenderer.{h,cpp}`:
  `RenderSettings::combatVfx`, bit 3 flag packing for `DecalPattern::RadialCracks`, and
  `EvalScorchCracks` + compute-safe analytical bevel normals in `ApplyDecalList`.
- `Editor/CombatDemo.{h,cpp}`: procedural courtyard, ornate bronze/crystal staff, rock shard
  mesh, 9.0 s combat strike clip with `AnimEvent`s, looping spline camera + DoF, slow-motion
  controller, VFX choreography, and `CombatDemo::runSelfTest()`.
- `Editor/EditorApp.{h,cpp}`, `Editor/EditorPanels.cpp`, `Editor/main.cpp`,
  `Runtime/GameMain.cpp`: `--combat-demo`, `--no-combat-vfx`, camera shake & time-scale wiring,
  UI checkbox/tooltip, menu item, telemetry, and `--selftest` integration.

### Verification

- **Build:** `Tools\dev\run_build.ps1 -ShowWarnings` → `BUILD_OK`, 0 new warnings in touched files.
- **Self-test & D3D12 Debug Layer (0 validation errors on every run):**
  - `--selftest --frames 40 --debug`: `T16.3: combat VFX camera shake, staff/shard meshes, AnimEvents and spline ok`, `Self test PASSED (0 failure(s))`, `valErr=0`.
  - `--combat-demo --deterministic --viewport-size 2560,1440 --render-scale 0.67 --frames 360 --debug` (ON & `--no-combat-vfx`): `valErr=0`; `0` PSOs compiled after frame 10; `0` CPU hitches > 33 ms after initial frames 0–3 (`p99 = 18.44 ms`, zero hitch on `"staff_impact"` at frame 213).
  - `--combat-demo --deterministic --preset high --frames 260 --debug` and `--preset low --frames 260 --debug`: both `valErr=0`.
  - `--combat-demo --deterministic --forward --frames 260 --debug`: `valErr=0` (visual impact frame inspected; cracked scorch decal, ribbon, shards, sparks, smoke, DoF and motion blur all active; fur omitted on forward per T13.3).
  - Packaged game binary (`AcheronPlayer.exe`) built cleanly with `CameraShake`, `timeScale`, and `--no-combat-vfx` support; full `run_validate.ps1` (including GBV and packaged game smoke test) deferred to lead merge gate per unattended contract.
- **Visual inspection:** Captured 3 full 54-frame sequences (`--capture-fps 6`, every 10 frames over 9.0 s) plus `--no-combat-vfx` and `--forward`; inspected frames across stance, wind-up, overhead apex, downswing ribbon arc, slow-mo impact flash, bouncing sparks/shards, volumetric smoke, cooling scorch cracks, and recovery. Polished away editor icons in capture mode, rainbow lens-flare ghosts, exposure blowout, rain-occlusion roughness contrast under feet/staff, flat background wall, spark thickness, and staff slam pitch.
- **Existing-scene parity (golden images untouched):** `--phase3-demo --deterministic` ON vs `--no-combat-vfx` → `IMAGE COMPARE: PSNR 86.84 dB, bad 0.000% (tolerance 0.00%) -> ok`.

### Known limitations

- **Forward path omits fur strands:** Per T13.3, strand fur runs on the visibility-buffer path only; `--combat-demo --forward` renders the creature's SSS skin, simulated cloth cape, staff, cracked decal, particles, DoF and motion blur cleanly without fur strands.
- **Single-hand staff slam pose:** Left-hand Two-Bone IK was replaced with an authored martial counterbalance arm pose in the procedural clip to avoid forearm twisting across the torso during the wide overhead swing.
- **Rain occlusion texel footprint:** Very small dry spots beneath the creature's feet (`0.125 m` rain occlusion texels) remain faintly visible in `--no-combat-vfx` when direct reflections hit the wet floor at grazing angles, though reduced by matching courtyard basalt roughness (`0.16`) to the surrounding wet stone.

### Continuation notes

- Author spatial audio impact/whoosh/crackle cues triggered on the same `"trail_start"` and `"staff_impact"` `AnimEvent`s when showcase sound design is added.
- Drop the procedural courtyard props and `CombatDemo` choreography directly into the T16.1/T16.2 open-world showcase clearing once those steps land.

## T16.2 — Hero character

The furry creature of Phase 13 (strands, skin, eyes, cape) as a character to play: it walks, runs, sprints, jumps and turns, and a
camera follows it. In the editor: **Create > Hero (Playable)**, then Play. In a packaged game the mouse belongs to the camera
until Esc opens the menu.

| Key | |
|---|---|
| W A S D | run, 4.4 m/s |
| Shift / Ctrl | sprint 7.3 m/s / walk 1.6 m/s |
| Space | jump, 1.1 m |
| Mouse (editor: right button held) | look around |
| Wheel | distance of the camera, 1.6 to 9 m |

![In the packaged game](Graphics/img/t162_forest.png)
![Walk, run, jump, sprint; no cape, for the legs](Graphics/img/t162_gait.png)

### Movement (`World/Hero.cpp`)

There is no motion capture data for this creature. So the motion-matching database of
v15 has nothing to search in and was not ported. The gait is computed instead:

- **Phase from distance.** A cycle (two steps) has a length for every speed (1.25 m walking, 2.75 m running, 3.75 m sprinting); the
  phase moves on by the distance the character really covered. Turning on the spot is walked with small steps.
- **Feet.** While a foot stands, its place and direction in the world are kept, however the body turns or brakes over it. It lands on the
  heel, rolls, and leaves from the ball. The swing is a Hermite curve that starts and ends with the speed of the ground.
  The legs are solved with the two-bone IK of `anim::solveTwoBoneIK`.
- **Ground.** Each foot looks for its own height (terrain or the top of a collider, up to 40 cm away) and tilts with the slope; the hips sink
  as far as the lower leg needs.
- **Body.** It leans into speed, acceleration and turns, the shoulders turn against the hips, elbows bend with the speed, the tail lags behind, a
  spring takes up a landing. The idle clip (breathing, blinking) lies below everything. Head and eyes follow the camera.
- The pose goes to `SkinnedMeshComponent::givenPose`; all parts of the character share it.

The character controller moves in every frame now. With the fixed step of 1/60 s it stood still in more than half of the frames at
144 fps, and a jump pressed in one of those was lost. New fields: Walk Speed, Acceleration, Turn Speed (0 turns at once, as before).
Characters stay on the ground downhill and down steps.

### Camera (`HeroCamera`)

A spring arm: five rays the size of the near plane; it shortens at once and relaxes slowly. It never goes below the ground, opens from 55 to
64 degrees in a sprint, and comes round behind the character when the mouse rests. Plants nearer than 80 % of the arm dissolve
(`RenderView::foliageNearFade`): they use the cross-fade list of the impostors, keep their shadows, and cost nothing when no such camera is on.

### Trees are solid

The biome's trees are placed by the GPU and had no collision. `BiomeSystem::publishTrunks` now hands the trunks within 24 m to the scene
(`Scene::trunks`, upright cylinders; the radius comes from the bark at knee to chest height). Characters and rays meet them.

### Found on the way: packaged forests

Nobody had looked at a packaged forest before. Two bugs, both older than this step:

- `--package` ran before the first frame, when the trees were not registered: they were saved without a name and **missing in the game**.
- The cooked mesh had lost the mark that a mesh is a tree, and its own levels of detail. In the game **whole trees bent like grass**.
  `.achmesh` version 2 has a flag for it now; trees get no cluster hierarchy (leaves cannot be simplified). Package again to get both fixes.

### Cost

RTX 4070 Laptop, 2560x1440 at 67 %, High, the forest with grass (`--hero-demo`, 900 frames of the route):

| | GPU frame |
|---|---|
| Hero running, three runs | 14.11, 14.15, 14.07 ms |
| The same place without a hero, camera standing | 10.98 ms |

About 3.1 ms for the hero and the moving camera together, right at the budget of 14 ms and a hair above it. The largest pass is Material Resolve
(about 4 ms; T19.1). The CPU needs 0.07 to 0.09 ms for all animation. In the packaged game (1280x720 window) it runs at 77 fps with the debug layer on.

### Verification

- Self-tests: at 1.6, 4.4 and 7.3 m/s a standing foot slides less than 6 % of the speed, no leg is too short, a jump lands, the camera stays out
  of a wall behind the character; a cooked tree keeps its wind and its levels.
- `--hero-demo` runs a route (walk, run, jump, sprint, jump, stop, turn) in measured runs; `--hero-auto` does it in a window.
  `--hero-view yaw,pitch,distance[,1]` looks from a fixed side (1: no cape). No errors in the debug layer or in GPU validation.

### Known limitations

- The route of the demo walks through bushes and low branches; only trunks are solid.
- No attack, climbing or swimming. Hands do not reach for anything.
- The dissolving plants exist on the meshlet path only, not with `--forward`, and show a fine grain while they fade.
- Trunks are known around the camera. A character more than 24 m away walks through trees.
- glTF characters with other bone names need a rig of their own (`rigOf`).
