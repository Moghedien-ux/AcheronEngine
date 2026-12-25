# Phase 22 — Animation tools

## T22.1 — Animation runtime

### Overview & Technique
T22.1 extends the existing animation pipeline (`AnimSystem`, `SkinnedMeshComponent`, `Combat` layers, `HeroComponent`, `DynamicBones`) into a full production runtime with our own compressed clip asset format (`.achanim`), named reusable bone masks, override and additive layers, Bollo (GDC 2018) inertial blending, one-shot actions over the running graph, exact root motion across loops and blends, and pre-/post-pose hooks enforcing a fixed 10-stage evaluation order.

![Hero running mid-stride while waving with an UpperBody layer](img/t22_1_hero_wave.png) ![Reference: exact same deterministic frame (390) without the wave layer](img/t22_1_hero_run_ref.png)

### Clip Asset Format (`.achanim`) & Compression
- **Versioned binary format** (`kAchAnimMagic = "ACHA"`, `kAchAnimVersion = 1`): stores clip name, duration, frame rate, loop flag, root motion flags (`rootMotion`, `rootMotionY`, `rootBone`), compressed or raw bone tracks, named float curves (`FloatCurve`), morph tracks (`MorphTrack`), and `AnimEvent` triggers.
- **Discovery, resolution & packaging:** `AssetDatabase::resolve` loads `.achanim` paths on demand; `EditorApp::scanClasses` scans `Content/Animations/*.achanim` at startup so clips appear in **Content Browser > Animations** and can be inspected (length, frame rate, loop, root motion, track/curve/morph counts, compressed vs uncompressed size, compression ratio, max error in mm, and event list); `AssetCooker` packs all clips in the `.achanim` format (preserving curves, events, root motion, and compression) while keeping read compatibility with legacy `AANM` pak clips.
- **Error-bounded compression (`compressAnimClip`):**
  - Tolerance is specified in **metres at the end of the bone chain** (default `0.002 m` = `2 mm`), not in degrees.
  - For each skeleton bone, computes its rest-pose subtree reach (maximum distance to any descendant joint, minimum `0.15 m` for leaves) and chain depth budget.
  - **Key reduction:** recursive Douglas-Peucker error-bounded decimation measured directly against quantized endpoints, plus constant-track collapse to 1 key.
  - **Quantization:** 48-bit **smallest-three** quaternion packing (2-bit largest-component index + three 15-bit signed values in $[-1/\sqrt{2}, +1/\sqrt{2}]$, max angular error $\approx 0.004^\circ$) + 16-bit normalized timestamp = **8 bytes/key** (vs 20 bytes uncompressed); positions and scales use per-track AABB 16-bit quantization + 16-bit timestamp = **8 bytes/key** (vs 16 bytes uncompressed).
  - **Iterative FK verification:** after each pass, measures the exact worst-case model-space joint displacement across dense timestamps on the skeleton and tightens the per-track budget if needed until `maxErrorMeters <= toleranceMeters`.

| Clip | Skeleton | Keys before → after | Size before → after | Ratio | Max end-effector error (tol 2.0 mm) |
|---|---|---|---|---|---|
| `HeroWave.achanim` | 63 bones (10 animated) | — | 7,853 B → 3,393 B | 2.31× | **0.182 mm** |
| `Hero Upper Wave + Root` (self-test) | 63 bones (11 animated) | 444 → 329 | 9,213 B → 3,769 B | 2.44× | **0.206 mm** |
| `Creature Swing Left` (T21.6) | 63 bones (full body) | 3,712 → 608 | 76,019 B → 10,647 B | **7.14×** | **0.181 mm** |

### Fast Sampling & Zero-Allocation Runtime
- Per-entity `AnimRuntimeHandle` (`AnimRuntimeState` on `SkinnedMeshComponent`, resets to null on copy) holds persistent scratch poses, per-track bone-index maps, **last-key cursors** (`AnimSampleCursor`: O(1) 2-comparison check on sequential frames with binary-search fallback on wrap/seek), cached `AnimGraphInstance`, cached mask weights, and reusable IK chains.
- `computeModelMatrices` writes directly into `SkinnedMeshComponent::boneModelMatrices` in place. Once warmed up, steady-state animation evaluation performs zero per-frame heap allocations.

### Root Motion
- `extractRootMotion` extracts horizontal XZ translation (and optional Y via `rootMotionY`) plus exact Y-twist yaw rotation (swing-twist decomposition around `+Y`) over `[prevTime, currTime]`, decomposing loop-boundary crossings into `(u0 → dur) + fullLoops × (0 → dur) + (0 → u1)` so root motion over $N$ loops equals exactly $N$ times one loop regardless of frame rate or step alignment.
- `stripRootMotionFromPose` removes extracted translation/yaw from the root bone while preserving vertical pelvis bob and torso tilt/pitch/roll.
- Root motion blends cleanly through `BlendSpace1D`, `BlendSpace2D`, `AnimGraphInstance` transitions, and override layers.
- Applied once per owning character entity on the main thread: fed into `CharacterControllerComponent::rootMotionMove` / `rootMotionYaw` and consumed by `SimPhysics::stepCharacters` (capsule collide-and-slide and terrain grounding), or directly onto `TransformComponent` when no controller is present.

### Bone Masks, Layers (Override & Additive), and One-Shot Actions
- **`BoneMask`:** named, reusable per-bone weights supporting `"this bone and all below"` branch roots plus explicit per-bone weight overrides (`registerBoneMask` / `findBoneMask`). Built-in masks: `FullBody`, `UpperBody`, `RightArm`, `LeftArm`, `Head`, `LowerBody`. Raw bone names also work as a fallback branch root, preserving 100% of T21.6's `AnimLayer` behavior.
- **Override & Additive layers (`addAnimLayer`, `removeAnimLayer`, `setAnimLayerWeight`):** `LayerBlendMode::Override` blends toward the layer pose weighted by `smoothstep(fade) * targetWeight * mask[bone]`. `LayerBlendMode::Additive` computes the difference `(add - ref)` against a reference clip/time or skeleton rest pose and applies `base.pos + deltaPos * w`, `base.rot * slerp(I, ref.rot⁻¹ * add.rot, w)`, and curve/morph deltas.
- **One-shot actions (`playOneShot`, `stopOneShot`, `isOneShotPlaying`, `oneShotPart`, `oneShotTime`):** play temporary masked clips over the running graph with fade-in, fade-out, and playback rate, automatically fading back to the underlying graph on completion.
- **AcheronScript & Logic Graph bindings** (`ScriptNatives.cpp`, `LogicGraph.cpp`):
  - Actions (flow nodes): `playOneShot(clip, mask, fadeIn, fadeOut, rate)`, `stopOneShot(fadeOut)`.
  - Queries (value nodes): `isOneShotPlaying()`, `oneShotPart()`, `animCurve(name, fallback)`.

### Inertial Blending (Bollo, GDC 2018)
- Reference: D. Bollo, *"Inertialization: High-Performance Animation Transitions in 'Gears of War'"*, GDC 2018.
- On a state transition in `AnimGraphInstance` (when `(tr.inertial || useInertialBlend) && anim::inertialBlendingEnabled()`), captures the current output pose and its linear/angular velocity (`fromNow`, `fromPrev`, `prevDt`) and the target state's starting pose and initial velocity (`targetNow`, `targetNext`, `nextDt`), jumps directly to the new state without evaluating both states, and decays the 3D position/scale and axis-angle rotation differences via Bollo's overshoot-clamped quintic polynomial ($C^0$ position, $C^1$ velocity, $C^2$ acceleration continuity at both endpoints).
- **Switch:** Render Settings checkbox **Inertial Blending** (right next to **Dynamic Bones**) and `--no-inertial-blend` in both `AcheronStudio` and `AcheronPlayer`, plus per-component `SkinnedMeshComponent::inertialBlend` and per-transition `AnimTransition::inertial`. When off, falls back to exact classic linear cross-fading.

### Fixed Evaluation Order & Pose Hooks
Defined once in `anim::PoseStage` (`Engine/Include/Acheron/Anim/AnimRuntime.h`) and executed in `anim::updateSceneAnimations` (`Engine/Source/Anim/AnimSystem.cpp`):

| Stage | Name | What runs |
|---|---|---|
| 1 | `ClipOrGraph` | `givenPose` (Hero gait), single clip, or `AnimGraphInstance` (with inertial blend, root motion, curves, events) |
| 2 | `Layers` | Stances and persistent override/additive layers with `BoneMask` |
| 3 | `OneShot` | T21.6 actions and T22.1 one-shot actions over the running graph |
| 4 | `PrePoseHooks` | Registered `PoseHookPoint::BeforePose` hooks (sorted by priority) |
| 5 | `LookAt` | Chest / neck / head / eye look-at solver (T13.6) |
| 6 | `IK` | Two-Bone analytical or FABRIK chain IK |
| 7 | `GripsAndJolt` | Spring hit jolt and off-hand weapon grip IK (T21.6) |
| 8 | `PostPoseHooks` | Registered `PoseHookPoint::AfterPose` hooks (sorted by priority) |
| 9 | `DynamicBones` | CPU XPBD secondary bone-chain simulation (T23.1, Phase 2 parallel pass) |
| 10 | `Attachments` | `AttachToBone` entities placed from final `boneModelMatrices` (T21.6) |

### Costs & Measurements
Measured on RTX 4070 Laptop host CPU (120 steady-state frames after 5-frame warm-up, `--selftest`):

| Benchmark | What is in the number | CPU time | Budget |
|---|---|---|---|
| **100 characters (1 thread, 12-bone)** | 100 distinct characters, `BlendSpace1D` locomotion graph + active `UpperBody`-masked compressed wave layer + `computeModelMatrices` + 12-bone GPU skin palette (single thread) | **0.318 ms/frame** | ≤ 1.000 ms |
| **100 characters (JobSystem MT, 63-bone)** | 100 distinct full 63-bone characters, compressed clip + active `UpperBody`-masked compressed wave layer + `computeModelMatrices` + 63-bone GPU skin palette | **0.166 ms/frame** | ≤ 1.000 ms |
| **Full `--anim-wave-demo` hero frame** | 63-bone Hero gait + `UpperBody` `HeroWave.achanim` layer + Look-At + skinning palette (`--frames 390`) | **0.099 ms/frame** | — |


### Authoring, Editor UI & CLI
- **Content Browser:** **Animations** filter (and included in **All**) lists `.achanim` clips discovered in `Content/Animations/` plus built-in/imported clips.
- **Asset Inspector:** selecting an `AnimClip` displays length, frame rate, loop flag, root motion, bone/curve/morph track counts, compressed vs uncompressed size, compression ratio, max error in mm, curve names, and event list (no timeline editor — that is T22.2).
- **Render Settings:** **Inertial Blending** checkbox with tooltip next to **Dynamic Bones**.
- **Component field:** `SkinnedMeshComponent::inertialBlend` (reflected checkbox with tooltip).
- **CLI:**
  - `--no-inertial-blend` (Editor & `AcheronPlayer`): disables inertial blending globally (classic cross-fade).
  - `--anim-wave-demo` (Editor): runs the procedural hero with `Content/Animations/HeroWave.achanim` layered on `UpperBody` while running.

### Code Map
- `Engine/Include/Acheron/Anim/AnimRuntime.h`, `Engine/Source/Anim/AnimRuntime.cpp` — `.achanim` codec, error-bounded compression, smallest-three quantization, `AnimSampleCursor`, root motion, `BoneMask`, override/additive blending, Bollo `InertialBlendState`, one-shot/layer API, `PoseStage` & pre/post pose hooks, `HeroWave.achanim` generator, self-test & 100-char CPU benchmarks.
- `Engine/Include/Acheron/Anim/AnimSystem.h`, `Engine/Source/Anim/AnimSystem.cpp` — zero-alloc `AnimRuntimeState`, `BlendSpace1D`/`2D` root motion & zero-alloc sampling, `AnimGraphInstance` inertialization, fixed 10-stage `updateSceneAnimations`.
- `Engine/Include/Acheron/Content/Phase3Assets.h` — `FloatCurve`, `CompressedPosKey`, `CompressedQuatKey`, `CompressedTrack`, `CompressedClipData`, extended `AnimClipAsset`.
- `Engine/Include/Acheron/World/Components.h`, `Engine/Source/World/Scene.cpp` — `AnimRuntimeHandle`, extended `AnimLayer`, `SkinnedMeshComponent` (`inertialBlend`, `curves`, root motion deltas), `CharacterControllerComponent` (`rootMotionMove`, `rootMotionYaw`).
- `Engine/Source/World/Combat.cpp` — mask-aware layer replacement in `advanceLayers`.
- `Engine/Source/Physics/SimPhysics.cpp` — root motion consumption in `stepCharacters`.
- `Engine/Source/Content/AssetDatabase.cpp`, `Engine/Source/Content/AssetCooker.cpp` — `.achanim` resolve & pak cooking/loading.
- `Engine/Source/Script/ScriptNatives.cpp`, `Engine/Source/Script/LogicGraph.cpp`, `Engine/Source/Script/GraphCheck.cpp` — `playOneShot`, `stopOneShot`, `isOneShotPlaying`, `oneShotPart`, `animCurve` (`kActions` count 51 → 53).
- `Editor/main.cpp`, `Editor/EditorApp.h`, `Editor/EditorApp.cpp`, `Editor/ClassEditor.cpp`, `Editor/EditorPanels.cpp`, `Runtime/GameMain.cpp` — CLI switches, `.achanim` folder scan, Content Browser filter & Inspector, Render Settings checkbox, `--anim-wave-demo`, self-test registration.

### Verification
- `Tools\dev\run_build.ps1 -ShowWarnings` → `BUILD_OK`, 0 new warnings.
- `AcheronStudio.exe --selftest --debug --frames 30` → `Self test PASSED (0 failure(s))`, `D3D12 validation errors this run: 0`.
- `AcheronStudio.exe --debug --no-inertial-blend --phase3-demo --frames 45` → `0` D3D12 validation errors.
- `AcheronStudio.exe --debug --scene Content/Scenes/Duel.achscene --play 60 --frames 90` → `196 handlers ran, 0 errors`, `0` D3D12 validation errors.
- **Ablation verification** (each fix removed one at a time, rebuilt, and confirmed to fail `T22.1` in `--selftest`):
  1. Corrupted `.achanim` curve deserialization → `FAILED: .achanim round-trip float curve mismatch`.
  2. Disabled compression tolerance (`trackTol = 10.0f`) → `FAILED: compression error 1.90151 m exceeds tolerance 0.00200 m`.
  3. Removed root-motion loop-wrap segment → `FAILED: single-loop root motion 0.0000 != 2.4000`.
  4. Ignored `layerWeight == 0` in `applyAdditivePose` → `FAILED: additive clip at weight 0 modified the pose`.
  5. Zeroed initial velocity `v0` in `InertialScalar::init` → `FAILED: inertial blend jumped in linear velocity (1.500 -> -1.215)`.
  6. Disabled non-looping one-shot auto-leave in `advanceLayers` → `FAILED: one-shot did not end and return to the running graph`.
  7. Skipped `solveLookAt` in `updateSceneAnimations` → `FAILED: old scene matrices differed from pre-T22.1`.
- **Visual verification** (both PNGs inspected directly, 0 D3D12 validation errors): `--anim-wave-demo` vs `--hero-demo` at deterministic frame 390 (`Docs/Gameplay/img/t22_1_hero_wave.png` and `t22_1_hero_run_ref.png`) confirms the hero waves clearly with the right arm raised overhead while legs stay in identical running stride and the GPU cape billows behind.

### Known Limitations & Continuation Notes
- **Timeline / curve / mask editor UI:** deferred to T22.2 (clips are inspectable now; authoring curves, events, and masks visually comes in T22.2).
- **Custom graph assets:** `AnimGraphInstance` is currently constructed in C++ (or the built-in locomotion graph); visual state-machine & blend-space graph assets (`.achanimgraph`) will build directly on `AnimGraphInstance` in T22.2/T22.3.

### Review (lead)

- Pose hooks did not run for characters worked out on worker threads: each thread looked into a list of its own, which was empty. With 16 characters
  on several threads only 1 ran its hooks. Fixed; the self-test has this case now and fails without the fix.
- Bone masks were looked up by name, under one lock for all threads, for every layer in every frame. Each layer keeps its weights now.
- Saved games (T21.7) hold the new values of a layer: mask, strength, additive with its reference.
- Not checked yet: GPU validation, a 3-round A/B, and clicking the new controls by hand.

---

## T22.2 — Animation editor

Animations are made and changed in the *Animation* tab at the bottom of the editor, on the character in the scene. Select a character, open the tab: the
animation it plays is open. `New` asks for a name and starts from the pose on the screen.

![A walk: skeleton, neighbouring poses, path of the foot, timeline](img/t22_2_walk.png)
![The walk and a stroke with a rod, both made only with the editor's controls, in the packaged game](img/t22_2_game.png)

### How to use it
| What | How |
|---|---|
| Pose | Click a joint in the viewport, pull it (W) or turn it (E). A hand or foot takes its limb along, the hips move the body over standing feet (*Feet Stay*), other bones turn their parent. *Auto Key* sets a key at once; without it, `Key` or K does. The fields *Turn*, *Place*, *Move* take exact numbers. |
| Time | Drag in the ruler; Left, Right, Home, End; `,` and `.` go to the next key; Space plays, *Play Speed* slows down. |
| Keys | Click, box, Ctrl and Shift select; drag moves, with Alt copies; Ctrl+C, X, V, A; Delete; double-click in a row sets one. A key in *All keys* stands for its whole frame. |
| Between keys | *Ease*: Smooth, Linear, Flat, Hold. *Curves* shows the chosen row as lines; numbers can be pulled there. |
| Walks | Pose half a step cycle, then *Second Half Mirrored*. *Travels* moves the character by *Travel* per round; the preview shows the ground passing and says how far the feet slide per step. |
| Help for the eye | *Ghosts* (poses of the keys before and after), *Path* (way of the chosen bone, a dot per frame). |
| More than bones | Expressions (morphs), events (`Hit`), and properties: `Light.intensity`, `Transform.scale.y`, `Lantern/Light.intensity`. They change while the game runs and go back when the animation ends. |
| Undo | Ctrl+Z and Ctrl+Y, 64 steps for the open animation, apart from the scene's undo. Ctrl+S saves both. |

Animations of the engine and of imported files are not changed: the first edit makes a copy in `Content/Animations`, and this character plays the copy.
Renaming changes the name shown, not the file, so that nothing loses it.

### How it works
- **Keys are kept beside the baked clip.** `AnimClipAsset::source` holds the keys as they were set; `bakeSource` makes the dense tracks from them, and the file stores
  both (version 2; version 1 files still load). The runtime of T22.1 plays the baked part and costs the same as before; packaging leaves the keys out.
- **Curves.** Monotone tangents (Fritsch & Carlson 1980, Fritsch & Butland 1984): a value never swings past its keys, so a foot does not sink into the
  ground between two keys. Rotations do the same with the logarithm of the turn from key to key and a Bezier of quaternions (Shoemake 1985). A loop has no kink at its seam.
- **Opening a clip without keys** picks the fewest keys that stay within 2 mm per bone: Creature Idle 3,136 -> 247 keys, 1.8 mm off at most.
- **Pulling** a hand or foot is two-bone IK in the plane the limb is already bent in; the hand keeps its turn.
- **Properties** go through the reflection of the components, so every number of every component works. The value from before is kept in the component and
  put back when no playing animation sets it any more.

### Code map
| File | What |
|---|---|
| `Engine/…/Anim/ClipEdit.h/.cpp` | Keys, curves, bake, open, move, copy, stretch, mirror, limbs, pull and turn |
| `Engine/…/Anim/AnimProperty.cpp` | Properties changed by curves |
| `Engine/Source/Anim/ClipEditCheck.cpp` | Self-test |
| `Editor/ClipPanel.cpp` | The tab, the overlay, undo, saving |
| `Editor/RigPanel.cpp` | Picking and pulling joints, shared with the rig editor |

There is no switch: it is a tool. A game without edited clips is unchanged, and the runtime cost is that of T22.1.

### Verification
- Self-test: curves never pass their keys (200 random curves), loops have no kink, three clips opened and baked again (whole frames within 6 mm; between frames within 10 %
  of the way of one frame, on the sword swing), files and cut-off files, moving, copying and stretching keys, mirroring, hands reach their target, feet stay within 3 mm under moving hips, properties change and go back.
- Broken on purpose, one at a time, and noticed by the self-test each time: no stop at turning points; no way round the loop; mirroring with a wrong sign; feet that go
  with the hips; a property that stays changed; half a file accepted.

- **Done when:** a walk (32 frames, 1.2 m per round) and a stroke with a rod (30 frames, event `Hit`) were made only through the editor's own controls, by a script that clicks,
  drags and types, saved, and play in the packaged game: six pictures, 0 debug-layer errors. The feet of the walk slide 0.1 cm per step.
- Also by script: undo and redo (63, 66, 63, 66 keys), Delete and its undo, moving, copying and pasting a key, a property key played after a restart, a copy made from Creature Idle.

Found on the way: a scene that is only looked at, not played, let characters with root motion walk away in the editor. Root motion now moves them only in play mode.

### Known limitations
- It was driven by scripts only; nobody has animated with it by hand yet.
- One character at a time; cutscenes with several come with T24.3.
- Curves of rotations are shown in degrees and can be changed by turning the bone or by typing, not by pulling the line.

## T22.3 — Control rig

A few rings move the whole body. They are there for every character with a skeleton that has limbs, made from the shape of the skeleton, in the *Animation* tab
(button *Handles*).

![Six handles in use: both feet held, hips down, chest and head forward, a hand up, the knee swung out; blue bars show while a foot is held](img/t22_3_handles.png)
![In the packaged game: one hand on a lever and the head following a ball; a staff carried by one hand and gripped by the other](img/t22_3_goals.png)

### How to use it
| What | How |
|---|---|
| Handles | Yellow: hips, chest, head (chest and head bend the bones below them together). Red and blue: hands and feet with their limb. The small ones swing an elbow or knee; the hand or foot stays. Pull with W, turn with E. |
| Hold | H, or *Held*: from this frame on a hand or foot stays where it is put, whatever the body does, also between the keys. H again at a later frame lets it go. Nothing moves at either frame. The timeline has a row per held limb, with a bar while it is held. |
| Goes With | What the held place belongs to: the character, another bone (the left hand on what the right one holds), or the ground (a foot of somebody who travels). Changing it keeps the limb where it is at its keys. |
| Poses | *Save Pose* writes `Content/Poses/<name>.achanim`. *Use Pose* sets it at the current frame, with a strength, mirrored, or only for the selected bone and what hangs on it. |
| More handles | *Rig* tab, *Handle Bends*: pulling this bone bends so many bones together (a tail, an ear). Kept in the `.achrig` of the skeleton. |
| In a game | Component *Handle Goal* on any entity: the hand or foot named there comes to it (the wrist or ankle, not the palm), the head looks at it. *Character* says whose; empty means the one the entity belongs to, as with the second grip of a weapon. Logic switches it: `Lever.HandleGoal.enabled = true`. It gets there and back in *Time to Get There*. |

### How it works
- **Held limbs are tracks of their own** in the source of a clip (`ClipSource::Handle`: held or not, place, turn, swing). `sampleSource` poses the bones first and then
  puts the held limbs in place by two-bone IK, one that follows another limb after it. `bakeSource` writes the result into the bones, so the game plays an ordinary clip at the
  cost of T22.1 and needs no handles.
- **No jump** when a limb is held or let go: holding takes the place, turn and elbow direction from the pose, letting go keys the three bones as they were shown.
- **Ground**: the key is a place on the ground; the ground goes back below the character by the travel of the clip, also over the seam of a loop.
- **Chest and head** are solved by turning each joint of the chain a part of the way, from the end to the body, again and again (cyclic coordinate descent, Wang & Chen 1991).
- **Goals** are collected before the characters are worked out in parallel and solved in stage 6 of the pose. What hangs on a bone of the same character is worked out from
  that bone in the same frame, so a second hand does not lag behind the first.

### Cost
A goal costs 5.7 us on 63 bones, on a machine that ran GPU validation at the same time. A limb is worked out from the bones above it only and without
allocating memory (it was 10 us with all bones); foot IK and grips share this. A game without goals pays for one look at an empty list. There is no switch: without the component nothing changes.

### Code map
| File | What |
|---|---|
| `Engine/…/Anim/ClipEdit.h/.cpp` | Held limbs: tracks, sampling, baking, switching, following, mirroring, saved poses |
| `Engine/…/Anim/ControlRig.h/.cpp` | The handles of a skeleton, pulling and turning them, goals in a game |
| `Engine/Source/Anim/ControlRigCheck.cpp` | Self-test |
| `Editor/ClipPanel.cpp`, `Editor/RigPanel.cpp` | Rings, *Held*, *Goes With*, poses; *Handle Bends* |

### Verification
- **Done when:** both feet held, then hips, chest, head, both hands and a knee pulled and keyed: by script with the mouse in the editor (picture above) and in the self-test, where the clip shows the
  pulled pose within 2 mm and the feet stay within 2 mm.
- Self-test: a held foot slides less than 1 mm between keys while the hips move; holding and letting go move nothing by more than 1 mm; the baked clip equals the solved one within 1 mm; a hand that follows stays within
  2 mm, also when the other hand is held too; no circles; a foot on the ground slides less than 1 mm over the seam of a loop; mirrored steps and poses; files; goals reach their place within 5 mm, 5 km away from the origin.
- Broken on purpose and noticed each time: no keys before and after the loop; any order of followers; swings not mirrored; held limbs not baked; held limbs that go with the body; a carried goal before its hand; a carried goal taken as a place in the model.
  Four of these got through at first; the self-test has cases for them now.
- Packaged game with four goals: visibility buffer and forward path, 0 debug-layer errors. GPU validation is part of the merge run.

### Known limitations
- Driven by scripts only so far, not by hand.
- A stretched arm or leg has no elbow direction of its own: pulling it again takes the usual one.
- Handles for limbs need two bones and an end that the bone map recognises; four-legged animals get chains (*Handle Bends*), not feet that can be held.
- A saved pose carries over to other skeletons by bone names only.

## T22.4 — Animation graph editor

### Overview & Technique
T22.4 turns the animation graph into a versioned, lossless JSON asset (`.achanimgraph`) compiled once per asset into a flat, shared, read-only runtime representation (`CompiledAnimGraph`), paired with a small, zero-allocation, lock-free per-character player (`AnimGraphPlayer`) and an interactive **Animation Graph** bottom-dock editor tab (`Editor/AnimGraphPanel.cpp`) sharing canvas, pan/zoom, wire/arrow drawing, undo/redo, search, and atomic file-save utilities (`Editor/GraphCanvas.h`) with the Logic Graph editor.

The procedural Hero (and `FurredCharacter` / `Fighter` / `PlayerFighter` / `Duelist`) movement logic is now authored as `Content/Animations/HeroLocomotion.achanimgraph` (and the built-in Mannequin as `Content/Animations/MannequinLocomotion.achanimgraph`) so an owner can change states, blend spaces, thresholds, transition curves, and upper-body layers without touching C++.

![Hero walking at speed 1.6 m/s with default runThreshold=2.8: Animation Graph shows Live State Walk (26%) and why Walk -> Run did not fire](img/t22_4_before_walk.png) ![After editing the Walk -> Run threshold in the editor and saving, the Hero enters Run at the exact same speed without code changes](img/t22_4_after_run.png)

![Double-clicking the Walk state opens the interactive 2D Blend Space plane (strafe x forward) with draggable sample points and a live parameter marker](img/t22_4_blend2d.png)

### Asset Format (`.achanimgraph`, Version 1)
Stored in `Content/Animations/*.achanimgraph` (`format: "AcheronAnimGraph"`, `version: 1`):
- **Parameters:** typed (`Float`, `Bool`, `Int`, `Trigger`) with `default`, `min`, and `max`.
- **Layers:** ordered array of layers with `name`, `mask` (named `BoneMask` or skeleton bone name), `weight`, `additive`, `referenceClip` / `referenceTime` / `referenceFromRest`, `entryState`, `states`, and `transitions`.
- **States:** `Empty`, `Clip`, `Blend1D` (`paramX`, sorted `samples1D`), `Blend2D` (`paramX`, `paramY`, `samples2D`), and nested `SubGraph` (`subGraph` asset path, depth-capped at 4), each with `speed`, `looping`, optional `syncGroup`, canvas `pos`, and state-level `events` (`time`, `name`, `value`, `normalized`).
- **Transitions:** `from` (`""` or `"*"` for **Any State**), `to`, `condition`, `duration`, `curve` (`Linear`, `SmoothStep`, `EaseIn`, `EaseOut`, `Cubic`, `Inertial` using T22.1 Bollo inertialization), `hasExitTime` / `exitTime`, `canInterrupt` / `interruptMode` (`None`, `Current`, `Next`, `Both`), `priority`, and `canTransitionToSelf`.
- **Condition language:** compares graph parameters, entity class properties (`prop.<name>`), and game facts (`fact.<name>`) with `>`, `>=`, `<`, `<=`, `==`, `!=`, joined by `and` / `or` / `not` and parentheses, compiled to a flat stack bytecode (`CondOp`). Load-time validation reports explicit errors naming the layer, source state, and target transition.
- **Lossless unknown fields:** every object level (root, parameter, layer, state, 1D/2D sample, event, transition) stores unrecognized JSON keys in `extra` and re-emits them verbatim on save.
- **Damaged-file safety:** corrupt JSON, unsupported version, wrong/out-of-range indices (`entryState`, `entryStateIndex`, `from`, `to`, `fromIndex`, `toIndex`), missing clips, nonexistent target states, multiple entry states, unknown condition parameters, or cycles of zero-length transitions (detected via 3-color DFS) fail with an explicit error, preserve the last good `CompiledAnimGraph`, and fall back cleanly to the rest pose if no valid graph exists.

### Compiled Runtime, Thread Safety, Hot Reload & Saved Games
- **Flat read-only `CompiledAnimGraph`:** compiled once per asset and shared (`std::shared_ptr<const CompiledAnimGraph>`) across all characters. Transitions are pre-sorted by priority; 1D samples are pre-sorted by coordinate; condition expressions are flat bytecode; trigger parameter indices are pre-resolved.
- **Per-character `AnimGraphPlayer`:** holds flat `params`, `propValues`, `factValues`, and per-layer runtime state (`currentState`, `stateTime`, `normalizedTime`, `syncPhases`, `InertialBlendState`, `AnimSampleCursor`s, cached per-layer `BoneMask` weights, and reusable scratch poses). Steady-state evaluation performs zero per-frame heap allocations, zero string lookups, and takes zero global locks on worker threads.
- **Handle-based parameters:** C++ (`Hero.cpp`) drives parameters via cached `AnimParamHandle` (`setEntityAnimParamFast`); scripts resolve integer handles once with `animParam(name)` and call `setAnimParam(handle, val)` / `setAnimTrigger(handle)` / `getAnimParam(handle, fallback)` with zero per-frame string lookups.
- **Multi-threading:** class properties (`prop.*`) and facts (`fact.*`) are snapshotted on the main thread before `JobSystem::parallelFor`; worker threads evaluate poses, sync groups, cached layer masks, and `applyHeroGrounding` concurrently with bit-identical results to single-threaded execution (verified across 16 characters).
- **Hot reload & saved games:** `pollAnimGraphHotReload` reloads edited `.achanimgraph` files on disk and `AnimGraphPlayer::bind` preserves each layer's active state, time, sync phases, and non-default parameter values by name. `SaveGame.cpp` persists and restores active state, time, transition progress, and parameter values across F5/F9 saves.

### Hero & Mannequin Movement Graphs & Parity
- `Hero.cpp` replaces the old procedural `givenPose` gait generator with `Content/Animations/HeroLocomotion.achanimgraph` (Layer 0 `Locomotion`: `Idle`, `Turn`, `Walk` 2D strafe/forward blend space, `Run` 1D run/sprint blend space, `Jump` 1D rise/fall blend space, `Land`, synced in group `Locomotion`; Layer 1 `UpperBody` masked to `Spine1`: `Empty`, `Guard`, `SwingLeft`, `SwingRight`, `Slam`, `Wave`) plus post-graph `applyHeroGrounding` (world-space planted-foot locking, slope/terrain two-bone foot IK, turning bank, and landing squash).
- `FurredCharacter.achclass` (parent of `Fighter`, `PlayerFighter`, and `Duelist`) references `Content/Animations/HeroLocomotion.achanimgraph` directly.
- Parity self-test drives both the disk-loaded asset and a direct code-built graph through `Idle -> Turn -> Walk -> Run -> Jump -> Land -> SwingLeft` and asserts max bone difference `< 0.1 mm` (measured: **`0.0000 mm`**, sequence checksum `0x7A85E9C000BB54B3`). `MannequinLocomotion.achanimgraph` likewise matches the legacy `createDefaultLocomotionGraph` to `< 0.1 mm`.

### Costs & Measurements
Measured on RTX 4070 Laptop host CPU (100 distinct 63-bone characters running `HeroLocomotion`, 120 steady-state frames after 5-frame warm-up, median of 3 rounds, `--selftest`):

| Configuration | Before (legacy `AnimGraphInstance`) | After (compiled `AnimGraphPlayer`) | Delta |
|---|---|---|---|
| **100 characters, 1 thread (63-bone)** | `0.789 ms/frame` (`0.931–1.009 ms` under concurrent host load) | **`0.676 ms/frame`** (`0.753–0.832 ms` under load) | **-14.3% to -19.1% faster** |
| **100 characters, multi-threaded (`JobSystem`, 63-bone)** | `0.134 ms/frame` (`0.179–0.184 ms` under concurrent host load) | **`0.133 ms/frame`** (`0.162–0.202 ms` under load) | **parity / faster** (noise ±0.02 ms while other builds run) |

GPU passes added: **0** (uses the existing GPU skinning path).

### Editor UI, Scripts & CLI
- **Bottom dock > Animation Graph (`Editor/AnimGraphPanel.cpp`):**
  - State nodes with directed arrows (offset for bidirectional pairs), **Any State** node, entry badge, sync-group label, and active-state green highlight + progress bar.
  - Drag from a node's right handle to create transitions; click any transition arrow or sidebar list item to inspect/edit condition, duration, curve, exit time, priority, and interruption mode.
  - **Double-click** any `Blend1D` or `Blend2D` state (or click **Edit Blend Space**) to open the interactive 1D/2D plane with draggable sample points and a live parameter crosshair.
  - **Layers** tab (add/remove, mask, weight, additive + reference clip/rest) and **Params** tab (add/remove/rename/type/range + live interactive preview sliders and trigger buttons).
  - **Live Watch:** displays the selected character's active state, normalized playback %, transition progress, and per-transition live diagnostics explaining why each transition did or did not fire (`inspectTransitionLive`).
  - Full undo/redo (`Ctrl+Z`/`Ctrl+Y`), copy/cut/paste/duplicate (`Ctrl+C`/`X`/`V`/`D`), rename (updates `entryState` and transitions), search/add popup (`Ctrl+F` or right-click), Fit (`F`), and `Ctrl+S` atomic save.
- **Content Browser & Inspector:** **New Anim Graph** button in Content Browser; double-click `.achanimgraph` to open; Asset Inspector shows layer/state/transition/parameter counts and compile errors; `SkinnedMesh` Inspector provides the `Anim Graph` asset picker and **Edit Animation Graph** button.
- **AcheronScript & Logic Graph (`ScriptNatives.cpp`, `LogicGraph.cpp`, `GraphCheck.cpp`):**
  - Handle lookup (value): `animParam(name)` -> integer handle (`-1` if missing).
  - Actions (flow, `kActions` sorted, count 62 -> 64): `setAnimParam(handleOrName, value)`, `setAnimTrigger(handleOrName)`.
  - Queries (value): `getAnimParam(handleOrName, fallback)`, `animState(layer)`.
  - Events: `on animStateEnter(state, layer)` and `on animStateExit(state, layer)` dispatched from `EntityRuntime::afterAnimation`.
- **CLI:** `--open-anim-graph <path>` opens the Animation Graph tab on the specified `.achanimgraph`.
- **Packaging:** `AssetCooker` cooks all `.achanimgraph` assets into `PakEntryKind::AnimGraph` in `.achpak` and `AcheronPlayer` loads and compiles them at startup.

### Code Map
- `Engine/Include/Acheron/Anim/AnimGraphAsset.h`, `Engine/Source/Anim/AnimGraphAsset.cpp` — `.achanimgraph` v1 lossless JSON codec, condition lexer/parser/compiler, cycle detector, `CompiledAnimGraph`, `AnimGraphPlayer`, `inspectTransitionLive`, hot-reload, Hero/Mannequin graph generators.
- `Engine/Source/Anim/AnimGraphCheck.cpp` — T22.4 self-test suite (round-trip, Hero & Mannequin parity, threshold edit + hot reload, `prop.*`/`fact.*` + additive layer + diagnostics, damaged files, saved games, handle-based scripts & enter/exit events, 16-char MT determinism, 100-char ST/MT CPU benchmark).
- `Engine/Source/Anim/AnimSystem.cpp`, `Engine/Include/Acheron/Anim/AnimSystem.h` — `AnimGraphPlayer` integration in `updateSceneAnimations`, main-thread `prop.*`/`fact.*` snapshotting, `findEntityAnimParam` / `setEntityAnimParamByIndex` / `getEntityAnimParamByIndex` / `setEntityAnimParamFast`.
- `Engine/Source/World/Hero.cpp`, `Engine/Include/Acheron/World/Hero.h`, `Engine/Source/World/CreatureGenerator.cpp` — procedural Hero locomotion clips, handle-driven parameter push, post-graph `applyHeroGrounding`.
- `Editor/GraphCanvas.h`, `Editor/AnimGraphPanel.h`, `Editor/AnimGraphPanel.cpp`, `Editor/LogicGraphPanel.cpp` — shared graph canvas utilities and Animation Graph editor tab.
- `Editor/EditorApp.h`, `Editor/EditorApp.cpp`, `Editor/EditorPanels.cpp`, `Editor/ClassEditor.cpp`, `Editor/main.cpp` — `.achanimgraph` scanning, hot-reload polling, Content Browser **New Anim Graph**, Inspector picker & **Edit Animation Graph**, `--open-anim-graph`, self-test registration.
- `Engine/Source/Content/AssetDatabase.cpp`, `Engine/Include/Acheron/Content/AssetDatabase.h`, `Engine/Include/Acheron/Content/Phase3Assets.h`, `Engine/Source/Content/AssetCooker.cpp`, `Engine/Include/Acheron/Content/AssetCooker.h`, `Engine/Include/Acheron/Reflect/Reflect.h` — `AssetKind::AnimGraph`, `AnimGraphAsset`, and `PakEntryKind::AnimGraph`.
- `Engine/Source/Entity/EntityClass.cpp`, `Engine/Source/Entity/EntityRuntime.cpp`, `Engine/Source/Game/SaveGame.cpp`, `Engine/Source/Script/ScriptNatives.cpp`, `Engine/Source/Script/LogicGraph.cpp`, `Engine/Source/Script/GraphCheck.cpp`, `Runtime/GameMain.cpp` — `animStateEnter`/`animStateExit` messages, saved-game graph state, script natives, and `Facts` forwarding in standalone player.
- `Content/Animations/HeroLocomotion.achanimgraph`, `Content/Animations/MannequinLocomotion.achanimgraph`, `Content/Classes/Library/FurredCharacter.achclass` — shipped movement graph assets.

### Verification & Ablation Checks
- `Tools\dev\run_build.ps1 -ShowWarnings` -> `BUILD_OK`, 0 new warnings.
- `AcheronStudio.exe --selftest --debug --frames 30` -> `Self test PASSED (0 failure(s))`, `D3D12 validation errors this run: 0` (including `T22.4` and `T21.4: every script function is a node`).
- **Packaged game from `.achpak`:** `AcheronStudio.exe --hero-demo --package <dir> --frames 5 --debug` cooked `141` entries (`2` animation graphs, `20` clips, `2` skeletons, `0` D3D12 validation errors); running `<dir>\AcheronGame.exe --debug --frames 30` mounted `Data/game.achpak` cleanly with `0` AnimGraph compile warnings and `D3D12 validation errors: 0`.
- **Fighter / Duel scene:** `AcheronStudio.exe --debug --scene Content/Scenes/Duel.achscene --play 60 --frames 90` -> `Scripts: 194 handlers ran, 22 instructions each, 0 errors`, `D3D12 validation errors this run: 0`.
- **UI-driven visual verification (`--ui`, all PNGs inspected directly, 0 D3D12 validation errors):**
  - `img/t22_4_before_walk.png` & `img/t22_4_after_run.png`: `--hero-demo --open-anim-graph Content/Animations/HeroLocomotion.achanimgraph` before and after editing the Walk -> Run threshold in the Animation Graph editor and saving — at the same walk speed (`1.6 m/s`), the Hero stays in `Walk (26%)` with live diagnostic `-> Run: Condition false: speed > runThreshold` before the edit, and enters `Run (92%)` after saving the lowered threshold without any code change.
  - `img/t22_4_blend2d.png`: `--hero-demo --open-anim-graph Content/Animations/HeroLocomotion.achanimgraph --ui "wait 35; double state:Walk; wait 35" --frames 90 --debug` -> `[UiScript] all steps done`, `D3D12 validation errors this run: 0`; double-clicking `Walk` opens the 2D Blend Space (`strafe` x `forward`) showing all 4 draggable clip points (`hero_walk`, `hero_walk_left`, `hero_walk_right`, `hero_walk_back`) and the green live marker at `Live (0.00, 1.00)`.
- **Ablation verification** (each mechanism disabled one at a time, rebuilt, and confirmed to fail `T22.4` in `--selftest --frames 15` with `Self test FAILED (1 failure(s))`, then restored):
  1. Disabled `mergeUnknown` in `AnimGraphAsset.cpp` -> `T22.4 FAILED` (caught lost unknown root field on JSON round-trip).
  2. Disabled 3-color DFS zero-length cycle check in `compileAnimGraph` -> `T22.4 FAILED` (caught zero-length transition cycle passing validation).
  3. Cleared `asset->compiled` on compile error in `updateAnimGraphAsset` -> `T22.4 FAILED` (caught damaged file overwriting last good compiled graph).
  4. Skipped `resolveGraphExternalValues` in `AnimSystem.cpp` -> `T22.4 FAILED` (caught `prop.*`/`fact.*` condition failing to fire).
  5. Skipped `stateEvents` dispatch in `EntityRuntime::afterAnimation` -> `T22.4 FAILED` (caught missing `on animStateEnter`/`animStateExit` script events).
  6. Skipped `graphState` restore in `SaveGame.cpp` -> `T22.4 FAILED` (caught saved game failing to restore active state `Run`).

### Review (lead, 2026-12-23)
The comparison of the hero's graph with "the code version" compared two copies of the same graph, and the checksum only looked at poses long after a blend. `AnimGraphBlendCheck.cpp` now plays clips
that keep a bone at x = 1, 2, 3, so that what is seen can be measured. On the first version it found, all fixed:
- **Every blend lasted one frame.** While A became B, A's own way to B was still open and began again, now from B. (Measured: half way through a blend of 0.5 s the bone was at 1.00.)
- A blend that interrupted another one jumped to the state that was being entered; now it goes on from what was seen, also in a layer that is only half faded in.
- An inertial blend out of an empty layer jumped to full strength and used an old pose.
- A walk whose speed changes jumped by up to a whole step after some time (time divided by a length that changes). Now it keeps its place in the step.
- Clips in 1D and 2D blends were silent (no footsteps). Now the one that counts most is heard.
- Two states of a sync group ran apart during the blend (up to half a step). Now they take their steps together, at a pace between the two.
- 2D blends jumped where the third nearest point changed. Now: gradient bands (R. S. Johansen, "Automated Semi-Procedural Animation for Character Locomotion", 2009), up to 32 points. The length of the step also follows the weights.
- Graphs in states: two of them shared one player and began anew every frame while they blended, a trigger was never used up, facts and properties were always 0, "at the end" meant one second, and in a packed game a
  graph was refused when the one it uses came later in the file.
- "At the end" of a loop could be missed between two frames.
- A condition with thousands of brackets crashed the editor; one with more than 32 values at once was wrong without a word. Both are refused now. Two ways without a duration from Any State ("hit", "dead") were refused as a circle.
- Conditions of the state that is being entered can interrupt by default (`interruptMode` "Both"): a hero who is told to run does not finish the change from standing to walking first.
- `setAnimParam(handle)` wrote into the graphs of other parts of the character with the same number.
- 1,500 damaged versions of the hero's file (random letters and values): no crash; the 332 that are accepted give finite poses.
- Editor: tab names have a short form when there is no room, the layer is a list, text stays inside its box, a new state is not put on another one.

Cost after the review, 100 heroes, median of 3, one run: 0.694 ms on one thread, 0.158 ms on all (the old graph in the same run: 0.835 / 0.163 ms).

### Known Limitations & Continuation Notes
- A handle from `animParam(name)` is an index: after a graph was changed in the editor while the game runs, scripts that keep handles must ask again.
- A blend that is interrupted goes on from the pose that was seen then; that pose stands still while it fades (it is on its way out for the length of the blend).
- The rules of a graph in a state cannot be seen live in the editor, only that the state is active.

---

## T22.5 — Import and retargeting

### Overview & Technique
T22.5 extends the existing glTF 2.0 importer (`Engine/Source/Content/GltfImporter.cpp`) and adds a humanoid bone-mapping and retargeting pipeline (`Engine/Include/Acheron/Anim/Retarget.h`, `Engine/Source/Anim/Retarget.cpp`, `Editor/RetargetPanel.cpp`) so clips authored for external skeletons (different naming conventions, T-pose or A-pose rest poses, different heights/proportions, different spine bone counts, and Z-up or centimeter-scaled parent nodes) can be imported, mapped automatically, and retargeted onto any humanoid skeleton in Acheron—including the 63-bone procedural Hero/Creature and the 12-bone Mannequin—as ordinary compressed `.achanim` clips without foot sliding.

![Four moments of a retargeted Mixamo 1.5x Z-up walk step on the Hero from the side, showing the planted right foot remaining locked on the exact same floor tile across frames 34, 42, 50, and 58](img/t22_5_retarget_step_sheet.png)

### Extended glTF 2.0 Importer (`Engine/Source/Content/GltfImporter.cpp`)
- **Strict bounds & malformed-file validation:** checks every buffer URI/size, `bufferView` offset/length/stride (overflow-safe), accessor count/type/componentType/bounds, skin joint/IBM index, node child index, cycle detection in the node hierarchy, animation sampler/channel/input/output indices, and non-finite (NaN/Inf) float values. Damaged files return `ok = false` with an explicit error message and never crash or write partial assets.
- **Multi-skin & mesh-less clip support:** imports all skins and all animation clips in a single `.gltf`/`.glb` file (`ImportedScene::skeletons`, `animClips`, `clipSkeletons`). Clips with no mesh or no `skins` entry synthesize a skeleton from the animated node hierarchy automatically.
- **Node hierarchies, parent scale & non-Y up axes:** folds intermediate non-joint ancestor transforms (such as Z-up to Y-up rotations or `0.01` cm-to-m armature scaling) cleanly into the skeleton root and its animation channels, converts right-handed glTF coordinates to Acheron's left-handed coordinate system, topologically sorts joints (remapping `JOINTS_0` vertex attributes accordingly), and bakes exact `inverseBindMatrix` matrices.
- **All channels & interpolations:** supports `translation`, `rotation`, `scale`, and `weights` (morph targets) with `STEP`, `LINEAR`, and `CUBICSPLINE` (cubic Hermite spline evaluation with tangents and normalized quaternions). Resamples skeletal channels uniformly to the clip frame rate (preserving linear morph keys directly), compresses each clip with T22.1's `compressAnimClip` (2 mm end-effector tolerance), and optionally writes `.achanim` files into `Content/Animations/` using `makeUniqueClipFilePath` so existing clips are never overwritten.

### Humanoid Bone Map (`.achbonemap`) & Automatic Suggester
- **Asset format (`Content/Rigs/*.achbonemap`, JSON v1):** stores `version`, `skeletonPath`, `skeletonName`, detected `facing` and `up` model-space axes, and per-part entries across 53 canonical `HumanoidBone` roles (`Hips`, `Spine1..4`, `Neck`, `Head`, left/right `Clavicle`, `UpperArm`, `Forearm`, `Hand`, `Thigh`, `Shin`, `Foot`, `Toe`, and 30 finger joints) with `boneName`, `confidence` (`0..1`), and `method` (`name`, `shape`, `name+shape`, `manual`).
- **Automatic suggestion (`anim::suggestBoneMap`):**
  1. **Name matcher:** strips namespaces and rig prefixes (`mixamorig:`, `ValveBiped_`, `Bip01_`, `DEF-`, `ORG-`, `J_Bip_`, `CC_Base_`, etc.) and scores conventions across Mixamo, numbered (`thumb_01`), Blender/Rigify, VRM, Acheron, and plain English, including left/right tokens (`_L`, `.R`, `Left`, `Right`, `L_`, etc.) and finger chains.
  2. **Shape & symmetry matcher:** analyzes rest-pose hierarchy, chain lengths, joint height, bilateral mirror symmetry across the median plane, and torso/limb branching so completely unnamed skeletons (e.g. `Bone_00`..`Bone_22`) still map core bones cleanly.
  3. **Confidence & missing-parts report:** fuses name and shape scores, detects facing/up axes from bilateral landmarks, and populates `BoneMap::missingCore` plus per-bone confidence.

### Common-Space Retargeting, Foot IK & Hand Preservation (`Engine/Source/Anim/Retarget.cpp`)
- **Common canonical space & T/A-pose alignment:** rotates both source and target rest poses into canonical `(Right = +X, Up = +Y, Forward = +Z)` via `basisToQuat(up, facing)` so opposite facing directions (e.g. glTF `-Z` vs Acheron `+Z`) preserve left-stays-left. Computes per-limb rest alignment `alignCanon[role]` from bone direction vectors so T-pose sources map cleanly onto A-pose targets (and vice versa) while staying exact identity for self-retargeting.
- **Variable spine counts:** maps source cumulative spine rotation deltas along normalized spine parameter $u \in (0, 1]$ via SLERP across any combination of 1–4 spine bones.
- **Proportion scaling:** measures source and target leg lengths (`measureLegLength`) and scales hip translation and root motion by `scaleRatio = targetLegLength / sourceLegLength` (so a 2× tall source walks at 0.5× its source speed on a 1× target). Unmapped target bones preserve their rest pose.
- **Planted-foot contact detection & two-bone foot IK:** detects stance contacts from ankle height and backward/forward horizontal speed (`detectFootContacts`), locks planted stance windows to a steady XZ anchor with 2-frame smoothstep ramps, clamps feet upward-only against the target floor (`floorY`), lowers the hips when a planted foot target exceeds max leg reach, and runs exact analytical `solveTwoBoneIK` (upgraded with singularity-free `Quat{ cross(a, b), 1 + dot(a, b) }` in `AnimSystem.cpp` to eliminate a 0.57° / 3.8 mm deadzone). For 2-bone legs without a dedicated foot bone (such as the 12-bone Mannequin terminating at `ShinL`/`ShinR`), synthesizes an internal virtual foot tip at the bottom of the shin during IK and measurement, emitting tracks only for the target's real bones. Also emits `FootContactL` / `FootContactR` float curves on the output clip.
- **Optional hand-to-hand distance preservation:** when `preserveHandDistance` is enabled, runs two-bone arm IK on both arms to hold the scaled inter-hand distance (within < 5 mm) for two-handed props/weapons.
- **Output:** an ordinary compressed `.achanim` clip on the target skeleton, with zero new GPU passes or runtime cost.

### Measured Results & Metrics
Measured via `anim::checkImportAndRetarget` (`--selftest --debug --frames 30`) and `--retarget`:

| Test Case | Scale Ratio | Foot Slide (before → after) | Ground Penetration (before → after) | Compression (2 mm tol) |
|---|---|---|---|---|
| **Self-retarget (Mixamo → self)** | `1.000` | — | — | Max joint error: **0.928 mm** (`0.005 mm` without foot IK) |
| **Mixamo 2× tall T-pose Z-up cm (2 spines) → Hero/Creature (63 bones)** | `0.479` | `1.17 → 0.00 cm/step` (max `1.76 → 0.00`) | `9.87 → 0.00 mm` | `14,353 → 6,193 B` (**2.3×**, max err **0.158 mm**) |
| **Unnamed 0.85× A-pose (4 spines) → Hero/Creature (63 bones)** | `1.126` | `1.19 → 0.00 cm/step` (max `1.78 → 0.00`) | `10.36 → 0.00 mm` | 2 mm bounded |
| **Mixamo 1.5× demo → Hero/Creature (`--retarget demo builtin://skeleton/creature`)** | `0.638` | `1.17 → 0.00 cm/step` (max `1.76 → 0.00`) | `9.87 → 0.00 mm` | `14,353 → 6,193 B` (**2.3×**, max err **0.158 mm**) |
| **Mixamo 1.5× demo → Mannequin (`--retarget demo builtin://skeleton/mannequin`)** | `0.751` | `1.47 → 0.00 cm/step` (max `2.21 → 0.00`) | `11.07 → 0.00 mm` | `10,527 → 4,719 B` (**2.2×**, max err **0.272 mm**) |
| **2× tall source walk speed on 1× target** | `0.500` | Speed ratio: **0.500** (tol ±2%) | — | — |
| **Two-hand distance preservation** | — | Hand separation error: **< 5 mm** | — | — |

GPU passes added: **0** (retargeting produces standard `.achanim` clips evaluated by the T22.1 runtime).

### Editor UI & CLI
- **Clip Asset Inspector > Retarget (`Editor/RetargetPanel.cpp`):**
  - **Source Skeleton** & **Target Skeleton** selectors (auto-detects the best matching source skeleton for the selected clip).
  - Checkboxes with tooltips: **Foot IK & Grounding**, **Lock Planted Feet**, **Clamp Above Ground**, **Preserve Hand Distance**, **Show Finger Bones**.
  - **Auto-Suggest** and **Save Bone Map** (`Content/Rigs/<skeleton>.achbonemap`).
  - Per-part editable mapping list with color-coded confidence percentage and detection method (`name`, `shape`, `name+shape`, `manual`) plus missing-core-parts readout.
  - **Preview on Target Entity / Stop Preview** (plays retargeted clip live on the selected or target skinned entity and restores original clip state on stop).
  - **Retarget & Write .achanim** (writes a non-overwriting compressed clip to `Content/Animations/` and displays scale ratio, foot slide before/after, and ground penetration before/after).
- **CLI:**
  - `--retarget <file.gltf|demo> <target skeleton path> --frames N` — imports the glTF, suggests bone maps, retargets all clips onto the target skeleton (supports `builtin://skeleton/creature`, `builtin://skeleton/mannequin`, project skeleton paths, or another `.gltf`/`.glb`), prints the full report (mapped pairs, confidence, missing bones, foot slide before/after, penetration before/after, compression), and renders the target character if frames are requested.
  - `--retarget-demo` — spawns the Hero on a checkered studio floor with 0.5 m ruler ticks playing a retargeted walk imported from a synthetic 1.5× tall Mixamo T-pose Z-up glTF.

### Code Map
- `Engine/Include/Acheron/Anim/Retarget.h`, `Engine/Source/Anim/Retarget.cpp` — `HumanoidBone` (53 roles), `.achbonemap` v1 JSON serialization, `suggestBoneMap` (names + geometry/symmetry), `measureFootSliding`, `retargetClip`, `makeUniqueClipFilePath`, `findBestSkeletonForClip`, `writeDemoRetargetSourceGltf`, `checkImportAndRetarget`.
- `Engine/Source/Content/GltfImporter.cpp`, `Engine/Include/Acheron/Content/AssetDatabase.h` — hardened glTF 2.0 bounds/cycle/NaN validation, multi-skin + mesh-less skeleton import, STEP/LINEAR/CUBICSPLINE resampling, parent scale/up-axis folding, compressed non-overwriting `.achanim` export.
- `Engine/Source/Anim/AnimSystem.cpp` — exact singularity-free `quatFromTo` for analytical two-bone IK (removed 0.57° deadzone).
- `Editor/RetargetPanel.cpp` — Clip Inspector **Retarget** section, `--retarget` CLI runner, `--retarget-demo` scene.
- `Editor/main.cpp`, `Editor/EditorApp.h`, `Editor/EditorApp.cpp`, `Editor/EditorPanels.cpp` — minimal hooks for `--retarget`, `--retarget-demo`, `drawClipRetargetSection`, `importGltf(..., "Content/Animations")`, and self-test registration.

### Verification & Ablation Checks
- `Tools\dev\run_build.ps1 -ShowWarnings` → `BUILD_OK`, 0 new warnings.
- `AcheronStudio.exe --selftest --debug --frames 30` → `Self test PASSED (0 failure(s))`, `D3D12 validation errors this run: 0`.
- `AcheronStudio.exe --retarget demo builtin://skeleton/creature --debug --frames 30` → `0` D3D12 validation errors, `Foot slide: 1.17 -> 0.00 cm/step`, `Ground penetration: 9.87 -> 0.00 mm`.
- `AcheronStudio.exe --retarget demo builtin://skeleton/mannequin --debug --frames 30` → `0` D3D12 validation errors, `Foot slide: 1.47 -> 0.00 cm/step`, `Ground penetration: 11.07 -> 0.00 mm`.
- `AcheronStudio.exe --retarget <damaged.gltf> builtin://skeleton/creature --debug --frames 15` → logs `RETARGET_ERROR` cleanly with no crash and `0` D3D12 debug-layer errors.
- **Ablation verification** (each fix removed one at a time, rebuilt, and confirmed to fail `T22.5` in `--selftest` before restoring):
  1. Disabled geometry/shape suggester → `FAILED: Unnamed-bone shape suggester missed 11 core bones`.
  2. Disabled foot IK → `FAILED: Mixamo->Creature foot slide max 0.0176 (mean 0.0117) m/step >= 0.01`.
  3. Disabled leg-length scaling → `FAILED: 2x tall source speed ratio 1.0000 != 0.500 (src 1.495 m/s -> dst 1.495 m/s)`.
  4. Disabled T-to-A limb rest alignment → `FAILED: left-stays-left / T-to-A alignment failed: LeftHand.y=1.267, RightHand.y=0.717, Head.y=1.375`.
  5. Disabled hand-distance IK solve → `FAILED: hand distance preservation error 0.0759 m > 5 mm`.
  6. Disabled glTF node cycle check → `FAILED: damaged glTF 'node_cycle.gltf' unexpectedly succeeded or had empty error`.
- **Visual verification:** 4 deterministic side-view frames (`t225_step1..4`, frames 34, 42, 50, 58, 0 D3D12 validation errors each) stitched into `Docs/Gameplay/img/t22_5_retarget_step_sheet.png` and inspected directly: the Hero's planted right foot stays locked to the exact same checker square next to the center orange 0.5 m tick bar through heel strike, early stance, mid-stance, and push-off while the left leg swings cleanly above the floor.

### Review (lead, 2026-12-23)
Read, rebuilt on top of T23.3, self-tested. Changed:
- **Clips that walk in place.** Contacts were found (the speed of the ground was estimated), but then not used: such feet were neither locked nor measured right, so they slid by 1.75 cm/step on the hero. The retargeter now takes the ground's motion out, locks the feet and puts it back: 0.00 cm/step. `RetargetReport::groundSpeed` says how fast the character has to move; the Inspector shows it.
- **Skeletons with another up axis.** Floor height, the made-up foot of a two-bone leg and the lowering of the hips used `y` of the skeleton, not its `up`. A lying source on a lying target now moves like the upright pair (0.001 mm apart).
- **Hips.** They came down only in the frames where a foot was out of reach, and jumped there. The amount is now known for the whole clip and eased over 0.07 s (a source on legs 25 cm longer: hips 7.0 cm lower, with no kink above 1.8 mm per frame).
- Three tests for these. With each of the three changes taken out again: the self-test fails (feet not locked in place; floor height by `y`; hips not eased).
- One-off fuzz run of the importer (not in the self-test): 1,500 damaged copies of a good file: 336 still valid and imported, 1,164 refused with a message, no crash.

### Known Limitations & Continuation Notes
- **Non-humanoid / quadruped retargeting:** `HumanoidBone` covers biped rigs (torso, head, arms, legs, fingers); quadruped/creature-to-creature chain mapping can reuse the same common-space solver once custom chain definitions arrive in a future rig tool.
