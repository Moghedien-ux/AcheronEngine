# Acheron Engine 6.0 — Native DirectX 12 Studio & Hardware DXR 1.1 Engine

**Acheron Engine 6.0** is a modern C++23 / DirectX 12 / Hardware Raytracing (DXR 1.1) 3D game engine and authoring suite featuring a **100% custom, from-scratch Native DirectX 12 GPU SDF Studio UI (`AcheronUI`)** with zero external UI libraries, viewport-bounded rendering, and full production authoring tools.

---

## Key Capabilities

### Native DirectX 12 Hardware SDF Studio UI (`AcheronUI` + `AcheronFont`)
- **Zero External UI Dependencies**: Built completely from scratch directly on DirectX 12 (`Shaders/AcheronUI.hlsl` + triple-buffered persistently mapped upload vertex buffers + 4-layer Z compositor + scissor clipping).
- **Win32 TrueType 2× Supersampled GPU Font Atlas (`AcheronFont`)**: Packs 4 crisp font faces (`Segoe UI Regular`, `SemiBold`, `Small`, and `Consolas Mono`) into a `1024×1024` RGBA8 bindless GPU texture.
- **Bounded Resizable 3D Viewport & Interactive 3D Orientation ViewCube**:
  - The 3D scene renders strictly inside the center Studio Viewport rectangle (expanding to full window in `--standalone` or `F11` Clean Mode), surrounded by resizable splitter panels for **Realm Outliner**, **Entity Inspector**, and the **12-Tab Studio Workbench**.
  - Floating glassmorphic Viewport Shading & Camera Bar + interactive **3D Orientation ViewCube** that snaps the camera to any cardinal axis (`+X/-X/+Y/-Y/+Z/-Z`).
- **Rich Native Studio Widgets**: GPU HSV Color Picker popups, live bindless GPU texture thumbnails, double-click numeric scrubbers, syntax-highlighted monospace Code Editor with line numbers, GPU Sparkline Area Plots, and interactive glowing cubic Bezier node-graph canvases.

### Next-Generation DirectX 12 & Hardware DXR 1.1 Rendering
- **Hardware DirectX Raytracing (DXR 1.1 Inline `RayQuery`, SM 6.5)**:
  - Lazy per-mesh GPU BLAS builder + triple-buffered per-frame TLAS manager (`D3D12Raytracing`).
  - Half-resolution **RT Soft Area Sun Shadows**, **RT Ambient Occlusion (RTAO)**, and **RT Sky Bounce GI** with a 2-pass depth-aware **5×5 A-Trous Spatial Denoiser**.
- **Pre-Integrated Physically Based IBL & Multi-Scattering Metal BRDF**:
  - GPU compute-generated `128×128` RG16F GGX Split-Sum BRDF LUT + `256×128` HDR atmospheric sky & volumetric cloud environment map (`IBLPrefilter.hlsl`).
- **3D Raymarched Volumetric Cloudscape, 512×512 PBR Textures & Post-Processing**:
  - Carved weathered ashlar limestone, brushed titanium, hardwood, terracotta brick, cobblestone splatting, Beer-Lambert caustics water, CAS sharpening, FXAA, Compute HDR Bloom, Compute GTAO, Volumetric Sun Shafts, Bokeh DoF, ACES Filmic & AgX tone mapping, and PSO/Mesh/Material draw-batch sorting.

### Full Production Authoring Subsystems
- **Landscape Sculptor & Multi-Species Foliage Brush**:
  - 11 live brushes including **Hydraulic/Thermal Erosion**, **Ramp/Road Grading (`A → B` elevation + cobblestone splat)**, ridged noise, falloff curve, Terrain Undo/Redo stack, and binary `.achterrain` sidecar persistence.
  - Multi-species Foliage Brush with **Shift+Drag Erase**, slope filtering, and live A* `NavMesh` re-baking.
- **Conduit Visual Scripting (33+ Nodes) & `.achconduit` Persistence**:
  - Zoomable/pannable GPU dot-grid canvas with live glowing Bezier wire execution pulses, timers, cooldown gates, graph-scoped float variables, light/material/physics/orb actions, and JSON save/load.
- **Prism Node Shader Graph & `.achprism` Persistence**:
  - Visual PBR shader graph with `SampleTexture`, `WorldNormal`, `Smoothstep`, `Clamp`, `CheckerPattern`, Voronoi & FBM noise compiling live via DXC SM 6.0 into custom D3D12 PSOs, plus syntax-highlighted HLSL preview.
- **Multi-Track Level Sequencer**:
  - 4-lane timeline animating **Transform**, **Color Tint**, **Light (Intensity + Color)**, and **Cinematic Camera Track (Position/Rotation/FOV + live Preview Camera toggle)** with draggable diamond keyframes and ease curves.
- **Animation & Rig Studio**:
  - Interactive skeleton bone hierarchy viewer, clip switcher & frame scrubber, one-click pose preview, and configurable `AnimStateMachine` thresholds (`Walk`, `Run`, `CrossFade`, 2-Bone Foot IK weight).
- **Entity Inspector, Script Studio IDE (`.achs`), Class Forge & Standalone Packager**:
  - Per-submesh material slot overrides, full Collider editor with **Fit Collider to Mesh Bounds**, AI waypoint authoring, Audio SFX test playback, drag-and-drop Outliner reparenting, syntax-highlighted `.achs` Script IDE (`Ctrl+S` hot-reload), async live C++23 project builder, and one-click Windows x64 Standalone Game Packager.

---

## Building & Running (Windows x64 / MSVC / Ninja)

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

### Command-Line Options
| Flag | Description |
|---|---|
| `--run-tests` | Executes all 35+ automated engine, native UI shader/font, DXR shader, terrain, Conduit/Prism, Sequencer, script VM, and packager self-tests |
| `--standalone` | Launches directly in clean playable game mode with full-window 3D viewport |
| `--scene <path>` | Loads a specific `.achscene` file (and sidecar `.achterrain`) on startup |
| `--play` | Starts directly in Play Mode |
| `--d3d-debug` | Enables the DirectX 12 Debug Layer |
| `--gpu-validation` | Enables D3D12 Debug Layer + GPU-Based Validation (GBV) |
| `--preset <0..4>` | Selects startup realm (`0=Citadel Highland Valley`, `1=Arena Relic Trial`, `2=Citadel Siege`, `3=Alpine Peaks`, `4=Material Lab`) |
| `--tab <0..11>` | Opens a specific Studio Workbench tab on boot (`0=Content`, `1=Script IDE`, `2=Conduit`, `3=Prism`, `4=World`, `5=Sequencer`, `6=Surfaces`, `7=Rig Studio`, `8=Class Forge`, `9=Lighting & DXR`, `10=Telemetry`, `11=Console`) |
| `--debug-view <0..10>` | Selects shading buffer visualization (`8=DXR RT Shadows`, `9=DXR RT AO`, `10=DXR Sky Bounce`) |
| `--smoke-test <N>` | Runs `N` GPU frames and exits with validation error count |
| `--screenshot <path>` | Captures a BMP frame on the final smoke-test frame |
