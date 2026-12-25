# Phase 11: open-world terrain and vegetation

## T11.1: large terrain

**Status: DONE (2026-12-22), on by default for scenes with a Large Terrain component.** A terrain of 2, 4, 8 or
16 km with a height sample every 0.5 m, streamed around the camera. A 16 km crossing at 300 m/s shows no hole pixels and no
slow frame after start-up, and terrain passes cost about 0.12 ms together (budget: 1.0 ms).

![Eroded mountains, morning](img/t111_mountains.png)

![The same valley, closer to the ground](img/t111_valley.png)

### Technique
- **Tiles.** Level 0 has a sample every 0.5 m, each coarser level half as many, up to one tile for the whole world (8 levels for 16 km). A tile covers 256 x 256
  quads and stores one more sample on every side. Heights are integers (1/256 m), so tiles that share an edge agree bit for bit.
  Each tile is compressed on its own (gradient predictor + Rice codes): 1.1 GB for 16 km, read through a memory mapping.
- **Level of detail** is CDLOD (Strugar, "Continuous Distance-Dependent Level of Detail for Rendering Heightmaps", 2010; Acheron v15 shaders are the
  reference for morphing over a GPU-culled patch list). A tile has 32 x 32 patches of 8 x 8 quads. Level 0 reaches 40 to 130 m depending on resolution and field of view
  (about 4 px per quad), and every level reaches twice as far. In the last 30% of a level's range its odd vertices slide onto the next level's surface.
- **Culling** on the GPU, two-phase like the meshlets: level, frustum, then last frame's and this frame's Hi-Z, per patch. A mesh shader writes the visibility
  buffer, with an id range of its own; Material Resolve rebuilds the vertices from the tile textures.
- **A patch and its parent decide who draws from the same distance.** Both compute it, in different shader paths, and rounding made them disagree on rare
  patches: about 8 single frames in 40 000 had 1 to 17 empty pixels. The distance is now `precise`, and 44 000 frames had none.
- **Streaming.** A pool of 256 tiles on the GPU (heights, normals, layers, patch ranges). Up to 24 tiles load on workers, 3 upload per frame, children are evicted before
  parents. If a tile is missing, its level's range shrinks to end before it and grows back over 0.75 s, so a late tile means coarser ground, never a hole.
  The first frame of a scene waits for its tiles.
- **Normals and layers** come from a level that reaches twice as far as the geometry, so shading is finer than the triangles.
- **Ground material**: grass, rock, dirt and snow by weight, with five octaves of procedural noise that fade out below pixel size. T11.2 will cache this.
- **Shadows.** The sun's virtual shadow maps get terrain patches per page, cached like other still geometry. A tile that changes level invalidates only the clip levels that can show the
  difference. `--csm` and `--forward` draw the same patches. Mountains further out use the horizon map, as before.
- **Ray tracing.** 5 x 5 meshes of 256 m with 4 m quads around the camera, never above the drawn surface, so rays that start on the ground do not hit it.
- **Generator** (GPU, 14 s for 16 km, once; kept in the derived data cache): domain-warped ridged fBm, then hydraulic erosion on a virtual-pipe water model (Mei, Decaudin, Hu, "Fast Hydraulic Erosion
  Simulation and Visualization on GPU", 2007), thermal erosion and soil creep on grids of 16, 8 and 4 m (1400, 420 and 160 steps). Crags, blocks and ledges
  finer than 4 m are added by slope. Layers follow slope, height, water flow and noise.

### Passes and costs
RTX 4070 Laptop, 2560x1440 output, render scale 0.67.

| Pass | 16 km flight at 300 m/s, last frame | Still view |
|---|---|---|
| Terrain Culling, both phases | 0.021 ms | 0.020 ms |
| Terrain, both phases | 0.072 ms | 0.067 ms |
| Terrain Shadow Tiles + Patches | 0.027 ms | 0.011 ms |
| Together | **0.12 ms** | **0.10 ms** |

These are single frames. Another flight ended on a frame with 0.31 ms, 0.18 ms of it in phase 2.

Whole frame (`perf.ps1`, 400 frames, 3 rounds, frame span):

| Scene | A | B |
|---|---|---|
| Still view over the 16 km terrain vs `--no-large-terrain` | 2.943 / 3.010 / 2.977 ms | 1.976 / 1.963 / 1.983 ms |
| Demo scene without a large terrain: main vs this step, 6 rounds in alternating order | 4.81-4.97, average 4.904 ms | 4.88-5.06, average 4.976 ms |

The terrain adds 1.0 ms to the whole frame: its own passes are a tenth of that, the rest is shading, GI and shadows on pixels that were sky before, including Material Resolve at 0.58 ms
(0.93 ms on one sampled flight frame). The demo scene's difference (1.5%) is inside the spread of the runs.
CPU: 0.4 ms or less per update in flight.

### Authoring, switches and CLI
- **Create → Large Terrain**, then size, seed, mountain height and spacing, erosion, fine relief and snow line in the Inspector, and **Generate**.
- **Sculpt / Paint Mode** has the brushes of the small terrain. Changed tiles are saved next to the scene as `<scene>_<entity>.achterrain`.
- **Render Settings → Large Terrain** (`RenderSettings::largeTerrain`), `--no-large-terrain` in the editor and the game.
- `--large-terrain [km]`: test scene (2, 4, 8 or 16; default 16). With `--flythrough` it crosses once at `--terrain-speed` m/s (default 300).
- `--exact-coverage` counts hole pixels every frame: empty ones with drawn pixels at most 3 px above and below. It finds cracks, not the middle of a large gap.
- Packaging copies the world file and the sculpted tiles into `Terrain\` beside the game.
- Log: `Large terrain: levels, tiles resident (wanted), uploaded, evicted, reach at least, patches (late), into shadow pages, CPU`. "Reach at least 1.00" means streaming never fell behind.

### Code map
- `Engine/Source/Content/TerrainTiles.cpp`: codec, world file, tile cache, height queries, sculpting, edits file, `checkTerrainTiles`.
- `Engine/Source/World/TerrainGenerator.cpp`, `Shaders/World/TerrainGen.hlsl`: the generator.
- `Engine/Source/World/LargeTerrain.cpp`: component, brushes, save and load, packaging. `SimPhysics.cpp` collides with the level 0 surface.
- `Engine/Source/Render/TerrainSystem.{h,cpp}`: tile pool, streaming, level ranges, draw passes, ray meshes.
- `Shaders/World/Terrain.hlsl`: culling, mesh shaders, shadows. `Terrain.hlsli`: vertices, morphing, ground material.

### Verification
- **Holes.** `--exact-coverage`: four live flights of 11 000 frames after the `precise` fix and three crossings of the whole 16 km (15 500 frames each): 0 pixels.
- **Hitches.** Four whole crossings: two frames over 33 ms in each. In the three runs that list every one, they are frames 0 and 2, before the flight is under way. p99 is 5.6-5.8 ms, and reach stayed at 1.00.
- **Pops.** Two still pictures with all level ranges 0.5% apart, so patches along every border switch level: rms 0.16 of 255, about 300 pixels changed visibly, along silhouettes, and no patch shapes in the difference. Measured
  before the last change to the ground noise. In flight, pops were not measured separately.
- **Sculpting.** The same strokes made at frame 5 and at frame 80 end in the same picture (largest difference 5 of 255), shadows included. A packaged game shows the strokes.
- **Other scenes** match main to within main's own run-to-run noise: demo scene (default, `--forward`, `--csm`) and `--forest`.
- Self-test: codec round trip, tile edges, coarser levels, sculpting, edits file. `validate.ps1` adds `dbg_terrain` (tiles stream, 0 hole pixels), `gbv_terrain` and `gbv_terrain_fwd`.

### Also fixed
- Uploads into a texture that the GPU is reading now run on the graphics queue (`uploadTexture(..., inUse)`): D3D12 does not allow a copy queue to write a texture that another queue reads.
- The validation check for impostor shadows looked only at the last frame, which often redraws no cached page (on main too), so it failed at random. It now counts the frames of the run that drew any.
- The hitch report lists every frame it counts (over 33 ms); it listed only those over 50 ms.

### Known limitations
- One large terrain per scene. Only its position counts, not rotation or scale.
- Sculpt strokes are not part of undo, and **Generate** discards them.
- The world ends at its edge: beyond it there is only the sky's ground colour.
- Overhangs and caves need meshes.
- Rays see the terrain up to about 600 m; beyond that, GI and reflections use the sky.
- The procedural ground is soft close up; T11.2 and T11.4 add real materials and grass.
- The world file is not inside the pak, and a 16 km game ships 1.1 GB of it.

### Continuation
- T11.2 can fill virtual texture tiles from `TerrainGround` and the same tile pool.
- T11.3 can read heights, normals and layers on the GPU through the terrain's tile table (`WorldView.terrainSrv`).

## T11.2: runtime virtual texturing for the ground

The large terrain's ground is no longer computed in every pixel of every frame. Sixteen ground layers, roads and still decals are blended once into small pages of a virtual texture,
only where the camera looks and only as finely as it needs, and shading reads the finished result.

### Technique
- **Pages.** 128 x 128 texels: 112 plus a border of 8 on each side, with a second mip. Level 0 pages cover 0.5 m (4.5 mm per texel); every level doubles that, up to the whole world. A page is one slice of two
  texture arrays: sqrt(albedo) + occlusion (RGBA8), and normal xz + roughness (RGB10A2).
- **Page table.** Each level has a window of 64 x 64 pages around the camera, wrapped around, so moving rewrites no address. An entry names the page's slice, or that of its nearest resident ancestor: one read
  always finds something to sample. The CPU rebuilds the table when pages come, go or fade.
- **Feedback.** A changing share of the pixels sets one bit per page it wants (8 KB). The CPU reads it back a few frames later and decodes it with the window positions of the frame that wrote it.
- **Choice of pages.** Coarse levels first, then near ones. The four coarsest levels are always resident. The least recently wanted page is evicted; if everything resident is in use, a level bias rises slowly until
  the wanted pages fit, and falls again. New pages fade in over 0.3 s on top of the page they replace.
- **Baking.** One compute dispatch per frame, one group layer per page, at most 20 pages (128 with `--deterministic`). Per texel: heights, normals and painted weights of the terrain tile that suits the page; the 16
  ground layers picked from the four painted ones by noise and slope; hex tiling against repetition; triplanar rock; height blend; roads; decals.
- **Layers.** 20 layers of 2 x 2 m, 512 texels with mips, generated at start by a shader: lush and dry grass, moss, litter, cracked, layered, broken and lichen rock, soil, pebbles, mud, sand, four kinds of snow,
  and track, gravel, cobbles, asphalt for the roads.
- **Roads.** A `Road` entity runs through its children (Catmull-Rom). Track roads have two ruts and a grassy crown; height decides along the ragged border. A road paints the ground, it does not flatten it.
- **Decals.** A decal that stays still for 20 frames and does not glow is baked into the pages; shading then skips it on the terrain. Other surfaces still get it live.
- **Changes.** Sculpting, moving a road point or a decal bakes the pages under it again, those baked longest ago first. A page baked from a coarser terrain tile than it wanted is baked again when that tile arrives.

Sources: Barrett, Sparse Virtual Textures (GDC 2008); Chen, Adaptive Virtual Texture Rendering in Far Cry 4 (GDC 2015); Widmark, Terrain in Battlefield 3 (GDC 2012); Mikkelsen, Practical Real-Time Hex-Tiling
(JCGT 2022). Implemented from the descriptions.

### Passes and costs
RTX 4070 Laptop, 2560 x 1440 output, render scale 0.67, `--large-terrain 4`.

| Camera | Frame span, three rounds | `--no-terrain-vt` | Difference |
|---|---|---|---|
| 150 m, looking down | 4.163 / 4.158 / 4.107 ms | 3.861 / 3.719 / 3.846 ms | +0.33 ms |
| 75 m | 4.378 / 4.268 / 4.261 ms | 4.043 / 3.939 / 4.002 ms | +0.31 ms |

`--no-terrain-vt` is the procedural ground of T11.1: no textures, no layers, no roads. The goal was "the same as one material", so the lookup was replaced in the shader by plain textures of the same format and compared
in Material Resolve, the last frame of each run:

| Ground | Material Resolve |
|---|---|
| Virtual texture (16 layers, roads, decals) | 1.08 to 1.09 ms |
| One material that touches as much texture memory (1,024 slices, no page table) | 1.01 to 1.03 ms |
| One small repeating texture (a single 128 x 128 slice) | 0.87 to 0.89 ms |

So it costs 0.06 ms more than one large material, and 0.2 ms more than a tiny repeating one; the number of layers, roads and decals does not matter. Page requests cost nothing measurable: with them stopped after the
pages had loaded, the pass took as long.

In flight over 16 km (pool of 1,024 pages): Terrain VT Bake 0.11 ms, Terrain VT Table 0.024 ms, frame span 4.49 ms, CPU update 0.66 ms at worst. Memory: 240 MiB for the default pool of 1,536 pages.

### Authoring, switches and CLI
- **Create → Road (Large Terrain)** adds a road with four points. Move, add or delete its children to shape it; the X scale of a point changes the width there. Surface, width, ragged edge, opacity and a
  closed loop are in the Inspector.
- Decals are baked by themselves; **Bake Into Large Terrain** in the decal's Inspector turns that off for one that is about to move.
- Painted layers (**Sculpt / Paint Mode**) choose between the 16 ground layers as before: every painted layer stands for four.
- **Render Settings → Terrain Virtual Texture** (`RenderSettings::terrainVt`), `--no-terrain-vt` in the editor and the game: off = the procedural ground of T11.1, without roads.
- `--terrain-vt-pages N`: size of the pool (default 1536 pages of 160 KiB = 240 MiB).
- The `--large-terrain` scene has a track, a cobbled road and five scorch marks near its centre.
- Log: `Terrain virtual texture: levels, pages resident, asked for, missing, baked, evicted, roads, decals, bias, CPU update`. A bias above 0 means the pool was too small for the view.

### Code map
- `Engine/Source/Render/TerrainVt.{h,cpp}`: pool, page table, requests, eviction, roads, decals, passes. `TerrainSystem` owns it and reports tiles that arrive or change.
- `Shaders/World/TerrainVt.hlsl`: layer generator, bake, clear. `TerrainVt.hlsli`: lookup for shading.
- `Shaders/World/Shading.hlsli`: the branch in the surface function; `Meshlet.hlsl`, `Forward.hlsl` and `Translucent.hlsl` pass the derivatives.
- `RoadComponent` and `DecalComponent::bakeIntoTerrain` in `Engine/Include/Acheron/World/Components.h`.

### Verification
- Pool: with 1,536 pages the view from 150 m asks for 1,237 pages and none is missing, bias 0.01; with 1,024 the bias was 0.38.
- Pops: 150 consecutive frames of a flight at 60 m/s and 1440p, with the normal page budget, compared block by block (64 px). 26 of 40,320 blocks jump, against 12 without the virtual texture; the largest are the edge of a cloud
  shadow in both. The three places that jump only with it were looked at up close: no visible change of sharpness and no seams.
- Debug layer: 0 errors with one and four viewports, in flight, with `--forward` and with `--no-terrain-vt`.
- Pictures looked at from eye height, 75 m and 150 m: layers, roads and decals are clean, no page borders.

![Ground at eye height](img/t11_2_ground.png)
![Roads and decals](img/t11_2_roads.png)

### Known limitations
- A road follows the ground as it is; it does not flatten it, and meshes on it (kerbs, bridges) are separate.
- Glowing or moving decals stay live and cost what they did.
- The ground has no real displacement up close. The layers' height only decides how they blend.
- Page requests come from the primary view. Other viewports use what is resident.
- Rays (GI, reflections) still see the procedural colour of T11.1.

### Continuation
- T11.4 can read the grass layers' weight for blade density. T11.5 can bake wet or snowy ground into the pages, or apply it on top.

## T11.3: procedural placement of plants and rocks

Rules cover the large terrain with trees, bushes, rocks and ground plants. The GPU places them tile by tile as the camera moves; nothing is stored in the scene but the rules.

### Technique
- **Pattern.** A square stamp of 256 points repeats over the world. The points keep a distance from each other, across the stamp's edges too, and their order gives each a threshold. Every repeat starts at another threshold, and each point was picked at random among those far enough from the earlier ones: always the farthest would give a grid whose rows show from afar. The species of a
  layer stack their densities at a point; the one whose share holds the threshold gets it. So species of one layer never overlap, a lower density leaves an even pattern, a tile needs nothing from its
  neighbours, and the same rules give the same forest every time.
- **Layers.** Large (trees), Medium (bushes, rocks), Small (ground plants). A layer uses the smallest spacing of its species. Plants of different layers can stand in the same place.
- **Rules per species.** Density, liking for each of the four painted ground layers, steepest slope, height range, moisture range, groups (size and strength), scale range, how far it follows the slope, and how deep it
  sinks in. Moisture comes from hollows, flat ground and two octaves of noise. Roads and `Biome Clearing` entities keep their surroundings free.
- **Tiles.** 512 m, the terrain's level 2, always read at that level, so finer ground that streams in later moves no plant sideways. One tile per frame is placed.
- **From the GPU to the pool.** Places are 16 bytes each. A worker thread reads them back, groups neighbours into chunks of 64 with bounds and writes impostor records. Tiles nearer than 500 m stand on the finest heights.
- **Drawing.** The records are those of T10.6: far plants are impostors, culled and drawn by the same passes, shadows included. Near the camera the same records become mesh instances
  with a cross-fade. A mesh keeps its slot while it is near, so culling history and motion vectors stay valid.
- **World Partition.** Biome entities stay loaded in every cell. There is no HLOD to build: the impostors are the far level.

Source: van Muijden, GPU-Based Run-Time Procedural Placement in Horizon Zero Dawn (GDC 2017). Implemented from the description.

### Passes and costs
RTX 4070 Laptop, 2560 x 1440 output, render scale 0.67, `--large-terrain 4 --biome`: 962,265 plants and rocks on 4 x 4 km, five species.

| What | Cost |
|---|---|
| Biome Placement (GPU, only in a frame that places a tile) | 0.06 ms |
| Worker thread per tile (15,000 places on average) | 3.0 to 3.1 ms, 15 ms at worst |
| Main thread | 0.02 ms, 1.5 ms at worst |
| Impostor Culling + Impostors | 0.45 ms from 260 m up (65,000 drawn), 0.54 ms at 75 m (45,000 drawn and 804 meshes) |

| Camera | Frame span with biome | `--no-biomes` | Difference |
|---|---|---|---|
| 75 m, along the forest | 4.566 ms | 3.777 ms | +0.79 ms |
| 260 m, looking down | 4.511 ms | 3.781 ms | +0.73 ms |

One run each. A plant takes 32 bytes in the pool, in chunks of 64: 6,160 of 8,192 chunks for this scene. The goal was 50 ms of streaming work per tile.

### Authoring, switches and CLI
- **Create → Biome (Large Terrain)** adds an example with pines, young pines, bushes, boulders and ground plants. Every species is an entity with a `Biome Species` component; copy one to add another (at most 32).
- **Create → Biome Clearing** keeps a circle free, for camps and buildings.
- **Render Settings → Biomes** (`RenderSettings::biomes`), `--no-biomes` in the editor and the game: off = nothing is placed.
- `--large-terrain 4 --biome`: the test scene with the example biome and one clearing.
- Log: `Biomes: species, tiles (missing), instances, drawn as meshes, tiles placed, instances that did not fit, pool, worker ms per tile, main thread ms`.

### Code map
- `Shaders/World/BiomePlace.hlsl`: placement.
- `Engine/Source/Render/BiomeSystem.{h,cpp}`: stamp, tiles, readback, worker, pool, mesh slots.
- `Engine/Source/Render/ImpostorSystem.{h,cpp}`, `Shaders/World/Impostor.hlsl`: a second record buffer and tiles in the culling and shadow passes.
- `BiomeSpeciesComponent`, `BiomeClearingComponent` in `Engine/Include/Acheron/World/Components.h`.

### Verification
- 4 km: 64 tiles, none missing, every instance fits the pool. Flight over 16 km at 200 m/s for 900 frames: 158 tiles placed, none missing at the end, CPU frame p99 7.1 ms; the two hitches are at start-up.
- Debug layer: 0 errors with one and four viewports, in flight, and with `--forward`, which draws the near meshes and no impostors.
- Pictures looked at from 75 m and 260 m, and in the mountains of the 16 km map. The first version showed rows from above: the farthest-point pattern was close to a square grid. The pattern is now irregular, the rows are gone.

![Biome from 75 m](img/t11_3_biome.png)
![Biome in the mountains of the 16 km map](img/t11_3_mountains.png)

### Known limitations
- A species has one mesh; variety comes from several species.
- Placed plants have no collision and cannot be picked or moved one by one.
- `--forward` draws the near meshes, but no impostors.
- Changing a rule places every tile again.

## T11.4: grass

A `Grass` entity covers the large terrain's grass layer with blades that are made in mesh shaders, every frame, from nothing but their position. They sway in the wind and bend under whatever passes.

### Technique
- **Places.** The world is divided into fixed cells of 1 m with 800 ranked places each. A hash of cell and rank gives a blade its position, direction, height, droop and tint, so nothing is stored and a blade never changes. Clumps of
  about half a metre share a direction and a height.
- **Distance.** Every blade is drawn up to 14 m. Beyond that the high ranks drop out in proportion to the distance and the remaining blades widen, so the ground stays covered. A blade shrinks before it goes. Blades are never much thinner
  than a pixel.
- **Shape.** A quadratic Bezier curve: three quads near the camera, then two, then one, the last one a triangle. Blades turn a little towards the camera, or those seen edge-on would vanish.
- **Ground map.** 512 x 512 texels of 0.5 m around the camera hold the height of the drawn ground (the same two triangles per quad, the same slide between levels), its normal and the grass density: painted grass layer, slope, patches
  of noise, and nothing on roads.
- **Culling.** The CPU splits the surroundings into blocks of 1 to 16 m, a few thousand at most. The GPU tests each against the frustum and the depth pyramid and writes one entry per mesh shader group.
- **Visibility buffer.** Blades write an id like any other geometry; the material resolve builds the blade again from the id. So they get every light, shadow, GI and motion vector the rest of the scene has.
- **Shading.** T8.1's two-sided foliage model, so blades glow with the sun behind them. The root takes the colour of the ground below it (from T11.2's pages), and with distance the whole blade does, so the grass ends without an edge. The
  foliage model sends part of the light through the blade; in a meadow the blades behind it return that light, so the colour is raised to match.
- **Wind.** 128 x 128 texels of 2 m with gusts and swirls that travel with the environment's cloud wind, after Acheron v15's wind field.
- **Interaction.** 512 x 512 texels of 12.5 cm around the camera hold how far blades are pushed and where to. Characters, moving rigid bodies and `Grass Pusher` entities write into it; it fades over the recovery time.

Source: Wohllaib, Procedural Grass in Ghost of Tsushima (GDC 2021). Implemented from the description.

### Passes and costs
RTX 4070 Laptop, 2560 x 1440 output, render scale 0.67, eye height 1.7 m in the meadow of `--large-terrain 4 --grass`.

| Pass | Default (every blade up to 14 m, 2.43 M blades) | `--grass-full 32` (4.88 M blades) |
|---|---|---|
| Grass Maps (height, normal, density, wind) | 0.19 to 0.38 ms | 0.38 ms |
| Grass Bend | 0.012 ms | 0.013 ms |
| Grass Culling | 0.035 ms | 0.068 ms |
| Grass (mesh shaders into the visibility buffer) | 0.592 ms | 1.105 ms |
| Material Resolve, with against without grass | 1.161 / 1.074 ms | 1.147 / 0.857 ms |
| **Frame span with / without grass** | 5.422 / 4.162 ms: **+1.26 ms** | 6.106 / 4.324 and 6.066 / 4.301 ms: **+1.77 ms** |

Blade counts are upper bounds (every mesh shader group full). The goal was 2.0 ms for about 5 M blades. Single passes are those of the last frame, spans are averages over 270 frames. Grass covers pixels for which GTAO
would search further, so that pass gets cheaper. Traced reflections skip blades: with them the default view cost 0.8 ms more, for glints of sky.

### Authoring, switches and CLI
- **Create → Grass (Large Terrain)**: density, height, width, droop, wind, distances, recovery time, roughness and two colours in the Inspector. The first enabled one counts.
- `Grass Pusher` on any entity makes it push blades aside; characters and moving rigid bodies do so by themselves.
- **Render Settings → Grass** (`RenderSettings::grass`), `--no-grass` in the editor and the game: off = no blades, no passes.
- `--large-terrain 4 --grass`: test scene with a character and three spheres in the grass. `--grass-full m` sets the distance up to which every blade is drawn. `--camera-on-ground`: the height in `--camera` counts from the terrain.
- Log: `Grass: blocks, mesh shader groups (up to N M blades), pushers`. The blade count is an upper bound: every group full.

### Code map
- `Shaders/World/Grass.hlsli`: places, blade shape, maps. `Grass.hlsl`: maps, bending, wind, culling, mesh shader.
- `Engine/Source/Render/GrassSystem.{h,cpp}`: view windows, blocks, pushers, passes.
- `Shaders/World/Meshlet.hlsl`: the grass branch of the material resolve.
- `GrassComponent`, `GrassPusherComponent` in `Engine/Include/Acheron/World/Components.h`.

### Verification
- Debug layer: 0 errors with one and four viewports, in flight at 12 m/s, and with `--forward` (no blades there).
- Pictures looked at from eye height, 60 m up and in flight: no edge where the grass ends, no blades on roads and bare soil. Blades lie flat around the character's feet and part around the spheres.
- Far blades were half as bright as the ground at first, because the foliage model lets half of the light pass; the colour now makes up for it.
- 40 consecutive frames in the wind at 1440p, compared block by block (64 px): no block jumps. Looked at up close, blades keep their shape from frame to frame; blades that move show some fine grain.

![Meadow at eye height](img/t11_4_meadow.png)
![A character bends the grass](img/t11_4_character.png)

### Known limitations
- Only on the large terrain, and only in the visibility-buffer path: `--forward` and `--csm --forward` draw no blades.
- Blades cast no shadow into the shadow maps; near the camera the screen-space contact shadows stand in.
- Rays (GI, reflections) do not see blades.
- Motion vectors contain a blade's flutter, but not the gust that moves over it.
- One kind of grass per scene.

## T11.5: trees

Oaks, birches, firs, shrubs and ferns are grown by the engine, with real leaf geometry. They bend, swing and flutter in the wind, and turn into impostors (T10.6) far away.

### Technique
- **Skeleton.** Broadleaf trees use space colonisation: a crown of overlapping lobes is filled with points, every point pulls at the nearest twig, twigs grow towards the mean pull, and points that were reached vanish. Firs are built from whorls of
  branches that hang low down and rise at the top. A branch is as thick as all it carries (pipe model, exponent 2.3).
- **Mesh.** Bark is one tube per branch with a root flare. A leaf is two triangles folded along its midrib, a branchlet of fir twelve narrow, uneven twigs. There is no alpha testing: every leaf is geometry, so the visibility buffer and the virtual shadow
  maps draw it like anything else. Leaf normals lean outwards from the crown, which therefore shades like one round volume.
- **Levels of detail.** Leaves cannot be simplified by collapsing edges. Each tree brings its own four levels: 100, 42, 16 and 6 % of the leaves, and those that stay grow to cover for the others; thin twigs drop out. All levels share one vertex buffer.
- **Wind.** Three levels, in world space. The trunk bends with the square of the height, in gusts that travel over the forest at the speed of the ones in the grass. Branches swing, each main branch with its own phase. Leaves flutter around their
  stalk. A vertex stores its share of branch and leaf motion and the phase in the unused magnitude of `tangent.w` (22 bits), so the vertex format did not change. The impostor follows the trunk, so the swap does not jump.
- **Material.** One material per tree: the left half of a 1024 x 1024 atlas is bark, the right half four leaves. A thickness channel separates them, so T8.1's two-sided foliage model lets light through the leaves but not through the bark.
- **On demand.** A tree is grown (10 to 20 ms) the first time a scene refers to it; the atlases stay in the derived data cache.

Sources: Runions, Lane and Prusinkiewicz, Modeling Trees with a Space Colonization Algorithm (2007); Shinozaki's pipe model; Sousa, Vegetation Procedural Animation and Shading in Crysis (GPU Gems 3). Implemented from the descriptions.

### Passes and costs
RTX 4070 Laptop, 2560 x 1440 output, render scale 0.67, eye height in the forest of `--large-terrain 2 --biome --grass` (233,383 plants on 16 tiles, about 1,100 of them meshes). Frame spans, 300 frames, three rounds:

| | Round 1 | Round 2 | Round 3 | Mean |
|---|---|---|---|---|
| Forest and grass | 9.761 | 9.469 | 9.469 | 9.57 ms |
| `--no-biomes` (grass alone) | 5.380 | 5.312 | 5.203 | 5.30 ms |
| Forest, tree wind on | 9.664 | 9.441 | 9.886 | 9.66 ms |
| Forest, `--no-tree-wind` | 9.737 | 9.657 | 9.361 | 9.59 ms |

The forest costs **4.3 ms** in this view, the wind nothing that stands out from the noise. Where the time goes, from one frame each:

| Pass | With the forest | Without |
|---|---|---|
| Material Resolve | 2.82 ms | 0.90 ms |
| Visibility, both phases | 1.01 ms | below 0.1 ms |
| Impostors, cross-fade included | 0.59 ms | - |
| VSM Render Pages | 0.35 ms | below 0.1 ms |
| GTAO | 0.62 ms | 0.32 ms |

Foliage is expensive to shade: the two-sided model, and triangles of a few pixels. From 60 m up, where impostors fill the view, they take 2.6 ms and the frame 10.7 ms.

### Authoring, switches and CLI
- **Create → Tree: Oak / Birch / Fir** places one tree. Foliage and biome species can use `builtin://mesh/tree_oak`, `tree_oak_young`, `tree_birch`, `tree_fir`, `tree_fir_young`, `shrub` and `fern` with the materials `Oak Tree`, `Birch Tree` and `Fir Tree`.
- **Create → Biome (Large Terrain)** now plants oaks, birches, firs, young firs, shrubs and ferns.
- Wind strength is the species' or foliage's `Wind Strength` times the environment's cloud wind; its heading is the cloud heading.
- **Render Settings → Tree Wind** (`RenderSettings::treeWind`), `--no-tree-wind` in the editor and the game: trees stand still.
- Test scene: `--large-terrain 4 --biome --grass --camera-on-ground`.
- Log: `[Trees]` lists triangles per level, vertices and time for each tree that was grown.

### Code map
- `Engine/Source/World/TreeGenerator.cpp`: skeletons, meshes, levels, atlases, builtin trees, self-test.
- `Shaders/World/WorldShared.hlsli`: `MakeTreeSway`, `TreeOffset`, `TransformVertex`, `TransformTriangle`. `Impostor.hlsli`: `ImpostorSway`.
- `MeshData::lods`, `MeshData::windHierarchy` in `AssetDatabase.h`: levels and wind data that come with a mesh.

### Verification
- Self-test "T11.5: generated trees": every tree is the same twice, has four levels that shrink, valid indices and wind data, the asked height, and a trunk whose foot stands still.
- Debug layer: 0 errors at eye height, from 60 m up, with `--forward`, and with four viewports.
- Pictures looked at from eye height, from the road and from 60 m up; no visible repetition from above, impostors and meshes match in colour.
- Popping: 300 consecutive frames at walking pace (2 cm per frame, no wind) and 105 at 7 m/s, compared block by block (64 px): no block jumps. The fast run is weak evidence, because leaves change a lot from frame to frame there.
- Found on the way: far shrubs in the shade shone blue. Leaf normals follow the crown, so on impostors many point away from the viewer, and the Fresnel term took that for a grazing view of a mirror. Foliage now uses the unsigned angle, and leaves in
  the sun's shadow reflect less sky. This also applies to grass and older foliage.
- Firs first had wide tufts that looked like fern fronds; that shape is the fern now.

![In the forest](img/t11_5_forest.png)
![From above](img/t11_5_above.png)
![At the road](img/t11_5_clearing.png)

### Known limitations
- A single `Create → Tree` entity that is ray traced is seen by rays without its wind.
- Every tree of a kind has the same shape; size and rotation vary.
- Impostors do not swing their branches or flutter.

## T11.6: deformable snow and mud

Near the camera, snow and mud lie on the large terrain with real depth. Feet, rolling and sliding bodies press them down, push up a rim, and leave prints and trails that fill up again with time and snowfall.

### Technique
- **Cover.** Terrain vertices of the finest level rise by the depth of the cover: the snow layer (or the snow weather brings, except on rock) times `Snow Depth`, the dirt layer times `Mud Depth`. The rise fades out before the terrain's
  levels start to blend, at 90 m at most. Collision stays on the ground below, so feet sink in.
- **Map.** 2048 x 2048 texels of 3.1 cm over the 64 m around the camera (R16F) hold how far the cover is pressed: 0 untouched, 1 down to the ground, below 0 the rim. Texels are named by their place on the terrain; the map scrolls by
  wrapping and only tiles that come into the window are cleared.
- **Touched tiles.** A mask of 128 x 128 tiles, one per terrain quad (0.5 m, 16 x 16 texels), says where anything was pressed. A small pass lists the tiles that were touched, have something on them, or scrolled in; only those are updated. Shading reads the mask first.
- **Stamps.** Up to 64 capsules per frame. For a character, the soles: the lowest vertices bound to each foot bone (or shin, where a skeleton has no feet), moved by this frame's pose, so prints come from the animation. For moving rigid
  bodies and `Grass Pusher` entities, the sphere inside them along the way since the last frame, so fast ones leave no gaps. The deepest press wins; what only skims the surface hardly leaves a mark, so steps stay apart.
- **Geometry.** The terrain's mesh shader leaves out touched quads within 24 m, and a second mesh shader draws them with a vertex per texel (4 groups of 8 x 8 cells). Tiles count as touched when a neighbour is, and the depth fades to
  flat before 24 m, so the edges meet the coarse quads without cracks. They write their own ids into the visibility buffer; the material resolve builds the triangle again from the id.
- **Shading.** The slope of the map bends the normal, also beyond 24 m; pressed snow is a little darker and smoother, pressed mud dark and wet; the bottom of a print gets less ambient light.
- **Refill.** Everything returns to 0 over `Trail Lifetime`, ten times as fast at full Snow Amount. T7.7 (weather) will drive that amount.
- **Shadows.** Casters stay on the ground below the snow, or the snow would shade its own prints. The sun's shadow inside a print comes from the contact shadows.

Source: Acheron v15's `SnowTrail.hlsl` for the idea of a scrolling trail map with a rim; the geometry, the mask and the stamps from poses are new. Background: Barré-Brisebois, Deformable Snow Rendering in Batman: Arkham Origins (GDC 2014).

### Passes and costs
RTX 4070 Laptop, 2560 x 1440 output, render scale 0.67, `--large-terrain 2 --trails --snow 1`, camera 2.6 m up with all three trails in view, after 900 frames.

| Pass | Cost |
|---|---|
| Ground Deformation Tiles (what has work) | 0.011 ms |
| Ground Deformation (refill, stamps) | 0.013 ms |
| Ground Deformation List | 0.009 ms |
| Deformed Ground (mesh shaders) | 0.076 ms |

Frame span with and without `--no-ground-deform`, 500 frames, three rounds: 6.939 / 6.600, 6.748 / 6.410, 7.030 / 6.759 ms: **+0.32 ms**. The passes are a third of it; the rest is the material resolve, which rebuilds the fine triangles
and reads the map. Where nothing was pressed, the passes find nothing to do.

### Authoring, switches and CLI
- `Large Terrain` in the Inspector: **Snow Depth**, **Mud Depth**, **Trail Lifetime** (0 = prints stay). Both depths 0 = no passes.
- Snow comes from the painted snow layer, the snow line, or **Render Settings → Snow Amount** (`--snow x`).
- **Render Settings → Snow and Mud Deformation** (`RenderSettings::groundDeform`), `--no-ground-deform` in the editor and the game: off = flat ground, no passes.
- `--large-terrain 2 --trails --snow 1`: test scene in which a character walks and two balls roll in circles. `--large-terrain 2 --trails-mud`: the same on bare earth.

### Code map
- `Shaders/World/GroundDeform.hlsli`: map access, fine vertices, look. `GroundDeform.hlsl`: stamps, list, mesh shader. `Terrain.hlsli`: `TerrainCover`.
- `Engine/Source/Render/GroundDeform.{h,cpp}`: window, soles, stamps, passes.
- `Shaders/World/Meshlet.hlsl`: fine triangles in the terrain branch of the material resolve.

### Verification
- Debug layer: 0 errors in snow and mud, with four viewports, with `--csm` and with `--forward --csm` (flat ground there). GPU validation: see the `gbv_trails` row of `validate.ps1`.
- Pictures looked at from eye height, close up and from 14 m: grooves with rims, single footprints, no cracks between fine and coarse quads.
- Scrolling: the camera moves 64 m sideways past the trails, exactly one map width. The snow there is untouched; a map that kept old texels would show the trails again.
- The first version woke every tile of the map each frame (0.158 ms). Listing the tiles that have work brought that to 0.025 ms.
- Walls of one or two texels showed as a sawtooth in the contact shadows. They are three texels wide now, and vertices read the map through a 3 x 3 tent.

![Tracks in the snow](img/t11_6_snow.png)
![Grooves in mud](img/t11_6_mud.png)

### Known limitations
- Only on the large terrain and in the visibility-buffer path; `--forward` draws flat ground.
- What scrolls out of the 64 m window is forgotten.
- Each viewport keeps its own map; prints appear in it once something is within 34 m of its camera.
- Rays (GI, reflections) and shadow maps see the ground without snow.
- Sand has no layer of its own; the dirt layer with a larger Mud Depth stands in.
