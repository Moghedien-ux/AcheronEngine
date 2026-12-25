# Acheron Engine

A game engine written from scratch in **C++23** and **DirectX 12**: a GPU-driven renderer, an editor with its own UI toolkit, gameplay, animation, physics, AI, sound and networking, and a packager that turns a project into a game that runs on its own. No third-party engine, library or middleware is built in; the only exceptions are Microsoft's own Windows and DirectX components.

It is experimental, in development, and made for Windows.

## What it can do

**Rendering**
- Visibility buffer with mesh shaders, cluster level of detail and two-phase occlusion culling; a software rasterizer for tiny triangles
- Virtual shadow maps for the sun and up to 64 lights, thousands of clustered lights, area lights, light patterns and measured light profiles
- Global illumination with ray-traced probes and screen-space rays, ray-traced reflections, bent-normal ambient occlusion
- Physical sky, day and night, volumetric clouds and fog, god rays, weather made in data
- Skin, eyes, hair and fur strands, cloth, layered materials, a material graph
- Temporal upscaling with dynamic resolution, motion blur, depth of field, colour grading

**Worlds**
- Terrain up to 16 x 16 km with erosion, virtual texturing, biomes, grass, trees, snow and mud that keep tracks
- Ocean, rivers, lakes and waterfalls
- Double-precision positions, streaming of geometry, textures and world cells within a memory budget

**Making games**
- **Acheron Studio**: scene editing, inspector, undo, Play mode, and editors for classes, logic graphs, animation, rigs, effects, sound, interfaces, quests and cutscenes
- Classes made in the editor, in AcheronScript or in C++ that is reloaded while the editor runs, plus a library of ready-made ones
- Animation graphs, control rig, retargeting, motion matching, dynamic bones, clothing, ragdolls, talking faces
- Physics with vehicles, ropes, joints and things that break
- Navigation, AI with senses and plans, crowds, conversations
- 2D sprites, split screen, multiplayer in a local network, saved games, translations

## Requirements

- Windows 10 or 11, 64 bit
- A graphics card with DirectX 12, mesh shaders, Shader Model 6.6 and ray tracing
- To build: Visual Studio with the C++ workload and a recent Windows SDK, [CMake](https://cmake.org) 3.24 or newer and [Ninja](https://ninja-build.org)

Everything was developed and measured on one computer with an RTX 4070 Laptop. Other cards have not been tried yet.

## Build and run

```powershell
git clone https://github.com/Moghedien-ux/AcheronEngine.git
cd AcheronEngine
Tools\build.bat
Tools\run_studio.bat
```

The build ends with `BUILD_OK`. The first start takes longer, because all shaders are compiled then; later starts use a cache. The programs are in `build-acheron`: `AcheronStudio.exe` (the editor) and `AcheronPlayer.exe` (runtime for packaged games).

Optional: `Tools\fetch_directstorage.ps1` gets Microsoft DirectStorage, with which packages are compressed and load faster. Run it with `powershell -NoProfile -ExecutionPolicy Bypass -File Tools\fetch_directstorage.ps1` and build again.

## Your first game

1. **File > New Project**, and choose a starting point: third person, first person, top down, 2D from the side, or empty.
2. Build the scene. Classes are made in the editor from those in `Content/Classes/Library`, or from your own, and get their logic from AcheronScript, a graph or C++.
3. Press **Play**.
4. **File > Package Standalone Game** makes a folder that runs without the editor.

## Layout

| Folder | Content |
|---|---|
| `Engine` | The engine: graphics layer, renderer, world, animation, physics, AI, sound, networking, UI |
| `Shaders` | HLSL, compiled when the program starts |
| `Editor` | Acheron Studio |
| `Runtime` | The player for packaged games |
| `Game` | Your own classes in C++, with a door as an example |
| `Content` | What every project can use: classes, interfaces, effects, weather, light patterns |
| `Templates` | Starting points for new projects |
| `Tools` | Build and start scripts |

The papers and talks behind the techniques are named in the source files and shaders.

## Self-test

```powershell
cd build-acheron
.\AcheronStudio.exe --frames 240 --selftest --debug
```

## Known limits

- One graphics card tested; no consoles, no Linux
- Multiplayer is for local networks: no encryption, no lag compensation, no matchmaking
- No HDR output and no frame generation
- Real gamepads and network games between two computers have not been tried

## Earlier versions

Older engines are kept as branches: `acheron-dx11` (DirectX 11), `acheron-v4`, `acheron-v4-full_release`, `acheron-v10-experimental` and `acheron-v15-experimental`.

## Licence

[MIT](LICENSE). Parts made by others keep their own terms: [third-party notices](THIRD_PARTY_NOTICES.md).
