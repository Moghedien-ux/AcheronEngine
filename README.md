# Acheron Engine 12.0 — General-Purpose DirectX 12 Open-World, DXR 1.1 & Multi-Style AAA Engine

**Acheron Engine 12.0** is a general-purpose C++23 / DirectX 12 Deferred + Hardware Raytracing (DXR 1.1) 3D game engine and authoring suite built from scratch with a **GPU-Driven `ExecuteIndirect` + 5-Mip Hi-Z Occlusion Culling Pipeline**, **Dimensional Volumetric Clouds + Live Cloud Shadows + Aerial Perspective**, **Spectral 8-Wave Gerstner Ocean + Archimedes Buoyancy Physics**, **Coherent 2D Advected Wind Field (`WindField.hlsl`)**, **Procedural Rule-Based Biome Scattering (`BiomeScatterSystem`)**, **Multi-Part Detachable Damage & Weak-Point Raycasting**, **Motion Matching + Head/Neck Look-At IK + Morph Target Blendshape Driving**, a **100% Native DirectX 12 GPU SDF Studio UI (`AcheronUI`)**, **Per-Material Multi-Style `ShadingModel` Architecture**, a **Virtual-Geometry Content Cook Toolchain (`MeshOptimizer`, `ContentCooker`, `LightmapBaker`, `OcclusionBaker`, `TextureStreaming`)**, **Frame-Graph / GPU Profiler (`FrameProfiler`)**, **Shader Permutation Pipeline Cache (`ShaderPermutationDB`)**, and a strictly decoupled **`AcheronCore` library vs. External Sample Game Modules (`Sandbox/Samples/`)** architecture.

---

## Clean General-Purpose Architecture

- **`AcheronCore.lib` (`Engine/`)**: 100% genre-agnostic core engine containing the DirectX 12 renderer, DXR 1.1 acceleration/raytracing pipeline, multi-ShadingModel deferred lighting, automatic GPU instancing, ECS, physics + triangle-mesh BVH, animation/IK, audio, WinSock2 UDP networking, open-world cell streaming, Prism node shader graphs, Conduit visual scripting, AcheronScript VM, `RealmTemplateRegistry`, and the native DX12 Studio UI. Zero game-specific HUDs, weapons, or genre logic live inside `AcheronCore`.
- **External Sample Games (`Sandbox/Samples/` & `Sandbox/GameClasses/`)**: Genre-specific gameplay modules (Action/Expedition, Survival Horror, Tactical Arena, Photorealistic Cavern, and Stylized Open-World Action-RPG) subclass `Avatar` and `RealmDirective`, draw their own custom Play Mode HUD via `RealmDirective::onDrawGameHud`, and register themselves into `RealmTemplateRegistry`.

---

## Key Capabilities

### Multi-Style DirectX 12 Rendering & Ultra-Efficient GPU Architecture
- **GPU-Driven Hi-Z Occlusion & `ExecuteIndirect` (`HiZPyramid.hlsl`, `GpuCullIndirect.hlsl`)**:
  - Builds a 5-mip conservative MAX-depth Hi-Z pyramid every frame (`CSBuildMip0`, `CSDownsample`) and dispatches compute frustum + Hi-Z occlusion tests writing directly to `D3D12_DRAW_INDEXED_ARGUMENTS` and atomic telemetry counters for hardware `ExecuteIndirect` rendering.
- **Dimensional Volumetric Clouds, Live Cloud Shadows & Aerial Perspective (`VolumetricClouds.hlsl`, `SkyAtmosphere.hlsl`, `DeferredLighting.hlsl`)**:
  - Evaluates altitude-sculpted Perlin-Worley FBM clouds with Beer-Powder multiple scattering, dual-lobe Henyey-Greenstein silver lining, high-altitude cirrus, `2x2` temporal checkerboard reprojection, and a synchronized `256x256` world Cloud Shadow Map projected onto terrain, grass, and water.
- **Spectral Trochoidal Ocean & Coherent Advected Wind Field (`OceanWater.hlsl`, `WaterSystem`, `WindField.hlsl`)**:
  - Renders 8-octave Gerstner waves with screen-space refraction thickness, seabed caustics, shoreline/crest foam, and Fresnel reflections, synchronized identically with CPU Archimedes multi-pontoon buoyancy physics (`BuoyancyComponent`) and a `128x128` advected `WindField` driving grass, foliage, and strand hair.
- **Per-Material `ShadingModel` Deferred Dispatch (`Material.h`, `GBufferPass.hlsl`, `DeferredLighting.hlsl`, `.achmat` v2)**:
  - **`DefaultLit` / `Subsurface` / `ClearCoat` / `Refractive`**: Full photorealistic PBR with up to 128 dynamic Point & Spot lights, 4-cascade PCF CSM sun shadows, 32-tile local Point/Spot shadow atlas (`4096×2048` D32F), Fdez-Aguera Multi-Scattering IBL, Screen-Space Micro Contact Shadows, Dual-Lobe Skin Specular, Separable Screen-Space Subsurface Scattering (`SubsurfaceScattering.hlsl`), and Chromatic-Dispersion Refractive Ice/Glass (`RefractiveSurface.hlsl`).
  - **`StylizedToon`**: Per-material cel-shaded stepped Half-Lambert lighting ramp (`toonSteps`, `toonSmoothness`), color-theory warm/cool shadow shifts, stylized stepped specular highlights, crisp Fresnel rim lighting (`rimStrength`), and full compatibility with real CSM shadows, local torches, and DXR sky occlusion.
  - **`Foliage`**: Wrapped spherical-normal botanical canopy shading with sun-direction backlit petal translucency (`foliageTranslucency`) and GPU wind sway.
  - **`Unlit`**: Pure artist-authored emissive/stylized surfaces.
- **Per-Material Inverted-Hull Ink Silhouette Outlines (`OutlinePass.hlsl`)**:
  - Distance-compensated backface outline pass supporting both skeletal skinned characters and hardware-instanced meshes, driven by per-material `outlineWidth` and `outlineColor` with **zero GPU cost** on photorealistic materials (`outlineWidth == 0`).
- **Automatic Hardware GPU Instanced Draw Batching (`SceneRenderer.cpp`)**:
  - Groups repeated non-skinned opaque meshes (`Mesh + SubMesh + Material`) into contiguous `GpuInstanceData` structured buffers and submits single `DrawIndexedInstanced` batches across `GBufferPass`, `CSMShadows`, `LocalShadowAtlas`, and `OutlinePass`, paired with front-to-back Early-Z depth sorting.
- **Dynamic `RenderScale` Resolution Scaling (`100% / 85% / 75% / 67%`)**:
  - Scales internal 3D render targets (`GBuffer`, DXR, Volumetric Fog, Deferred, SSSSS, TAA, Bokeh, Bloom) dynamically while keeping `PostProcess` + Contrast-Adaptive Sharpening (CAS) and the Native DX12 Studio UI at razor-sharp native swapchain resolution.
- **Hardware DXR 1.1 Inline RayQuery GI, GPU Strand Hair & Film Optics**:
  - Split-pass DXR 1.1 short-range RTAO + long-range 28 m sky visibility rays (`RaytracedGI.hlsl`, SM 6.5) for true dark interiors and colored local firelight bounce GI, `512 × 8` GPU Verlet Strand Hair with Marschner anisotropic shading (`HairSim.hlsl`, `HairRender.hlsl`), 64-bin GPU Histogram Auto-Exposure (`AutoExposure.hlsl`), 16-tap Circular Bokeh DoF (`BokehDof.hlsl`), Halton(2,3) TAA, 3D Volumetric Fog, Snow Trails, and GPU Instanced Meadow Grass.

### General World Authoring, Assets, Physics & Gameplay Systems
- **Sculpted Reusable World Meshes (`WorldMeshFactory`)**: `BlossomTree` (curved trunk + radial-normal canopy clouds), `FloweringShrub`, `StoneLantern`, `TerracedCliff`, `StoneStairs`, `AncientColumn`, `RuinedArch`, `RunicObelisk`, `OakTree`, `PineTree`, `MossyBoulder`, `BrazierStand`, `CrystalCluster`, `RelicArtifact`, `WaterSurface`, and `GrassTuft`, plus `EmberPreset::FloatingPetals` VFX.
- **glTF 2.0 / GLB Morph Targets & Exact Triangle-Mesh BVH Colliders**: Imports glTF blendshape targets and constructs iterative-stack AABB BVH trees (`ColliderShape::TriangleMesh`) for exact raycasting on concave geometry.
- **Offline Content Cook & Runtime Tooling (Acheron 12.0)**: **Virtual Geometry** (`MeshOptimizer`, `ContentCooker`) — Quadric-Error-Metric edge-collapse LOD chains + spatial cluster/BVH decomposition (virtualized cluster geometry) with a one-pass `ContentCooker::cookScene` capstone; **Lightmap Baking** (`LightmapBaker`) — padded power-of-two UV atlas packing + deterministic Hammersley hemisphere irradiance bake with sun-visibility rays; **Software Occlusion** (`OcclusionBaker`) — CPU Potentially Visible Set (PVS) bake between world cells; **Texture Streaming** (`TextureStreaming`) — texel:pixel mip planner + bounded LRU virtual-texture page table with pinning; **Frame Graph & Profiler** (`FrameProfiler`) — render-pass lifetime analysis + transient-resource aliasing and rolling CPU/GPU scope timing; **Shader Permutation Cache** (`ShaderPermutationDB`) — `.achpipelinecache` of compiled DXIL permutations for hitch-free packaged builds.
- **Multiplayer, Streaming & Scripting**: Non-blocking WinSock2 UDP Listen Server/Client (`NetworkManager`), spatial cell streaming + LOD0/1/2 (`WorldPartitionSystem`), Prism Node Shader Graphs (live DXC SM 6.0), Conduit Visual Scripting, hot-reloadable `AcheronScript` (`.achs`), and Standalone Windows x64 Game Packager.

### Playable Sample Realms (`Sandbox/Samples/`)
- **`--preset 9` *Sakura Cavern Overlook (Stylized 10.0)***: Sunlit stylized emerald hillside, warm stratified ochre cliff overhang with deep emerald cavern mouth, towering sakura blossom tree with drifting petals (`FloatingPetals`), mossy stone stairs & glowing shrine lanterns (hardware-instanced), playable `StylizedRpgAvatar` with 4-character party switcher (`[1..4]`), Elemental Skill (`[E]`), Elemental Burst (`[Q]`), flowing flame-gold GPU strand hair, crisp ink outlines, and custom stylized RPG HUD.
- **`--preset 8` *Siberian Abyss Cavern***: Photorealistic dark vaulted basalt cavern lit by 32-tile local-shadow campfires, refractive glacial ice, SSS idol, climbable ice-axe crag, rope-arrow winch + vault gate, swimmable abyssal pool, and sunlit canyon mouth.
- **`--preset 5` *Glacial Tomb of Acheron***, **`--preset 6` *Eclipse Ritual Grounds***, **`--preset 7` *Aether Storm Royale***: Action-adventure, survival-horror, and tactical arena sample worlds.

### Native DirectX 12 Hardware SDF Studio UI (`AcheronUI` + `AcheronFont`)
- Zero external UI dependencies. Includes **Tab 6 Surface Studio** (live `ShadingModel` switcher, Toon Steps/Smoothness, Rim, Ink Outline Width/Color, Foliage Translucency, `.achmat` v2 persistence, procedural texture baker), **Tab 9 Lighting & DXR Lab** (`RenderScale`, Instancing, Outlines, DXR 1.1, Film Optics), and **Tab 10 Telemetry & Net** (live GPU pass timings, `Inst: objs->batches` savings, internal resolution, WinSock2 UDP, World Partition).

---

## Building & Running (Windows x64 / MSVC C++23 / Ninja)

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

### Editor Launcher (`AcheronLauncher.exe`)
A native Win32 launcher with a procedural Acheron emblem, a **world-preset gallery** (all 10 realms with descriptions), and one-click **Launch Editor / Play / Run Tests** buttons. It starts `AcheronEngine.exe` with the selected `--preset` and **closes itself** once the editor is launched (add `--list` to print the preset catalog headlessly).

### Editor Right-Click Menus & Viewport Tools
- **Viewport (Context Menu)**: a right-**click** (press + release without dragging) opens a context menu to **create** primitives/props, **focus / snap / duplicate / delete** the selection, and **toggle wireframe**; a right-**drag** still flies the camera.
- **Outliner**: right-click any entity for focus, snap-to-terrain, duplicate, save-as-prefab, unparent, and delete.

### Drag-and-Drop & Asset Import
Drop files anywhere onto the editor viewport to import them at the ground under the camera:
- **Models**: `.glb` / `.gltf` (PBR materials, embedded/external textures, skins, animations, morph targets, alpha-mask/blend, double-sided, emissive, KHR_materials_unlit) and `.obj`.
- **Textures**: `.png` / `.jpg` / `.jpeg` / `.bmp` / `.tif` (applied to the selected entity's material).
- **Materials**: `.achmat` (applied to the selected entity).
- **Audio**: `.wav` (imported and previewed via XAudio2).
- **Scenes / Prefabs / Scripts**: `.achscene`, `.achprefab`, `.achs`.

### Command-Line Options
| Flag | Description |
|---|---|
| `--run-tests` | Runs all 175 automated engine, HLSL SM 6.0/6.5 shader, GPU Hi-Z/Clouds/Ocean/Wind, `WaterSystem`, `BiomeScatterSystem`, `EntityPartComponent`, `MotionMatchingDatabase`, `solveLookAtIK`, Multi-ShadingModel `.achmat`, GPU instancing/outline, `RealmTemplateRegistry`, Morph Target, Triangle-Mesh BVH, WinSock2 UDP, physics, packager, glTF/GLB + USD DCC mesh import, cook pipeline, cooked asset store, cook job queue, parallel cook queue, virtual texture baker, USD scene import, world cell loader, virtual texture mip planner, asset browser, frame graph, GPU timestamp profiler, bindless resource table, mesh shader, meshlet culling, meshlet indirect builder, GPU meshlet cull shader, GPU VT/VSM passes, GPU VT feedback shader, meshlet draw shader, muscle rig, facial solve, cloth collider, cover system, Verlet chain, GPU virtual texturing (page table + atlas + feedback UAV wired into the G-Buffer, with async feedback readback → residency → page-table re-upload streaming loop), GPU virtual shadow maps (request compute + raster PSOs + deferred sampling), and Acheron 12.0 performance/content/world tooling (virtual-geometry cluster culling, virtual texturing + feedback + GPU sampling, virtual shadow maps + GPU request/raster shaders, hierarchical world cell streaming + load/unload driver, facial blendshapes + skinned facial evaluation, Hi-Z depth pyramid, Hi-Z occlusion culling, parallel instance culling, dynamic-resolution governor, indirect draws, animation decimation, virtual-geometry LOD streaming, GPU memory budget, dynamic weather, day/night cycle, Verlet cloth, flocking boids, spring-bone secondary animation, explosion terrain deformation, ambient crowds, precipitation, stealth detection, quest tracking, `MeshOptimizer`, `FrameProfiler`, `TextureStreaming`, `LightmapBaker`, `ShaderPermutationDB`, `OcclusionBaker`, `ContentCooker`) self-tests |
| `--preset <0..9>` | Selects startup realm (`0=Citadel Valley`, `1=Arena Relic`, `2=Citadel Siege`, `3=Alpine Peaks`, `4=Material Lab`, `5=Glacial Tomb`, `6=Eclipse Ritual`, `7=Storm Royale`, `8=Siberian Abyss (Photoreal)`, `9=Sakura Cavern Overlook (Stylized)`) |
| `--standalone` | Launches directly in clean playable game mode with full-window 3D viewport and custom Sample HUD |
| `--render-scale <0.5..1.0>` | Sets dynamic internal 3D render scale (`1.0`, `0.85`, `0.75`, `0.67`) while keeping UI at native resolution |
| `--dof` | Enables physically-based 16-tap Circular Bokeh Depth of Field on startup |
| `--scene <path>` | Loads a specific `.achscene` file (and sidecar `.achterrain`) on startup |
| `--play` | Starts directly in Play Mode |
| `--d3d-debug` | Enables the DirectX 12 Debug Layer |
| `--gpu-validation` | Enables D3D12 Debug Layer + GPU-Based Validation (GBV) |
| `--tab <0..11>` | Opens a specific Studio Workbench tab on boot (`6=Surface Studio`, `9=Lighting & DXR`, `10=Telemetry & Net`) |
| `--debug-view <0..12>` | Selects Deferred G-Buffer / DXR visualization (`1=Albedo`, `2=Normals`, `3=Roughness`, `8=DXR Shadows`, `9=DXR AO`, `10=DXR Sky Vis`, `11=Volumetric Fog`, `12=DXR Reflections`) |
| `--smoke-test <N>` | Runs `N` GPU frames and exits with D3D12 validation error count |
| `--screenshot <path>` | Captures a BMP frame on the final smoke-test frame |
