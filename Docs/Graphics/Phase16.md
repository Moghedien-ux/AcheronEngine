# Phase 16 — The showcase

T16.2 to T16.4 (hero character, look, sequencer) are described where they were built. This file holds the last steps.

## T16.5 — Final performance pass (2026-12-24)

The hero scene (forest, 500k-triangle creature with fur and a cape, grass, DDGI, god rays), 2560x1440 out at scale 0.67, High, RTX 4070 Laptop.

![The hero scene at noon and at night](img/t165_hero.png)

| GPU frame span, 300 frames | Before | After |
|---|---|---|
| Noon, mean of 3 rounds | 14.39 / 14.53 / 14.51 ms | **13.50 / 13.04 / 13.37 ms** |
| Night, mean of 3 rounds | 15.15 / 15.22 / 15.35 ms | **14.07 / 13.62 / 13.91 ms** |
| Noon, 95 % of the frames within | 17.5 ms (both switches off) | **16.0 / 16.5 ms** |
| Night, 95 % of the frames within | 21.6 ms (both switches off) | **15.9 / 15.9 ms** |

A validation run shared the PC during all of these. Switches alone, night, alternating rounds: on 13.77 / 13.57 / 13.44, off 14.84 / 14.56 / 14.83 ms. `--phase3-demo`: on 5.73 / 5.62 / 5.36, off 5.77 / 5.44 / 5.40 ms (noise).

### What was done

- **Exact Cloth Shadows** (`RenderSettings::shadowClothPieces`, Rendering panel, `--no-cloth-pages`). Moving cloth used to invalidate every shadow page it *could* reach: a cape with 1.15 m tethers redrew 83 of the 140 pages of a frame. The GPU knows better: `SkinBoundsCS` already writes one sphere per meshlet of the pose, and now keeps last frame's beside it. The renderer sends a marker per meshlet instead of a sphere (`w` = infinity, `x` = where the bounds are, `y` = the instance), and `VsmChangedSphere` (`Vsm.hlsl`) turns it into one sphere around then and now. 140 -> 65 pages, 751 -> 363 draws, `VSM Render Pages` 1.77 -> 1.34 ms at a fixed frame. The first frame of a cloth, a changed level of detail and pieces of more than 128 meshlets take the old way.
- **Spread Shadow Updates** (`shadowTurnSpread`, `--no-shadow-spread`). The sun moves 0.08° about every 24 frames (a day lasts 24 minutes), and then every shadow page is wrong at once: a frame of 5-8 ms at noon and 10-12 ms at night where 1.2-1.5 are usual. Now the ten levels follow one every other frame, near ones first; the levels still waiting are read in the old light's space (`vsmLightOld`, `vsmOldLevels`, `vsmTurn`). The longest `VSM Render Pages`: 5.0 ms at noon, 6.4 ms at night. All at once when the sun jumps by more than 0.3°, when it turns around the zenith, or without camera-relative rendering. The moon's shadows follow in steps of 0.16°.
- **Order of the material tiles.** `MaterialClassifyCS` walks blocks of 8x8 tiles in Z order, so neighbours in the list are neighbours on the screen: `Material Resolve` 3.80 -> 3.63 and 3.00 -> 2.87 ms (its two paces, see below), same picture.
- **Skinned Bounds** read finished vertices through a `globallycoherent` buffer, past the cache: 0.12 -> 0.066 ms without the word.

Tried and dropped: a bin of its own for layered materials (no gain beyond the noise), no aliasing of the resolve's targets.

### Lesson: registers in the big shading shader

The first version of the spread shadows cost `Material Resolve` 0.4 ms **even when switched off**. Neither the branch nor the second matrix was the reason: a second page anchor (two more integers alive through the whole shadow filter) was. Both light spaces now share one anchor, and the lookup is within 0.05 ms of the shader without it. New per-pixel state in `SampleSunVsm` must be measured with the feature off, too.

### The budget (ms)

| Pass | Noon before | Noon | Night before | Night |
|---|---|---|---|---|
| Material Resolve | 3.92 | 3.28 | 3.92 | 3.72 |
| VSM Render Pages | 1.57 | 1.15 | 2.38 | 1.34 |
| Visibility (Phase 1) | 1.16 | 1.17 | 1.16 | 1.15 |
| Grass | 0.59 | 0.59 | 0.59 | 0.59 |
| Temporal AA | 0.52 | 0.50 | 0.51 | 0.51 |
| GTAO | 0.38 | 0.38 | 0.38 | 0.38 |
| Impostors + Cross-Fade | 0.66 | 0.67 | 0.66 | 0.66 |
| Motion blur (TileMax, Reconstruct) | 0.41 | 0.40 | 0.39 | 0.39 |
| Cloth Simulation | 0.30 | 0.29 | 0.31 | 0.30 |
| Skinning | 0.28 | 0.26 | 0.27 | 0.28 |
| GI Trace + Prepare + Denoise | 0.83 | 0.81 | 0.82 | 0.82 |
| Composite | 0.22 | 0.20 | 0.19 | 0.18 |
| Grass Maps | 0.20 | 0.20 | 0.20 | 0.18 |
| Fog Inject + Apply | 0.30 | 0.32 | 0.32 | 0.30 |
| Fur Culling + Density | 0.26 | 0.26 | 0.26 | 0.26 |
| Impostor Shadow Culling | 0.12 | 0.12 | 0.20 | 0.14 |
| God Rays March | 0.12 | 0.11 | 0.11 | 0.11 |

### Tools

- `bench.ps1 showcase`: noon and night, `SHOWCASE_OK` when 95 % of the frames keep 16.67 ms. Never touches the baseline.
- `--pass-log "<GPU pass>"`: how one pass's time is spread over a run, and its course. It showed both the shadow hitch and the two paces that an average hides.

### Verification

Self-test passed. 90 frames under the debug layer without an error: noon, night, `--forward`, `--csm`, both switches off, two viewports, `--phase3-demo`. GPU validation of the changed shadow shaders: see T16.6.
Pictures with exact cloth shadows on and off are the same with `--no-tree-wind` (largest difference 6 of 255, as between two equal runs). Spread on and off: mean 0.17-0.18 of 255, because the shadows stand at another moment of the turn.

### Known limitations

- **`Material Resolve` has two paces**, about 2.9 and 3.7 ms for the same picture. It changes only at the frames where adaptive shading takes its probe, in some runs never. Target compression, shared memory, the async queue and the pipeline cache are ruled out; what remains is the driver or the GPU, outside the engine's reach.
- Shadows of trees and other plants stand still (repair of 2026-12-25, at the end of T16.8).
- Shadows of the far levels follow the sun up to 20 frames late (0.08° at most).

## T16.6 Packaged demo release

The hero scene as a game of its own: a folder of 136 MiB with `AcheronGame.exe`, made with

```
AcheronStudio.exe --hero-demo --frames 60 --package <folder>
```

It has the settings menu (picture, sound, controls, general, load, save), compressed packages read through DirectStorage and the shipped shaders and pipeline list. The release notes are in [`Docs/Release.md`](../Release.md).

### The first start

A game's first start on a computer used to wait for the graphics driver: 291 pipelines, 516 s of processor time, 30.4 s until the first picture, with an empty window.

| Packaged hero scene, RTX 4070 Laptop, 28 threads | Before | Now |
|---|---:|---:|
| First start, until the first picture | 30.4 s | 6.3 to 7.0 s |
| Second start | not measured | 1.8 to 2.0 s |

- **Only what the game asks for.** `pso_cache.bin` now also lists which pipelines were ever used. A game waits for those (147 of 291 in the hero scene) and for all small ones (shaders below 100 KiB; the other 85 cost next to nothing). The rest is made on a quarter of the cores with the lowest priority while the game runs, about 30 s at the first start.
- **The packager knows them** from the frames the editor has drawn: with `--package` the list is written again at the end of the run, in the editor's *Package* it holds what the session has shown. With fewer than 30 frames it takes the pipelines of earlier sessions as well.
- **No asking out of habit.** The renderer asked whether the full versions of the shading shaders were ready although the lean ones draw. That alone kept 20 large pipelines on the list. `PipelineCache::canUse` answers without waiting and without counting as use.
- **`TerrainVt.Layers`** contained the layer function eleven times. One loop around one call: 14 s of the driver become 3 s, the picture stays the same (largest difference 5 of 255, mean 0.006).
- **A stand-in instead of a stop.** If a shading version is wanted for the first time while the driver still works on it, a finished version that can do more draws the same picture; if there is none, one that can do less does for a moment. The wanted one is next in line.
- **The window shows something** after a moment: title, bar and a line of text (`Runtime/StartPicture.h`), translated like every other text of the menu.
- **Closing does not wait.** The driver cannot be interrupted, and a game closed early would have waited 21 s for the background work. `GfxDevice::endsProcess` saves what is there and ends the process, except with the debug layer or an exception on its way.

### Long frames of the first fight

The packaged `Duel` sample had frames of 290, 40 and 27 ms at the first blow. The first came from motion-blur pipelines (now always made before the start), the others from working out the ragdoll and the hit bodies of a mesh with 500,000 triangles. Both now happen when the character appears, and take a quarter of the time (36 to 9 ms for each of the two sets of bodies): the calculation selects the few ranks it needs instead of sorting every point twice. The longest frame of the fight is 14 ms, apart from waits for the graphics card, which was shared with a validation run.

`--pso-report` lists the shader size, the driver's time and the first use of each pipeline, and in the game every frame over 20 ms with its steps.

### Verification

- Self-test passed. Debug layer without an error: all six menu pages of the package; in the editor the hero scene, `--forward`, `--csm`, two viewports, `--phase3-demo` and `Duel`.
- Pictures looked at: the start picture in English and German, all menu pages.
- An editor start without any compiled shader: 13.9 s, the next one 5.7 s (the pipelines nobody had asked for are finished then), without errors.
- GPU validation of T16.5's shadow shaders (hero scene at night, 960 x 540, 40 frames): 0 errors. That of the packaged game is part of the full validation.

![Start picture](img/t166_start.png)
![Menu pages](img/t166_menu.png)

### Known limitations

- What a game shows only later is not on the list unless it was seen before packaging. Play through the game once in the editor, then package. A large material graph that nobody has seen can still stop the picture for seconds, only in the first half minute after the very first start.
- The driver forgets its work after a driver update: the next start is a first start again.
- Characters that appear in the middle of the game prepare their bodies at that moment, about 16 ms for a mesh with 500,000 triangles, once per mesh.
- The demo is not signed; Windows warns when it was downloaded from the internet.

## T16.7 Sample scene with scanned models: the cove

`Content/Scenes/Cove.achscene`: an expedition finds an abandoned pirate cove at sunset. 4,294 entities from 42 glTF files; 16.4 million source triangles, 108 million as placed; 4K scans. It exists to show the engine with the kind of models a studio would bring, and it found four gaps that every game with bought or scanned models would have met.

```
powershell -NoProfile -ExecutionPolicy Bypass -File Tools\samples\fetch_cove.ps1     # once: 1.9 GB of free models
build-acheron\AcheronStudio.exe --scene ../Content/Scenes/Cove.achscene
```

Without the models the scene opens with its ground and people only. `node Tools/samples/make_cove.js` makes the scene and its ground again; needed only to change the layout.

![Camp](img/t167_camp.png)
![Ship](img/t167_ship.png)
![Pier](img/t167_pier.png)

### Models and licences

| What | From | Licence |
|---|---|---|
| Ship, fort, pier, cliffs, rocks, trees, shrubs, grass, props, ground textures (38 models of the 40 that `fetch_cove.ps1` loads, 2 ground textures) | [Poly Haven](https://polyhaven.com) | CC0: any use, no credit needed. Not in the repository |
| Three people and their animations (`Content/Cove/People`) | [Microsoft Rocketbox](https://github.com/microsoft/Microsoft-Rocketbox) | MIT: any use, keep `LICENSE.md` with them |
| Fire, ocean, sky, clouds, the shape of the beach | the engine and `make_cove.js` | own |

`Tools/samples/convert_people.py` (Blender) turned the FBX characters into glTF: the clips were made on another rest pose, so each bone takes its direction in the world.

### What the engine learned

- **Cut-out materials** (`MaterialAsset::cutout`, Inspector *Cut Out*; `RenderSettings::cutouts`, checkbox *Cut-Out Materials*, `--no-cutouts`). Leaves and torn sails take their holes from the alpha of the colour texture, seen from both sides, in the visibility buffer, both shadow methods, the forward path, impostors and every ray. They are drawn once, after occlusion culling.
- **Leaves keep their area with distance.** Edge collapses shrink a 3 cm leaf to nothing, so trees stood bare from 40 m on. For leaf meshes a coarser level now drops whole leaves, picked by a hash, and enlarges the others about their middle until the area is that of before (the idea of Cook et al., "Stochastic Simplification of Aggregate Detail", 2007, inside the cluster hierarchy). In the test view at 40 m the crowns match the full model with 414,000 triangles in the cut. `buildClusterHierarchy(..., &leaves)`.
- **glTF:** `alphaMode` MASK and BLEND, opacity maps beside the colour map (`x_diff.jpg` + `x_alpha.png`), `KHR_texture_transform`, `KHR_materials_emissive_strength`. `doubleSided` counts when the surface really is an open sheet (more than 15 % open edges); exporters set it on everything. Cut-out materials named like a plant let light through.
- **Large meshes are cooked once** into streaming clusters (derived data cache) when they are imported: a tree of 1.07 million triangles 28 s before, 3 s the first time now, 0.2 s from then on.

### Costs

RTX 4070 Laptop, 2560 x 1440 at 67 %, 3 rounds, whole graphics frame:

| View | With cut-outs | `--no-cutouts` |
|---|---:|---:|
| Camp and ship | 7.71 ms (7.62-7.79) | 7.55 ms |
| Trees and shrubs near | 8.31 ms (8.20-8.45) | 7.91 ms |
| Hero scene, noon (no cut-outs in it) | 13.59 ms (13.18-13.80) | 13.52 ms |

The hero scene was at 13.3 ms after T16.5; 13.6 is inside its usual spread of rounds, but a small cost of the wider shaders cannot be excluded.
Packaged as a game (2.6 GB) at 1600 x 900: 113 to 154 frames per second on average in five views, longest frame 13.5 ms, start 1.9 to 2.5 s once the driver knows the shaders. The packager does not copy licences: put `Content/Cove/People/LICENSE.md` beside the game when passing it on.

### Verification

- GPU validation of the cove at 960 x 540, 24 frames: 0 errors with virtual shadow maps, `--csm` and `--forward`.
- Self-test passed, with a new check: a crown of 24,000 triangles keeps 100 % of its area over 11 levels, down to 32 triangles.
- Debug layer without an error: the cove, `--forward`, `--csm`, `--no-cutouts`, the packaged game. The validation rows `dbg_cove` and `gbv_cove` run where the models have been fetched and say so where not.

### Known limitations

- Ropes 2 cm wide are thinner than a pixel from about 30 m and look dashed.
- Trees placed as plain meshes do not move in the wind; trees of a biome or `Foliage` do.
- `--forward`, rays, mesh colliders and cloth use the copy of a cooked mesh in memory, which has at most 16,384 triangles (since T10.5 in packages, now in Studio too): larger leaves near the camera with `--forward`. A piece that needs its exact shape for collision gets a collider mesh of its own.
- The people are older models of 7,100 to 8,700 triangles, made for crowds. They fit the scene; a main character needs a better model.
- Opening the scene in Studio takes 4.5 to 7.5 s, because the source files are read to see whether they changed. A package does not do that.
- The end of the right headland shows the ground between two scanned pieces.

## T16.8 Large test world: the valley

`Content/Scenes/Valley.achscene`: 4 x 4 km of land, a river with a waterfall, a forest, a ruined town, a village with people, herds of machines, birds, butterflies, pollen, mist and shafts of light. 5,781 entities, 1.6 million plants of 21 kinds around the camera, 51 scanned models and 23 scanned surfaces. It exists to answer one question with numbers: does the engine hold 60 frames per second when a world is large, dense and busy at the same time? A camera flies 700 m through it in a minute.

```
powershell -NoProfile -ExecutionPolicy Bypass -File Tools\samples\fetch_valley.ps1     # once: 2.9 GB of free models
build-acheron\AcheronStudio.exe --scene ../Content/Scenes/Valley.achscene
```

Press Play for the flight. `node Tools/samples/make_valley.js` makes the scene, its height map and its layers again; `make_machines.js` the two machines. Butterflies, pollen, leaves and birds are effects of this scene (`Content/Valley/*.achfx`), not parts of the engine.

![Herd in the morning light](img/t168_meadow.png)

![Gate of the village](img/t168_village.png)

![Bridge over the river](img/t168_river.png)

### Models and licences

| What | From | Licence |
|---|---|---|
| Trees, shrubs, flowers, rocks, props, ground textures | [Poly Haven](https://polyhaven.com) | CC0. Not in the repository |
| Six people and their animations (`Content/Valley/People`) | [Microsoft Rocketbox](https://github.com/microsoft/Microsoft-Rocketbox) | MIT, keep `LICENSE.md` with them |
| Land (noise and simulated rain), machines, buildings, bridge, effects | `make_valley.js`, `make_machines.js`, the engine | own |

### Speed of the flight

RTX 4070 Laptop, 2560 x 1440 at 67 %, 3,600 frames, first 120 left out:

| | GPU per frame | Longest | Over 20 ms | Over 16.7 ms |
|---|---:|---:|---:|---:|
| Before | 18.53 ms | 67.4 ms | 765 | not counted |
| Now, fixed resolution (4 flights) | 15.2-15.6 ms | 22.5-26.0 ms | 14-27 | 549-812 of 3,480 |
| Now, dynamic resolution with room (50-74 %, 2 flights) | 14.3 ms | 22.7 and 28.7 ms | 7 and 5 | 120 and 115 of 3,480 |

So the average holds 60 fps, but at a fixed 67 % one frame in four to six is late. With dynamic resolution one in 30 is.

What brought it there:

- **Plants in the static shadow layer** (`shadowPlantLayer`, *Plants in the Shadow Cache*, `--no-shadow-plants`). Plants that sway counted as moving, so an animal walking through a wood drew the whole wood into the shadow map again.
- **No full shadow reset on a journey.** The depth range of the shadow map has 512 m of slack, and newly placed plants redraw only the pages they touch, a sixteenth of them per frame. Another level of detail of an object that stands still redraws nothing: finer pages near the camera are new anyway.
- **Shadow pages leave earlier when the pool is full** (after 12 frames above 90 %, 60 above 75 %, else 240). A full pool cost 4.7 ms per frame in the town.
- **Plants may be coarser** (`foliageLodScale`, *Plant Error (x)*, `--foliage-lod`, 8). Among leaves and needles it does not show; at 40 trees fall apart. The error counts rendered pixels, not those of the window.
- **Impostors as cards** (`impostorCards`, *Impostor Cards*, `--no-impostor-cards`). The depth test rejects hidden ones before they are shaded.
- **Cluster selection** skips the camera cut outside the view and the shadow cut of things without a shadow. The cluster pool is 512 MiB: with 256 a detail was awaited 1,385 ms on average, now 396 ms.
- **Dynamic resolution keeps room** (`drsRoom`, *DRS Room*, `--drs-room`, 12 %). It aimed at 16.6 ms exactly, so 1,215 to 1,277 of 3,480 frames were later than that. `--drs-room 0` is the old behaviour.
- **No slow cores.** Windows 11 may run a program in the background on efficiency cores at a low clock. One flight took 25 ms per frame that way, all of it processor time. The engine now asks for full speed; four flights since then were normal, which does not prove that this was the cause.

### What else the engine learned

- **Scanned ground** (`GroundTexturesComponent`, `--no-ground-textures`): scanned materials on the layers of a large terrain, mixed into its virtual texture.
- **Height maps from other programs**: square grey pictures (8 or 16 bit) and `.r16`.
- **Plants of several parts** (trunk, branches and needles as own meshes and materials), **species in water** (*In Water*; all others now keep out of rivers and lakes), leaves of glTF plants flutter.
- **Rivers have a colour** (`absorption`, `crestGlow`).
- **Equal building blocks share one mesh**, and the index buffer grows when it is full.
- Cut-out pictures take the colour around a hole into it, so leaves have no dark rims; an opacity map that an exporter forgot to link is found by its name.

### Costs of the switches

The first 18 s of the flight, 1,200 frames each, means of 3 rounds. The rounds differ by 0.1 to 0.6 ms, so smaller differences say nothing.

| Variant | GPU per frame | Longest | Over 16.7 ms (of 1,080) |
|---|---:|---:|---:|
| Everything on | 15.56 ms | 23.1 ms | 245 |
| `--no-shadow-plants` | 17.27 ms | 43.3 ms | 679 |
| `--no-impostor-cards` | 24.39 ms | 43.6 ms | 1,074 |
| `--foliage-lod 1` | 66.21 ms | 120.6 ms | 1,080 |
| `--no-shadow-spread` | 15.25 ms | 40.3 ms | 171 |
| `--no-ground-textures` | 15.75 ms | 23.9 ms | 305 |
| `--cluster-pool 256` | 15.25 ms | 23.5 ms | 185 |

Spreading the shadow pages costs 0.3 ms on average and halves the longest frame. A cluster pool of 256 MiB is 0.3 ms cheaper, but details arrive later (see above), so 512 stays the default. The scanned ground costs less than the rounds differ.

### Verification

- Self-tests passed, 0 errors of the debug layer; new ones: equal blocks share a mesh, height pictures of 8 and 16 bits.
- `validate.ps1`: 14 rows with the debug layer or GPU validation, among them the valley on the main path, with `--forward` and with GPU validation, 0 errors; packaged game, saving and loading, golden pictures: `VALIDATE_OK`.
- Pictures looked at: meadow, wood, village, bridge, river, waterfall, places along the flight, rain, storm, dusk and night.
- `fetch_valley.ps1` was run completely: 432 files, checksums right.

### Known limitations

- Shadows that plants throw on the ground stand still in the wind (see the repair below).
- `--forward` and `--csm` are far too slow for this scene (57 and 44 ms at 1520 x 900 in the meadow): they have neither the plants' shadow layer nor per-page culling. They work, but a world like this needs the main path.
- The first picture takes 8 to 9 s, when the driver knows the shaders.
- The people are the old low-detail Rocketbox models in modern clothes, and the machines are simple own designs. They fill the scene; they do not show what a studio's characters would look like.
- Dynamic resolution hides part of the load: in the densest places the picture is computed at 50 to 60 % of the width and height.
- One graphics card was measured, a laptop RTX 4070 with 8 GB.

### Code map

- Scene: `Tools/samples/make_valley.js`, `make_machines.js`, `fetch_valley.ps1` (uses `fetch_cove.ps1`), `convert_people.py`.
- Shadow layer and soft changes: `WorldRenderer.cpp` (`casterLayout`, `kVsmSoftChange`, `kVsmDepthSlack`), `Vsm.hlsl`, `VsmCommon.hlsli`, `Impostor.hlsl`, `ImpostorSystem.cpp`.
- Plants: `BiomeSystem.cpp` (`collectBlockers`, parts), `BiomePlace.hlsl`, `ClusterHierarchy.cpp` (`simplifyLeaves`), `ClusterLod.hlsl`.
- Ground: `TerrainVt.cpp`, `TerrainVtScan.hlsl`, `TerrainGenerator.cpp`. Blocks: `Building.cpp`. Dynamic resolution: `RenderSettings::drsAimMs`.

### Repair of 2026-12-25: false shadows on swaying plants

A page of the virtual shadow map is kept for seconds, and it held a plant in the pose of the frame in which it was drawn. The plant swayed on and
its sunny side then lay in its own old shadow: dark cones on pines, stripes on their edges. The shared air of T26.3 made it worse (the first page
was drawn before there was a wind map), and thicker clouds hid it from the parity test until T26.16.

- The pages now always hold plants **at rest** (`PLANTS_AT_REST` in `Vsm.hlsl`), for the sun and for local lights.
- The surface of a plant asks for the place it has at rest: Material Resolve has the triangle's vertices without wind anyway (`SurfaceInput::toRest`).
  Where no page is there, the seen place is asked for instead: pages are requested from the depth buffer.
- Cascades (`--csm`, `--forward`) are drawn anew every frame and keep the swaying pose.
- `cmp_forward_parity`: 0.670 % -> 0.385 % of the pixels; without clouds 1.049 % -> 0.721 %, the rest are shadow edges and the still shadows on the
  ground. With cascades on both sides it is 0.079 %.
- Impostors are not changed: they ask for the seen place as before.
- Cost (2560x1440, 67 %, 8 and 5 rounds): 3000 trees 1.03 ms against 1.02 ms in Material Resolve; the valley 3.36 against 3.09 ms on average, where
  the pass jumps between its two paces on both sides, so the difference is not separated from noise.
- Seen while measuring: Material Resolve is about 0.35 ms slower in the first one or two runs after any change of the shader and settles then,
  probably when the driver has optimized it in the background. Measure a changed shader only after some runs.

![Before, after, forward renderer](img/t168_plants_at_rest.png)

