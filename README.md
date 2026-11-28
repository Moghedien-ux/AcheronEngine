# Acheron Engine 4.0 — DirectX 12 & C++23 3D Game Engine

**Acheron Engine 4.0** is a modern, from-scratch Windows 64-bit 3D game engine and studio editor built on **DirectX 12 (Shader Model 6.0+)**, **C++23**, **HLSL 2021 via DXC**, and **SIMD DirectXMath**.

---

## Core Systems & Studio Features

### 1. Next-Generation DirectX 12 Multi-Pass Rendering Pipeline
- **4-Cascade Directional Shadow Maps (CSM)** in a `2048×2048` 2×2 texel-snapped atlas with 16-tap rotated Poisson PCF and wind-animated foliage shadows.
- **Physically Based Forward+ Renderer** with Cook-Torrance GGX, **Clearcoat** dielectric layer, **Subsurface Scattering (SSS)** translucency, bindless textures (`Texture2D[256]`), multi-material submesh dispatch, and 64 dynamic lights.
- **Compute GTAO (Screen-Space Ambient Occlusion)** + 2-pass depth-aware bilateral blur in `cs_6_0`.
- **Volumetric Atmospheric Sky, Moving Backlit Volumetric Clouds & Crepuscular Sun Shafts (God-Rays)**.
- **Animated Gerstner-Wave Water Surface** with dual-layer capillary ripples, shoreline foam, and Fresnel sky reflections.
- **4-Layer Triplanar Landscape Splatting** (Meadow Grass, Stone Path, Cliff Rock, Alpine Snow) with wet shoreline blending.
- **Ember HDR GPU-Instanced Particle & VFX Engine** (Additive & Alpha billboards for campfires, arcane sparks, dash shockwaves, dust motes, mist, snowfall).
- **Cinematic Post-Processing**: Compute HDR Bloom, Bokeh Depth-of-Field, FXAA, Color Temperature Grading, ACES Filmic / AgX / Reinhard tonemapping, and live `F5` HLSL hot-reload.

### 2. Sculpted Multi-Material Characters, 2-Bone IK & Skeletal Skinning
- **Valkyrie Sentinel**: 23-bone sculpted multi-material armored hero (titanium plate, carbon undersuit, gilded trim, glowing cyan visor/core, flowing 3-bone animated crimson cape, beveled energy greatsword) with 7 animation clips (`Idle`, `Walk`, `Run`, `Jump`, `Attack`, `Dash`, `EmoteWave`).
- **Aether Golem**: 17-bone sculpted basalt-and-gold guardian NPC with spinning molten chest core (`Golem_Idle`, `Golem_Walk`, `Golem_Slam`).
- **Analytical 2-Bone Foot IK** conforming feet to sloped landscape terrain + **Animation State Machine** cross-fading.
- **Detailed Architectural & Nature Meshes**: Fluted classical columns, curved voussoir ruined arches, basalt runic obelisks, wind-animated oak & alpine pine trees, ridged boulders, forged iron braziers, crystal clusters, relic artifacts, and grass tufts.
- **Zero-Dependency glTF 2.0 / `.glb` & Wavefront `.obj` Importers** with multi-material submeshes, embedded WIC textures, skeletal skins, and animation clips (drag-and-drop onto viewport).

### 3. Visual Node Editors: *Conduit* Visual Scripting & *Prism* Shader Graph
- **Acheron Conduit**: Interactive node-based visual scripting canvas (`OnBeginPlay`, `OnTick`, `OnKeyPressed`, `OnAvatarNear`, `Branch`, `Sequence`, `DoOnce`, `FlipFlop`, math/queries, entity transforms, VFX bursts, audio, banners, scoring) with live Play-Mode execution and active-node glow.
- **Prism Shader Graph**: Interactive node-based PBR material shader canvas (`UVCoords`, `Time`, `Fresnel`, `VoronoiCells`, `SimplexNoise`, `WavePulse`, `PannerUV`, math/blending) that **generates HLSL 2021 code and compiles live via DXC into a real DirectX 12 PSO** bound directly to scene materials.

### 4. Extensible C++23 Gameplay Framework & Class Forge
- Custom runtime reflection (`ACH_CLASS`, `ACH_REGISTER_CLASS`, `ClassRegistry`) exposing user-derived C++ properties automatically in the Inspector and scene serializer.
- Derive custom C++ classes from **`Vessel`** (entity controller), **`Avatar`** (playable character with locomotion, combat & camera rig), and **`RealmDirective`** (world/match rules & HUD).
- Built-in **C++ Class Forge** generates ready-to-compile `.h` / `.cpp` files directly into `Sandbox/GameClasses/`.

### 5. Interactive World Building, Physics & A* AI Navigation
- **Real-Time Landscape Sculptor & Splat Layer Painter**: 129×129 editable heightfield with viewport brush cursor (`Raise`, `Lower`, `Smooth`, `Flatten`, `Noise`, `Paint Grass/Path/Rock/Snow`) and live GPU mesh rebuilding.
- **Foliage & Prop Scatter Brush**: Paint organic trees, rocks, grass, and ruins directly across terrain.
- **3D Rigid-Body & Heightfield Physics**: 120 Hz fixed-step impulse solver with OBB/Sphere/Capsule/Trigger colliders and exact bilinear heightfield terrain collision.
- **Auto-Baked A* AI Navigation Grid (`NavGrid`)**: Slope, water, and obstacle-aware pathfinding driving autonomous patrolling NPCs with optional visual NavMesh overlay.

---

## Building & Running

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Run tests:
```powershell
.\build\AcheronEngine.exe --run-tests
```

Launch Acheron Studio 4.0:
```powershell
.\build\AcheronEngine.exe
```

### Keybindings
- **Studio Camera**: Hold `RMB` + `WASD` / `Q` / `E` to fly; scroll to adjust speed; `F` focus selected entity.
- **Gizmos & Tools**: `W` / `E` / `R` Move/Rotate/Scale; switch between `Select`, `Landscape`, and `Foliage` modes in the top toolbar.
- **Play Realm (`Play Realm` button)**: `WASD` move, `Shift` sprint, `Space` jump / double-jump, `E` air-dash shockwave, `F` greatsword slash, `H` wave emote, `G` launch kinetic orb, `V` 1st/3rd person camera, `Tab` switch Avatar/FreeCam, `Esc` stop Play Mode.
- **Utilities**: `F5` hot-reload HLSL shaders, `F11` clean viewport toggle, `F12` screenshot, `Ctrl+Z` / `Ctrl+Y` Undo/Redo, drag-and-drop `.glb`/`.gltf`/`.obj`/`.png`/`.jpg`/`.achscene`.
