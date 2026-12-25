# Phase 23 — Rigs, clothing and bodies

## T23.1 — Dynamic bones

### Overview & Technique
T23.1 adds CPU secondary-motion simulation (`DynamicBonesComponent`) for bone chains on any skinned mesh — coats, skirts, capes, hair/braids, tails, straps, and chains. It complements the GPU mesh cloth of T13.5 (`ClothSystem.cpp`) by moving ordinary skeleton bones after the animation pose and before GPU skinning.

**Algorithm & sources:**
- **Small-step XPBD** (Macklin, Storey, Lu, Terdiman, Chentanez, Jeschke, Müller, *"Small Steps in Physics Simulation"*, SCA 2019; Macklin, Müller, Chentanez, *"XPBD: Position-Based Simulation of Compliant Constrained Dynamics"*, MIG 2016): a fixed 60 Hz step (`1/60 s`) subdivided into 1–12 small substeps (default 4, reduced by camera distance LOD), running one top-down Gauss-Seidel constraint sweep per substep.
- **Particle topology:** one particle per joint in each chain (root pinned, `invMass = 0`) plus a virtual end-point particle beyond each leaf bone so leaf bones rotate naturally.
- **Forces & curves:** gravity (`-9.81 m/s²`), travelling gusting wind matching `Cloth.hlsl` driven by `EnvironmentComponent` (`cloudWindHeading`, `cloudWindSpeed`), air drag, inertial world-motion transfer, velocity damping, and substep-rate-invariant stiffness pull toward the animated pose. Stiffness, damping, gravity, and wind vary along each chain as 3-point curves (`root`, `mid`, `tip`); collision radius interpolates from `radiusRoot` to `radiusTip`.
- **Constraints:**
  1. Top-down distance projection along each chain (enforces exact bone lengths, `< 1%` stretch).
  2. Optional **sideways ties** between corresponding depth levels of neighbouring chains (`tieSideways`), with optional `closedRing` wrapping the last chain back to the first (for closed skirts and wraps).
  3. **Per-joint cone angle limits** (`angleLimitDeg`) relative to the animated segment direction rotated by the parent segment's simulated swing.
  4. **Body capsule & ground collisions:** extracts rest-pose capsules from skin weights via `world::bodyCapsules(..., 0.80f)` (cached once per mesh revision, excluding the entity's own dynamic bones; also includes sibling skinned meshes under the same character root such as `"Creature Body"` for `"Hero Coat"`). Tests both particle positions and parent-to-child segment midpoints against substep-interpolated capsule endpoints to prevent chord penetration through knees and thighs, with tangential friction. Ground plane height/normal is queried via `world::sampleSceneTerrain` (falling back to `y = 0`).
- **Twist-preserving rotation write-back:** bones are oriented top-down in entity model space using the minimum-arc swing quaternion (`quatFromTo(fromDir, toDir)`), never a look-at matrix, so bones keep their animated twist cleanly.
- **Framerate independence & zero root lag:** fixed 60 Hz accumulator with interpolation between `prevStepPos` and `currStepPos` plus a rigid root-anchor offset (`currRootFrame - lerp(prevRootStep, currRootStep, alpha)`). The root stays locked to the character at 0 mm lag while 30 fps and 144 fps match within millimetres after 1 s.
- **Large-world, teleport, pause & determinism:** particle coordinates live in a local double-precision `simOrigin` frame recentered whenever the entity moves more than 64 m (no jitter at 100 km); world transforms are computed from parent local transforms to handle non-uniform parent scale and pre-`updateTransforms` timing; root jumps larger than `teleportDistance` reset cleanly to the animated pose; `dt = 0` freezes the exact interpolated pose with zero pop; wind gusts use accumulated `simTime` only, so `--deterministic` produces identical frames across runs.
- **LOD & sleeping:** substeps scale down between `lodNearDistance` and `lodFarDistance`, blending smoothly back to the animated pose over the outer 25% and sleeping past `lodFarDistance` (0 cost, exact animated pose). Stationary chains below `sleepSpeed` for 12 steps also sleep until the root, pose, or wind changes.

### Design Decisions
1. **Multi-group storage (`std::string groups`):** Stored as a compact JSON array in one reflected string field on `DynamicBonesComponent` (same pattern as `ClothComponent::paint` and `MorphComponent::weights`), rather than one child entity per group. This keeps characters clean in the Outliner, requires no changes to `Reflect` or `Scene`, and automatically supports scene save/load, prefabs, duplication, and Undo/Redo. Runtime state is wrapped in `DynamicBonesRuntimeHandle`, whose copy constructor resets to null so duplicated entities never share mutable state.
2. **Two-phase animation update (`AnimSystem.cpp`):** Phase 1 evaluates all animated poses and body `skinMatrices` in parallel. Phase 2 (`updateSceneDynamicBones`) runs immediately after, gathering read-only body capsule transforms on the main thread and stepping every character's dynamic bones in parallel on `JobSystem` with zero shared mutable state and zero per-frame heap allocations.
3. **Global switch outside `RenderSettings`:** Dynamic bones are a CPU animation/simulation feature, so the master toggle lives in `acheron::anim` (`setDynamicBonesEnabled` / `dynamicBonesEnabled`) with a checkbox in Studio's Settings panel and `--no-dynamic-bones` in both `AcheronStudio` and `AcheronPlayer`. When off, Phase 2 is skipped completely and `skinMatrices` are bit-for-bit identical to the animated pose.
4. **Partial-bone `givenPose` support & `--dynamic-bones-demo`:** `kHeroCoatSkeleton` extends the 63-bone creature skeleton with 8 chains × 4 bones (32 coat bones = 95 bones) without altering `kCreatureSkeleton` or any existing scene. `AnimSystem` copies the first `givenPose->boneCount()` bones from `HeroComponent`'s pose and leaves appended garment bones in rest pose for `DynamicBones` to drive.
5. **Culling, VSM shadows, and motion vectors:** Because dynamic bones write back into `SkinnedMeshComponent::skinMatrices`, existing `WorldRenderer` machinery handles all three automatically with zero extra GPU passes: `MeshAsset::jointBounds` expands `g.sphere` when chains swing outside rest bounds, `SkinBoundsCS` computes exact post-skinning meshlet bounds, `SkinSlice::limbs` + `poseHash` invalidate only the VSM pages touched by moving limbs, and `SkinningCS` records previous-frame skinned positions for per-vertex motion vectors.

### Costs & Measurements
- **CPU self-test benchmark** (4 bones/chain, 4 substeps/step, sideways ties + closed ring + body capsules + ground, 200-frame steady-state average on RTX 4070 Laptop host CPU):
  - **20 chains (80 bones / 100 particles):** `0.0551 ms` CPU (budget `≤ 0.20 ms` — **3.6× under budget**).
  - **100 chains (400 bones / 500 particles):** `0.2857 ms` CPU (single-threaded; scales across characters via `JobSystem`).
- **GPU passes:** `0` new GPU passes; the hero coat is skinned through the existing `GPU Skinning` (`0.244 ms` total across all hero meshes in `--dynamic-bones-demo`) and `Skinned Bounds` (`0.042 ms`) passes.
- **A/B GPU timing** (`perf.ps1`, 3 rounds, 360 frames, `--dynamic-bones-demo --deterministic --hero-view 90,-18,3.2` vs `--no-dynamic-bones`): not run in 3 rounds: the GPU was shared with the validation run on 2026-12-23. One run each of 270 frames with the debug layer: graphics busy 5.94 ms on, 6.10 ms off, so no difference that rises above the noise.

### Authoring, Editor UI, Scripts & CLI
- **Component (`DynamicBonesComponent`):**
  - Global fields: `enabled`, `previewInEdit` (live simulation in edit mode without Play), `debugDraw`, `lodNearDistance` (15 m), `lodFarDistance` (45 m), `sleepSpeed` (0.004 m/s), `teleportDistance` (1.5 m).
  - Per-group fields (`DynamicBoneGroup`): `name`, `preset` (`Custom`, `Cape`, `Skirt`, `Coat`, `Hair`, `Tail`, `Strap`, `Chain`), `enabled`, `roots[]`, `tieSideways`, `closedRing`, `sideStiffness`, 3-point curves (`stiffness`, `damping`, `gravity`, `wind`), `radiusRoot`/`radiusTip`, `angleLimitDeg`, `strength`, `windMultiplier`, `drag`, `inertia`, `bodyMargin`, `friction`, `collideBody`, `collideGround`, `groundOffset`, `substeps`.
- **Three-click workflow in Studio:**
  1. Select a skinned entity in the viewport/Outliner.
  2. In `SkinnedMesh` → **Bone Tree & Dynamic Bones** (with live search filter and `[D]` badges), click a coat/skirt/hair/tail bone.
  3. Click **Make Dynamic** (or **Make Dynamic (Tie N Siblings)**, automatically suggested when sibling chains lie side by side in angular order around their parent).
- **Viewport Debug Draw:** draws chain segments and particle collision circles (gold when active, blue-grey when sleeping), magenta sideways ties, cyan joint cone limits, and orange body collision capsules.
- **Bake to Clip:** in `DynamicBones` Inspector → **Bake to Clip** (duration, 15–60 Hz sample rate, optional **Assign Baked Clip** checkbox). Runs an isolated copy of the entity with warm-up and registers a new `AnimClipAsset` in `AssetDatabase`. All editor actions support Undo/Redo.
- **AcheronScript bindings** (search entity and descendants by group name):
  - `setDynamicBoneStrength(groupName, value)` / `getDynamicBoneStrength(groupName)`
  - `setDynamicBoneWind(groupName, value)` / `getDynamicBoneWind(groupName)`
- **CLI & global switch:**
  - Studio Settings checkbox: **Dynamic Bones**
  - `--no-dynamic-bones` (Editor & `AcheronPlayer`): disables all dynamic bone simulation; exact animated pose bit-for-bit.
  - `--dynamic-bones-demo` (Editor): spawns the running hero wearing the procedural 8-chain × 4-bone crimson battle coat (no GPU cape); kept out of all other scenes.

### Code Map
- `Engine/Include/Acheron/Anim/DynamicBones.h` — public types, curves, presets, serialization, sibling detection, global toggle/stats, debug data, baking, hero coat generator, self-test.
- `Engine/Source/Anim/DynamicBones.cpp` — XPBD solver, parallel scene update, body capsule cache, clip baking, procedural 8-chain hero coat, self-tests & 20/100-chain CPU benchmark.
- `Engine/Include/Acheron/World/Components.h` — `DynamicBonesRuntimeHandle`, `DynamicBonesComponent`.
- `Engine/Source/World/Scene.cpp` — reflection registration for `DynamicBonesComponent`.
- `Engine/Include/Acheron/Anim/AnimSystem.h`, `Engine/Source/Anim/AnimSystem.cpp` — Phase 1 pose capture, partial-bone `givenPose` copy, Phase 2 parallel `updateSceneDynamicBones`.
- `Engine/Source/Script/ScriptNatives.cpp` — `set/getDynamicBoneStrength`, `set/getDynamicBoneWind`; the two setters are also nodes of the logic graph (`LogicGraph.cpp`).
- `Editor/main.cpp`, `Editor/EditorApp.h`, `Editor/EditorApp.cpp`, `Editor/EditorPanels.cpp` — CLI flags, demo hook, viewport debug overlay, self-test integration, Settings checkbox, SkinnedMesh bone tree + "Make Dynamic" + sibling suggestion, DynamicBones group/curve/preset/bake inspector.
- `Runtime/GameMain.cpp` — `--no-dynamic-bones` flag and camera position forwarding for LOD.

### Verification
- `Tools\dev\run_build.ps1 -ShowWarnings` → `BUILD_OK`, 0 warnings in touched files.
- `AcheronStudio.exe --selftest --debug --frames 30` → `Self test PASSED (0 failure(s))`, `D3D12 validation errors this run: 0`.
  - Verified in `anim::checkDynamicBones`: serialization round-trip; horizontal chain hangs to rest length under gravity with `< 2%` stretch on every frame (both skeleton bones and raw simulated particles); stays outside a body capsule; 30 fps vs 144 fps match within `< 0.03 m` after 1.0 s; 100 km teleport produces no NaN/explosion; `dt = 0` pause preserves exact matrices; global off equals animated pose bit-for-bit; 20 chains = `0.0551 ms`, 100 chains = `0.2857 ms`.
- Side-view visual captures (`--dynamic-bones-demo --deterministic --hero-view 90,-18,3.2`, 0 D3D12 validation errors):
  - **Running stride (frame 390, Dynamic Bones ON):** ![Running hero with dynamic coat](../Graphics/img/t23_1_dynamic_bones_run.png)
  - **Full sprint (frame 780, Dynamic Bones ON):** ![Sprinting hero with billowing coat](../Graphics/img/t23_1_dynamic_bones_sprint.png)
  - **A/B off (frame 390, `--no-dynamic-bones`):** ![Rigid rest-pose coat cutting through front leg](../Graphics/img/t23_1_dynamic_bones_off.png)

### Known Limitations & Continuation Notes
- **Self-collision between separate chains:** sideways ties prevent neighbouring panels from crossing, but independent chains (e.g., two loose braids) do not collide against each other yet; easy to add as an optional O(N²) particle-particle push-out in `stepEntity`.
- **External colliders (e.g., world props/walls):** currently collides against character body capsules (self + sibling skinned meshes) and scene terrain/ground plane. T23.3 (Rig editor: explicit bone colliders) can feed authored bone colliders directly into `rt.capsules` alongside automatic `bodyCapsules`.
- **T23.2 (Clothing tool):** GPU cloth far-LOD fallback to dynamic bones can activate `DynamicBonesComponent` beyond the cloth distance threshold and share the same `bodyCapsules` cache.

### Review (2026-12-23)
Built by one agent, read and merged by another on top of T21.6. Changed in the merge:
1. **Values change in place.** Any edit of a group (a slider, `setDynamicBoneWind` from a script every frame) changed the hash of the whole text, which rebuilt the chains and threw them back into the animated pose. Now only what decides the particles does that (roots, ties, ring, skeleton); everything else is written into the running chains (`shapeOf`, `applyValues`).
2. **Groups that come back.** A group with strength 0 or switched off kept its old particles and snapped from there when it was turned on again. It now starts from the animated pose.
3. **Ground.** Without terrain the ground was y = 0 everywhere, and terrain counted even above the character's head: in a cellar or a cave every chain was lifted to it. Ground more than 0.5 m above the entity's origin is now ignored.
4. **Baking** ran on a copy of the garment alone, so the baked clip went through the legs. The copy now has the other skinned parts of the character too.

All four have a self-test. A character whose pose comes from code (the hero) is baked in the pose it has at that moment; one that plays a clip or a graph is baked while it plays. The Bake button itself has not been clicked in the editor.

Order in a frame: layers, grips and jolt (T21.6) → animated pose → dynamic bones → attachments (a weapon on a dynamic bone follows it).

After the merge: self-test PASSED, 0 debug-layer errors, 20 chains 0.0612 ms, 100 chains 0.2967 ms (CPU, while other jobs ran). Validation row: `dbg_dynbones`. GPU validation comes with the next full `run_validate`.

## T23.2 — Clothing tool

### What it is
Any skinned mesh or part of one can be turned into GPU cloth without leaving the editor, keeping its settings in a small text recipe (`Content/Garments/<name>.achgarment`). The original model is never overwritten, and re-importing a model with shuffled vertex order keeps painted areas by rest-pose position.

- **Clothing tab** (fourth tab of the right panel): choose a garment region by **Whole Mesh**, **Material**, **Bone Group**, or **Brush**; review and confirm the auto-detected garment bone chains; click **Make Cloth**; paint **Freedom**, **Stiffness**, **Body Distance**, or **Select** right on the character with mirror, smooth, undo/redo, and live preview; pick a fabric preset (**Silk**, **Cotton**, **Coat**, **Leather**); save/load `.achgarment`.
- **Single source of truth:** when `ClothComponent::garment` names a loaded recipe, the `.achgarment` file drives the component (and the Inspector shows a read-only summary with an **Edit in Clothing Tab** button so edits never silently fork).
- **Sparse paint:** saving a garment writes only vertices whose painted freedom, stiffness, or body distance differs from the initial bone-weight estimate by more than `1/128` (`Hero Coat.achgarment` is 897 bytes when unedited).
- **Switch:** Render Settings → **Cloth Simulation** (`RenderSettings::cloth`); `--no-cloth` in both `AcheronStudio` and `AcheronGame` skips the GPU pass and leaves the skinned pose untouched.

### How it works
- **Unified GPU solver (`Shaders/World/Cloth.hlsl`):** `ClothStepCS` (1024 threads × 2/thread, up to 2048 particles) and `ClothStep1kCS` (768 threads × 1/thread, up to 768 particles) expand from one shared `DEFINE_CLOTH_STEP` body, guaranteeing bit-identical physics across the particle-count boundary (`0.0000 mm` measured parity). Small-step XPBD (Macklin et al., MIG 2016 / SCA 2019) with long-range tethers (Kim et al., SCA 2012), per-link precomputed stiffness compliance (`ClothLink` 16 B, removing two `particles[]` reads from the innermost loop), direct uniform `StructuredBuffer<ClothJob>` reads, and shared-memory normal calculation fused into the end of `ClothStep` (removing the separate `ClothNormalsCS` dispatch and barrier).
- **Coarse proxy for high-poly garments (`Engine/Source/World/Cloth.cpp`):** meshes at or below `kClothProxyTriggerParticles` (1024 particles, such as the 693-particle Hero Coat) simulate directly with zero proxy sag; larger garments (5k–50k vertices) collapse to a `kClothDefaultProxyMaxParticles` (512-particle) simulation cage with valence ≤ 9 and ≤ 8 bending colours, deforming every visible vertex by barycentric bindings and rest normal offset in `ClothWriteCS`. Cut seams stay pinned (`weight = 0`, `0.0000 mm` gap).
- **Layered clothing (`ClothSystem::planInnerLayerRanges`):** garments sort by ascending `layer` (0 = shirt, 1 = coat, 2 = cape). Per-character inner-layer buffer ranges are pre-sized before job submission so multiple layered characters never overlap (`ClothGatherLayerCS` packs inner particles; outer layers push out against their own character's lower layers only).
- **Far LOD & budget handoff (`ClothSystem::evaluateLods`):** beyond `lodDistance` (with 8% hysteresis) or over `RenderSettings::maxActiveCloths`, cloth warms up `DynamicBonesComponent` for 0.2 s and C1-smoothsteps out over `lodTransition` (0.4 s) instead of cutting abruptly.
- **Seamless split & Equipment coexistence:** splitting a cloth region off a combined body mesh stores the remainder on `MeshRendererComponent::garmentBody`, separate from `Equipment`'s `shown` field (`WorldRenderer` renders `shown ? shown : (garmentBody ? garmentBody : mesh.id)`, and `Equipment` hides covered triangles on top of `garmentBody`), so split garments and Equipment compose in either order. `syncSceneGarments` runs on scene open, undo/redo, play/stop, entity class spawn, and level load so deleting or undoing a split cloth child never leaves a hole in the body.
- **Language-agnostic bone detection (`detectGarmentBones`):** uses retargeting humanoid roles (`anim::suggestBoneMap`) to identify non-humanoid chains hanging off the torso/hips (works on unnamed `"b01".."b95"` skeletons; bone names are a fallback hint only).
- **Per-cage caches & zero per-frame allocations:** paint strings are hashed once per `ClothComponent` until `paintRevision` or the mesh changes; rest-pose piercing-capsule masks live inside each `Cage` keyed by `rig->revision` so Rig body edits invalidate immediately; `addPass` and `evaluateLods` reuse member scratch buffers with zero per-frame heap allocations.
- **Diagnosing and fixing coat clinging / hip lift in `--clothing-demo`:** 1:1 inspection at `2560×1400` showed four compounding causes:
  1. Tangential capsule friction was applied as raw `jFriction` on every substep (`(1 - 0.25)^12 = 0.032` = 96.8% sticking across 12 substeps). Fixed by substep-normalizing once per frame: `stepFriction = 1 - (1 - jFriction)^((dt * 60) / steps)`.
  2. Velocity damping damped world-space velocity toward zero, adding artificial backward drag at 5.5 m/s sprint speed. Fixed by damping relative to the pose velocity `vPose = (to - from) / dt`.
  3. The outdoor meadow uses `cloudWindSpeed = 12 m/s` (43 km/h high-altitude cloud wind); the coat takes a quarter of it (`windStrength = 0.25`, `airDrag = 0.55`).
  4. On over-constrained chains around a kicking shin, full-projection Gauss-Seidel concentrated 100% of strain into Color 0 (`88.7% / 20%` sawtooth). Applying `0.45` link relaxation on the final substep only equalizes the chain (peak 600-frame Hero stretch dropped from `88.8%` to `61.9%` while average stretch dropped to `1.22%`).
  5. What was left (review, 24 December): the coat still ended up hitched at the hip after a few strides. Leaving out tail, arms, friction or margin changed nothing; leaving out the body altogether did. A foot swings at 3 to 5 m/s and throws the hem half a metre up, and with `damping = 0.5` nothing took that speed away. Now contacts are inelastic (the push out of a body gives no speed of its own) and the fabric presets carry damping and weight: `Coat` 12 and 3.0. The hem of the walking hero hangs 14 cm above its pose on average instead of 48. `--selftest` fails above 22 cm.

### Costs
RTX 4070 Laptop, 3-run medians via `--frames` (`--deterministic`, 12 substeps/frame unless noted):

| Scene / mode | Cloth Simulation pass (3 runs → median) | Graphics frame span (median) | Notes |
|---|---|---|---|
| `--clothing-5k` BEFORE (`d110e7b`, 768p, 8 steps) | `0.178 / 0.189 / 0.178` → **0.178 ms** | 6.1 ms | 2 `particles[]` reads/link + separate `ClothNormalsCS` |
| `--clothing-5k` AFTER (512p proxy for 5,070 verts, 12 steps) | `0.117 / 0.131 / 0.116` → **0.117 ms** | 5.848 ms | **-34.3%**, below 0.15 ms goal (1667 links, 9 colours) |
| `--clothing-5k --no-cloth` | **0.000 ms** (not scheduled) | 5.906 ms | Off = no cloth pass, within run-to-run variance |
| `--clothing-50k` (512p proxy for 50,250 verts, 12 steps) | `0.153 / 0.130 / 0.138` → **0.138 ms** | 6.085 ms | 1607 links, 9 colours |
| T13.5 cape `--cloth-demo --creature-run` BEFORE (`--debug`) | `0.480 / 0.478` → **0.480 ms** | 5.5 ms | 2 capes (1843p) + 2 banners (1617p) |
| T13.5 cape `--cloth-demo --creature-run` AFTER (`--debug`) | `0.391 / 0.406 / 0.402` → **0.402 ms** | 5.264 ms | **-16.3%**, 0 D3D12 validation errors |

Whole frame after the merge, three alternating rounds, `--clothing-5k` with / without `--no-cloth`: 5.682, 5.685, 5.808 / 5.356, 5.566, 5.453 ms, so about 0.27 ms with everything that follows from a moving coat (another build was being validated meanwhile).

### Authoring, CLI & Packaging
- **Demos & CLI:** `--clothing-demo` (3 running heroes side-by-side: Plain | Dynamic Bones | GPU Cloth), `--clothing-5k` (5,070-vert coat), `--clothing-50k` (50,250-vert coat), `--clothing-lod` (far LOD demo), `--no-cloth` (Editor & `AcheronGame`).
- **Unified defaults (`Engine/Include/Acheron/World/Components.h`, `Cloth.h`):** `kClothDefaultSteps = 12`, `kClothDefaultMargin = 0.025 m`, `kClothDefaultProxyMaxParticles = 512`, `kClothProxyTriggerParticles = 1024`, `kClothDefaultLodDistance = 25 m`, `kClothDefaultLodTransition = 0.40 s`.
- **Packaging:** `AssetCooker` packs `.achgarment` files as `PakEntryKind::Garment`; `AssetDatabase::loadGarmentsFromPak` restores them on startup before `GameSession::openLevel` runs `syncSceneGarments`.

### Code map
- `Engine/Include/Acheron/Content/Garment.h`, `Engine/Source/Content/Garment.cpp`: `.achgarment` I/O, bone-chain detection (`suggestBoneMap`), sparse paint capture, seamless split, `syncSceneGarments`, `convertHeroCoatToCloth`.
- `Engine/Source/Content/GarmentCheck.cpp`: CPU self-tests (sparse paint, recipe-as-truth, split seam, re-import shuffle, brush mirror, unnamed bones, Equipment + split in both orders, class spawn / undo / load lifecycle, damaged files).
- `Engine/Include/Acheron/World/Cloth.h`, `Engine/Source/World/Cloth.cpp`: precomputed `ClothLink` compliance, thick-shell pairing, coarse proxy simplification & barycentric bindings.
- `Shaders/World/Cloth.hlsl`: unified `DEFINE_CLOTH_STEP` (`ClothStepCS` / `ClothStep1kCS`), fused normals, `ClothGatherLayerCS`, `ClothWriteCS`.
- `Engine/Source/Render/ClothSystem.h`, `Engine/Source/Render/ClothSystem.cpp`: shared `planInnerLayerRanges`, `evaluateLods`, `gatherBodyCapsules`, `fillClothJob`, per-cage `pierceCache` & paint-hash cache, GPU self-tests & ablations.
- `Editor/ClothPanel.cpp`, `Editor/EditorPanels.cpp`, `Editor/EditorApp.cpp`, `Engine/Source/World/Equipment.cpp`, `Engine/Source/Render/WorldRenderer.cpp`, `Engine/Source/Entity/EntityClass.cpp`, `Engine/Source/Game/GameSession.cpp`: Clothing tab, Inspector recipe summary, Equipment/`garmentBody` integration, lifecycle hooks.

### Verification
- `Tools\dev\run_build.ps1 -ShowWarnings` → `BUILD_OK`, 0 warnings in touched files.
- `AcheronStudio.exe --selftest --debug --frames 30` → `Self test PASSED (0 failure(s))`, `D3D12 validation errors this run: 0`:
  - **CPU (`T23.2`):** `cutSeam=0.0000mm (49 cut verts), sparsePaint=22/274v, reimportDiff=0.00769, brushMirror=0.0000, anonBones=8, equip+split=ok, lifecycle=ok, damagedRejected=ok`.
  - **GPU (`T23.2`):** `600f hero: hem +13.7cm, legPen=0.00mm (0.000%, ablNoCap=76.7mm), stretch avg=1.62% (>8%=4.46%, max=77.1%); step1k/2k parity=0.0000mm; fps RMS 30v60=2.3mm 144v60=1.2mm; 2char x 3layer ranges=ok, layers pen=0.00mm (abl=747.9mm); proxy 5k=512p/340mm 50k=512p/395mm; LOD out=13.0mm back=19.6mm (ablCut=239.2mm/57.3mm)`.
  - **Ablations verified inside `--selftest`:** disabling capsules penetrates `77.2 mm` (vs `0.00 mm`); disabling tethers drops > 25%; disabling inner-layer pushes penetrates `747.9 mm` (vs `0.00 mm`); instant LOD cut jumps `239.2 mm / 57.3 mm` (vs `13.0 mm / 19.6 mm`); unpinned cut boundary opens the seam. Also verified: 41 calls to `computeCageKey` hash once and re-hash on `paintRevision` bump; editing a Rig body invalidates `pierceCache`; 2 characters × 3 layers produce strictly disjoint ranges.
- **Editor UI (`--ui`):** selected `Hero Coat`, switched to `Clothing`, clicked `Make Cloth`, `Paint Cloth`, dragged a brush stroke, clicked `Undo`, `Save Garment` (897 B sparse `.achgarment`), `Load Garment`, `Paint Cloth` — `[UiScript] all steps done`, 0 D3D12 validation errors, screenshot inspected.
- **Visual inspection:** checked `2560×1400` front, 3/4 side, and behind comparison shots (plus 1:1 crops) of `--clothing-demo`, T13.5 cape BEFORE/AFTER, Clothing tab overlay, and packaged game output.
- **Packaged game:** `--clothing-5k --package` cooked `AcheronGame` cleanly (`0` validation errors); `AcheronGame.exe --frames 120 --debug` simulated `Hero Coat 5k` (512p proxy) with `0` validation errors; `--no-cloth` skipped cloth cleanly with `0` validation errors.
- Full validation runs with the merged line.

![Plain, Dynamic Bones, and GPU Cloth running side by side](img/t23_2_compare_side.png)
![The cloth coat every quarter of a second, walking](img/t23_2_walk.png)
![The Clothing tab with detected bone chains and live paint overlay](img/t23_2_cloth_tab.png)

### Known limitations
- Cloth collides against the character's own body capsules and inner cloth layers; it does not yet collide against other characters' cloth or world props.
- Coarse proxy simplification targets high-poly meshes (> 1024 particles); meshes with extreme non-manifold topology fall back to direct simulation when ≤ 2048 particles.
- Damping works against the pose, so a coat with much of it also follows the wind less; flags and capes keep the old defaults of `ClothComponent`.

## T23.3 — Rig editor: sockets, bodies, groups, weights, equipment

### What it is
A skeleton gets a **rig**: one text file, `Content/Rigs/<name>.achrig`, with what people add to a model that was made elsewhere. The model stays as it is. The
rig names bones by name and vertices by place, so it survives another export of the model.

| Part | What it does | Who uses it |
|---|---|---|
| **Sockets** | A named place on a bone, with position and rotation. | `Attach to Bone` takes a socket's name wherever it takes a bone's. |
| **Bodies** | A capsule per bone. Made from the skin weights; one made by hand replaces it, radius 0 takes it away. | Blows (T21.6), cloth (T13.5), dynamic bones (T23.1). |
| **Groups** | A list of bones with a name. | Animation layers (T22.1) as a mask; `Equipment` hides what a group moves. |
| **Weights** | Corrected skin weights, only the places that differ from the model. | The renderer, every pose. |

### The Rig tab
Third tab of the right panel, for the selected character or any part of it. Search or click a bone in the list or in the viewport. The gizmo moves the chosen
socket or either end of a body (scale: its radius). Ctrl+Z and Ctrl+Y belong to the rig while the tab is open. Saved with *Save Rig* or with the scene.

**Painting weights.** Red follows the chosen bone, blue hardly does. Four brushes:
- *Weight of the Bone*: towards a value. What the bone gains or loses is shared by the others in proportion; the sum stays 1, at most four bones.
- *Smooth*: towards the neighbours, for all bones.
- *From Another Skin*: what the nearest skin of another mesh of the character has, for clothes that should move like the body below.
- *The Model's Own*: back to what came with the model.

*Both Sides* does the same on the other side of the model with the bone of that side. *Copy Weights* copies for the whole mesh at once.

How it works:
- Vertices at one place are painted as one, so seams do not open.
- The brush is measured on the skin **at rest**: the triangle under the mouse is looked up in the rest pose. In the first version it was measured in the current pose, and
  places slid out from under the brush as soon as they followed another bone; a garment could be torn, but not repaired.
- A copy keeps more and more of the old weights in the outer half of its reach. Without that there is a step where the copy ends, which shows as a tear.

### Equipment
`Equipment` on a garment hides the skin below it: every place of the body that has the garment within `depth` above it, and all that a bone group moves. Two rings
of hidden skin stay at the edge for poses that show a little more. The triangles are taken **out of the mesh** instead of being masked: no triangles, fur or shadows
for what nobody sees, and nothing can come through the cloth. One mesh per outfit, made on a worker thread, with levels of detail; characters with the same clothes
share it. Blows, cloth and bodies still know the whole body.

### Costs
| What | Time |
|---|---|
| Garment or body ready to paint, 48,521 vertices | 38 ms, once |
| One frame of a brush stroke, 48,521 vertices | 0.36 ms |
| Creature, 264,324 vertices and 499,648 triangles, a frame of painting: pose / lines / ray | 1.0 / 3.1 / 3.7 ms with the ray on one thread; the ray is on all threads since, not measured again on its own |
| Outfit of the creature: 41,676 of 499,648 triangles hidden by the cape at 12 cm | ready after 0.5 s (4.2 s the first time on a computer, then the levels of detail are in the cache) |
| of it in the frames | 7 ms + 41 ms; the longest frame of that run was 135 ms |
| GPU, the caped creature from the front, one run each | 3.18 ms hidden, 3.22 ms not: no difference above the noise |

### Code map
- `Engine/Include/Acheron/Content/Rig.h`, `Engine/Source/Content/Rig.cpp`: the asset, bodies, brushes, copying, covered skin. `RigCheck.cpp`: the self-test.
- `Engine/Source/World/Equipment.cpp`: outfits. `Engine/Source/World/Combat.cpp`: things on bones and sockets.
- `Editor/RigPanel.cpp`: the tab, painting, gizmo handles, drawing. `AssetDatabase`: `setRig`, `editRig`, `setSkinWeights`; rigs are in the package (`PakEntryKind::Rig`).

### Verification
- Self-test "T23.3": file there and back, damaged files, a sword in a socket on a bent and turned character (below 1 mm), bodies by hand and automatic ones back,
  masks from groups, all brushes, seams, both sides, copying, outfits. PASSED, 0 debug layer errors.
- Taken out one at a time, the self-test fails without: the soft edge of a copy, the other side, hiding by group, the edge rings, groups as masks. It did **not**
  notice when the copying brush never got all the way; the check now asks for exactly the other weights.
- In the editor by script (`--ui`), pictures looked at: a socket made on the chest and the staff put in it, undo, redo, save; a socket moved with the gizmo; a body made
  by hand; a cape torn by painting and repaired. Nobody has painted with a real mouse yet. The Groups page and the scaling of bodies with the gizmo were not tried.
- Packaged game with a sword in a socket and a cape that hides the skin: 0 debug layer errors.
- Not done: GPU validation and the full validation (with the next merge).

![The Rig tab: weights of the chest](img/t23_3_rig_tab.png)
![A cape torn by wrong weights and the same after the brush](img/t23_3_weights_repaired.png)
![Packaged game: a sword in a socket, a cape that hides the skin](img/t23_3_game_socket_cape.png)

Fixed on the way:
- Colours of the cloth brush (T13.5) were never visible: the overlay was cleared after the brushes had drawn. Both brushes now draw into a list of their own.
- F framed only the origin of a character whose meshes are its children; now everything below the entity counts.
- `--ui` clicked on things that were scrolled out of sight; now it says that there is no such widget.

### Known limitations
- Corrected weights are found again by place: where another export moved a vertex by more than 0.01 mm its correction is lost (a warning says how many).
- Two layers of cloth at exactly the same place get the same weights.
- The first use of an outfit shows the whole body until its mesh is ready and costs one long frame (numbers above), in the packaged game too: outfits are not made
  while packaging. Bodies of 60,000 triangles need about an eighth of that by their size; not measured. Meshes of outfits are not removed again before the program ends.
- *From Another Skin* only reaches as far as *Within (m)*; cloth that hangs far from the body needs the other brushes.

## T23.4 — Ragdolls and hit reactions

### What it is
Add a **Ragdoll** component to a character with a skeleton. From then on:
- a blow pushes the part it meets: the shoulder goes back, the rest follows as far as it hangs on it, and the body comes back to its animation while that keeps running;
- a dead or fallen body falls as things fall, over ledges, steps, crates and other bodies, and comes to rest;
- it stands up again from where it lies: hands and knees or sitting up, crouch, step, standing.

Nothing has to be set up. The parts come from the skin (the bodies of T23.3), the joints from the clips of the skeleton: what a joint does in them, and a little more, is
its range. Knees and elbows become hinges. Both can be corrected in the Rig tab.

| Field | Meaning |
|---|---|
| Mass (kg) | 0 = from the size of the parts |
| Strength (Hz) | how firmly a struck body holds on to its animation |
| Muscles | how much a falling body keeps its pose; 0 = quite limp |
| From Back, From Front | clips for standing up; without one the movement is made by itself |
| Rise Time (s) | for the movement made by itself |

**Scripts and graphs:** `pushBody(impulse, point)` (N s, world), `fallDown(impulse)`, `standUp()`, `isDown()`; messages `cameToRest` and `stoodUp`. The first three say
false when there is no Ragdoll component, so a class can fall back to a clip. `Fighter` in the library uses all of them.
**Rig tab, page Bodies:** *Push*, *Let It Fall*, *Stand Up* try it without a game and without changing the scene. *Turns (deg)* is the range of the joint of the chosen bone,
drawn as three arcs in the viewport; *Automatic Joint* and *Joint on the Other Side* below it once it is set by hand. Ranges are kept in the `.achrig`.
**Switch:** Render Settings, *Ragdolls*; `--no-ragdoll` in the editor and the game. Off: clips only.

### How it works
- **Solver:** extended position based dynamics (Müller, Macklin et al., *Detailed Rigid Body Simulation with Extended Position Based Dynamics*, 2020) with 480 steps a second. The number of steps
  follows the time, so 30, 60 and 144 fps give the same kind of fall. Joints, ranges, contacts with friction, limbs against the own body.
- **Light parts between heavy ones** (tail, neck, toes) are what such solvers are bad at. None weighs less than 0.18 of what it hangs on, joints are solved once more
  after the contacts, and no part spins faster than 25 rad/s.
- **A blow** does not leave the animation: what is simulated is the distance to it, so a running character keeps running. Legs are held unless a leg was hit. A push goes
  into the struck part up to 3.5 m/s; what is more moves the whole body.
- **Falling** begins with the speeds of the last frame. **At rest** a body costs nothing but a look every 8th frame whether what it lies on is still there.
- **Standing up without a clip** blends from lying to a crouch to the animation, with feet and hands brought to their places. Knees turn about the side axis of the hips, remember where they
  pointed in the last frame, and no bone goes further in a frame than 6.5 m/s allow.
- A knee stays a hinge whatever a clip does with it, an elbow also lets the forearm twist.
- The entity follows the hips while its body falls, so cameras, sounds and messages are where the body is. A saved game keeps the pose of one that lies.

### Costs
CPU, computer in use by other work at the same time; no GPU work.
| What | Time |
|---|---|
| 20 bodies of 28 parts fall at once, 60 fps, all threads | 1.1 to 1.4 ms a frame, worst 1.9 ms |
| the same at 30 and 144 fps | 2.2 to 2.7 ms and 0.65 to 0.77 ms |
| One fighter struck or falling (Duel) | 0.21 ms |
| Nobody struck or down, or all at rest | not measurable |

### Code map
- `Engine/Include/Acheron/Anim/Ragdoll.h`: everything public. `RagdollSolver.cpp`: the body made from a skeleton, the solver.
  `Ragdoll.cpp`: struck, falling, resting, rising; the world around; saving. `RagdollCheck.cpp`: the self-test.
- `Anim/AnimSystem.cpp`: runs after the animation and before dynamic bones and things in sockets. `Editor/RigPanel.cpp`: `drawRigJoint`.

### Verification
- Self-test "T23.4". A blow on the shoulder: 5 cm back after 0.07 s, the feet do not move, over after 0.9 to 1.3 s without a jump. 20 falls each at 30, 60 and 144 fps on
  flat ground, from a ledge of 2 m, up steps and over crates: all at rest within 6.3 s, joints open at most 18 mm for single frames, bend at most 20 degrees too far for single
  frames when one lands on its head, no bone lower than 6 cm under the ground. All stand up again, no bone faster than 7 m/s. A slope of 20 degrees holds one, a
  block that is taken away lets it fall, a saved game brings it back within 12 cm, a damaged one makes it stand.
- Taken out one at a time, the self-test fails without: limbs against the own body, friction, hips that give way, held legs, the saved pose, the look at what it lies on, the crouch,
  the entity that follows, the limit on speed while getting up. Friction and the look were **not** noticed at first; the slope and the block were added for them.
- 800 more falls with other random numbers (40 runs, not part of the self-test): all came to rest and stood up without a jump; in 3 of them a bone was 6 to 8 cm under the ground for
  a moment. The first version failed 6 of 8 such runs although the self-test passed: knees flipped while getting up. Three of these runs are in the self-test now.
- Pictures looked at: the Rig tab with a push, a fall and standing up; the Duel to its end, where the last blow throws the loser down and the staff flies away.
- Packaged game with the Duel, 1,500 frames: blows push, 0 debug layer errors; one run each 138 fps with ragdolls and 145 with `--no-ragdoll` (not the same fight, other work running).
- Not done: GPU validation and the full validation (with the next merge).

![A fall, and standing up again without a clip](img/t23_4_fall_and_rise.png)
![The Rig tab: the ways a joint goes, and the buttons for trying](img/t23_4_joints.png)

Fixed on the way: searching for bones, assets and facts now follows every key. Before, the list only changed when the field was left, so the first click after typing went to a
row that was just being replaced.

### Known limitations
- Standing up without a clip is made for bodies with two legs. Others go straight from lying to their animation.
- Cloth and hair follow the bones as always; a cape can lie partly inside a body that rolls over it.
- A body falls on colliders and terrain. A mesh without a collider does not hold it, and where there is no terrain at all, the height 0 counts as ground.
- What the Rig tab shows does not move the entity: after standing up it glides back to its place.
