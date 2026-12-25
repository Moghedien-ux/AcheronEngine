# Acheron Engine

A game engine written from scratch in **C++23** and **DirectX 12**: a GPU-driven renderer, an editor with its own UI toolkit, gameplay, animation, physics, AI, sound and networking, and a packager that turns a project into a game that runs on its own. No third-party engine, library or middleware is built in; the only exceptions are Microsoft's own Windows and DirectX components.

It is experimental, in development, and made for Windows.

![A ship in the bay of the Cove sample scene](Docs/Graphics/img/t167_ship.png)

| | |
|---|---|
| ![River and bridge in the Valley](Docs/Graphics/img/t168_river.png) | ![Village in the Valley](Docs/Graphics/img/t168_village.png) |
| ![Camp on the beach of the Cove](Docs/Graphics/img/t167_camp.png) | ![Meadow with a herd of machines](Docs/Graphics/img/t168_meadow.png) |
| ![Combat effects](Docs/Graphics/img/t163_combat_impact.png) | ![Snow, sand, thunderstorm and northern lights](Docs/Gameplay/img/t261_weather.png) |
| ![Fur, skin and eyes of the procedural creature](Docs/Graphics/img/t13-3-fur.png) | ![The animation editor in Acheron Studio](Docs/Gameplay/img/t22_2_walk.png) |

All pictures were rendered by the engine in real time. The Cove and Valley scenes use free scanned models from [Poly Haven](https://polyhaven.com) and characters from Microsoft Rocketbox; see [third-party notices](THIRD_PARTY_NOTICES.md).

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
Tools\dev\build.bat
Tools\run_studio.bat --phase3-demo
```

The build ends with `BUILD_OK`. The first start takes longer, because all shaders are compiled then; later starts use a cache. The programs are in `build-acheron`: `AcheronStudio.exe` (editor), `AcheronPlayer.exe` (runtime for packaged games) and `GpuDrivenDemo.exe` (a small sample of the graphics layer).

Optional downloads:

| Script | What it gets |
|---|---|
| `Tools\fetch_directstorage.ps1` | Microsoft DirectStorage: packages are compressed and load faster. Build again afterwards |
| `Tools\samples\fetch_cove.ps1` | Models of the scene `Content/Scenes/Cove.achscene` |
| `Tools\samples\fetch_valley.ps1` | Models of the scene `Content/Scenes/Valley.achscene`. Both scenes together take about 5.6 GB |

Run a script with `powershell -NoProfile -ExecutionPolicy Bypass -File <script>`. Without the models the two scenes open with most of their objects missing.

### Try these

```powershell
Tools\run_studio.bat --hero-demo                                   # a playable character in a forest: press Play
Tools\run_studio.bat --scene ../Content/Scenes/Duel.achscene       # a small fight
Tools\run_studio.bat --large-terrain 4 --biome                     # 4 x 4 km with plants
Tools\run_studio.bat --combat-demo                                 # combat effects
```

Your own game: **File > New Project**, build the scene, press **Play**, then **File > Package Standalone Game**.

## Speed

Measured on the RTX 4070 Laptop at 2560 x 1440 with 67 % render scale:

| Scene | Graphics card, average | 95 % of the frames within |
|---|---|---|
| Hero in the forest, noon | 14.0 ms | 16.1 ms |
| Hero in the forest, night | 14.0 ms | 16.7 ms |

The editor shows the time of every pass. `Tools\dev\bench.ps1` compares a build with the stored numbers.

## Layout

| Folder | Content |
|---|---|
| `Engine` | The engine: graphics layer, renderer, world, animation, physics, AI, sound, networking, UI |
| `Shaders` | HLSL, compiled when the program starts |
| `Editor` | Acheron Studio |
| `Runtime`, `Game` | The player for packaged games, and an example of a class in C++ |
| `Content`, `Templates` | Sample scenes and assets, starting points for new projects |
| `Docs` | How everything works, what it costs, and its limits |
| `Tools` | Build, test, benchmark and download scripts |

Start reading with the [guide to the editor](Docs/Studio/AcheronStudio.md), the [release notes](Docs/Release.md) and the [graphics layer](Docs/Graphics/GfxFoundation.md). The documents in `Docs/Graphics` and `Docs/Gameplay` follow the phases in which the engine grew and name the papers and talks behind each technique.

## Tests

```powershell
build-acheron\AcheronStudio.exe --phase3-demo --frames 60 --selftest --debug
powershell -NoProfile -ExecutionPolicy Bypass -File Tools\dev\run_validate.ps1 -Quick
```

Without `-Quick` the second command runs every check, with the GPU validation of DirectX and image comparisons. That takes several hours.

## Known limits

- One graphics card tested; no consoles, no Linux
- Multiplayer is for local networks: no encryption, no lag compensation, no matchmaking
- No HDR output and no frame generation
- Real gamepads and network games between two computers have not been tried
- Each document ends with the limits of its features

## Earlier versions

Older engines are kept as branches: `acheron-dx11` (DirectX 11), `acheron-v4`, `acheron-v4-full_release`, `acheron-v10-experimental` and `acheron-v15-experimental`.

## Licence

[MIT](LICENSE). Parts made by others keep their own terms: [third-party notices](THIRD_PARTY_NOTICES.md).
