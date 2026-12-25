# Acheron Engine — Phase 3 (World & Simulation)

Phase 3 expands Acheron Engine and Acheron Studio from a GPU-driven rendering foundation into a complete world, simulation, authoring, cooking, and standalone game-packaging platform — built strictly from scratch in C++23 with zero third-party dependencies (only Win32, DirectX 12, DXGI, DXC, WIC, and XAudio2/X3DAudio).

All new subsystems follow the established layered architecture (`AcheronFoundation` -> `AcheronGfx` -> `AcheronRuntime` -> `AcheronStudio` / `AcheronPlayer`), use `acheron::reflect::TypeBuilder<T>` for automatic Inspector/JSON/Prefab/Undo support, and integrate directly into `acheron::gfx::RenderGraph` and the SM 6.6 bindless root signature.

---

## Implemented Subsystems (All 14 Phase 3 Deliverables)

| # | Deliverable | Core Files | Key Capabilities |
|---|---|---|---|
| 1 | **DDGI & RT Reflections (DXR 1.1)** | `Engine/*/Render/RaytracingWorld.*`, `Shaders/World/DdgiCommon.hlsli`, `Ddgi.hlsl`, `RtReflections.hlsl`, `Shading.hlsli` | Per-mesh static & dynamic skinned BLAS cache, per-frame TLAS in `RenderGraph` (`RGAccess::AccelerationStructure`), 12x6x12 (864 probes) inline `RayQuery` DDGI volume with octahedral irradiance (8x8+border) & Chebyshev visibility (16x16+border) multi-bounce atlases, GGX importance-sampled RT specular reflections with 3x3 edge-stopping bilateral denoise, terrain splat albedo decoding in ray hits, debug views (`DdgiIrradiance`, `RtReflections`), optional probe sphere overlay. |
| 2 | **Skeletal Animation, Blend Spaces & IK** | `Engine/*/Anim/AnimSystem.*`, `Shaders/World/Skinning.hlsl`, `Engine/Source/Content/GltfImporter.cpp` | `SkeletonAsset`, `AnimClipAsset`, `BlendSpace1D`, `BlendSpace2D`, `AnimGraphInstance` state machine with conditional crossfading, analytical Two-Bone IK with pole vector, iterative multi-bone FABRIK IK, GPU compute skinning directly into dynamic slices of `GeometryPool.Vertices` (feeding Meshlets, VSM, and DXR BLAS seamlessly), glTF 2.0 `skins` + `animations` import, built-in 12-bone articulated humanoid mannequin (`idle`, `walk`, `run`, `wave`). |
| 3 | **Physics (Rigid Bodies & Character Controller)** | `Engine/*/Physics/SimPhysics.*` | Fixed-timestep (60 Hz) dynamics with sweep-and-prune AABB broadphase (sorted on the axis of greatest spread), Sphere / Box (15-axis OBB SAT) / Capsule / Terrain narrowphase, 8-iteration sequential impulse solver (angular inertia tensor, Coulomb friction, restitution, Baumgarte stabilization, body sleeping), swept-capsule Character Controller (WASD, sprint, jump, coyote time, step-up, slope limit, dynamic body push, auto-drives `SkinnedMeshComponent::speedParam`), collision events, and analytic raycasting. |
| 4 | **3D Spatial Audio** | `Engine/*/Audio/SpatialAudio.*` | XAudio2 + X3DAudio 3D panning, inverse-distance rolloff, Doppler shift, physics-raycast low-pass occlusion filter (~750 Hz cutoff when blocked), RIFF/WAV decoder (8/16/24-bit PCM + float32), procedural sound synthesizers (`campfire`, `chime`, `footstep`, `impact`, `wind`), one-shot playback on physics impacts, silent fallback when headless/muted. |
| 5 | **Scripting Runtime (AcheronScript)** | `Engine/*/Script/ScriptRuntime.*` | Zero-dependency lexer, recursive-descent parser, AST evaluator with step-budget safety guard, persistent per-entity VM state (`var`, `fn`, `if/else`, `while`, `for`, `return`, `vec3` math), lifecycle callbacks (`onStart()`, `onUpdate(dt)`, `onCollision(other, speed)`), full engine bindings (transform, physics forces/impulses/raycast, input, audio, anim params, particle bursts, `spawnPrefab`), `.achs` disk hot-reload, built-in scripts (`orbit`, `bouncer`, `beacon`). |
| 6 | **World Partition & Streaming** (replaced by T25.4, `Docs/Gameplay/Phase25.md`) | `Engine/*/World/WorldPartition.*` | Uniform 2D XZ spatial grid (`cellSize`, `loadRadius`, `hlodRadius`), `StreamingSourceComponent` & `WorldPartitionTagComponent`, automatic per-cell HLOD proxy generation, async `JobSystem` cell parsing/streaming (`Unloaded` <-> `Loading` <-> `Loaded` <-> `Hlod`), optional `.achcell` disk backing, color-coded 3D grid overlay in Studio. |
| 7 | **Terrain** | `Engine/*/World/Terrain.*`, `Shaders/World/Shading.hlsli` | Chunked heightfield (`N x N` spatial chunks with meshlets & frustum culling), 4-layer RGBA splatmap PBR shader (Grass / Rock / Dirt / Snow + slope rock blend), interactive viewport sculpt/paint brushes (Raise, Lower, Smooth, Flatten, Noise, Paint 4 layers) with live 3D brush ring and in-place vertex/meshlet updates, exact height/normal/raycast queries shared with Physics & Foliage. |
| 8 | **Foliage** | `Engine/*/World/Foliage.*`, `Shaders/World/WorldShared.hlsli` | Procedural botanical meshes (`grass_clump`, `pine_tree`, `bush`, `boulder`), deterministic height/slope-masked terrain scatter, interactive foliage brush painting, GPU-driven distance culling, vertex shader/meshlet wind sway (`ApplyFoliageWind`). |
| 9 | **GPU Particle System** | `Engine/*/Render/ParticleSystem.*`, `Shaders/World/Particles.hlsl` | 100% GPU compute emission/bursts, gravity, drag, 3D curl-noise turbulence, alive-list compaction, `ExecuteIndirect` soft-depth-faded HDR billboard rendering (additive & premultiplied alpha) composited into HDR `SceneColor` prior to TAA & Bloom. |
| 10 | **Node-Based Material Editor** | `Engine/*/Content/MaterialGraph.*`, `Editor/EditorNodeGraphPanel.cpp`, `Shaders/World/Meshlet.hlsl`, `Shading.hlsli` | 22 node types (PBR Output, constants, UV, Time, WorldPos/Normal, ViewDir, TextureSample, math, Fresnel, Checker, Noise2D, Split/Combine), topological HLSL SM 6.6 generator with cycle detection, in-memory DXC compilation (`ShaderDesc::source`) cached by HLSL content hash, live indirect Material Binning permutations (up to 64 custom graph bins per frame), interactive pannable/zoomable `AcheronUI` node canvas with cubic Bezier wires & HLSL preview, 4 built-in presets (`Animated Plasma`, `Fresnel Hologram`, `Procedural Marble`, `Checker Glow`). |
| 11 | **Multi-Viewport** | `Engine/*/Render/WorldRenderer.*`, `Editor/EditorApp.*`, `Editor/EditorPanels.cpp` | `Single` (1x), `Split2` (2-pane), and `Quad4` (4-pane: Perspective, Top, Front, Right orthographic) layouts with independent per-viewport TAA history, exposure, occlusion state, pick readback, ortho pan/zoom, gizmos, and drag-drop. Primary viewport runs shared scene/VSM/DDGI work once per frame. |
| 12 | **Prefabs** | `Engine/*/World/Prefab.*` | `.achprefab` v1 JSON hierarchy format, `createPrefabFromEntity`, `instantiatePrefab` (fresh UUIDs + `PrefabComponent`), `applyPrefabOverrides` (propagates changes to all sibling instances while preserving root transforms), `revertPrefabInstance`, `unpackPrefab`, Outliner context menu, Content Browser drag-and-drop into viewport, built-in `Torch Pillar` and `Physics Crate` prefabs. |
| 13 | **Cooked Asset Pipeline** | `Engine/*/Content/AssetCooker.*` | Binary `.achmesh` format (vertices, indices, optional skin weights, bounds) and `.achpak` v1 archive (`magic = 'APAK'`, TOC + payloads for cooked meshes, skeletons, anim clips, 16-bit PCM audio, scripts, prefabs, material graphs, materials, and startup scene). |
| 14 | **Packaged Game Builds & Standalone Player** | `Engine/*/Content/GamePackager.*`, `Runtime/GameMain.cpp` | `AcheronPlayer` standalone executable linking only `AcheronRuntime` (zero editor UI/gizmos), boots directly from `game.json` + `Data/game.achpak` into full Play mode. Studio **File -> Package Standalone Game...** (or CLI `--package <dir>`) cooks `Data/game.achpak`, writes `game.json`, and stages `<GameName>.exe`, `Shaders/`, DXC, and optional Agility SDK runtime. |

---

## Verified Measurements (NVIDIA GeForce RTX 4070 Laptop GPU, D3D12 Debug Layer ON)

All 6 verification stages pass with **0 MSVC `/W4` warnings**, **0 D3D12 validation errors**, and **0 GPU-Based Validation errors**:

| Verification Stage | Command | Result | Measured GPU / FPS |
|---|---|---|---|
| **1. Comprehensive Self-Test (25 checks)** | `AcheronStudio.exe --frames 90 --debug --selftest` | **25/25 PASSED (0 failures), 0 D3D12 errors** | 1.065 ms GPU gfx, 248.7 FPS avg |
| **2. Phase 3 Showcase + Material Graph + Packager** | `AcheronStudio.exe --frames 120 --debug --phase3-demo --matgraph-tab --package Tools/logs/PackagedDemo --screenshot Tools/logs/phase3_demo.bmp` | **0 D3D12 errors**, cooked `.achpak` (1.18 MiB, 29 entries) in 2.9 ms, packaged 18.07 MiB standalone build | 1.063 ms GPU gfx, 300.0 FPS avg (`GPU Skinning 0.009 ms`, `RT AS 0.184 ms`, `DDGI 0.134 ms`, `RT Refl 0.046 ms`, `Material Resolve (17 bins + 4 custom graphs) 0.212 ms`, `GPU Particles 0.032 ms`) |
| **3. Multi-Viewport Quad (4-Pane) on Phase 3 Showcase** | `AcheronStudio.exe --frames 60 --debug --viewports 4 --phase3-demo --screenshot Tools/logs/phase3_quad.bmp` | **0 D3D12 errors** | 1.462 ms GPU gfx, 244.4 FPS avg |
| **4. D3D12 GPU-Based Validation** | `AcheronStudio.exe --frames 20 --gpu-validation --phase3-demo` | **0 D3D12 GPU validation errors** | 3.822 ms GPU gfx (with GBV instrumentation) |
| **5. Phase 1 Regression Check** | `GpuDrivenDemo.exe --frames 30 --debug` | **0 D3D12 errors** | 0.178 ms GPU gfx, 220.9 FPS avg |
| **6. Packaged Standalone Game Execution** | `Tools/logs/PackagedDemo/AcheronGame.exe --frames 90 --debug --screenshot Tools/logs/phase3_packaged.bmp` | Mounted `Data/game.achpak` (29 entries, 24 entities), **0 warnings, 0 D3D12 errors** | 2.908 ms GPU gfx (full 1600x900 standalone window) |

---

## Review Fixes (December 10, 2026)

Fixes made after the Phase 3 review. Every run below finished with **0 D3D12 validation errors**, including GPU-based validation. The self-test passes on the default scene (28 checks). On `--phase3-demo` it also passes: 21 checks, with the 7 checks that need default-scene entities skipped.

| Area | Problem | Fix |
|---|---|---|
| Scripting | `fn f(n) { return f(n + 1); }` or very deep nesting overflowed the native stack | Call depth limit (64) with a clear script error, and a parser nesting limit (200). New self-test: *AcheronScript recursion & nesting limits* |
| RT coverage | The TLAS held only the first 2,048 instances | The budget is now 65,536. Above it, the nearest instances are kept and a warning is logged once. The 10k-object scene traces all 10,016 instances |
| RT cost | TLAS was rebuilt every frame | Unchanged scene: build skipped. Moved instances or refitted skinned BLASes: in-place refit (`PERFORM_UPDATE`), with a full rebuild every 240 refits or when the instance set changes. The summary log shows builds, refits and skips |
| DDGI cost | All 864 probes were traced and blended every frame | Full rate for 30 frames after a reset or instance-set change, then round-robin: 1/4 of the probes per frame (interleaved stride), via push constants in `Ddgi.hlsl` |
| Culling | `World Culling` declared a read of the vertex pool, so it waited for skinning and the AS build | Dependency removed (`Cull.hlsl` uses only instance spheres) |
| Binning | Material binning was forced on whenever any graph material existed in the project | Forced only when a drawn instance uses a graph material |
| Physics | O(n²) pair loop | Sweep-and-prune on the axis of greatest variance. Pairs keep lower-index-first order, so normals are unchanged |
| Cooker / pak | Counts read from the file were trusted before `resize` | Each count is checked against the bytes left in the file before allocating. TOC size/offset overflow, entry count and entry ranges are validated |
| Material graph | Input and output pin labels overlapped | Node width fits the widest input label plus the widest output label. Rows are never shorter than a text line |
| Self-test | Crashed (null transform) when run on a scene without the default entities | Default-scene checks are skipped with a log line when those entities are absent |
| Build | Parallel post-build `Shaders` copies into the shared output folder could fail | Link steps share a one-slot Ninja job pool (`acheron_stage`) |

New CLI switch: `--no-rt` (disables DDGI and RT reflections, for A/B timing).

### Timings (RTX 4070 Laptop, 798x491 render, GPU gfx ms)

| Scene | Before Phase 3 | Phase 3 as submitted | After fixes | After fixes, `--no-rt` |
|---|---|---|---|---|
| Default scene | 0.457 | 0.787 | 0.570 | 0.408 |
| 10k objects, default camera | 0.571 | 1.024 | 0.730 | 0.598 |
| 10k objects, top view | 1.367 | 1.701 | 1.49-1.62 | 1.350 |
| 10k objects, no LOD | 2.744 | 2.956 | 2.728 | - |
| Streaming gallery | 0.398 | 0.685 | 0.462 | 0.376 |
| Phase 3 demo (400 frames) | - | 1.106 | 0.894 | - |

In static scenes, ray tracing (DDGI at 216 probes/frame plus RT reflections) now costs about 0.13-0.16 ms. `World Culling` measures about 0.14 ms at 10k instances with or without ray tracing. That points to frame-start work landing in its timestamp, not to the acceleration structures.

