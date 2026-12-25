# Acheron rendering pipeline (Phase 2)

Everything below is GPU-driven, runs through the render graph and was written from scratch.
It was verified on an RTX 4070 Laptop GPU with the D3D12 debug layer: **0 validation errors**.

```
World Culling (CS)        instances x {camera, 4 cascades} -> ExecuteIndirect / DispatchMesh args;
                          phase 1 only keeps instances that were visible last frame
Light Clusters (CS)       64 px tiles x 24 exponential slices, one 64-thread group per cluster
Shadow Cascades           (CSM mode only) meshlet AS/MS into a 2x2 CSM atlas
Meshlet Setup (CS)        clears GPU counters / visibility bits when the instance layout changes
Visibility (Phase 1)      AS: frustum + normal-cone culling of meshlets visible last frame
Hi-Z Pyramid (CS)         conservative min-depth pyramid (handles odd mip sizes)
Instance Occlusion (CS)   Hi-Z test of every remaining instance's bounding sphere
Visibility (Phase 2)      AS: Hi-Z occlusion test of the meshlets of surviving instances; draws newly
                          visible ones and records per-(instance, meshlet) visibility bits
VSM Page Update (CS x6)   mark pages needed by visible pixels, free pages unused for 240 frames,
                          invalidate pages under moved casters, allocate + list dirty pages
VSM Page Culling (CS)     (dirty page x caster instance) sphere tests -> DispatchMesh commands
VSM Render Pages          clear dirty pages, then AS/MS meshlet culling against each page and
                          depth-only raster into the 8192x4096 physical pool (SV_ClipDistance)
Streaming Feedback Clear  zero the per-texture "finest mip wanted" buffer
[Material binning, optional]
  Material Classify (CS)  shade sky pixels; one (8x8 tile, bin, pixel mask) entry per bin in a tile;
                          the last group runs the prefix sum + 1 dispatch arg per permutation
  Material Scatter (CS)   indirect: reorder the tile entries by bin
Material Resolve (CS)     visibility buffer -> triangle -> analytic barycentrics + UV derivatives
                          -> full PBR shading (shared Shading.hlsli) -> HDR, entity ids, motion;
                          also writes texture-streaming feedback (1/4 of the pixels per frame)
Streaming Feedback Readback  copy the feedback to a readback buffer for the CPU streamer
Temporal AA (CS)          TAAU: jittered render-res samples -> output res, YCoCg variance clipping,
                          Catmull-Rom history, luminance-weighted blend
Exposure (CS x2)          256-bin log-luminance histogram, trimmed mean, temporal adaptation
Bloom (CS x9)             13-tap Karis downsample chain + tent upsample (energy conserving)
Composite (PS)            CAS-style sharpening, bloom, exposure, ACES, sRGB, grid, selection outline,
                          resampled depth for editor lines
```

The **forward path** (vertex shaders, same shading code) remains as a fallback for GPUs without
mesh shaders, and as a reference. You can switch to it in Render Settings or with `--forward`.

## Key design points

* **Meshlets** are built when a mesh is imported. A greedy builder caps each meshlet at 64 vertices
  and 124 triangles, then computes a bounding sphere and a normal cone. All meshlets live in one
  global pool (3 buffers) next to the vertex/index pool.
* **The visibility buffer** is `RG32_UINT` (`instance + 1`, `meshlet << 7 | triangle`) plus
  depth. Shading cost no longer depends on overdraw. Material evaluation happens once per pixel.
* **Two-phase occlusion** follows Haar & Aaltonen. It never culls something that
  is visible, and it needs no CPU readback. Visibility bits are stored per (instance, meshlet);
  each instance's base bit is packed in `Instance.normal[0].w`.
* **Clustered lighting** supports up to 4096 lights in view, 128 per cluster. The forward and
  resolve passes read the same lists.
* **Temporal**: Halton(2,3) 8-sample jitter. Per-instance previous transforms give motion vectors
  for moving objects, and camera cuts reset history. Render scale goes from 50 to 100 % (TAAU).
* **Virtual shadow maps** (sun) replace cascades by default. A clipmap of 10 levels covers 16 m
  to 8 km around the camera; each level is a 128x128 table of 128x128-texel pages, so level 0 is
  about 1 mm per texel. Page tables are toroidal: when the camera moves, cached pages keep their
  contents and only newly exposed pages are drawn. Pages are requested by the visible depth buffer,
  so hidden areas never cost memory or raster time. A page is re-rendered only when it is new or
  a shadow caster overlapping it moved. Shading uses 3x3 PCF and falls back to a coarser level if a
  page is not resident. Change of light direction resets the cache. Cascades remain available
  (Render Settings > Shadows > Technique, or `--csm`) and are used by the forward path.
* **Mesh LODs.** When a mesh is imported, a quadric-error simplifier (`Content/MeshSimplifier`)
  builds a chain of up to 8 LODs, each with half the triangles of the previous one. It uses
  half-edge collapses onto existing vertices, so every LOD reuses the mesh's vertex buffer and
  only adds indices and meshlets. Vertices that share a position move together, and each UV or
  normal "wedge" is remapped to the matching wedge of the target. Seams and open borders stay
  intact, and collapses that would flip a triangle are rejected. Each LOD records its
  geometric error. Every frame, each instance gets the coarsest LOD whose error projects below
  `lodErrorPixels` (1 px by default), with a hysteresis band so LODs don't flicker. A LOD is
  just another entry in the GPU mesh table (`tableIndex + lod`), so culling, mesh shaders,
  shadows and the resolve pass needed no changes. When a shadow caster changes LOD, its VSM
  pages are invalidated.
* **Texture streaming.** At import, textures are cooked to BC1 / BC3 / BC5 with full mip
  chains (block encoders written from scratch: principal-axis fit plus least-squares
  refinement). Cooked files go to `%LOCALAPPDATA%/AcheronEngine/DerivedDataCache`, outside
  the synced project folder.
  At runtime each texture is a *reserved* (tiled) resource. Only its packed mip tail is mapped
  up front; finer mips are mapped 64 KiB tile by tile from a pool of 64 MiB heaps. Shading
  writes the mip each visible texture needs (16x-anisotropic footprint; a plain load skips the
  atomic once the value is stored)
  and a per-texture LOD clamp hides mips that are not resident yet. A background IO thread
  reads mips coarse-to-fine, and the copy queue uploads them from a private staging ring.
  A mip becomes visible only after its copy completes, so rendering never waits. A VRAM budget
  is enforced by evicting the least recently needed fine mips. The LOD clamp is raised before
  the tiles are unmapped, and unmapping waits until no in-flight frame can sample them.
* **Material binning** (Render Settings > Geometry, or `--binning`) shades the visibility
  buffer in per-material batches. Pixels are
  counted and scattered into one bin per material. Bins of the same shader permutation are
  adjacent, so each permutation is one `DispatchIndirect`, where every 64-thread group shades
  64 pixels of a single material. The material is then wave-uniform, its data is fetched once
  per wave, and untextured materials run a permutation compiled without any texture code
  (`SHADE_TEXTURES=0`). Counting uses a 64-entry groupshared hash table per 8x8 tile, with only
  groupshared atomics. An earlier version used wave intrinsics inside a divergent "waterfall"
  loop, which gave wrong counts on this driver and garbled the image. The binned output matches
  the direct resolve to within 1/255. At editor resolution, with one uber-material, binning
  costs about 0.03 ms more than it saves, so it is off by default. It pays off with many
  materials or heavier, specialised material shaders.
* **Persistent render targets** created in not-zeroed placed memory are discarded on first use by
  the render graph (`Texture::needsInit`).
* The **pipeline library** rebuilds itself when an entry turns out stale. Mesh-shader PSOs bypass
  it, because `LoadPipeline` rejects them on some drivers; they still use the DXC disk cache.

## Measured (RTX 4070 Laptop, 1680x980 editor window, 798x491 viewport)

| Scene | GPU frame | Notes |
|---|---|---|
| Demo scene (24 entities, 162 meshlets) | 0.41 ms | full pipeline incl. TAA, bloom, exposure, UI |
| + 1024 point lights, 67 % render scale | 0.47 ms | light clustering 0.03 ms (was 0.72 ms single-thread-per-cluster) |
| 10 000 objects behind a wall (313 516 meshlets), **virtual shadow maps** | **0.76 ms** | 3 156 meshlets rasterized (99 % culled); VSM update + cull + render 0.05 ms with a warm cache, 106 resident pages |
| Same, cascaded shadows | 2.32 ms | shadow cascades 1.75 ms |
| Same, top-down view over the whole field, **mesh LODs on** | 1.47 ms | 8 631 meshlets rasterized; 6 580 instances at LOD 6 |
| Same view, mesh LODs off | 2.64 ms | 249 067 meshlets rasterized; visibility phase 1 1.67 ms (0.51 ms with LODs) |
| 10 000 objects, default camera, LODs + VSM | 0.58 ms | total meshlets of drawn instances 313 516 -> 10 307 |
| Same, cascades, before instance occlusion | 2.76 ms | visibility phases 0.30 + 0.28 ms (now 0.04 + 0.02 ms) |
| Same, cascades, before meshlet shadows | 4.62 ms | shadows 3.41 ms via indexed draws |

### Texture streaming (Streaming Gallery: 24 panels, 48 maps of 4096 x 4096, 770 MiB of full mip chains)

| Budget | Resident | Notes |
|---|---|---|
| 256 MiB | 4.1 MiB | static view at the 798x491 viewport: nearest panel needs mip 3, the rest their 256 px tails |
| 8 MiB | 8.0 MiB | flythrough: 111 mips loaded, 27 evicted, budget held, 0 validation errors |

Cooking a 4K map takes about 150 ms (base colour, BC1) or 125 ms (normal, BC5), only the first
time. Feedback costs 0.004 ms (clear) + 0.002 ms (readback copy) of GPU time per frame. (The
first version requested mips through a wave-aggregated atomic inside a divergent loop; it
over-requested, e.g. 17 MiB instead of 4 MiB for the static view. That is fixed.)

### Material binning (same scenes, 798x491)

| Scene | Direct resolve | Binned: classify + prefix + scatter + shade |
|---|---|---|
| 10 000 objects, top view (9 materials, 1 textured) | 0.067 ms | 0.020 + 0.004 + 0.015 + 0.055 = 0.094 ms |
| Streaming gallery (33 materials, 25 textured) | 0.055 ms | 0.019 + 0.006 + 0.014 + 0.061 = 0.100 ms |

The shading pass alone is up to 18 % faster when binned (coherent materials, no texture code
for untextured bins), but the binning passes cost more than that at this resolution.

## Next steps

> Phase 4 (physical atmosphere, volumetric fog, GTAO, camera-following DDGI) is in
> [`Phase4.md`](Phase4.md). Its continuation notes supersede this list where they overlap.
> Phase 5 (volumetric clouds) is in [`Phase5.md`](Phase5.md); its continuation notes are the newest.

1. **Material graph permutations**: per-material compiled shaders on top of the bins (the
   point where binning pays off), and binning in the forward path.
2. **Cluster-level LOD** (a cluster DAG): pick LODs per meshlet group rather than per
   instance, for huge meshes that span many screen sizes. The simplifier and error metric
   above are the building blocks.
3. **Per-tile texture residency**: done in T10.7, see [`Phase10.md`](Phase10.md).
4. **VSM for local lights**, and an HZB of the VSM pool to cull casters per page.
