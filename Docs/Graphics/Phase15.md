# Phase 15

## T15.1 Multithreaded frame

`RenderSettings::multithreadedFrame`, editor checkbox "Multithreaded Frame", `--no-mt-frame` (editor and game), `--frame-threads N` (editor; 0 = automatic, at most 8). The picture is the same either way.

### Where the frame went

New in the profiler: CPU sections. `ScopedCpuTimer lap("A"); ... lap.next("B");` times consecutive sections, `ACH_PROFILE_SCOPE` a block. With `--frames` the summary prints their averages after frame 30 (nested, waits for the GPU and the display counted apart), and the passes that take longest to record.

The 10,000-object scene (`--objects 10000 --lights 64`), before: 7.3 ms of work per frame, of which 3.5 ms went to building the instance list, 1.7 ms to transforms (the editor and the renderer each update them), 0.4 ms to freeing hash maps, 0.3 ms to recording. The reasons were not a lack of threads:

- Every component access looked its pool up in a map keyed by type name, which hashes the name each time. A component type now has a number, and its pool is one array access away (`ECS/Registry.h`).
- Last frame's transforms and levels lived in two hash maps that were rebuilt every frame, one allocation per object. Now one slot per entity index with its generation and the frame it was drawn in (`WorldRenderer::m_history`).
- The instance list was a new allocation of 1.8 MB every frame, so every frame paid for page faults. The lists are kept (`FrameScratch`).

These help on one thread too, so `--no-mt-frame` has them. "Off" is therefore not the old cost; the table lists both.

### What runs in parallel

- **Loops.** `JobSystem::parallelFor` hands out chunks through one counter. The caller takes chunks as well and waits only for chunks that are already running, never for a worker to come free. Before, each chunk was a queued task with a future, so a frame could stand behind a long shader compile. No allocation per loop, loops may nest, exceptions reach the caller. Handing out chunks balances the load, so work stealing between queues was not needed; nor were dependency counters, as the stages of a frame follow each other.
- **Transforms.** Parts of the hierarchy that don't depend on each other. A list with more than 128 children is cut into pieces once its parent is done.
- **Animation.** One pose per task. Parts of a character that share a pose copy it afterwards.
- **Instances.** Per object: lookups, matrices, bounds of the pose, pose hash, last frame's place. A serial loop then goes through them in order for all that depends on order or on shared state (levels, skin slots, shadow invalidation, emissive triangles).
- **Command lists.** A long batch of the render graph is recorded in parts of about equal time, each into its own list, submitted together. The time comes from the last frames (smoothed, per pass). A part is at least 0.08 ms, as another list costs about 0.02 ms. All pass callbacks were checked: they change nothing but their own captures. New passes must keep to that. The GPU profiler sorts its results by time, because lists finish in any order.

The render graph is compiled in 0.1 ms and particles are set up on the GPU, so both stay on the main thread.

### Results

RTX 4070 Laptop, Core i7-14700HX (8 fast and 12 small cores, 28 threads). CPU work per frame without waits, in ms, 1440p output at 67 %, 3 rounds of 600 frames, median (range):

| Scene | Before, one viewport of 798x491 | `--no-mt-frame` | Default | GPU frame span off / on |
|---|---|---|---|---|
| 10,000 objects, 64 lights | 7.33 (one run) | 3.38 (3.27 to 3.40) | **2.59** (2.52 to 2.70) | 6.80 / 6.71 |
| Crowd of 50 characters | 4.07 (one run) | 3.97 (3.88 to 4.07) | **2.52** (2.41 to 2.54) | 20.35 / 20.11 |
| `--phase3-demo` | not measured | 1.31 (1.27 to 1.42) | 1.34 (1.20 to 1.65) | 5.65 / 5.59 |

The goal, 4 ms for 10,000 objects, is met. Small scenes gain nothing from threads. The GPU differences are within the noise: more command lists cost it nothing measurable.

Threads (`--frame-threads`, 798x491, 400 frames, one run each; other builds ran on the machine at the same time):

| Threads | 10k objects: frame | transforms (both) | instances | Crowd of 50: frame | animation | instances | recording |
|---|---|---|---|---|---|---|---|
| 1 | 3.10 | 0.79 | 0.87 | 3.29 | 0.28 | 0.77 | 1.35 |
| 2 | 2.62 | 0.46 | 0.66 | 2.79 | 0.21 | 0.59 | 0.98 |
| 3 | 2.23 | 0.34 | 0.63 | 2.57 | 0.19 | 0.45 | 0.79 |
| 4 | 2.30 | 0.31 | 0.58 | 2.29 | 0.17 | 0.44 | 0.65 |
| 6 | 2.07 | 0.24 | 0.54 | 2.20 | 0.16 | 0.41 | 0.66 |
| 8 | 2.16 | 0.24 | 0.53 | 2.18 | 0.15 | 0.42 | 0.59 |
| 12 | 2.19 | 0.26 | 0.54 | 2.23 | 0.17 | 0.41 | 0.62 |

Transforms scale 3.3 times on 6 threads, recording 2.3 times on 8, the whole frame 1.5 times. The rest of the frame (interface, graph setup, submission, driver) stays on the main thread. More than 6 to 8 threads bring nothing, hence the limit.

### Verification

- Self-test: every item of a loop runs once for many sizes, loops in loops, the thread limit, a loop finishes while all workers are busy with long tasks, exceptions arrive; 2,000 transforms in a hierarchy are bit for bit the same on one thread and on several.
- Pictures (`--deterministic`, 120 frames) of the 10k scene, phase3, forward and a crowd with a moving camera against the build before this step: 0.04 to 3.3 % of the pixels differ, at most 18/255. Two runs of the old build differ by as much (0.18 to 3.3 %, at most 18), so nothing changed that can be told from noise.
- Debug layer: 0 errors with 10k objects, 4 viewports, `--forward`, `--no-async`, `--no-mt-frame` and the crowd. New validation row `dbg_no_mt`. The GPU validation rows all run with threads on.

### Limits

- The serial part of the instance loop is about 50 ns per object and now the largest item for many objects.
- Other views (2 or 4 viewports) build their own instance list each; only the lookups are shared.
- Physics, audio and scripts still run on the main thread.
- A pass that takes long by itself (Skinned Bounds, GPU Skinning: one dispatch per part of a character) can't be split.

## T15.2 Fast reads: DirectStorage and compressed packages

A packaged game is about a third smaller, and detail that comes into view is there sooner, because many pieces are read at
the same time. Sources: Microsoft's DirectStorage documentation and headers (1.4.0), and its GDeflate notes (64 KiB tiles).

### How it works

- **Block file.** After cooking, the pak is cut into blocks of 64 KiB, each compressed by itself (GDeflate, best ratio, on
  all threads). A table at the end says where each block starts. Blocks that save less than 1/16 stay plain. Every offset in
  the engine stays the offset in the uncompressed file: only `Storage` and `AsyncFileReader` know about blocks.
- **Pak version 2.** Texture tiles and cluster pages start on a block, so a 64 KiB tile is one block and a 128 KiB page two.
  Games packaged before have to be packaged again.
- **Reads.** `AsyncFileReader` hands the streamers' reads to DirectStorage, up to 512 at a time. Reads up to 256 KiB (tiles,
  pages) have a queue of their own with high priority, whole mips another. Files stay open for 2 s after the last read.
- **Unpacking on the CPU**, by two to four threads of DirectStorage. Its GPU decoder is off on purpose: the GPU is what a
  frame waits for here, and the data goes through the streamers' staging memory anyway.
- **Loading a scene** uses the same way for reads of 512 KiB and more; smaller ones are unpacked by the thread that asks.
- **Terrain tiles** keep their own store (compressed heights, memory-mapped, T11.1). At 200 m/s over 16 km no tile was late.
- **Without the DLLs** plain files and plain paks work as before; a compressed pak stops with a message that names them.

DirectStorage lies in `External/DirectStorage` (header, two DLLs, licence); it is loaded at run time. Its telemetry is
switched off.

### Settings and code

| What | Where |
|---|---|
| Render Settings → DirectStorage | `RenderSettings::directStorage`, `--no-direct-storage` (editor and game) |
| Render Settings → Compress Packages | `RenderSettings::cookCompress`, `--no-pak-compression` |
| Block files, waiting reads, latency statistics, self-test | `Content/Storage.h/.cpp`, `StorageDirect.h` |
| Background reads | `Content/AsyncFileReader.h/.cpp` |
| Numbers in the log at the end of a run | "File reads: …" (`AssetDatabase::describeStreaming`) |

### Results

File cache emptied before each run. "Usable" = from the first frame that asks for a piece on screen until it is drawn.

| | one thread | DirectStorage |
|---|---|---|
| Statue flight (5,930 pages, pool 185 MiB): read, average | 33.6 ms | 3.3 ms |
| … page usable: average / 95% / worst | 68 / 233 / 713 ms | 31 / 100 / 124 ms |
| Megatexture flight: tile usable: average / 95% / worst | 14 / 49 / 66 ms | 9 / 23 / 26 ms |
| Packaged statues, compressed, first view: average / 95% | 120–132 / 217–233 ms | 38–66 / 52–78 ms |
| Packaged megatexture, compressed, first view: average / 95% | 144–153 / 254–262 ms | 48–89 / 56–106 ms |
| Packaged megatexture, plain, first view: average / 95% | 37–43 / 64–69 ms | 28–38 / 33–44 ms |

In the statue flight every page that took longer than 60 ms fell into the first 25 frames, when the whole scene is missing at once.

| Pak | plain | compressed | loads in |
|---|---|---|---|
| Statue gallery | 842 MiB | 524 MiB | 0.57–0.59 → 0.70–0.74 s |
| Megatexture | 314 MiB | 216 MiB | 0.31–0.32 → 0.38 s |
| Self-test scene | 89 MiB | 37 MiB | |

Frame time: no GPU pass is touched. Three alternating rounds, DirectStorage / one thread (GPU validation of another build ran beside them): phase3 2.475, 2.535, 2.464 / 2.505, 2.500, 2.429 ms; statue flight 1.874, 1.862, 1.910 / 1.872, 1.877, 1.899 ms.

### Verification

- Self-test "T15.2": 306 ranges of a plain and of a compressed file, waiting, through the thread and through DirectStorage,
  equal byte for byte; reads past the end, a missing file and a file cut short are refused; random data stays plain.
- Packaged games with the debug layer: 0 errors, compressed, plain and `--no-direct-storage`. Pictures: mean difference
  0.0002 (megatexture) and 0.006 (statues) of 255, because detail arrives in other frames.
- Without `dstorage.dll`: a plain package runs, a compressed one stops with the message.

### Limits

- The first burst of a scene can take a little over 100 ms (worst 124 ms in the editor, 115 ms packaged).
- On a fast SSD a compressed pak is not faster than a plain one, it is smaller. It pays off in download, disk space and on slow disks.
- Measured on one NVMe SSD. A hard disk was not tried.
- Whole mips (textures without tiles) are part of "File reads" but have no "usable" number.

## T15.3 Quality presets

Low, Medium, High, Ultra and Cinematic set resolution, sample counts, distances and switches together. Editor: **Quality Preset** at the top of Render Settings. Game: its menu (Esc). Both: `--preset low|medium|high|ultra|cinematic`; every other switch on the command line comes after the preset and wins.

**High** is the look everything is tuned for: the engine's defaults at 67 % render scale. A self-test keeps it that way. Without a preset nothing changes; the editor still starts at 100 % render scale and calls that "Custom".

### The table

`Render/QualityPresets.cpp` holds one row per setting. A new feature with a price adds its row there; nothing else is needed for editor, game and tests.

| Setting | Low | Medium | High | Ultra | Cinematic |
|---|---|---|---|---|---|
| Render scale | 50 % | 58 % | 67 % | 77 % | 100 % |
| Mesh and cluster error (px) | 2 | 1.4 | 1 | 0.75 | 0.5 |
| Cluster pool (MiB) | 128 | 192 | 256 | 384 | 512 |
| Grass: density, distance | 0.4, 0.6 | 0.7, 0.8 | 1, 1 | 1, 1.25 | 1, 1.5 |
| Sun shadow detail (levels) | -1 | -0.5 | 0 | 0 | +0.5 |
| Contact shadow steps | off | 12 | 16 | 16 | 32 |
| Ambient occlusion: directions, steps | 1, 4 | 1, 6 | 2, 6 | 3, 6 | 4, 8 |
| Near light bounce (SSGI) steps, rays | off | 6, no | 8, yes | 12, yes | 16, yes |
| Light probes updated | half | half | 1 | 1 | double |
| Reflections, many lights (ReSTIR), motion blur | off | on | on | on | on |
| Fog grid | 96x54x48 | 128x72x64 | 160x90x64 | 192x108x96 | 240x136x128 |
| Cloud steps | 32 | 48 | 64 | 96 | 160 |
| Characters with strands, narrowest strand (px) | 1, 1.0 | 2, 0.85 | 8, 0.7 | 8, 0.6 | 8, 0.45 |
| Adaptive shading, contrast (T15.4) | 0.2 | 0.15 | 0.1 | 0.07 | off |
| Sharpening | 0.35 | 0.3 | 0.25 | 0.25 | 0.2 |

Three things looked cheap to switch off and are not, because the scene then looks different instead of simpler. They stay on in Low:

- *Shadows of local lights.* Without them fires shine through stone.
- *Height maps.* They also decide how the layers of a terrain blend, so the ground changed its colour. Their cost there is 0.01 ms.
- *Strands on the nearest character.* The coat of T13.8 is made for distant ones and looks painted on close by.

The sample counts travel packed in one word of the view constants (`WorldViewCB::quality`), so shaders need no variants. The fog history starts over when its grid changes.

### The menu of a packaged game

Since T24.4 the menu is an asset, `Content/Interface/GameMenu.achui` (see [Phase 24](../Gameplay/Phase24.md)); its settings are in `Game/GameScreens`. Drawn with the engine's own interface over the running picture (`UiRenderer::addPass` without a clear). Esc opens and closes it; before, Esc quit the game. The game stands still behind it. Preset, render scale, dynamic resolution with its frame rate, reflections, motion blur, depth of field, clouds, vertical sync, GPU time, Resume, Quit. Choices are written to `settings.json` next to the executable and loaded at the next start, except in measured runs (`--frames`). `--menu` starts with the menu open.

![The settings menu of the packaged demo](img/t153_menu.png)

![Low on the left, High on the right](img/t153_presets.png)

### Results

RTX 4070 Laptop, GPU frame span in ms, three rounds taken in turns, median (range). The forest and the lights ran with Low before height maps stayed on in it (0.01 ms):

| 1920x1080 | Low | Medium | High | Ultra | Cinematic |
|---|---|---|---|---|---|
| `--phase3-demo` | 2.6 (2.6 to 2.7) | 3.4 (3.4 to 3.5) | 3.9 (3.8 to 3.9) | 4.8 (4.5 to 4.8) | 7.3 (7.1 to 7.5) |
| Forest of 53,000 trees on flat ground (`--forest`) | 2.2 (2.2 to 2.3) | 3.0 (3.0 to 3.1) | 3.5 (3.5 to 3.7) | 4.4 (4.3 to 4.8) | 6.9 (6.7 to 7.4) |
| Large terrain with biome and grass (2026-12-23) | 4.6 (4.5 to 4.8) | 6.0 (5.8 to 6.1) | 7.4 (7.0 to 7.5) | 9.2 (9.1 to 9.2) | 12.6 (12.6 to 13.6) |
| `--creature-demo`, fur close by | 5.4 (5.0 to 5.5) | 7.3 (6.9 to 7.4) | 7.9 (7.8 to 8.6) | 10.1 (9.0 to 10.2) | 14.8 (14.0 to 15.4) |
| 2,000 objects, 2,000 lights | 2.7 (2.7 to 2.7) | 4.2 (4.2 to 4.2) | 4.9 (4.9 to 5.2) | 6.2 (6.2 to 6.6) | 10.4 (10.0 to 10.8) |

| 2560x1440 | Low | Medium | High | Ultra | Cinematic |
|---|---|---|---|---|---|
| `--phase3-demo` | 3.4 (3.4 to 3.6) | 4.7 (4.5 to 4.7) | 5.6 (5.4 to 5.6) | 7.2 (6.9 to 7.3) | 12.1 (12.0 to 12.2) |
| Forest of 53,000 trees on flat ground (`--forest`) | 3.1 (3.1 to 3.2) | 4.2 (4.2 to 4.6) | 5.1 (5.1 to 5.7) | 6.6 (6.6 to 7.3) | 11.6 (11.4 to 12.1) |
| Large terrain with biome and grass (2026-12-23) | 6.3 (6.3 to 6.5) | 8.7 (8.2 to 8.7) | 11.1 (11.1 to 11.2) | 14.3 (13.9 to 14.6) | 22.6 (21.1 to 22.7) |
| `--creature-demo`, fur close by | 7.3 (6.9 to 7.3) | 9.3 (9.2 to 10.1) | 12.4 (12.1 to 12.4) | 14.0 (13.7 to 14.9) | 23.9 (21.7 to 24.1) |
| 2,000 objects, 2,000 lights | 3.7 (3.7 to 3.8) | 6.0 (6.0 to 6.4) | 8.2 (7.6 to 8.3) | 10.0 (9.9 to 10.7) | 17.9 (16.7 to 18.1) |

Low needs 5.4 ms at most at 1080p, so 60 fps (16.7 ms) are reached with much to spare. At 1440p every preset up to High stays within 14 ms in all five scenes; Ultra is right at that limit with the furry creature close by (14.0) and a little above it on the large terrain (14.3). Cinematic is for screenshots and faster machines: 18 to 24 ms in the two hard scenes at 1440p.

### Verification

- Self-test: High equals the defaults apart from the render scale, every preset is recognised after it was applied, names are parsed.
- Without a preset against the build before: 0.17 % (phase3) and 1.25 % (10k objects) of the pixels differ, at most 18/255, the noise of two equal runs.
- Debug layer: 0 errors for all presets in the forest, for Low and Cinematic in phase3, for Low, High and Cinematic with the creature, and in the packaged game with the menu open.
- The menu operated by window messages: Esc opens it, a click on Reflections changes the setting and the file, Resume and Quit work, the next start loads the choice. 0 errors.
- New validation rows `dbg_preset_low`, `gbv_preset_cine`, `packaged_menu`.

### Limits

- The menu works with mouse and Esc only, no gamepad or arrow keys.
- Texture budget and the number of particles are not part of the presets yet (memory: T15.5 below).
- There is no automatic choice of a preset for the machine.

## T15.4 Adaptive shading

On by default. Most of a picture is calm: a wall, a wooden floor, a meadow far away. There, neighbouring pixels come out almost the same, and shading each of them is wasted work. Where last frame's picture was calm, only one pixel in four is shaded now and stands for its 2x2 block. It is another one of the four every frame, and the temporal upscaler, which collects samples over time anyway, puts them together. Edges, textures and highlights keep every pixel. (After Yang et al., *Visually Lossless Content and Motion Adaptive Shading in Games*, 2019. The port idea comes from v15's `VrsGenerate.hlsl`.)

### How a tile is chosen

1. `ShadingContrastCS` (`CoarseShading.hlsl`) looks at 16 places in every 8x8 tile of last frame's upscaled picture and keeps the largest step between two neighbouring pixels, as a share of their brightness.
2. `ShadingTilesCS` (`Meshlet.hlsl`) decides for this frame. It finds out where the tile was one frame ago (depth and both camera matrices) and takes the largest contrast around that place. A tile is calm if that stays below `adaptiveShadingContrast` (0.10). Movement blurs what the eye sees, so up to twice the contrast is allowed from 8 pixels per frame on.
3. Only tiles that show one single object qualify, because the shaded pixel also writes object id, motion, reflection surface and light surface for its block. Grass, fur strands, graph materials (they have shaders of their own) and the sky keep every pixel.

A calm tile only gets cheaper if the GPU's thread groups are full. A group of the coarse resolve (`ResolveCS` with `COARSE_SHADING=1`) therefore takes four calm tiles at once, 16 blocks each. Everything the resolve writes goes through `WRITE_PIXEL`, which fills the block in that variant. With material binning (graph materials in sight, or `--binning`) the classification skips the calm tiles; the coarse resolve is the same.

The forward renderer and the translucent passes use the hardware for it (variable rate shading, tier 2): `ShadingRateCS` writes the same decision as a shading rate image. It is made before their depth is known, so it looks one tile further in every direction.

**It switches itself off where it does not pay.** In a forest nothing is calm. When fewer than 5 % of the tiles qualify, the passes run only every 16th frame to have a look, and come back from 10 % on.

### Settings and code

| What | Where |
|---|---|
| On or off | Render Settings > **Adaptive Shading**, `RenderSettings::adaptiveShading`, `--no-adaptive-shading` (editor and game) |
| How calm is calm | **Calm Below (contrast)**, `adaptiveShadingContrast`, `--shading-contrast x`. Presets: 0.20, 0.15, 0.10, 0.07; off in Cinematic |
| See it | View Mode **Shading Rate** (`--view 16`): green tiles are shaded at quarter rate |
| Counters | Telemetry line "Adaptive shading: x % of n tiles", `stats().coarseTiles` |
| Hardware image | `RGAccess::ShadingRate`, `CommandList::setShadingRateImage`, `GfxCaps::vrsTileSize` |

It needs the temporal upscaler and a previous frame: with TAA off, after a cut and in orthographic views every pixel is shaded.

![Left the picture, right the tiles shaded at quarter rate in green](img/t154_rate.png)

### Results

2560x1440 at 67 %, High, GPU frame span in ms, three rounds taken in turns:

| Scene | Off (`--no-adaptive-shading`) | On | Material Resolve off / on |
|---|---|---|---|
| `--creature-demo` | 13.62 / 13.18 / 13.07 | 12.09 / 11.72 / 11.16 | 6.20 / 4.32 |
| `--phase3-demo` | 5.82 / 5.45 / 5.37 | 5.13 / 5.49 / 5.25 | 1.70 / 1.31 |

That is 1.6 ms (12 %) with the furry creature. In the small scene the pass saves 0.4 ms, of which about 0.15 ms go into finding the calm tiles; the frame as a whole is 0.26 ms faster on average, but one of the three rounds shows no gain.

Error against shading every pixel, `--phase3-demo` at 1280x720 with 67 % render scale. Values are of 255; "worst block" is the 8x8 block that differs most:

| Contrast allowed | Calm tiles | Standing: average, worst block | Turning: average, worst block |
|---|---|---|---|
| 0.05 | 6 % | 0.25, 2.7 | 0.52, 3.6 |
| **0.10** | 21 % | 0.56, 2.9 | 0.75, 5.4 |
| 0.20 | 32 % | 0.77, 6.7 | 0.91, 8.7 |
| no limit | 48 % | 1.44, 20.7 | 1.24, 30.4 |

At 0.10 nothing is visible, also when switching back and forth. Without a limit fine texture turns soft and highlights flicker.

### Verification

- Off, the golden pictures match as before (77.9, 86.8 and 90.3 dB), and on they match too (59.5, 59.1 and 66.5 dB, no pixel beyond the tolerance).
- `--debug`: 0 errors in both renderers, with four viewports, without async compute, with material binning, on the large terrain and with the creature. `--gpu-validation` on the large terrain with every tile allowed to go coarse: 0 errors; it stays as the validation row `gbv_coarse`.
- The creature close by, standing: 0.75 of 255 on average, worst block 3.7, with 66 % of the tiles calm. While the camera turns: 0.87 and 4.9. The same scene twice without the feature: 0.05 and 1.2.

### Limits

- What suddenly appears in a calm place (a light that goes on, a shadow that moves in) is shaded at quarter rate for one frame, until the contrast is in the last picture.
- Graph materials always keep every pixel: each of them would need a second variant of its shader.
- On hardware without variable rate shading tier 2 only the compute resolve profits.

## T15.5 Memory budgets

Windows tells every program how much video memory it may use right now (`IDXGIAdapter3::QueryVideoMemoryInfo`). It changes: another game or a browser takes some, and a program above its budget gets its memory moved to system memory, which shows as long stalls. `gfx::VramBudget` keeps the engine below that number, first by making the caches smaller and only then by lowering quality.

### How the memory is shared

1. The target is the budget (or the one forced with `--vram-budget`) minus a reserve of 1/16, at least 64 and at most 384 MiB.
2. Memory outside the pools (render targets, geometry, acceleration structures) is what the process uses minus what the pools report. The rest goes to the pools.
3. Each pool reports what it uses, the least it can work with, what it would like and the most it may take. First all get their minimum, then the wanted sizes are filled by priority, then the maxima.
4. A smaller limit holds at once, a larger one after 60 frames of room, so a pool does not shrink and grow in turns.
5. If memory is still missing after 30 frames, quality goes down one step, at most three. A step is taken back after 600 frames, if a quarter of the budget is free.

| Pool | Priority | Least | How it shrinks |
|---|---|---|---|
| Cluster pages (T10.4) | 3 | the root pages | the pool is rebuilt smaller, in steps of 32 MiB; coarser clusters stand in |
| Terrain cache (T11.2) | 2 | 512 pages, 80 MiB | the cache is rebuilt with fewer pages; what is on screen is baked again |
| Streamed textures (T10.5, T10.7) | 1 | 64 MiB | finest mips and tiles go first, then empty 64 MiB heaps are released |

| Step | What it changes |
|---|---|
| 1 | no second shadow pool for things that do not move (128 MiB) |
| 2 | render scale x 0.75, fog grid at most Medium |
| 3 | render scale x 0.5, no ray-traced reflections |

The settings themselves are not touched: the step works on a copy, so everything is back when there is room.

Also new: empty blocks of the general allocator are given back, blocks are 64 instead of 128 MiB when the budget is below 3 GiB, a block that does not fit is tried again smaller, and the heap of the temporary render targets shrinks when much less has been enough for 600 frames (30 when memory is short).

**Decision: release instead of evict.** The step asked for `Evict` / `MakeResident` on cold heaps. Heaps that nobody needs are released instead. It gives back the same memory, and the content is on disk or can be computed anyway. `MakeResident` blocks the thread that calls it, exactly when memory is short.

### Settings and code

- Editor: Render Settings > "Memory Budget", "Video Memory Limit (MiB, 0 = auto)". The profiler lists the budget, every pool and the owners with the most memory.
- Editor and game: `--vram-budget MiB`, `--no-vram-budget`. Editor only: `--vram-budget-frames A,B` holds the forced budget only during these frames (test). The summary of `--frames N` has the same list as the profiler.
- `VramBudget.*` (sharing, steps), `GpuMemory.*` (use per owner, `trim`), `RenderGraph.cpp` (heap of temporary targets), `ClusterStreamer.cpp`, `TextureStreamer.cpp`, `TextureTiles.cpp` (`evictFinest`, `trimPool`), `WorldRenderer.cpp` (`reduceForMemory`, terrain cache).

### Results

RTX 4070 Laptop, 2560x1440 with 67 % render scale unless noted, debug layer on, 0 errors in every run:

| Scene | Budget | Process | Outcome |
|---|---|---|---|
| Large terrain, biome, grass | auto (7180) | 1617 MiB | step 0 |
| Large terrain, biome, grass | 1200 | 1251 MiB | step 3, terrain cache 80 of 240 MiB, 1 page missing |
| `--phase3-demo` | 1000 | 823 MiB | step 1 |
| `--phase3-demo` | 700 | 834 MiB | step 3; 770 MiB outside the pools is the floor at this size |
| `--statue-gallery`, pool of 512 MiB | 1100 | 999 MiB | step 1, 64 MiB of cluster pages, coarser statues |
| `--streaming-gallery`, all mips asked for (1600x1000) | 1100 | 1003 MiB | step 0, textures held at 144 of 770 MiB |
| the same, 1000 only for frames 500 to 800 | auto | 1644 MiB at the end | all 770 MiB loaded again, no frame above 33 ms after the first |
| Packaged `--phase3-demo` | 700 | 719 MiB | step 3 |

The 4 GB of the step's goal are far more than any scene needs today (1.6 GiB at most), so it was tested with much less. With 900 MiB during frames 200 to 400 the large terrain goes to step 3 and then back to 2 and 1, one step per 600 frames.

![phase3 and the forest: no limit on the left, 700 and 1000 MiB on the right](img/t155_budgets.png)

Cost: none that could be measured. `--phase3-demo` at 1440p with and without `--no-vram-budget`, three rounds: 5.75 / 5.18 / 5.17 against 5.53 / 5.29 / 5.19 ms.

### Verification

- Self-test "T15.5: video memory shared by priority": minimum first, then by priority, nothing above a maximum, the lack is reported.
- Golden pictures with and without the feature: at least 81 dB, 0.000 % of the pixels differ. Without a lack of memory nothing changes.
- New validation rows `dbg_vram_textures` (textures stay below the budget without a loss of quality) and `dbg_vram_drop` (the budget falls and comes back while running).

### Limits

- Below about 800 MiB at 1440p the budget cannot be kept: render targets, shadow pages and geometry are not pools. The engine keeps running with step 3 and goes over the budget by the amount in the log.
- Geometry and acceleration structures of the scene are always loaded completely.
- When a pool is rebuilt its content is loaded or baked again, which is visible as coarser detail for some frames.

## T15.6 Frame pacing and latency
`gfx::FramePacer` decides when a frame starts and measures when it is seen.

### What it does
- **Input after the waits.** Before this step, game and editor read mouse and keyboard and then
  waited for the display and the GPU. Now they wait first, so the input is up to a frame newer.
  This is the mode *Standard* and the default.
- **Frame limit.** With vsync, a limit that divides the refresh rate (up to 4 refreshes per
  frame, a DXGI limit) keeps every picture for the same number of refreshes: 60 fps at 240 Hz is
  every fourth. Otherwise a high-resolution timer holds the start, with the last 0.6 ms spinning.
- **Low latency.** A frame that starts early only waits later. This mode moves the wait to the
  front, before the input. It starts at the later of two moments: when the CPU part would end just
  as the GPU gets free (shortest times of the last 15 frames, so the GPU does not run dry), and,
  with vsync, when the work would end just before the frame's refresh (longest times plus a
  margin). A missed refresh adds 0.75 ms to the margin, and it shrinks by 0.1 ms per 1000 frames.
- **Measurement.** `IDXGISwapChain::GetFrameStatistics` gives the refresh that showed a picture;
  the GPU's last timestamp is moved to the CPU's clock with `GetClockCalibration`. The latency is
  input to start of scan-out, split into CPU, GPU and waiting. The mouse before it and the panel
  after it are not included, so it is not the full time from hand to eye.

Sources: Microsoft's documentation of the waitable swap chain and of `DXGI_FRAME_STATISTICS`; the
idea of starting late instead of queueing is public in talks about latency (e.g. GDC). The code is new.

### Settings and code
`RenderSettings::latencyMode` (0 off, 1 standard, 2 low) and `fpsLimit`; editor: Render panel
"Latency Mode" and "Frame Limit", numbers in the profiler panel; game menu: "Low latency" and
"Frame limit", stored in `settings.json`. Command line of both: `--low-latency`,
`--fps-limit N`, `--no-frame-pacing` (the old order), `--vsync` (measured runs have no vsync
otherwise). Every `--frames` run prints a "Frame timing" line.
Code: `Gfx/FramePacer.h/.cpp`, `SwapChain::present/lastShown`, `GpuProfiler::queueEndTime`,
`GfxDevice::waitForFrameSlot`.

### Results
`--phase3-demo`, display with 240 Hz, the last 256 of 400 frames, median of three runs. Latency is input to start of scan-out.

| Limited by | | Off | Standard | Low |
|---|---|---|---|---|
| GPU: 2560x1440, scale 1, no vsync | time per frame | 8.6 ms | 8.8 ms | 9.8 ms |
| | latency | 23.7 ms | 17.5 ms | 13.8 ms |
| The same with vsync | time per frame | 8.9 ms | 9.0 ms | 9.8 ms |
| | latency | 24.4 ms | 17.9 ms | 16.1 ms |
| Display: small window, vsync at 240 Hz | latency | 10.8 ms (one run) | 8.3 ms | 7.6 ms |
| `--fps-limit 60` | latency | not measured | 6.7 ms | 6.7 ms |
| `--fps-limit 60` with vsync (one run each) | latency | not measured | 33.3 ms | 13.5 ms |

With the limit of 60 the frames are 16.67 ms apart with a deviation of 0.05 to 0.08 ms.

### Verification
Golden pictures 0.000 % with and without `--no-frame-pacing`; self-test, forward path, streaming
fly-through and packaged game without validation errors. Validation row: `dbg_pacing`.

### Limits
- The display here is driven by the Intel chip and the window is composed by Windows, which costs
  one refresh (4.2 ms). Exclusive presentation was not tested.
- *Standard* with vsync and a low limit fills the queue: use *Low* there (see the table).
- *Low* gives up about 10 % of the frame rate when the GPU is the limit (8.8 to 9.8 ms per frame), for 4 ms less latency.
- Displays with variable refresh report their highest rate; the frame limit then works by timer only
  without vsync. Not tested.
- The demo in `Samples` keeps its own loop.

## T15.7. Material textures in standalone games

File > Cook and File > Package include cooked textures by default. To reproduce a texture-free archive, launch Studio with `--no-pak-textures`, clear Render Settings > "Cook Textures Into Pak" (`RenderSettings::cookPakTextures`), or set `CookOptions::pakTextures` or `PackageOptions::pakTextures` to false. The player accepts `--texture-budget MiB`, `--camera x,y,z,yaw,pitch` (radians) and `--deterministic` (fixed 60 Hz simulation and frozen shader clock) for comparisons. The player summary reports peak residency including pending evictions, full size, mip and tile counts.

### Format and code map

- `AssetCooker.cpp` collects the six texture bindings of registered materials, including generated materials, and texture nodes in material graphs. It visits textures in registration order, once per asset. Built-ins already exist in the player. A referenced non-builtin texture without a cooked slot fails packaging.
- The v1 header, table layout and previous kind values are unchanged. Kind 11 uses the existing flags field for TextureKind. Its payload is a cooked ATEX header followed by the original BC or RGBA blocks. Entry starts and mip starts are aligned to 4096 bytes. Mip offsets on disk are relative to the entry. Padding adds up to 4095 bytes per alignment boundary. A 1 MiB scratch buffer bounds the copy irrespective of texture size.
- `TextureCooker.cpp` checks the entry range, format, dimensions, complete chain, exact row and mip sizes, tile geometry, alignment and final length before converting offsets to file positions. `TextureStreamer.cpp` uses these positions for the initial tail, including gaps between mips, and later asynchronous reads. `TextureTiles.cpp` continues to read one 64 KiB tile per request. No extraction, new GPU pass or extra per-frame work.
- `AssetDatabase.cpp` registers the original paths before graph and material deserialization. Texture-bearing archives skip source material import. Older archives retain the previous material resolution path. The implementation uses the existing engine formats and algorithms in [Phase 10](Phase10.md), especially T10.5 and T10.7.

### Limits

Packaging uses the live asset database. Bake generated maps before packaging. Textures absent from that database cannot be recovered. The player still creates its own built-ins. The existing streamer keeps tails resident even under a very small budget. Non-reserved hardware uses the existing fully resident fallback. A future cooker could share the dependency walk with reflection when new texture fields are added.

### Verification and costs

![Packaged streaming gallery at frame 200, reduced from 1600 by 900](img/t157_gallery.png)

RTX 4070 Laptop, debug layer on, separate LOCALAPPDATA directories for editor and player. Build with warnings shown succeeded, self-test passed, zero validation errors in the successful captures and budget runs. Full validation is reserved for the merged build.

- Studio `--streaming-gallery --package Tools/logs/pkg157 --capture-dir Tools/logs/cap157 --capture-res 1600x900 --capture-fps 1 --frames 201 --camera 40,2.2,-6,0,-0.04 --texture-budget 64 --debug --deterministic`. Player from the package directory with the same camera, budget, debug and deterministic flags plus `--frames 200 --screenshot game.bmp`. Compared the fourth editor PNG (frame index 180) with the game BMP. Both show the same colored brick panels and surface detail. RMS 2.63/255 over all RGB values, 38,608 of 4,320,000 differed by more than 8. This is a visual match with residual shading differences. The earlier wall-clock game runs varied in brightness, hence the fixed step for comparisons.
- Gallery package 770.63 MiB, 48 textures. Peak 8.06 MiB of 64, full chains 769.56 MiB including the built-in checker, 69 mips loaded. Editor feedback clear/readback 0.004/0.003 ms. Three alternating 200-frame player runs with the same flags and no screenshot gave GPU spans of 2.706 / 2.683 / 2.616 ms versus 2.671 / 2.520 / 2.518 ms with the 1.32 MiB texture-free pak. Mean increase 0.099 ms, ranges overlap. The old image lacks the maps, so this includes shading cost. Used player runs because the editor perf wrapper renders loose assets on both sides.
- Studio `--megatexture --texture-budget 64 --debug --frames 50 --package Tools/logs/mega157`. Player `--camera 0,40,-300,0,-0.18 --texture-budget 64 --debug --frames 200 --screenshot mega.bmp --pak ../mega157/Data/game.achpak` from the gallery package. Peak 23.50 MiB of 64, 256.81 MiB full, 372 tile loads. This run preceded the optional player fixed-step flag.
- Independent binary comparison against the editor cache verified all 624 gallery and 29 megatexture mips (12 tiled) byte for byte and checked alignment. A test archive with an all-ones first mip offset was rejected at mount. The opt-out archive loaded with zero texture entries. No historical archive or non-reserved GPU was tested.
