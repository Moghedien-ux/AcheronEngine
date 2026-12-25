# Acheron Gfx — the low-level DirectX 12 foundation

`Engine/Include/Acheron/Gfx` + `Engine/Source/Gfx` is a new, self-contained graphics layer
(namespace `acheron::gfx`) written from scratch on the raw D3D12/DXGI API — no d3dx12.h, no
D3D12MA, no third-party code. It is the base the renderer for high-end scenes gets built on:
everything above it (G-buffer, shadows, GI, post) is "just passes".

`Samples/GpuDrivenDemo` exercises all of it with 120k culled instances.

---

## 1. Why a new layer (what the old RHI couldn't do)

| Old `acheron::rhi` | New `acheron::gfx` |
|---|---|
| One `CreateCommittedResource` per buffer/texture | TLSF sub-allocator over 256 MiB `ID3D12Heap` blocks (placed resources, O(1) alloc/free) |
| 1,024 SRV descriptors, 256 bindless textures | 500k persistent + 64k/frame transient bindless descriptors, SM 6.6 `ResourceDescriptorHeap[]` |
| Graphics queue only | Graphics + **async compute** + **copy** queues with timeline fences |
| `executeImmediate` uploads stall CPU *and* GPU | Async copy-queue uploads through a fence-reclaimed staging ring |
| Resources freed immediately (use-after-free risk) | Fence-gated deferred destruction of resources, descriptors, PSOs |
| Hand-placed barriers in a 3,900-line renderer | Render graph: automatic barriers, pass culling, memory aliasing, cross-queue sync |
| PSOs compiled on first use (hitches) | Pipeline-state streams + on-disk `ID3D12PipelineLibrary` + async compile + hot reload |
| No GPU crash diagnostics | DRED breadcrumbs + page-fault report on device removal |
| SDR only | HDR10 / scRGB swap chain, frame-latency waitable, tearing/VRR |

## 2. Module map

| File | Responsibility |
|---|---|
| `GfxCommon.h` | ComPtr, `SyncPoint`, error handling, hashing, raw struct builders, format helpers |
| `GfxTypes.h` | Handles, `BufferDesc`/`TextureDesc`, `Buffer`/`Texture`, root-signature contract |
| `TlsfAllocator.h` | Generic O(1) offset allocator (unit-tested: overlap, alignment, coalescing) |
| `GpuMemory.h` | VRAM blocks + placed resources, heap-tier aware, budget query |
| `Descriptors.h` | Bindless shader-visible heaps, CPU RTV/DSV heaps |
| `CommandQueue.h` / `CommandList.h` | Timeline-fenced queues, pooled allocators, batched barriers, indirect, PIX events |
| `GfxDevice.h` | Device, caps, frame pacing, resource pools, deferred release, root & command signatures |
| `UploadManager.h` | Async CPU→VRAM transfers (buffers + textures) |
| `ShaderCompiler.h` | DXC, per-thread compilers, include tracking, disk cache, change detection |
| `PipelineCache.h` | Graphics / mesh / compute PSOs, pipeline library, async compile, hot reload |
| `SwapChain.h` | Flip model, latency waitable, HDR10/scRGB |
| `GpuProfiler.h` | Hierarchical timestamps for graphics + async compute |
| `RenderGraph.h` | Frame graph (see §5) |
| `Gfx.h` | Umbrella include |

## 3. Frame protocol

```cpp
swapChain.waitForNextFrame();          // DXGI latency waitable: caps input latency
device.beginFrame();                   // waits for frame N-3 slot, reclaims memory/descriptors, reads GPU timers
graph.reset();
auto bb = graph.importTexture(swapChain.currentBackBuffer(), D3D12_RESOURCE_STATE_PRESENT);
/* addPass(...) ... */
graph.execute();                       // compile + parallel record + ordered multi-queue submit
swapChain.present();
device.endFrame();                     // flush uploads, resolve timers, signal frame fences
```

## 4. The bindless contract (one root signature for everything)

| Slot | Content |
|---|---|
| `b0` | 16 root constants. Dword 0 = draw id (ExecuteIndirect writes it), 1..15 = pass args |
| `b1` | root CBV, per-pass constants (`cmd.setPassConstants(struct)`) |
| `b2` | root CBV, per-view constants (`cmd.setViewConstants(struct)`) |
| `s0..s7` | static samplers: linear/point/aniso × wrap/clamp, reversed-Z shadow compare, mirror |
| everything else | `ResourceDescriptorHeap[index]` / `SamplerDescriptorHeap[index]` |

A draw never binds descriptor tables or vertex buffers: it pushes indices. Geometry is pulled
in the vertex shader from one global vertex buffer (see `Shaders/Gfx/MeshIndirect.hlsl`), which
is exactly what makes GPU-driven rendering and ExecuteIndirect trivial.

Conventions: **reversed-Z** depth (clear 0, `GREATER_EQUAL`), infinite far plane, row-major
matrices (`-Zpr`, `mul(v, M)` like DirectXMath).

## 5. Render graph

```cpp
struct BloomData { RGTexture input, output; };
graph.addPass<BloomData>("Bloom", RGQueue::AsyncCompute,
    [&](RGBuilder& b, BloomData& d) {
        d.input  = b.read(sceneColor);
        d.output = b.write(b.createTexture("Bloom", { .width = w / 2, .height = h / 2,
                                                       .format = DXGI_FORMAT_R11G11B10_FLOAT }),
                           RGAccess::UnorderedAccess);
    },
    [=](const BloomData& d, RGContext& ctx) {
        ctx.cmd.setPipeline(bloomPso);
        const u32 args[2] = { ctx.srv(d.input), ctx.uav(d.output) };
        ctx.cmd.setPushConstants(args, 2);
        ctx.cmd.dispatchGroups(w / 2, 8, h / 2, 8);
    });
```

What happens in `execute()`:

1. **Culling** — passes whose results nobody consumes are removed (`sideEffect()` opts out).
2. **Usage inference** — RT/DS/UAV/SRV flags come from declared accesses.
3. **Memory aliasing** — transient resources with disjoint lifetimes share VRAM (greedy
   interval packing per heap category); placed resources are cached across frames.
4. **Barriers** — transitions, UAV and aliasing barriers are generated and batched per pass;
   aliased render targets get `DiscardResource`.
5. **Async compute** — passes are grouped into per-queue batches; only the minimal fence waits
   are inserted. Transitions the compute queue can't perform (e.g. `DEPTH_WRITE → SRV`) are
   moved to the end of the preceding graphics batch. Resources touched by async work are
   excluded from aliasing (they overlap in time). Since Phase 4:
   - Fence waits sit at batch boundaries, so a graphics batch is split right before the first
     pass that consumes new async results. A compute pass that doesn't consume the current
     compute batch starts its own batch, so each consumer waits only for what it reads.
   - Reads wait for the other queue's last *write or transition* (`lastWriteBatch`). Before
     this, a same-queue read in between could hide an earlier write and skip a needed wait.
   - Compute-side transitions run on the graphics queue when no compute batch could still be
     using the resource. Later graphics readers then don't wait on the compute batch.
   - `RGBuilder::computePass()` marks a graphics-queue pass that only dispatches. Its
     `ShaderRead`s use `NON_PIXEL_SHADER_RESOURCE` (the state both queues can share), so
     resources read on both queues don't bounce between states.
   - `describeBatches()` lists each batch with its passes and the resource behind each wait.
   - `GpuProfiler::queueSpanMs()` is first-to-last timestamp on a queue. It counts idle time
     and cross-queue waits, so it's the metric to compare async on and off.
6. **Parallel recording** — each batch is recorded on a JobSystem thread, then submitted in order.

`graph.dumpGraphviz()` writes the compiled frame as a `.dot` file (press **P** in the demo).

## 6. Building and running

Requirements: Windows 10 21H1+ / 11, Visual Studio 2022 (or CLion with MSVC), Windows SDK
10.0.22621+, a GPU with Shader Model 6.6 + resource binding tier 3 (NVIDIA Turing+, AMD RDNA+,
Intel Arc — i.e. every DX12 Ultimate card) and a current driver.

Easiest: double-click `Tools\build_and_run.bat`, then `Tools\run_demo.bat`. Manually, from a
"x64 Native Tools Command Prompt":

```powershell
cmake -S . -B build-acheron -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-acheron
build-acheron\GpuDrivenDemo.exe    # --debug, --gpu-validation, --hdr, --no-async, --instances 500000
```

Optional, recommended: download the `Microsoft.Direct3D.D3D12` NuGet package, extract it
(it is a zip), and configure with
`-DACHERON_AGILITY_SDK_DIR=C:/path/to/package -DACHERON_AGILITY_SDK_VERSION=<minor version, e.g. 614>`.
The newest D3D12 runtime is then shipped next to the exe in `D3D12/`.

Demo keys: `WASD/QE` move, hold right mouse to look, `Shift` fast, wheel speed,
`O` occlusion culling, `F` freeze the culling camera (fly away and look at what was culled),
`C` async compute on/off, `V` vsync, `P` print GPU timings + write `RenderGraph.dot`.
Shaders hot-reload: edit any file in `Shaders/` next to the exe while it runs.

The title bar shows FPS, CPU ms, GPU time per queue, visible/total instances, live passes,
barriers, transient memory before → after aliasing, and VRAM in use.

## 7. Verification status (measured on the dev machine)

RTX 4070 Laptop GPU, driver 32.0.16.2140, Windows 11 build 26300, Visual Studio 2026 (MSVC 19.51),
Windows SDK 10.0.26100, 1600x900, default scene (120k instances):

| Check | Result |
|---|---|
| MSVC build at `/W4 /permissive-` | clean, zero warnings |
| D3D12 debug layer, 900 frames | 0 errors |
| GPU-based validation, async compute + 2 window resizes | 0 errors |
| Occlusion culling on vs off, same camera | **bit-identical images** |
| Visible instances | 2,713 / 120,000 with occlusion (49,013 without) |
| Opaque pass GPU time | 0.14 ms with occlusion vs 4.93 ms without (~36x) |
| Whole frame GPU time | ~0.19 ms graphics + 0.04 ms async compute |
| Average frame rate (vsync on) | ~237 FPS |
| Second launch | all 5 PSOs loaded from the pipeline library, 0 compiled |

`TlsfAllocator` is additionally stress-tested (200k random alloc/free per capacity with alignment,
overlap checks, exact accounting and full coalescing).

### Scripts

* `Tools\build_and_run.bat` — finds Visual Studio, configures + builds with Ninja into
  `build-acheron\`, then runs a smoke test. Results go to `Tools\logs\` (`status.txt` = OK /
  CONFIGURE_FAILED / BUILD_FAILED / RUN_FAILED). Optional `Tools\logs\frames.txt` and
  `Tools\logs\args.txt` set the frame count and extra arguments.
* `Tools\run_demo.bat` — starts the demo interactively.
* Smoke-test arguments: `--frames N`, `--screenshot file.bmp` (captures the last frame),
  `--no-occlusion`, `--no-async`, `--resize-test`, `--debug`, `--gpu-validation`.

## 8. Known limitations (by design for this milestone)

* Legacy resource barriers (universally supported). Enhanced barriers are detected
  (`caps().enhancedBarriers`) and are the next optimisation for the render graph.
* Hi-Z occlusion uses the previous frame's pyramid:
  very fast camera cuts can show a one-frame pop. Two-phase culling (re-test the culled set
  against the current frame's depth) removes it and is the first item below.
* Placed buffers have 64 KiB granularity — many tiny buffers should live in one big buffer
  sub-allocated with `TlsfAllocator` (as the demo's global vertex/index buffers do).

## 9. Roadmap of the renderer

1. **Two-phase occlusion culling + meshlets** — mesh-shader path (`caps().supportsMeshShaders()`,
   `dispatchMeshIndirectSignature()` already exist), per-meshlet cone/frustum/Hi-Z culling.
2. **Visibility buffer + deferred material evaluation** — rasterise 64-bit triangle IDs, classify
   pixels per material in compute.
3. **Asset streaming** — DirectStorage + GPU decompression feeding `UploadManager`, sampler
   feedback for texture residency, budget from `memory().stats().budgetBytes`.
4. **Shadows** — cascaded + virtual shadow maps rendered through the same GPU-driven path.
5. **Lighting** — clustered lights, DXR 1.1 inline ray-traced GI/reflections (`supportsRaytracing()`),
   froxel volumetrics, physically based sky/clouds (Nubis-style).
6. **Temporal pipeline** — motion vectors, TAA, then an own temporal upscaler.
7. **Port `SceneRenderer`** onto `acheron::gfx` pass by pass, deleting `acheron::rhi`.
