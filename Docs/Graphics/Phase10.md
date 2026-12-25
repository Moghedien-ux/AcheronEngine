# Phase 10: geometry at scale

## T10.1: large-world coordinates

**Status: DONE (2026-12-21), on by default.** Positions are double precision on the CPU (entity
transforms, cameras, physics) and the GPU only sees float data relative to a render origin near the camera. At
(100 000, 0, 100 000) geometry and shadows are as steady as at the origin. Near the origin the image is the same as
before (mean difference 0.06 of 255 against main) and the frame costs the same, within noise.

![100 km: origin, camera-relative, absolute](img/t101_100km_on_off.png)

`--phase3-demo` at the origin (left), moved 100 km away with `--world-offset 100000,0,100000` (middle), and the same
with `--no-camera-relative` (right, the previous path). Clouds and cloud shadows differ between left and middle
because they are anchored to the world: 100 km away is a different patch of sky. The absolute path shows blocky
cloud and sky artifacts, jagged pillar edges and coarse grass shadows.

![frame-to-frame difference during a slow spin](img/t101_spin_frame_diff.png)

Difference between two consecutive frames of a slow camera turn (`--camera-spin 0.0004`, frames 150 and 151, ×16
gain): at the origin (left), at 100 km camera-relative (middle) and at 100 km absolute (right). Middle and left are
the same; on the right the whole sky flickers and every surface crawls. That is the jitter this step removes.

### Technique
Float has 24 bits of mantissa: at 100 km neighbouring floats are 7.8 mm apart, so a vertex transformed with an
absolute world matrix and an absolute view matrix lands on a 7.8 mm grid that moves with every camera change.
The standard cure (camera-relative or "floating origin" rendering) keeps the large numbers on the CPU in double
and gives the GPU only differences, which are small. References: Thorne, "Using a Floating Origin to Improve
Fidelity and Performance of Large, Distributed Virtual Worlds" (CW 2005); Persson, "Creating vast game worlds"
(SIGGRAPH 2012 Advances, Just Cause 2); Cozzi & Ring, "3D Engine Design for Virtual Globes" ch. 5 (GPU RTE,
relative-to-eye). Implemented from these ideas; no code from any engine.

1. **Double positions.** `DVec3` (`Math.h`): widens from `Vec3` implicitly; narrowing back is explicit
   (`toFloat()`), so every place that would drop precision shows up at compile time (about 30 did; all were
   reviewed). `TransformComponent::position` is a `DVec3`; `Scene::updateTransforms()` also fills
   `TransformComponent::worldPosition` (double world translation: parent position + parent rotation-scale applied
   to the child's position, in double). `world` stays a float matrix with absolute translation for gameplay, audio,
   editor picking and scripts (millimetres at 100 km is fine there). The editor camera, the game camera and
   `RenderView::position` are double. Scenes save doubles with `%.17g` (floats keep `%.9g`, so old files and their
   diffs stay byte-identical).
2. **Render origin** `O = (round(camera.x / 256) * 256, 0, round(camera.z / 256) * 256)`, chosen once per frame by
   the primary view and shared by all viewports. Height stays absolute: altitude-based effects (atmosphere, fog
   height, cloud layers) need no change. `O` moves only when the camera crosses a 256 m line, so instance data, the
   ray-tracing TLAS and caches stay unchanged while the camera moves inside a cell. `--no-camera-relative` sets
   `O = 0`, which is the previous path.
3. **Everything uploaded is relative to `O`:** instance and previous-instance matrices (translation
   `worldPosition - O` in double), lights, area lights, decals, fog volumes, emissive triangles, RT instances,
   foliage (stored relative to a double `FoliageComponent::instanceOrigin`), GPU particles, editor lines, the
   camera (`cameraPos`), cloud-shadow and terrain-map corners, DDGI cascade origins. `RenderView::view` supplies the
   rotation; the renderer rebuilds the translation from the relative camera. `RenderView::makeView()` builds that
   rotation from the forward vector alone: `lookAt(eye, eye + forward)` in float at 100 km is off by about half a
   degree.
4. **Previous frame.** When `O` moves by `d`, last frame's view-projection becomes `T(d) * prevViewProj` (exact:
   both origins are on the grid). Per-instance previous matrices are rebuilt from last frame's double positions
   relative to this frame's origin. Movement detection compares double positions. GPU particles stay relative to
   the origin they were simulated at and are shifted by `-d` in the simulation pass.
5. **World-anchored grids** are snapped in double on the CPU and uploaded relative:
   - **DDGI**: cascade cells from the absolute camera, origin `cell * spacing - O`. The toroidal scroll is in cell
     units, so it doesn't change.
   - **Sun VSM**: light space in double. Shaders see absolute light space minus an anchor `A` whose xy is a whole
     number of coarsest-level pages (64 m) and whose z is the snapped depth centre. Shaders work with
     anchor-relative page numbers; `VsmEntry`, `VsmTag` and `VsmEntryPage` add the anchor's page offset
     (`vsmAnchor << (9 - level)`), so slots and tags stay absolute. Cached pages and the static layer survive both
     the origin and the anchor moving.
   - **Local-light VSM**: per-slot change detection compares the absolute position, so a snap doesn't re-render
     their pages.
   - **Cascaded shadows**: texel snapping uses the world origin transformed in double.
   - **Clouds**: weather, shape and detail noise use `p + (O mod 40 km)`. Every noise tile divides the 40 km
     weather tile, so this is exact. The cloud shadow map is placed in double world coordinates.
   - **Cirrus, fog noise, fog volume noise and the editor grid**: same idea, with the origin wrapped to each
     texture tile in double (`fogNoiseOrigin[9]`, `originXZ`).
   - **Wind**: the foliage sway phase gets `(0.73 Ox + 0.59 Oz) mod 20π`. 20π is the common period of the phase,
     2.3 × the phase and 0.8 × the phase used in `ApplyFoliageWind`.
6. **Procedural patterns.** Patterns can't take absolute floats far out, so they take `relative + worldTile`
   (`O mod 4096 m`) and are made periodic in 4096 m:
   - The `LayerNoise` value-noise lattice (detail normals, dust/moss/snow breakup) wraps every
     `period = 4096 m × frequency` cells. The wrap is centred, so it is the identity within ±2 km of 0 and the old
     pattern is unchanged near the origin. Frequencies 1.7, 7.3 and 3.83 became 6963/4096, 29901/4096 and
     94126/24576 (changes of under 0.01 %).
   - The terrain-colour cell hash wraps every 10 240 cells.
   - The terrain sine patterns keep their frequencies and get the origin's phase from the CPU in double
     (`patternPhase`), so they are exact everywhere.
   - Material-graph **World Position** returns the absolute position (relative + `O`; `O` is exact in float), as
     before.
7. **Physics** (`SimPhysics.cpp`) integrates `position` in double. Proxies (centres, bounds, contacts, broadphase)
   are float relative to a per-step anchor: the first character, else the first dynamic body, snapped to 256 m,
   with height absolute. Terrain is sampled in the terrain's own frame from double coordinates
   (`sampleSceneTerrain(scene, f64 x, f64 z, ...)`). Raycasts are anchored at the ray origin and return absolute
   hit points.

### Passes and costs
No new passes. The change is a few extra ALU ops in shading (lattice wrap, page offset). RTX 4070 Laptop,
`--phase3-demo`, 2560×1440 output at 0.67 scale (1715×965 render), graphics frame span:

| Run (3 rounds each, alternating) | main 1e1033b | T10.1 |
|---|---|---|
| origin, 400 frames | 4.861 / 4.726 / 4.753 (avg 4.780) | 4.788 / 4.880 / 4.853 (avg 4.840) |
| origin, 600 frames | 4.757 / 4.765 / 4.749 (avg 4.757) | 4.701 / 4.827 / 4.842 (avg 4.790) |

| Run (3 rounds each) | camera-relative | `--no-camera-relative` |
|---|---|---|
| 100 km, 400 frames | 4.851 / 4.744 / 4.792 (avg 4.796) | 4.695 / 4.761 / 4.728 (avg 4.728) |

The differences (+0.03 to +0.07 ms, about 1 %) are within this machine's run-to-run noise (±0.1 ms between
rounds). Per-pass numbers moved by up to ±0.09 ms in both directions between the two builds. The one that looked
consistent, VSM Page Update (+0.055), did identical work in both builds (570 resident pages, 44 rendered with 152
draws, 44 reused from the static layer) and measured 0.092 vs 0.096 ms in a separate run, so it was async overlap.
CPU: two double transforms per instance (`worldPosition`, relative matrix); no new allocations in hot paths except
the editor's line copy (`m_lineScratch`, reused).

### Authoring, switches and CLI
- `RenderSettings::cameraRelative` (default on), Render Settings checkbox **Camera-Relative Rendering** with a
  tooltip, `--no-camera-relative` in the editor and the packaged game. The `--frames` summary prints
  `Camera-relative: on | render origin (x, y, z)`.
- `--world-offset x,y,z` (editor, test harness): adds the offset to every root entity, foliage anchor and viewport
  camera before the first frame.
- Inspector: `DVec3` fields get a double drag widget (`Ui::dragDouble3`). Reflection type `FieldType::DVec3`.
- Gameplay code that needs exact positions far out should read `TransformComponent::worldPosition`, not
  `world.getTranslation()`.

### Code map
- `Engine/Include/Acheron/Math/Math.h`: `DVec3`, `Mat4::withTranslation`, `Mat4::transformVectorD`.
- `Engine/Include/Acheron/World/Components.h`, `Engine/Source/World/Scene.cpp`: double `position`,
  `worldPosition`, `OscillatorComponent::origin`.
- `Engine/Include/Acheron/Core/JsonWriter.h`, `Reflect.h/.cpp`, `Ui.h/.cpp`, `Editor/EditorPanels.cpp`:
  serialization and editing of doubles.
- `Engine/Source/Render/WorldRenderer.cpp`: `renderOrigin`, `rel`/`relWorld`, relative view and `prevViewProj`
  rebase, VSM anchor, DDGI origins, `worldTile` / `patternPhase` / `originXZ` / `fogNoiseOrigin`, `relativeLines`.
- `Engine/Source/Render/WorldViewConstants.h` and `Shaders/World/WorldShared.hlsli`: new `WorldViewCB` fields
  (`worldTile`, `cloudOrigin`, `vsmAnchor`, `patternPhase`, `originXZ`, `fogNoiseOrigin[9]`).
- `Shaders/World/VsmCommon.hlsli` (`VsmAnchorPages`, `VsmEntry`, `VsmTag(level, page)`, `VsmEntryPage`),
  `Shading.hlsli` (`LayerNoise(x, period)`, terrain colour), `Clouds.hlsli`, `Atmosphere.hlsl`, `Post.hlsl`
  (grid), `Particles.hlsl` (`originShift`, `curlOrigin`).
- `Engine/Source/Render/AtmosphereRenderer.cpp`: cloud shadow placement in double, `cloudOrigin`, cirrus offset.
- `Engine/Source/Render/ParticleSystem.cpp`: per-emitter origin, GPU shift.
- `Engine/Source/World/Foliage.cpp`, `Terrain.cpp`: foliage anchor, double terrain sampling.
- `Engine/Source/Physics/SimPhysics.cpp`: physics anchor, double integration.
- `Engine/Source/Content/MaterialGraph.cpp`: absolute World Position node.
- `Editor/EditorApp.cpp`, `Editor/main.cpp`, `Runtime/GameMain.cpp`: double cameras, `makeView`, switch,
  `--world-offset`, self-tests.

### Verification
- Build: no warnings in touched files. `run_validate`: VALIDATE_OK (self-tests, debug layer, GBV, packaged game,
  GpuDrivenDemo, goldens).
- **Same image at the origin:** main vs T10.1, `--phase3-demo --deterministic`: mean 0.075 of 255, 0.02 % of
  pixels over 2 (particles). With clouds off: mean 0.047.
- **Jitter at 100 km** (spin test above), consecutive frames 150/151:

  | Case | Mean difference | Pixels over 2 |
  |---|---|---|
  | origin | 5.10 | 20.5 % |
  | 100 km, camera-relative | 5.11 | 20.4 % |
  | 100 km, absolute | 10.82 | 46.3 % |

- **Origin snap:** strafing at 0.5 m/frame across a 256 m line (`--world-offset 103.5,0,0`), the snapping frame
  (61→62) differs from the previous one by 12.158, against 12.160 with the origin fixed at 0, so the
  reprojection rebase is exact. VSM, TLAS and DDGI see no reset.
- **Same scene elsewhere:** at (12 288, 0, 28 672), where the wind phase repeats to 0.0035 rad, with clouds, fog and
  RT off, geometry, materials and object shading match the origin. What still differs is anchored to the world by
  design: the shadow texel grid falls differently on the objects, particle curl noise, and a 0.0035 rad wind
  residual. The absolute path adds shading errors on the spheres and blocks and jagged edges.
- **Paths:** forward, cascaded shadows, 4 viewports (orthographic too) at 100 km look right;
  `--debug --gpu-validation` at 100 km: 0 errors.
- **Self-tests:**
  - `T10.1: double positions survive save/load exactly` (100000.123456789, -123456.987654321).
  - `T10.1: physics 102.4 km from the origin matches the origin`: ball height bit-identical, raycast hit point
    absolute, character grounded.

### Known limitations
- Physics uses one anchor per step: bodies more than ~10 km from the first character or dynamic body lose
  sub-millimetre contact precision. Per-island anchors would fix this.
- Gameplay, audio, streaming partition, scripts and editor picking still read float `world` translations: fine to
  millimetres at 100 km, coarser beyond ~1000 km. Scripts get float positions.
- World-anchored content (clouds, wind, particle curl noise, the VSM texel grid) differs between two places by
  design, so a scene moved far away is not pixel-identical to the original.
- Fog value noise without the noise texture (`RenderSettings::fogNoiseTexture` off) is hash-based and not periodic: it is offset
  correctly but still loses precision far out.
- `FoliageComponent::instanceOrigin` is where the scatter was generated. As before, moving a foliage entity doesn't
  move its instances until a scatter field changes and they are regenerated; the `--world-offset` harness shifts the
  anchor itself.
- The legacy renderer (`Engine/Source/Renderer`, `Engine/Source/Application`) is not built and not converted.

### Continuation
- T10.2+ (Phase 10): streaming and partition cells can use `worldPosition` and the render origin directly; with
  world cells keyed by integer coordinates, the render origin could snap to cell corners.
- Per-island physics anchors, and a double `RayHit::point` once gameplay needs it.
- If a feature needs a new world-space pattern: feed it `rel + worldTile` and make it 4096 m periodic, or pass an
  origin phase from the CPU in double (`patternPhase`).

## T10.2: cluster hierarchy builder (offline)

**Status: DONE (2026-12-22), on by default when cooking.** The cooker builds a cluster DAG for
every rigid mesh and stores it in `.achmesh` version 2. A 2.0M-triangle mesh builds in 2.5 s (28 threads; 7.6 s on
one thread). Every hierarchy is checked: errors never shrink up the DAG, bounds nest, and no fixed level or
view-dependent cut has a crack or an overlap. Nothing renders from it yet: T10.3 adds the GPU selection.

![cluster lab](img/t102_cluster_lab.png)

`--cluster-lab` (a 307 200-triangle sculpture). Back row: the 13 fixed levels, from full detail (left, 3354
clusters) to the root (right, one 74-triangle cluster), every cluster in its own colour. Front row: cuts that a view
from just left of each statue would render (thresholds 0.004, 0.02 and 0.08), coloured by level: levels mix across
the surface without gaps.

![close-ups](img/t102_levels_closeup.png)

Levels 2, 5 and 8 up close, and the cut row. No sky shows through any surface. The jagged cluster outlines are
the edges of simplified triangles.

### Technique
The virtualized-geometry talk of Karis, Stubbe and Wihlidal (SIGGRAPH 2021 Advances in Real-Time Rendering) describes the structure; everything here is
written from that description and the papers below, with no code from any engine or library.

1. **Clusters** (level 0, and again after every simplification): greedy growth. Seeds are taken in Morton order of
   the triangle centroids; the cluster adds the neighbouring triangle that brings the fewest new vertices, then the
   one nearest its centre, until 64 vertices or 124 triangles (the meshlet limits, so T10.3 can feed clusters
   straight to the mesh shaders). When an island runs out (UV seams, separate parts), it continues with the next
   free triangle in Morton order. About 92 triangles per cluster on the sculpture.
2. **Groups**: the clusters of a level form a graph (edge weight = number of position-space edges two clusters
   share) that is cut into groups of at most 32 clusters by recursive bisection. Each bisection is multilevel, after
   Karypis & Kumar, "A Fast and High Quality Multilevel Scheme for Partitioning Irregular Graphs" (SIAM J. Sci.
   Comput. 1998): heavy-edge matching coarsens the graph to about 64 nodes, greedy graph growing (8 seeds) splits
   it, and the split is projected back with Fiduccia–Mattheyses refinement (Fiduccia & Mattheyses, DAC 1982) at
   every level. Disconnected pieces grow toward the nearest free cluster, so groups stay compact in space.
3. **Simplification**: each group is simplified to half its triangles with the engine's QEM simplifier (Garland &
   Heckbert 1997), which got two options for this:
   - `locked` vertices: every position shared with another group, and every position next to a root, never moves.
     Neighbouring groups therefore keep the same border, so any mix of their levels is watertight.
   - `manifold`: collapses that break the link condition (Dey, Edelsbrunner, Guha, Nekhayev, "Topology preserving
     edge contraction", 1999) are rejected. Without it a few collapses folded two triangles onto one edge (2
     overlapping edges at some levels of the sculpture).
   Groups run in parallel (one thread per group), and results are merged in group order, so the build is
   deterministic. A group that cannot get below 90 % of its triangles stops there: its clusters become roots and
   their border stays locked for the levels above.
4. **Next level**: the simplified triangles of each group are split into new clusters, which form the next level.
   The build stops at one cluster (the sculpture: 16 levels, each with half the triangles of the one below).
5. **Errors and bounds**: a group's sphere encloses the spheres of its members; its error is the larger of its
   largest member error and the simplifier's error for this group (T10.3; T10.2 added the two, see below). Clusters made from the group carry that sphere and error as
   their own (`lodSphere`, `lodError`). So errors never shrink and spheres nest going up, and a view's projected
   error (error / distance to the sphere) never shrinks either. The selection rule "render a cluster when its own
   projected error is at or below the threshold and its group's is above" picks the same answer for every cluster
   of a group, which is what makes any cut crack-free.
   - T10.2 added the child error and the simplification error. The sum bounds the deviation from the source
     (triangle inequality), but over 16 levels it overstated coarse levels so much that T10.3 drew up to 30x the
     triangles the image needed at a distance. T10.3 switched to the maximum, which keeps errors monotone
     (all that the crack-free rule needs).
6. **Welding**: positions closer than 2^-19 of the mesh size count as one point (neighbour-cell search). Seams
   computed with cos(0) and cos(2π) land about 1e-7 apart. Without the tolerant weld, such a seam left a group border
   unlocked and cracked (UV sphere, cylinder, cone). The simplifier also gets the welded position for every wedge,
   because it welds on a grid scaled to the group, which is finer than the mesh's.

### Format: `.achmesh` version 2
Version 1 files still load. After the version 1 payload (header, vertices, indices, skin weights) comes `u32 flags`;
with bit 0 set, the hierarchy follows:

| Field | Size |
|---|---|
| levelCount, sourceTriangles, clusterCount, groupCount, memberCount, vertexRefCount, triangleCount | 7 × u32 |
| clusters (`HierarchyCluster`: offsets, counts, culling sphere, normal cone, lodSphere, lodError, group, generatingGroup, level) | 80 B each |
| groups (`ClusterGroup`: lodSphere, error, level, member range, generated range) | 48 B each |
| group members (cluster indices) | u32 each |
| cluster vertex refs (mesh vertex indices) | u32 each |
| cluster triangles (3 × u8 local indices, as meshlets) | u32 each |

The loader checks every count against the remaining bytes and every index against its array before accepting the
hierarchy, so a corrupt file can't make the runtime read out of bounds. For the 2.0M-triangle sculpture the file is
99.5 MiB, of which 30.4 MiB is the hierarchy.

### Passes and costs
No GPU passes, and the frame costs the same. `--phase3-demo`, 2560×1440 output at 0.67 scale, graphics frame span
in 3 alternating rounds: 4.863 / 4.845 / 4.792 ms with the hierarchy cooked, 4.872 / 4.843 / 4.729 ms with
`--no-cluster-hierarchy`.

Build time, 2 007 372 triangles / 1 008 600 vertices (`--cluster-test 409`), RTX 4070 Laptop host CPU:

| Threads | Total | Clusters (level 0) | Partition (all levels) | Simplify + re-split |
|---|---|---|---|---|
| 28 | 2.5 s | 0.57 s | 0.52 s | 0.64 s |
| 4 | 3.5 s | 0.57 s | 0.52 s | 1.64 s |
| 1 | 7.6 s | 0.57 s | 0.53 s | 5.75 s |

The rest of the total is the tolerant weld (about 0.7 s). Level-0 clustering and partitioning are single-threaded.
Cooking the demo scene builds 10 hierarchies (178 clusters) in 20 ms.

### Authoring, switches and CLI
- **Render Settings → Cook Cluster Hierarchies** (`RenderSettings::cookClusterHierarchies`, default on), with a
  tooltip. `--no-cluster-hierarchy` turns it off: File → Cook, File → Package, `--package` and the self-test then
  write `.achmesh` v2 without the hierarchy (flags 0), at the cook cost of before.
- `--cluster-test n [file]`: builds `primitives::sculpture(n)` (12 n² triangles; 409 = 2.0M), validates it, round
  trips it through `.achmesh` v2 (and writes the file), and exits with 0 when everything passes and the build took
  under 30 s. `--cluster-test 0` checks the built-in primitives instead. `ACHERON_CLUSTER_THREADS=N` limits the
  threads. No window or GPU is needed.
- `--cluster-lab [n]` (default 160): the scene above. The log lists every level (clusters, triangles, error) and
  every cut.
- Skinned meshes are cooked without a hierarchy, as before.

### Code map
- `Engine/Include/Acheron/Content/ClusterHierarchy.h`, `Engine/Source/Content/ClusterHierarchy.cpp`: data
  structures, `buildClusterHierarchy`, `validateClusterHierarchy`, `selectClusterLevel`, `selectClusterCut` (the
  CPU version of the rule T10.3 runs on the GPU), `gatherClusterTriangles`. Inside: `weldPositions`,
  `buildClusters`, the partitioner (`coarsen`, `growBisect`, `refine`, `bisect`, `partitionGraph`),
  `clusterGraph`.
- `Engine/Include/Acheron/Content/MeshSimplifier.h`, `Engine/Source/Content/MeshSimplifier.cpp`: `locked` and
  `manifold` options. Existing callers (the LOD chains) pass neither, so their output is unchanged.
- `Engine/Source/Content/AssetCooker.cpp`: `.achmesh` v2 (`writeHierarchy`, `readHierarchy`, `parseCookedMesh`),
  `CookOptions`, `runClusterHierarchyTest`, `checkClusterHierarchy`, `checkPrimitiveClusterHierarchies`.
- `MeshAsset::clusterHierarchy` and `AssetDatabase::setClusterHierarchy`: filled when a pak with hierarchies loads.
- `primitives::sculpture(n)` (`AssetDatabase.cpp`): the closed, bumpy test mesh, with UV seams on the cube-face edges.
- `Editor/EditorApp.cpp`: `createClusterLabScene`, self-tests, cook options. `Editor/main.cpp`: CLI.

### Verification
- `--cluster-test 409`: 16 levels (2 007 372 → 1 003 094 → … → 60 triangles; 21 920 → … → 1 clusters),
  46 846 clusters, 1 693 groups, 0 stalled groups. Validation: 0 error, sphere and structure violations; 16 fixed
  levels and 16 view-dependent cuts with 0 crack edges and 0 overlapping edges. 1, 4 and 28 threads give the
  same level, cluster and group counts. Round trip through `.achmesh` v2 is byte-identical.
- `--cluster-test 0`: cube, UV sphere (poles), open 64×64 plane (borders), cylinder, cone, torus, 49k-triangle torus,
  sculpture: all pass.
- Self-test:
  - `T10.2: .achmesh v2 in the pak: 10 of 11 meshes carry a cluster hierarchy, 10 validate` (the 11th is the
    skinned character).
  - `T10.2: cluster hierarchies of 8 primitives validate`.
- `--cluster-lab`: the shots above. The level errors grow monotonically (T10.2's summed errors: 0, 0.0038, 0.0074,
  0.013, 0.021, 0.033, 0.049, 0.068, 0.10, 0.18, 0.24, 0.31, 0.41 m; T10.3's maximum gives smaller values, same order).
- `run_validate`: VALIDATE_OK, with the golden images unchanged.

**Fixed on the way:** loading a cooked mesh passed the skin-weight pointer as `addMesh`'s `buildLodChain` bool. So
packaged skinned meshes lost their weights, and rigid ones skipped the LOD chain only by accident. Weights now
travel in `MeshData::skinWeights`, and no cooked mesh runs the simplifier at load (as the cooker's header always
said).

### Known limitations
- The error is the QEM estimate (the maximum over levels since T10.3), not a measured Hausdorff distance.
- Attributes (UV, normal) don't add to the error; seams stay intact as wedges, but UV stretch isn't penalised.
- The hierarchy stores 32-bit vertex refs and float bounds: +44 % on top of the mesh at 2M triangles. Further
  compression (quantized local positions per cluster, 16-bit refs) is for the streaming step (T10.5 / T15).
- Level-0 clustering, partitioning and welding are single-threaded (about 1.8 s of the 2.5 s).
- Editor meshes don't carry a hierarchy at run time; only cooked paks do. T10.3 will build one at import or on
  first use.
- Skinned meshes get none.

### Continuation (T10.3)
- Upload `clusters` (80 B) and `groups` (48 B) as structured buffers. The cluster vertex refs plus the mesh's
  `firstVertex`, and the packed triangles, are already meshlet-compatible.
- Threshold: τ = pixel error × 2 tan(fov/2) / viewport height. Select a cluster when
  `projected(lodSphere, lodError) <= τ < projected(group.lodSphere, group.error)` (`selectClusterCut` on the CPU is
  the reference for checking the GPU result).
- Traverse groups top-down (a BVH over group spheres, or the generated → member links) with persistent threads,
  then run the existing frustum and two-phase Hi-Z culling on the selected clusters.

## T10.3: runtime DAG cut selection and culling

**Status: DONE (2026-12-22), on by default.** Meshes that carry a cluster hierarchy (cooked `.achmesh` v2,
or `--cluster-field`) no longer draw their full-detail meshlets. Every frame, every view picks per instance the
clusters whose simplification error is just under one pixel (the *cut*), and the existing meshlet passes draw that
cut with their frustum, normal-cone and two-phase Hi-Z culling. Shadows (virtual shadow maps and cascades) draw a
second cut per instance. 100 copies of a 2.0M-triangle statue (200.7M source triangles) cost 0.14 to 0.29 ms of
geometry passes at 2560×1440 output (0.67 render scale). The whole frame takes 3.9 ms, against 10.6 ms drawing full
detail. The GPU cut equals the CPU reference cluster for cluster, so it inherits T10.2's crack-free proof.

![cut vs full detail](img/t103_cut_vs_full.png)

Left: the cut (958k triangles drawn for 100 statues). Right: `--no-cluster-lod`, every statue at full detail (the
meshlet culling still draws several million). The distant statues lose the 3 mm ripple, which is below a pixel
there; shapes, silhouettes and shadows match.

![levels](img/t103_levels.png)

`--view 11` (Mesh LOD) colours cut clusters by hierarchy level: green 2, cyan 3, blue 4, pink 5, grey 6 and up (red
is the floor, which has no hierarchy). Right: 2.4 m from a statue, the levels change across one surface with no
gap at the borders.

### Technique
Karis, Stubbe, Wihlidal, SIGGRAPH 2021 Advances in Real-Time Rendering, section "LOD selection"; written from the
talk, no engine code.

- **The rule.** A cluster is drawn when its own projected error fits the threshold and its group's (its parents')
  does not. For a view at camera position e, a sphere (c, r) with error ε projects to ε / (|c − e| − r)
  (infinite when e is inside the sphere). The threshold is τ = pixels / focal length (output pixels, the same
  scale as `RenderSettings::lodErrorPixels`). A cluster's `lodSphere` and `lodError` are bit copies of the group
  it came from, and one function computes both tests (`precise`, so both inline copies do the same arithmetic).
  So the clusters on the two sides of any group border agree, and the cut has no cracks (T10.2's validator checks
  the same rule on the CPU).
- **Persistent thread group per instance** (`ClusterLodSelectCS`, `Shaders/World/ClusterLod.hlsl`): one group of
  512 threads walks one instance's whole hierarchy, with no global work queue and no spin-waits, so it can't hang.
  All threads first test the instance's groups in parallel and list the refined ones in shared memory (rounds of
  4096 groups). Then teams of 32 threads expand the listed groups, one thread per member cluster. A distant
  instance refines a handful of groups, so its second step is nearly empty. A first pass counts; one atomic
  reserves the instance's range in the cut list; a second pass writes it.
  - Karis et al. traverse a BVH over the groups with a global persistent-thread queue, which can skip whole subtrees.
    With a few thousand groups per mesh, the parallel test of every group costs less than the queue (0.017 ms for
    one statue, 0.03 ms for 100), and it can't hang. The BVH is the continuation for scenes with millions of
    groups.
- **Shadow cut.** Shadow views use a threshold in metres, 2^e, with e picked per instance on the CPU from the
  camera's footprint at the instance's nearest point (1 to 2 camera pixels, with hysteresis). It stays fixed
  while the camera moves, so the static shadow cache keeps its pages. A change of e re-renders that instance's
  pages, like the LOD chain's `lodChanged`.
- **One cut list for every pass.** The renderer stores, per instance, two ranges (camera and shadow) of meshlet
  indices; hierarchy clusters are meshlets of the shared pool (`MeshAsset::dagMeshletOffset`). `InstanceMeshlets`
  / `ListMeshlet` (`WorldShared.hlsli`) give every meshlet path its list: `Cull.hlsl` sizes the DispatchMesh
  commands from it, and `MeshletAS`, `ShadowAS`, `VsmCullCS` and `VsmAS` read it, so frustum, normal-cone and
  two-phase Hi-Z culling apply to the cut unchanged. A cut meshlet's visibility bit is its cluster index, so last
  frame's visibility survives a changing cut.
- **Error metric** (changed in T10.2's builder): a group's error is now the maximum of its children's errors and
  its own simplification error. With the sum, the drawn triangles per covered pixel of one statue grew with
  distance: 0.78, 4.6, 18, 23 at 2.5, 10, 40 and 160 m. With the maximum: 0.50, 2.0, 2.8, 3.1.

### Passes and costs
RTX 4070 Laptop, 2560×1440 output, render scale 0.67 (1715×965), `--cluster-field` (100 statues of 2 007 372
triangles each, 46 846 clusters and 1 694 groups per statue), error 1 px. Geometry = Cluster LOD Select + World
Culling + Visibility phases 1 and 2 + Hi-Z + Instance Occlusion.

| Camera | Camera cut | Drawn (after culling) | Select | Visibility 1 / 2 | Geometry total |
|---|---|---|---|---|---|
| z = −3 m (front row 6 m away) | 21 265 clusters, 1.65M triangles | 958k triangles | 0.031 ms | 0.162 / 0.017 ms | 0.285 ms |
| z = −20 m | 5 493 clusters, 436k triangles | 392k | 0.028 ms | 0.082 / 0.016 ms | 0.197 ms |
| z = −60 m | 1 100 clusters, 97k triangles | 96k | 0.024 ms | 0.031 / 0.014 ms | 0.137 ms |

`--no-cluster-lod` at z = −3 m (every statue at full detail, 3.24M meshlets before culling): Visibility 1 / 2
6.438 / 0.713 ms, geometry 7.23 ms, so the cut is 25x cheaper there.

Whole frame (`perf.ps1`, 3 alternating rounds, z = −3 m, ray tracing on), graphics frame span:

| | Round 1 | Round 2 | Round 3 |
|---|---|---|---|
| cluster LOD | 3.912 ms | 3.977 ms | 3.877 ms |
| `--no-cluster-lod` | 10.573 ms | 10.648 ms | 10.548 ms |

One statue, no floor, `--exact-coverage` (camera 2.5 to 160 m from the statue's front):

| Distance | Camera cut | Drawn | Covered pixels | Triangles per pixel | Select |
|---|---|---|---|---|---|
| 2.5 m | 3 332 clusters, 264k | 176k | 350 259 | 0.50 (source resolution: level 0 can't be finer) | 0.044 ms |
| 10 m | 619, 47.7k | 40.3k | 20 078 | 2.0 | 0.024 ms |
| 40 m | 49, 3.9k | 3.5k | 1 254 | 2.8 | 0.020 ms |
| 160 m | 3, 242 | 242 | 78 | 3.1 | 0.017 ms |

The drawn triangles follow the screen area (÷16 per 4× distance: ÷11.7, then ÷14.3) instead of the mesh size. The
density stays between 2 and 3 triangles per covered pixel (about half of them face away inside clusters whose
normal cone is too wide to cull). Scenes without hierarchy meshes don't run the pass and cost the same as before
(`--phase3-demo`, main vs this branch, 3 rounds: 4.977 / 4.779 / 4.878 ms vs 4.954 / 4.790 / 4.881 ms).

### Authoring, switches and CLI
- **Render Settings → Cluster LOD** (`RenderSettings::clusterLod`, default on) with a tooltip, and **Cluster Error
  (px)** (`clusterLodPixels`, default 1). `--no-cluster-lod` (editor and packaged game): hierarchy meshes draw
  their full-detail meshlets, the previous image and cost. `--cluster-lod-px x`.
- Which meshes: any rigid mesh with a hierarchy. Cooked paks have one per rigid mesh since T10.2 (so the packaged
  game uses the cut). In the editor, `--cluster-field` builds one; imported glTFs get none yet (continuation).
- `--cluster-field [n]` (default 409: 2.0M triangles), `--cluster-copies N` (100), `--cluster-no-floor`: the test
  scene. `--exact-coverage`: counts covered pixels, so the log prints triangles per pixel.
- The log line `Cluster LOD on: N instances | camera cut … shadow cut … drawn …`, and after `--frames`,
  `Cluster LOD check: camera cut GPU … CPU reference …` (`selectClusterCut` for every instance).
- `--view 11` (Mesh LOD) colours cut clusters by level.
- Forward path (`--forward`) and orthographic views: unchanged, full-detail meshlets or indices.

### Code map
- `Shaders/World/ClusterLod.hlsl`: `ClusterLodSelectCS`.
- `Shaders/World/WorldShared.hlsli`: `MeshInfo::dag`, `WorldView::clusterLod`, `DagCluster`, `InstanceMeshlets`,
  `ListMeshlet`, `ListBit`. Users: `Cull.hlsl`, `Meshlet.hlsl` (`MeshletAS`, `ShadowAS`, the level debug view,
  the drawn-triangle counters), `Vsm.hlsl` (`VsmCullCS`, `VsmAS`).
- `Engine/Source/Content/AssetDatabase.cpp`: `setClusterHierarchy` turns clusters into meshlets and fills the DAG
  tables (`DagGroupGpu`, members, `DagClusterGpu`, plus a pseudo-group of the roots with error 3e38);
  `uploadClusterDag`; `GpuMesh::dag`.
- `Engine/Source/Render/WorldRenderer.cpp`: the shadow exponent per instance (instance flags bits 16..23), the
  per-viewport cut table and list (`ViewportState::clusterTable`, `clusterCut`, grown when the GPU reports an
  overflow), the "Cluster LOD Select" pass, the reads of the cut by every meshlet pass, the counters.
- `Engine/Source/Content/ClusterHierarchy.cpp`: the maximum error rule.
- `Editor/EditorApp.cpp`: `createClusterFieldScene`, the CPU reference check, settings. `Editor/EditorPanels.cpp`:
  UI. `Editor/main.cpp`, `Runtime/GameMain.cpp`: CLI.
- `Tools/dev/validate.ps1`: `gbv_cluster_lod` (GPU-based validation, and the GPU cut must equal the CPU
  reference).

### Verification
- The GPU camera cut equals the CPU reference (`selectClusterCut`), both the cluster and the triangle count, in all
  seven measured views (above) and in `gbv_cluster_lod`.
- `--view 11` close-ups: level borders without gaps (the shot above).
- T10.2 tests after the error change: `--cluster-test 409` (2.5 s, 16 levels, 0 cracks / 0 overlaps over 16 levels
  and 16 view cuts) and `--cluster-test 0` (8 primitives) pass.
- `run_validate`: VALIDATE_OK, including the new `gbv_cluster_lod` case (GPU-based validation of a 9-statue field, 0
  errors, GPU cut = CPU cut); golden images unchanged (67.68 / 70.00 / 72.62 / 68.85 dB). Its packaged game is the
  Phase 3 demo, built-in primitives only, so it does not use the cut.
- Packaged game with hierarchies, by hand: `--cluster-field 100 --cluster-copies 4 --package <dir>` cooks 11 hierarchies;
  `AcheronGame --debug` logs `Cluster DAG: 107 groups, 2799 clusters uploaded`, draws the statues and their shadows,
  0 debug-layer errors. (The field's procedural materials aren't cooked, so the game shows the default material.)

### Known limitations
- The selection walks every group of every hierarchy instance, also those outside every view (shadows need them).
  With thousands of hierarchy instances, an instance-level frustum test against camera and shadow volumes, then a
  group BVH, are the next steps.
- The cut is not frustum-culled itself: off-screen clusters cost only their meshlet culling, but they take space
  in the cut list.
- Cut order within an instance comes from atomics: the draw order can change between frames (no visible effect).
- Shadow cuts use one threshold per instance: a large instance near the camera gets fine shadows all over.
- Ray tracing (BLAS) still uses the full-detail mesh: RT effects trace the source surface, while raster shows the
  cut (up to 1 px of difference).
- Imported meshes have no hierarchy at edit time; only cooked paks and `--cluster-field`. Skinned meshes: none.
- Triangles smaller than a pixel still go through the hardware rasterizer; T10.4 adds the software rasterizer.

### Continuation (T10.4)
- The cut list is the input of the software rasterizer: clusters whose triangles are below a few pixels (their
  `lodError` against τ, or their projected sphere) go to a compute raster writing 64-bit depth+id atomics into the
  visibility buffer; the rest stay on the mesh-shader path.
- Build hierarchies at import (in the background) so editor meshes use the cut too.

## T10.4: software rasterizer for micro-triangles

**Status: DONE (2026-12-22), on by default, automatic.** Clusters whose triangles project to about 2 px
or less can skip the mesh shader. A compute shader rasterizes them into a 64-bit buffer (atomic max of
depth | id), and a merge writes the winners into the visibility buffer and depth, in both occlusion phases. The
renderer runs these passes only while at least 1M triangles qualify. On 100 full-detail 2M-triangle statues 60 m
away (82M qualifying triangles), the frame drops from 12.00–13.48 ms to 11.30–11.52 ms (3 alternating rounds). On
scenes where the cluster cut already keeps triangles near a pixel, the passes stay off and cost nothing.

![dense: software vs hardware](img/t104_dense_sw_hw_diff.png)

100 statues at full detail (`--no-cluster-lod`), camera 60 m away, 3x zoom. Top: 1.33M clusters / 82M triangles
rasterized in compute. Middle: mesh shader only (`--no-sw-raster`). Bottom: |difference| x 8; mean 0.003 / 255,
0 of 391 020 viewport pixels above 24 / 255.

![forced, close](img/t104_forced_near.png)

The hardest case: limit forced to 8 px (`--sw-raster-px 8 --sw-raster-min-tris 0`), 6 345 clusters of the
statues close to the camera software-rasterized next to mesh-shader clusters on the same surfaces. Right:
|difference| x 8 against `--no-sw-raster`; mean 0.034 / 255, 2 pixels above 24 / 255, no holes along the borders
between the two paths.

### Technique
Karis, Stubbe, Wihlidal, SIGGRAPH 2021 Advances in Real-Time Rendering, software rasterizer section; Pineda,
"A Parallel Algorithm for Polygon Rasterization" (SIGGRAPH 1988) for the edge functions. Written from the papers.

- **Routing** (`MeshletAS`, `Meshlet.hlsl`): after frustum, cone and Hi-Z culling, each surviving cluster
  estimates its triangle size: projected sphere diameter (conservative: r f / (d − r)) / √triangles. At or below
  the limit (`swRasterPixels`, 2 px), the cluster goes to a list (instance, meshlet; 8 B) instead of the payload.
  Only perspective views, and only clusters with d > 2 r, so every vertex is far in front of the camera (no
  clipping). One list per occlusion phase (2^19 entries each; when full, clusters stay on the mesh shader).
- **Raster** (`SwRasterCS`, `SwRaster.hlsl`): one 64-thread group per listed cluster (indirect dispatch,
  `SwArgsCS` turns the phase's count into arguments). Each thread transforms one vertex to 1/16-pixel fixed point.
  Then each thread takes up to two triangles: back faces culled like the hardware (clockwise = front), pixel
  centres inside the bounds tested with exact integer edge functions (inclusive, so a pixel on a shared edge is
  never missed), depth interpolated from the three NDC depths. A pixel is written with `InterlockedMax64` of
  (depth bits << 32 | list entry << 7 | triangle): reversed-Z, so the larger value is the nearer surface. A
  plain read first skips pixels a nearer sample already owns.
- **Merge** (`SwTileVS` + `SwMergePS`): the raster lists the 8 x 8 tiles under each cluster's bounds (one bit per
  tile, appended once). The merge draws one quad per listed tile (indirect, instanced); the pixel shader turns
  the 64-bit sample into the visibility-buffer id (instance + 1, meshlet << 7 | triangle) and writes `SV_Depth`.
  The depth test (GREATER_EQUAL) keeps whichever of the two paths is nearer, and the pixel shader clears the
  sample, the vertex shader the tile bit, so both buffers are zero again for the next phase. The phase-1 merge
  runs before the Hi-Z pyramid, so phase-2 occlusion sees software-drawn geometry too. Resolve, materials and
  everything after are unchanged.
- **Automatic switch.** `MeshletAS` counts the qualifying triangles even while the list is off. The renderer
  reads that count back (primary viewport, 2 frames late) and runs the software passes from
  `swRasterMinTriangles` (1M) on, stopping below half of it.

**Why automatic, and what was measured.** On this GPU, the hardware rasterizer handles 1–2 px triangles well. With
the cluster cut (T10.3, 1 px error), forcing the software path on 327k of 958k triangles saved only 0.024 ms of
mesh shading. The extra passes cost more (raster 0.066, merge 0.019, args 0.010 ms, and Hi-Z 0.015 ms slower once
the merge has written depth), so the geometry went from 0.269 to 0.371 ms (z = −3 m) and from 0.187 to 0.253 ms
(z = −20 m). The software path pays off for triangles far below a pixel: meshes without a hierarchy, or with too
fine a cut. Profiling the raster with its triangle phase removed left the time unchanged (2.59 ms for 1.33M
clusters): the cost is fetching and transforming vertices, which both paths pay. What the software path saves is
the hardware's per-triangle setup.

### Passes and costs
RTX 4070 Laptop, 2560×1440 output, render scale 0.67 (1715×965), no ray tracing, `--cluster-field
--no-cluster-lod` (100 statues at full detail, 200.7M source triangles), camera z = −60 m, limit 2 px:

| Pass | Software raster on | `--no-sw-raster` |
|---|---|---|
| Visibility (Phase 1), mesh shader | 6.913 ms | 10.454 ms |
| SW Raster Args (Phase 1, 2) | 0.005 + 0.005 ms | – |
| SW Raster (Phase 1) | 2.983 ms (1.33M clusters, 82M triangles) | – |
| SW Merge (Phase 1) | 0.007 ms | – |
| Visibility (Phase 2) | 0.829 ms | 0.905 ms |
| SW Raster (Phase 2) / SW Merge (Phase 2) | 0.282 / 0.006 ms | – |
| Geometry total (with culling, Hi-Z, instance occlusion) | 11.090 ms | 11.420 ms |

Frame span, `perf.ps1`, 3 alternating rounds:

| View | Round 1 | Round 2 | Round 3 |
|---|---|---|---|
| z = −60 m, on | 11.329 ms | 11.518 ms | 11.299 ms |
| z = −60 m, `--no-sw-raster` | 13.479 ms | 12.003 ms | 12.005 ms |
| z = −3 m, on | 10.134 ms | 9.515 ms | 10.317 ms |
| z = −3 m, `--no-sw-raster` | 9.979 ms | 10.612 ms | 10.510 ms |

At z = −60 m the software path wins every round (0.5–0.7 ms; round 1 of B is an outlier). At z = −3 m the
statues are bigger on screen and the result is within the noise (mean 9.99 vs 10.37 ms). Run-to-run clock
changes on this laptop move whole runs by up to 1.4 ms, so only the alternating pairs compare.

Limit sweep (z = −60 m, single pairs, geometry passes): 1 px 11.133 vs 11.427 ms, 2 px 9.830 vs 10.067 ms (earlier
build), 4 px 11.195 vs 11.485 ms. All win by about 0.3 ms; 2 px is the default.

Scenes without enough micro-triangles run no software pass: `--phase3-demo`, main vs this branch, 3 rounds:
5.025 / 4.931 / 4.968 ms vs 4.977 / 4.990 / 4.916 ms. The cluster field with the cut (958k triangles, 327k
qualifying) also runs without it.

Rejected variants, measured: 1 024 persistent groups looping over the list (2.87–2.90 ms for the same raster:
latency-bound, one cluster after another per group) and 128-thread groups (no faster than 64). A full-screen merge
cost 0.06 ms per phase even with nothing to merge.

### Authoring, switches and CLI
- **Render Settings → Software Raster** (`RenderSettings::swRaster`, default on) with a tooltip, and **Software
  Raster Max Triangle (px)** (`swRasterPixels`, default 2). `--no-sw-raster` (editor and packaged game): every
  cluster on the mesh shader, the previous image and cost. `--sw-raster-px x` (0 to 8).
- `--sw-raster-min-tris N` (`swRasterMinTriangles`, default 1 000 000): qualifying triangles needed to run the
  software passes; 0 runs them every frame (A/B tests, validation).
- Log: `Software raster on|off: N clusters / M triangles (largest triangle 2.00 px; Q triangles qualify, runs from
  1000000)`. The cluster LOD line's "drawn" counts both paths.

### Code map
- `Shaders/World/SwRaster.hlsl`: `SwArgsCS`, `SwRasterCS`, `SwTileVS`, `SwMergePS`, `SwClearCS`.
- `Shaders/World/Meshlet.hlsl` `MeshletAS`: the routing and the counts (meshlet stats words 8, 9 = clusters per
  phase, 10 = qualifying triangles).
- `Engine/Source/Render/WorldRenderer.cpp`: pipelines `World.SwRaster/SwArgs/SwClear/SwMerge`; per-viewport
  `swVis` (8 B per render pixel) and `swTiles` (tile bits + tile list), cleared once when created, zero after
  each merge; the passes "SW Raster Args", "SW Raster (Phase n)", "SW Merge (Phase n)" after each visibility
  pass; the automatic switch (`m_swAutoOn`).
- `Editor/EditorPanels.cpp`, `Editor/main.cpp`, `Editor/EditorApp.cpp`, `Runtime/GameMain.cpp`: settings and CLI.
- `Tools/dev/validate.ps1`: `gbv_cluster_lod` now forces the software path (`--sw-raster-min-tris 0`) under
  GPU-based validation.

### Verification
- Images against `--no-sw-raster` (viewport only, |difference| per channel): dense far view 0.003 / 255 and 0
  pixels above 24; cluster field at z = −20 m with an 8 px limit (2 144 clusters) 0.010 / 255 and 0 pixels;
  close-up with 8 px (6 345 clusters) 0.034 / 255 and 2 pixels, no holes.
- Debug layer and GPU-based validation with the software path forced: 0 errors; the cut still equals the CPU
  reference.
- `run_validate`: VALIDATE_OK; `gbv_cluster_lod` runs the software path (390 clusters) under GPU-based validation with 0
  errors; golden images unchanged (67.69 / 70.00 / 72.62 / 68.85 dB), where the automatic switch keeps it off.

### Known limitations
- Visibility buffer only: the forward path, shadow maps (cascades and virtual) and orthographic views stay on
  the hardware path. VSM pages of dense geometry would benefit too (continuation).
- The vertex stage dominates the raster's cost, the same as the mesh shader's, so the win is bounded by the
  hardware's per-triangle setup: 3–6 % of the frame for the densest content here. Fewer triangles (the cluster
  cut) remains the big lever.
- The 1/16-pixel snap and the inclusive edge rule are not the hardware's rules: where both paths meet, a few
  pixels pick a different triangle (the speckle in the difference images), never a hole.
- The switch reads counters of 2 frames ago and only the primary viewport's; other viewports follow it.
- No depth test against the previous phase inside the raster (the merge's depth test resolves it): hidden
  software pixels still cost their atomics.

### Continuation
- Rasterize VSM pages of micro-triangle clusters the same way (64-bit atomic max in a page-space buffer, then
  write into the pool).
- T10.5 streams cluster pages: the list format (instance, meshlet) does not change.

## T10.5: cluster page streaming

**Status: DONE (2026-12-22), on by default for large cooked meshes.** The hierarchy of a large mesh
stays on disk in fixed 128 KiB pages. The GPU reports which pages its cut wants, missing ones load in the
background, and coarser clusters stand in until they arrive. A fixed pool holds the resident pages. The test
scene has 50 different statues (9.8M triangles, 741 MiB of pages) and a pool of 185 MiB, a quarter of that. A
flight through it shows the same picture as with every page resident, stays inside the pool, and costs nothing
measurable on the GPU.

![moving camera: resident, streamed, starved](img/t105_moving_streamed_starved.png)

In flight, 0.33 px error. Left: all 741 MiB resident. Middle: 185 MiB pool, 3 483 pages already evicted and 1 017
wanted pages missing (14 on screen); mean |difference| to the left 0.050 / 255, 4 of 391 020 pixels above 24.
Right: a 16 MiB pool, 46x too small: coarser, but closed surfaces and matching shadows.

### Technique
Karis, Stubbe, Wihlidal, SIGGRAPH 2021 Advances in Real-Time Rendering, streaming section. Written from the
talk's ideas.

- **Pages** (`buildClusterPages`). The unit is a group: its member clusters are what a view needs to refine the
  clusters made from it. The roots come first, then the groups coarse to fine, children in the order of their
  parents. Clusters are packed one after another (vertices of 48 B as in the pool, then packed triangles), so a
  group lies in one page or in two consecutive ones, and pages are 98% full.
- **Dependencies.** A group may only be refined while every group above it can be. Each page lists the pages of
  its groups' parents; they always come earlier in the file. A page becomes resident only after them, and is
  evicted only when no other page needs it.
- **Cut with missing pages** (`ClusterLod.hlsl`). A group whose page is missing is not refined, and the clusters made
  from it count as the finest there are. Both tests read the same page table, uploaded once per frame, so they
  agree and the cut has no cracks or holes for any resident set closed over the dependencies.
- **Feedback.** While the selection pass tests the groups, it writes one importance per page: log2 of the
  projected error over the threshold (1/32 octave steps), + 1024 when the group is in the frustum; 1 when only the
  shadow cut wants it. It is read back like the texture feedback, a few frames later, without waiting.
- **Pool** (`ClusterStreamer`). Missing pages are requested most important first. When the pool is full, the page
  that has gone longest without a request (over 60 frames) makes room; if all are in use, the least important one
  does, but only for a page at least half an octave more important. So a pool that is too small lowers the detail
  of the least visible parts and doesn't thrash. A freed slot is reused after the frames in flight have finished.
- **Loading.** Reads run on the texture streamer's IO thread, now shared (`AsyncFileReader`, one result queue per
  streamer). Copies go through a 32 MiB staging buffer on the copy queue, up to 16 MiB per frame.
- **Shadows.** The shadow cut follows the same rule. When a page comes or goes and holds more error than an
  instance's shadow cut allows, the cached shadow pages under that page's bounds are rendered again.
- **Always resident:** the root page(s) of each mesh (128 KiB, also kept in system memory), the cluster and group
  records (about 0.8 MiB per 120k triangles), and the **proxy**: the finest whole level of at most 16 384 triangles, in
  the ordinary vertex and index pools. Everything that doesn't draw clusters uses the proxy: ray tracing, forward
  path, cascades without meshlets, `--no-cluster-lod`.

### Format: `.achmesh` version 3
A header, then the proxy, the hierarchy records and the page tables (the "head", the only part read at load), then the
pages. The cooker writes it for rigid meshes with at least 16 pages (2 MiB, very roughly 25k triangles) of clusters;
smaller ones stay version 2. Pages stream straight from the `.achpak`. Cooking a streamed mesh again copies its
file, and cooking over a pak that the open scene streams from is refused.

### Passes and costs
RTX 4070 Laptop, 2560×1440 output, render scale 0.67. Frame span, 3 alternating rounds:

| Scene | A | B |
|---|---|---|
| Demo scene (nothing streams): main vs this step | 4.827 / 4.810 / 4.825 ms | 4.942 / 4.755 / 4.861 ms |
| `--cluster-field 200` (not streamed): main vs this step | 3.725 / 3.727 / 3.760 ms | 3.780 / 3.679 / 3.799 ms |
| Gallery flight: streaming on vs `--no-cluster-streaming` | 4.216 / 4.060 / 4.184 ms | 4.143 / 4.155 / 4.042 ms |

All three are within the run-to-run noise. In the gallery flight, Cluster LOD Select takes 0.043 ms and the feedback
readback 0.004 ms. The streamer's CPU update averaged 0.32 ms per frame in the 240-frame flight at 0.33 px error,
which loaded 618 MiB. Memory for the gallery: 185 instead of 741 MiB of pages.

### Authoring, switches and CLI
- **Render Settings → Cluster Streaming** (`RenderSettings::clusterStreaming`, default on) and **Cluster Pool (MiB)**
  (`clusterPoolMB`, default 512 since T16.8, at most 2048; never smaller than the root pages + 4 MiB). `--cluster-pool MiB`.
- `--no-cluster-streaming` (editor and packaged game): the pool holds every page, loaded up front. In the editor it
  also cooks large meshes as version 2, the format before this step.
- `--statue-gallery [n]`: the test scene, 50 sculptures of 12 n² triangles (default n = 128), cooked once into the
  derived data cache (`Clusters/`, 784 MB at the default n). `--flythrough` flies down it.
  `--cluster-streaming-toggle` switches streaming off, on and to half the pool during the run.
- Log: `Cluster streaming on|off: ... pages resident ..., loaded / evicted, missing (on screen), dependency
  violations, CPU ms`; every 100 frames in the gallery.

### Code map
- `Engine/{Include/Acheron,Source}/Content/ClusterPages`: page layout, dependencies, proxy, validation.
- `Engine/{Include/Acheron,Source}/Content/ClusterStreamer`: pool, page table, feedback, eviction, uploads.
- `Engine/{Include/Acheron,Source}/Content/AsyncFileReader`: the shared IO thread; `TextureStreamer` uses it too.
- `Engine/Source/Content/AssetCooker.cpp`: version 3 (`writeStreamedMesh`, `readStreamedHead`,
  `loadCookedMeshFile`, `cookStreamedMeshFile`). `AssetDatabase::addStreamedMesh` registers the mesh.
- `Shaders/World/WorldShared.hlsli`: `OpenCluster`, `ClusterVertex`, `ClusterTriangle`: the one place that knows where a
  cluster's geometry lives; used by the visibility, shadow, VSM, software raster, resolve, SSGI and reflection shaders.
- `Shaders/World/ClusterLod.hlsl`: `PageResident`, `PagePriority`. `WorldRenderer.cpp`: feedback clear and readback,
  shadow invalidation.

### Verification
- **Offline** (`--cluster-test n`, and in the self-test): every cluster in the pages equals its source byte for byte;
  96 view cuts with random pages missing (0 to 100% kept) have 0 crack edges and 0 overlaps; the version 3 head
  round-trips.
- **Coverage, frame by frame** (600 frames of the flight at 0.33 px, no floor, exact covered pixels): the 185 MiB pool
  differs from the fully resident run by 3.1 of 159 078 pixels on average, and by at most 12 after frame 30 (160 at
  frame 5, during start-up). The 16 MiB pool differs by 179 on average and 554 (0.35%) at worst: coarser outlines.
- The GPU cut equals the CPU reference (now residency-aware) once streaming settles; at 1 px error it also equals
  the fully resident cut (11 858 clusters / 970 024 triangles). At 0.33 px the whole
  cut does not fit the pool: 909 wanted pages stay missing, all of them outside the view. 0 dependency violations in every run.
- Budget: used slots never exceed the pool (peak 185 of 185 MiB). At 1440p and 1 px error, 49 to 78
  on-screen pages were missing in flight (sampled every 100 frames), 0 after the camera stopped.
- 0 debug-layer errors: flight, streaming toggled mid-run, forward, 4 viewports, `--no-cluster-lod`, and the packaged game
  streaming from its pak. 0 GPU-based validation errors.
- `validate.ps1` adds `dbg_cluster_stream` (flight with an 8 MiB budget, must evict) and `gbv_cluster_stream`.

### Known limitations
- Vertices are stored uncompressed (48 B) and repeated in every cluster that uses them. Quantized positions
  and packed normals would make pages hold roughly 2-3 times more triangles.
- Ray tracing sees the proxy, so ray-traced reflections of a very close streamed mesh are coarser than the mesh.
- Only the primary viewport drives streaming; other views draw what is resident.
- The page index has 16 bits: 65 535 pages (8 GiB) over all meshes; meshes past that draw their proxy.
- Pages of a mesh stay registered until the asset database is destroyed (like the rest of the mesh pools).
- Coarse clusters can show single front-facing pixels when the camera is inside a closed mesh (also without
  streaming).
- glTF meshes imported in the editor have no hierarchy yet; they stream once cooked.

### Continuation
- Vertex quantization per page (see above), then GPU decompression with DirectStorage (T15.2).
- T10.6: impostors take over where even the root clusters are too much.

## T10.6: octahedral impostors

**Status: DONE (2026-12-22), on by default for components that ask for it.** Trees, rocks and props turn into
impostors at the distance where a texel of their baked atlas covers a render pixel, with a dithered cross-fade. A
forest of 50 000 trees (about 380M triangles at full detail) plus 3 000 rocks and 64 stones costs about 1.2 ms of
GPU time for all its geometry passes at 1440p output, inside the 2 ms target.

![50 000 trees](img/t106_forest_50k.png)
![impostors and meshes](img/t106_impostors_vs_meshes.png)

Second image: a 2x crop from the middle of the first, impostors (left) and full meshes (right).

### Technique
Sources: R. Brucks, "Octahedral Impostors" (2018, the view layout and three-view blend); I. Castaño, "Computing Alpha
Mipmaps" (2010, coverage-preserving mips); J. Jimenez, "Next Generation Post Processing in Call of Duty" (2014,
interleaved gradient noise). Written from the ideas.

- **Atlas.** 12 x 12 orthographic views of the mesh's bounding sphere, laid out on an octahedral map: the upper hemisphere for
  foliage, the full sphere for mesh renderers. 128 x 128 texels per view, six mips, three textures: BC3 sRGB base
  colour + roughness, BC5 mesh-space normal, BC5 depth + coverage. 9 MiB per (mesh, material) pair.
- **Bake** (`ImpostorBake.hlsl`, `ImpostorSystem::bake`). The editor draws every view at 4 x 4 samples per texel, fills
  empty texels from their neighbours, scales each mip's coverage to keep the silhouette's area (measured with antialiased samples; counting hits was biased low), and compresses on
  the job system: about 0.4 s per pair, once. The result is kept in the derived data cache under a hash of
  geometry and material, so an edit bakes again and an unchanged scene only loads.
- **Swap distance** = `2 * focal length (render px) / 128 * sphere radius * Impostor Detail`, so resolution, field of view
  and object size are accounted for: about 100 m for a 15 m tree at 1440p with scale 0.67.
- **Cross-fade.** Over the last 15% before the swap both are drawn. The mesh keeps the pixels whose noise is above the
  fade value and the impostor the ones below: together exactly one of them per pixel, blended by TAA.
- **Draw** (`Impostor.hlsl`). One 32-byte record per object. A compute pass culls chunks of 64, then objects (distance, frustum, Hi-Z),
  into 8 distance buckets, drawn front to back. The rectangle lies at the object's nearest depth and the pixel
  shader only moves depth away (`SV_DepthLessEqual`), so early-Z keeps working. The ray is intersected with the baked
  depth of the nearest views (one or two lookups each), which gives parallax and a true depth.
- **One view per pixel for small objects.** Up to half the swap size the three nearest views are blended per pixel; below
  that (or always without TAA: three) each pixel picks one of them at random, with its weight as the probability.
- **Visibility buffer.** An impostor writes its record and its depth offset (bit 31 marks it); the resolve pass fetches
  colour, normal and roughness and runs the ordinary shading, so lights, shadows, GI, fog and motion vectors work.
- **Foliage instances** stay on the GPU as records. Only trees up to the swap distance exist as mesh instances, in slots that keep their
  index, so occlusion history survives while the camera moves. They now also use mesh LODs / the cluster cut.
- **Shadows.** Past the swap an object casts into the sun's virtual shadow pages with the view nearest to the light, pushed 5% of its
  radius away from the light: atlas depth has 8 bits, and without the bias trees just past the swap were too dark.
- **HLOD cells** (world partition): root objects with an impostor keep showing it while their cell is an HLOD. The
  coloured box now stands only for the rest of the cell.

### Passes and costs
RTX 4070 Laptop, 2560x1440 output, render scale 0.67, `--forest`. `perf.ps1`, 3 alternating rounds, frame span:

| Scene | A | B |
|---|---|---|
| Forest: impostors vs `--no-impostors` | 4.307 / 4.283 / 4.276 ms | 27.865 / 27.898 / 27.803 ms |
| Demo scene (no impostors): main vs this step, 6 rounds in alternating order | 4.67-4.83, average 4.765 ms | 4.74-4.92, average 4.866 ms |

`--no-impostors` draws every tree at full detail, as foliage always did: the comparison includes the LODs foliage gains here.
With the sun moving (`--time 10 --day-speed 24`, 512 shadow pages per frame) it is 5.2 against 50.7 ms, one run each.

| Pass (ms) | Above the trees | Eye level | Moving, eye level | 150 m up, moving |
|---|---|---|---|---|
| Impostors drawn | 42 009 | 11 098 | 17 529 | 44 335 |
| World Culling + Visibility 1 + 2 | 0.324 | 0.196 | 0.182 | 0.062 |
| Impostor Cross-Fade | 0.040 | 0.027 | 0.033 | 0.001 |
| Impostor Culling | 0.039 | 0.020 | 0.026 | 0.038 |
| Impostors | 0.721 | 0.057 | 0.096 | 0.967 |
| Impostor Shadow Culling | 0.007 | 0.006 | 0.078 | 0.110 |
| **Sum** | **1.13** | **0.31** | **0.42** | **1.18** |

These are last-frame timings; Impostors varied between 0.72 and 1.19 ms over all runs of the first view. Shading (Material Resolve,
0.7-1.0 ms) covers the whole screen and is not in the sum. Moving the sun adds up to 2.0 ms of VSM Render Pages (22-23 ms with meshes).

Scenes without impostors pay about 0.10 ms (2%): see the demo scene above. It is not the new branch in the shading pass: the same build
with that branch compiled out measured 4.870 against 4.851 ms (6 alternating rounds). The cause is not known.

The first version of the draw took 3.3 ms. All of it was pixel work: moving the per-object setup to the vertex shader, picking one view
per pixel, and a sane wind strength in the test scene (it had swayed the trees by 9 m) brought it to 0.9 ms.

### Authoring, switches and CLI
- **Foliage → Impostors**, **Mesh Renderer → Impostor**, and **Impostor Detail** on both (scales the swap distance). Off by default, on for
  the "Foliage Forest (Pines)" menu entry. Foliage now takes 65 536 instances per component (was 8 192).
- **Render Settings → Impostors** (`RenderSettings::impostors`), `--no-impostors` in the editor and the game.
- `--no-impostor-fade`: hard swap, for comparison. `--forest [n]`: the test scene, default 50 000 trees.
- Packaging stores the scene's impostors from the cache and warns about any that are not baked yet (open the scene once first).
- Log: `Impostors on: objects, drawn, (object, shadow page) pairs, mesh instances | loaded, baked, waiting | frames that drew into shadow pages`.

### Code map
- `Engine/{Include/Acheron,Source}/Content/ImpostorAsset`: `.achimp` format, mips, compression, cache, `wantedImpostors`.
- `Engine/Source/Render/ImpostorSystem`: bake scheduling, records and chunks, foliage slots, draw and shadow passes.
- `Shaders/World/Impostor.hlsli` (records, view selection, ray, resolve), `Impostor.hlsl` (culling, draw, shadows), `ImpostorBake.hlsl`.
- `Cull.hlsl` (fade list), `Meshlet.hlsl` (`MeshletFadePS`, `ResolvePixel`), `Vsm.hlsl`, `Shading.hlsli` (`SurfaceInput::baked`).
- `WorldRenderer.cpp`: foliage slots, `World.VisibilityFade`, pass order. `WorldPartition.cpp`: HLOD proxies.
- `MeshSimplifier.cpp`: two-sided sheets (below).

### Verification
- **No pop.** Still camera at 1280x720, swap distance shrinking by 0.3% per frame for 78 frames (a temporary shader patch), every frame
  compared with the mesh-only run in 16 x 16 pixel tiles. Largest frame-to-frame change of a tile, in levels of 255: 2.35 without any
  swap (noise), **2.50 with the cross-fade**, 14.18 with the hard swap; tiles changing by more than 4: none, none, 1.4 per frame.
  With a moving camera the comparison says nothing: near trees passing in front of bright gaps change tiles by 90 and more in every version.
- **Against meshes** (1440p still, 8 x 8 block means, 0-255): near half rms 0.8, means within 1%; just past the swap rms 5.1, mean 68.6 against 71.3;
  far rms 6-9, 3-7 levels brighter. The far meshes sample texture mips that mix bark into the needles; the impostors do not.
  The thinnest tree tops at the horizon end about 2 pixels lower.
- The image without impostors is unchanged: demo scene against main PSNR 84 dB, 0% bad pixels (main against itself: 90 dB); forward path identical.
- 0 debug-layer errors: four viewports, forward, cascades, `--no-rt --binning`, `--no-impostors`, moving sun, packaged game.
  0 GPU-based validation errors with a moving camera and sun.
- Self-tests: mips keep their coverage (fails without the scaling), header round trip, an HLOD cell keeps its impostors. `validate.ps1` adds `gbv_impostors`.

### Also fixed
- `MeshSimplifier`: in a two-sided sheet (leaves with a back face) no edge counted as a border, so removing it cost nothing: a tree of 8 016 triangles got an LOD of
  62 with error 0, chosen at any distance. Edges used by one triangle and its twin only are now borders. Other meshes simplify as before.
- `--capture-dir` wrote PNGs with red and blue swapped.

### Known limitations
- Materials with a node graph are not baked (the object keeps its mesh); emissive textures are left out of the atlas.
- Uniform scale only; skinned, translucent and moving objects keep their mesh. Not on the forward path or in orthographic views.
- Local lights cast shadows only from mesh instances, so foliage past the swap has none from them.
- With cascades instead of virtual shadow maps, and in secondary viewports with shadows, all foliage meshes stay in the instance list for the shadows.
- Ray tracing does not see foliage at all (as before).
- Paks contain no textures (true for every material, not new), so in a packaged game a textured tree is untextured near and textured as an impostor.

### Continuation
- T11.5 builds its tree LOD chain on this. An octagon instead of a rectangle would cut the empty corners around conifers.

## T10.7: per-tile texture residency

**Status: DONE (2026-12-22), on by default.** Textures of 8192 texels and more load only the 64 KiB tiles that
visible pixels need. The test scene is a terrain with a 16384 x 16384 colour map and an 8192 x 8192 normal map (256.8 MiB
with all mips): a still 1440p view needs 29-43 MiB, and a flight never went above 61.4 MiB with the budget set to 64 MiB.

![lit and resident mips](img/t107_lit_and_tiles.png)
![megatexture and live layers](img/t107_mega_vs_layers.png)

First image: the terrain, and the finest mip resident per tile (`--view 10`). Second image: the baked megatexture (top) and the
terrain's live layers (bottom) in the packaged game.

### Technique
Sources: S. Barrett, "Sparse Virtual Textures" (GDC 2008, feedback and residency per page); J. van Waveren, "Software Virtual
Textures" (2012, coarse pages stand in for missing ones); P. Heckbert, "Fundamentals of Texture Mapping" (1989, the footprint
ellipse); the D3D12 documentation on reserved resources. Written from the ideas.

- **A feedback buffer of our own** instead of D3D12 sampler feedback: the streamer already had one, it works in the compute resolve
  pass, and it needs one word per tile of mip 0 instead of a feedback map per texture.
- **Cooked layout.** The mips above the driver's packed tail are stored tile by tile, 64 KiB each (BC1: 512 x 256 texels, BC3 and BC5:
  256 x 256, uncompressed: 128 x 128), so one tile is one aligned read. The cooker works in strips, so a 16k texture never has to
  exist uncompressed in memory. Older cooked files of large textures are cooked again when they are next imported.
- **Feedback.** The shader writes the mip it needs into the cell (mip-0 tile) under the pixel, for one of the four corners of the filter
  footprint in turn, so tiles that only a filter kernel touches are requested too. The CPU then wants that tile and all coarser ones above it.
- **Residency.** Tiles are Absent, Loading, Uploading, Resident or Evicting. Coarse tiles load before fine ones and leave after
  them, so whatever is resident forms complete chains. The least recently wanted tile goes first, after 30 frames without a request; if
  everything is in use, finer tiles give way to coarser ones. Memory counts against the budget until the GPU has stopped using it.
- **Clamp in the shader.** One byte per cell holds the finest mip resident there. A lookup raises its mip until the cells under all four corners
  of its footprint have it, so it never reads a tile that is missing or still uploading; it reads a coarser one.
- **Footprint size.** A lookup clamped to a coarser mip keeps its number of anisotropic taps and spaces them in the coarser texels, so its
  footprint grows with the clamp. The first version missed that and read unmapped texels at tile borders (see Verification).
- **Terrain megatexture.** The terrain's four layers with their painted weights, plus relief for the normal map, baked once into the derived data
  cache under a hash of heights, weights, size and seed.

### Passes and costs
RTX 4070 Laptop, 2560x1440 output, render scale 0.67. `perf.ps1`, 500 frames, 3 alternating rounds, frame span:

| Scene | A | B |
|---|---|---|
| `--megatexture`, still: tiles (64 MiB) vs `--no-texture-tiles` | 3.673 / 3.636 / 3.571 ms | 3.550 / 3.493 / 3.496 ms |
| `--megatexture --flythrough`: the same | 4.013 / 3.975 / 3.956 ms | 3.791 / 3.773 / 3.816 ms |
| Demo scene (no large textures): main vs this step, 6 rounds in alternating order | 4.77-4.94, average 4.874 ms | 4.87-5.01, average 4.912 ms |

So tiles cost 0.11 ms (3%) still and 0.19 ms (5%) in flight against whole mips. That side shows a blurrier image, though (below).
It is the residency lookup in Material Resolve: 0.83 against 0.75 ms (last frame, one run each).
The demo scene's difference (0.8%) is inside the spread of the runs.
Streaming Feedback Clear and Readback stay at 0.004 and 0.003 ms.
CPU: 0.04 ms per frame on average, 0.11 ms with four viewports or a 16 MiB budget; worst frame 1.1-1.6 ms.
Baking 16384 + 8192 takes about 6 s, once.

### Authoring, switches and CLI
- **Terrain → Megatexture** (Off, 8192, 16384; default Off) and the **Bake Megatexture** button. Bake again after painting or sculpting.
- **Render Settings → Texture Tiles** (`RenderSettings::textureTiles`), `--no-texture-tiles` in the editor and the game. It can change while running.
- Any imported texture with power-of-two sides, one of at least 8192 and the other of at least 1024, is tiled automatically.
- `--megatexture [--flythrough]`: the test scene. `--texture-budget MiB`: the budget. `--no-texture-feedback`: everything resident, for reference images.
  `--texture-tiles-toggle`: test, switches tiles off and on and halves the budget during the run.
- Log: `Texture tiles: textures, resident, wanted, missing, loaded / evicted, peak, pool, CPU`.

### Code map
- `Engine/Source/Content/TextureTiles.cpp`: tile sets, feedback, eviction, mapping, IO, clamps. `TextureStreamer.{h,cpp}`: whole mips, heaps, upload ring.
- `TextureCooker.{h,cpp}`: `cookTextureTiled`, `textureTileShape`, `checkTiledCook`. `AssetDatabase`: `addTextureRows`.
- `Shaders/World/TextureStreaming.hlsli`: `StreamTileLod`, `StreamReach`, `StreamTileClamp`. `Shading.hlsli`: `StreamRequest`, `SampleMaterialTexture`.
- `Engine/Source/World/Terrain.cpp`: `GroundBaker`, `applyMegatexture`. `EditorApp::createMegatextureScene`.

### Verification
- **No reads of unmapped tiles.** A temporary shader patch marked every pixel whose lookup failed `CheckAccessFullyMapped`. Four camera moves of
  300 frames with 6-12 MiB budgets (so tiles were always missing): 0 pixels. With the check of the footprint corners removed: 203 832 pixels in
  233 of 240 frames. The first version of the footprint had 261.
- **Same image as fully resident.** Two still 1440p views against `--no-texture-feedback`: rms 0.05 of 255 in the last frame, largest difference 2
  (the reference against itself: 0.03 and 4). In flight at 64 MiB: rms 0.26 on average, at most 1.3% of the
  channel values off by more than 8 in one frame, while new tiles arrive.
- **Whole mips at the same 64 MiB** cannot hold the finest mips: rms 1.6 and 3.9 in the same two views, up to 6% of channel values off by more than 8.
- **Budget.** Peak 61.4 of 64 MiB (750 frames, 1770 tiles in, 814 out), 12.0 of 12, 16.0 of 16.
- 0 debug-layer errors: flight, tiles switched off and on, four viewports, forward path, packaged game.
- Self-test: a tiled cook holds the same blocks as the plain cook. `validate.ps1` adds `dbg_megatexture` (peak within the budget, evictions happen) and `gbv_megatexture`.

### Also fixed
- **Ray hits read mips that were not resident.** GI and reflection rays sampled mip 2 or 3 of the hit's texture without asking whether it was loaded, and
  unmapped memory reads as black. They now use the finest resident mip. Against a fully resident reference, `--objects 500` went from 52.7 to 97.5 dB and the demo
  scene from 66.3 to 92.9 dB. So images with ray tracing differ slightly from before; without it they are identical (over 92 dB, like main against itself).
- **Material graphs** sampled their textures without the residency clamp and sent no feedback.

### Known limitations
- Paks hold no textures (T15.7): a packaged game shows the megatexture only where the derived data cache has it, otherwise the live layers, with a warning.
- After painting, the terrain shows its live layers until the next bake; after sculpting, the old bake stays until then. Every bake of changed content adds 256 MiB to the
  cache and a new streamer slot for the session.
- 16384 texels over 1 km are 6 cm per texel, so the ground right in front of the camera is soft; there is no detail layer on top yet.
- All tiled textures together may have 65 536 cells (about sixteen 16k BC3 textures); beyond that a texture streams whole mips.
- Ray hits use the tail mip of a tiled texture (always resident), which is coarser than what they read of other textures.
- The bake's ground patterns are procedural, not the terrain's layer textures.

### Continuation
- T11.2 (runtime virtual texturing) can use the same cells, clamps and feedback, with a compute pass filling the tiles instead of the disk.
- T15.7 puts textures into paks; tiled files can be read from there as they are, one aligned read per tile.
