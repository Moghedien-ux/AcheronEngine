# Phase 13: Characters

One procedural creature serves the whole phase: an upright, monkey-like humanoid
made in C++ with a fixed seed. T13.1 makes the body, skin, eyes, skeleton and two clips. Later steps add eye optics
(T13.2), hair and fur, facial morph targets, cloth and level of detail.

## T13.1 Skin shading and the test creature

### Technique

**The creature** (`CreatureGenerator.cpp`). One signed distance field describes the whole body: about 150 cones,
ellipsoids and slabs, joined by smooth unions, each owned by one of 63 bones. Everything is derived from it, so
nothing has to be painted or matched by hand:

- *Mesh*: naive surface nets (Gibson 1998) over a sparse grid, 1.5 mm cells around eyes and mouth, coarser on the
  body; vertices are pulled onto the field and normals are its gradient. 500,000 triangles.
- *Skin weights*: distance to each primitive's bone, blended where primitives blend. The jaw separates at the lips.
- *Charts*: the surface is cut into regions with similar normals and projected; a region that would lie over itself is split;
  all are packed with a skyline into one 4096 x 4096 atlas. The head gets 2.3 times the texel density of the average.
- *Textures*: every texel is projected back onto the field. Normal map = field gradient plus fine relief (forehead and
  frown lines, crow's feet, lip creases, palm lines); cavity = how open the space above the skin is at 3, 8 and 20 mm;
  thickness = a march through the body along the inward normal; colour and roughness from the same landmarks.

The mesh takes about 1.3 s at scene load. The textures take about 5 s once and then come from the derived data cache.

**The shading** (`Shading.hlsli`, shading model Subsurface). Four additions on top of the screen-space SSS of T8.2:

1. *Two highlights.* Measured faces need two specular lobes (Weyrich et al. 2006; d'Eon and Luebke, GPU Gems 3 ch. 14;
   Jimenez et al. 2015): the broad one of the skin and a sharper one of the oil film. Both are GGX with F0 = 0.028
   (IOR 1.4). The second has a share and a roughness factor. Rectangle and disk lights evaluate both; image-based
   light and traced reflections use one lookup with the blended roughness.
2. *Pores.* A 512 x 512 tiling normal map (cells between furrows, and pores), procedural, repeated over the charts.
   It fades through its mip chain.
3. *Cavities.* The G channel of the thickness map keeps highlights, reflections and indirect light out of pores and
   folds. Pale skin loses less indirect light, because light bounces inside the fold.
4. *Skin profile.* Diffuse mean free paths of 3.7, 1.4 and 0.7 mm for red, green and blue, divided by 3.5 to get
   Burley's d (Christensen and Burley 2015), through the existing Burley pass; ears and nostrils transmit light through the thickness map.

### Authoring

Material fields, used by the shading model Subsurface only. All are off by default, so existing materials keep their image.

| Field | Meaning | Creature |
|---|---|---|
| Skin Second Highlight | share of the sharper lobe | 0.22 |
| Second Highlight Roughness | factor on Roughness | 0.62 |
| Cavity Strength | effect of Thickness Map G | 0.85 |
| Detail Normal Map, Detail Tiling, Detail Strength | tiled pores | 45 per UV unit, 0.55 |
| Subsurface Color x Subsurface Radius x 35 mm | Burley's d per channel | (1, 0.37, 0.19) x 0.030 |

The GPU material stays at 160 bytes: Subsurface materials reuse the slots of clear coat, anisotropy and sheen
(see `Material` in `WorldShared.hlsli`).

- Create menu > **Creature**. Its parts are builtin assets, so a saved scene stores only their names.
- `--creature-demo`: the creature in a studio, a second one walking. `--no-skin` (editor and game) and the checkbox
  **Skin Detail** turn points 1 to 3 off.

### Cost

RTX 4070 Laptop, 2560 x 1440 output at 67 % scale, average of three rounds (the first run of a session is warm-up and left out
for the resolve).

| View | Material Resolve on / `--no-skin` | Frame span on / `--no-skin` |
|---|---|---|
| Face fills half the picture | 2.73 / 2.19 ms (+0.54) | 12.9 / 12.3 ms (single runs scatter by 0.6 ms) |
| `--creature-demo` start view, 800 x 491 | 0.68 / 0.56 ms (+0.12) | 7.47 / 7.40 ms (within noise) |

GPU Skinning of two creatures (500,000 triangles each, no LOD before T13.7) takes 0.53 ms, including the new bounds.

### Code map

- `Engine/Source/World/CreatureGenerator.cpp`: field, mesh, charts, textures, skeleton, clips, materials, `checkCreature`.
- `Shaders/World/Shading.hlsli`: the second lobe, pores and cavities; `WorldShared.hlsli` `Material`: which slots are reused.
- `Shaders/World/Skinning.hlsl` `SkinBoundsCS`, `MeshletBounds()` in `WorldShared.hlsli`, `MeshAsset::jointBounds`: bounds of
  the current pose. Until now moving meshes were culled with the spheres of the rest pose, and parts of them vanished.

### Verification

Self-test "Phase13 T13.1: procedural creature" (closed surface, weights, charts, skeleton, clips). Validation rows
`gbv_creature` and `dbg_creature_fwd`. Pictures: `img/t13-1-skin.png` against `img/t13-1-no-skin.png` (`--no-skin`): the pores break the
highlights on nose and brow, and folds no longer shine.

![Skin with pores and two highlights](img/t13-1-skin.png)
![The same face with --no-skin](img/t13-1-no-skin.png)

### Known limitations

- Traced hits and the many-light path see the first lobe only.
- The pores repeat over the charts; at chart borders their direction changes.
- The creature has no levels of detail yet (T13.7), and its mouth does not open far.
- The face has no blood flow or stretch maps; wrinkles are fixed in the texture.

## T13.2 Eye shading

### Technique

Shading model **Eye** (`Shaders/World/Eye.hlsli`). The eyeball mesh is a plain sphere with a slight bulge; what makes it
an eye happens per pixel, on the unit sphere, so the material does not need to know the size:

1. *Cornea.* A second, smaller sphere (radius ratio 7.8 mm to 12 mm) meets the eyeball around the iris and gives the
   normal there. The view ray is refracted into it (IOR 1.336) and followed down to the plane of the iris. Base colour is
   then read at the point it hits, so the iris lies visibly deep and shifts when the camera moves (compare Jimenez et al.
   2013, "Next-Generation Character Rendering").
2. *Light on the iris.* The cornea is a lens: light from one side gathers on the opposite side of the iris. A small
   analytic function of light direction and position stands in for it. The iris itself dips towards the pupil.
3. *Limbus.* A soft dark ring where the cornea meets the white of the eye.
4. *Wet surface.* F0 = 0.025 (IOR 1.376), roughness 0.04 over the iris and 0.14 on the white.
5. *Lids.* Instead of a separate occlusion mesh, the G channel of the thickness map holds how much of the space above
   the eyeball is open. It is computed from the creature's distance field at rest and dims reflections, highlights and
   indirect light under the lids. It turns with the eyeball, which is an error of a few degrees when the eye looks aside.

The white of the eye scatters light through the SSS pass; the iris keeps the smallest radius the mask can store.
Eyes are shaded in the Subsurface permutation, so scenes without eyes get no new pass or dispatch.

### Authoring

Fields: Iris Angle (half angle, degrees), Iris Depth (eye radii), Limbal Darkening, Cornea Roughness, and Cavity Strength
for the lid occlusion. Mesh convention: normals from the centre, tangents away from the front pole, tangent.w = -1 for a
mirrored texture, uv = 0.5 + 0.5 x angle from the front / 180 degrees. `--no-eyes` and the checkbox **Eye Shading** give a
plain ball with the same texture.

![Golden eyes under a key light](img/t13-2-eyes.png)

### Cost

Same setup as T13.1. Face filling half the picture: Material Resolve 2.73 ms, with `--no-eyes` 2.26 ms (+0.47). Start view of
`--creature-demo` at 800 x 491: 0.68 against 0.58 ms (+0.10). Frame span: 12.9 against 12.3 ms close up, single runs scatter by
0.6 ms. Scenes without eyes: unchanged.

### Code map

`Shaders/World/Eye.hlsli` (cornea, refraction, light on the iris), its use in `Shading.hlsli` (Subsurface permutation),
`CreatureGenerator.cpp` (eyeball mesh, iris texture, lid occlusion), `RenderSettings::eyeShading`, `kMeshletFlagEye`.

### Verification

Looked at from the front, the side and close up, on and off; `--debug` and GPU-based validation report no errors.

### Known limitations

- Lid occlusion turns with the eyeball. The meniscus between lid and eye is not modelled.
- The caustic is analytic: right for one light at a time, not for area light shapes.
- Eyes do not follow a target yet (T13.5).

## T13.3 Hair and fur

### Technique

A **Fur** component grows strands on the mesh of its entity. The creature carries one million of them.

1. *Strands.* One strand is 20 bytes: a triangle and a place on it, a direction, a length, a colour and the way to the middle
   of its tuft (`World/Fur.h`). They are grown once on the CPU, in another thread, spread evenly over the surface along a
   Morton curve of its triangles, in chunks of 64 neighbours. Any first n strands of a chunk are spread over the whole chunk.
   A style function says how long, which way and in which colour hair grows at a point. The creature's style comes from the
   same landmarks as its skin, so face, ears, palms and soles stay bare; other meshes get short fur that hangs down.
2. *Curve.* The GPU makes the curve from the skinned triangle every time it needs it: a quadratic Bezier that rises from the
   skin, falls with gravity and wind and leans into its tuft. For the strands it draws, the raster leaves the finished curve in a
   record of 64 bytes (`FurDrawn`), so shading a pixel reads one cache line and not the strand, its triangle in two poses and its guides.
3. *Raster.* Compute shaders cull strands (frustum, facing, Hi-Z) and draw each as thin lines with a 64-bit atomic
   maximum per pixel (depth and number of the record), as Tafuri, "Strand-based Hair Rendering in Frostbite" (SIGGRAPH 2019). A
   pixel is covered when its jittered centre lies on the strand; the temporal pass averages that into smooth hair. A
   merge pass writes visibility buffer and depth. Every later pass sees fur as ordinary geometry.
4. *Distance.* One continuous rule instead of levels: a strand is never narrower than 0.7 pixels (`--fur-pixels`). Where it would
   be, fewer strands are drawn, and those are wider by the same factor. The last ones shrink before they go.
5. *Shadow inside the fur.* A volume of 128 x 128 x 128 voxels around the body holds the side area of strands per volume. It is
   filled every frame from an eighth of the strands. A short march from a pixel to any light gives the number of
   strands in between. A deep opacity map would need one map per light; the volume serves sun, lamps and sky alike. Skin under fur is
   dimmed by the same volume.
6. *Light.* Shading model **Hair** (`Hair.hlsli`): the three paths of Marschner et al. (SIGGRAPH 2003), off the surface, through the
   fibre, and reflected once inside, with the fits of Karis (SIGGRAPH 2016 course). Light that met other fibres before
   becomes soft and takes the colour of the fur (after the idea of dual scattering, Zinke et al., SIGGRAPH 2008).

**Decision: no shells, fins or cards.** The step asked for shells in the distance. The rule in point 4 covers every distance with the
same strands, so there is no second representation to author, store and hide the change to.

### Authoring

Add component > **Fur** on an entity with a mesh. Its strands follow the skeleton of a skinned mesh.

| Field | Meaning | Default |
|---|---|---|
| Strands (thousands) | grown on the mesh; a change grows them anew in the background | 1000 |
| Density | share of them that is there, without growing anew | 1 |
| Length, Width (mm) | factor on the style's length; width at the root | 1, 0.11 |
| Tufts, Droop, Unruly Tips | lean into tufts, weight of the tips, how far tips part | 1, 0.35, 0.16 |
| Wind Strength | share of the scene's wind | 1 |
| Roughness | 0.15 wet or silky, 0.5 dull | 0.32 |
| Self-Shadow, Tint | how much fur dims light; factor on the colour | 1, white |

Up to 8 furs, 16.7 million strands and 524,288 drawn strands per view. Hair cards: give the material the shading model **Hair** and a mesh whose
tangents run along the hair. `--no-fur` (editor and game) and the checkbox **Fur** leave the skin bare and add no pass.

### Code map

- `World/Fur.*`: strand format, growth, styles, `checkFur`. `CreatureGenerator.cpp` `creatureFur`: the creature's coat.
- `Render/FurSystem.*`: strand buffers, view data, passes. `Shaders/World/Fur.hlsli`: curve, thinning, density march.
  `Fur.hlsl`: culling, raster, merge, density.
- `Hair.hlsli`: light on a fibre. `FurShading.hlsli`: all lights of one fur pixel. `Meshlet.hlsl` `ResolvePixel`: marker `kFurVis`.
- The Hair permutation is number 7 of 8 (`kShadePermCount`), in the deferred bins and in forward binning.
- Motion vectors: `SkinningCS` now keeps last frame's positions of every skinned vertex behind the current ones
  (`SkinPrevPosition`). Until now animated meshes used their current pose for both frames, so moving limbs had no motion of their own.

![One million strands per creature](img/t13-3-fur.png)
![Close up, 1440p output, 2x enlarged](img/t13-3-fur-close.png)

### Cost

`--creature-demo --viewport-size 2560,1440 --render-scale 0.67 --deterministic`: two creatures with a million strands each, one of
them filling half of the picture. 74 000 strands are drawn.

| Pass | ms |
|---|---:|
| Fur Density (2 volumes) | 0.215 |
| Fur Culling (2 million strands) | 0.296 |
| Fur Raster | 0.143 |
| Fur Merge | 0.050 |
| Material Resolve, more than without fur | 1.086 |

Frame span, three rounds of 300 frames against `--no-fur`: +1.78, +1.72 and +1.49 ms (13.7 to 14.4 against 12.2 to 12.6 ms). The target was 3 ms.
Most of it is light on fur pixels, so it falls with distance: at 9 m the resolve costs 0.06 ms more. Density and culling do
not depend on distance.

### Verification

Looked at close up, at 3 m and 9 m, with the camera turning, and with the views Motion Vectors, Base Color and Normals.
`checkFur` runs in the self-tests (even spread, strands start on the skin and leave it, bare places stay bare). The debug layer reports
no errors. The passes read the argument buffer as indirect arguments and as a shader resource; both uses must be declared to
the render graph, otherwise the buffer has no view and the raster silently draws nothing.

### Known limitations

- No fur in the forward path (`--forward`), in traced reflections or in the shadow maps: the shadow on the ground is that of the skin.
- Fur Culling and Fur Density visit every chunk also at a distance; skipping chunks as a whole would save up to 0.4 ms far away.
- One coat per mesh, from a style function in C++. There is no groom import and no brush.

## T13.4 Hair and fur in motion

### Technique

One strand of every 64, the first of its chunk, is a **guide**. 15,600 guides carry the creature's million strands.

1. *Guide.* A guide has the shape of every strand: a curve with three control points. The root is on the skin; the other two are
   particles. Each step pulls them to where the pose wants them, adds the wind, and restores their distances (position based
   dynamics, Mueller et al. 2007). Steps are at most 1/120 s. Spring and drag are solved implicitly, so no step can explode.
2. *Shape.* The pull to the pose stands in for bending and twisting stiffness, as in Han and Harada, "Real-time Hair Simulation with
   Efficient Hair Style Preservation" (VRIPHYS 2012). With two particles there is no twist to constrain. Long strands are softer.
3. *Motion of the body.* The root's way within a frame is spread over the steps. Drag acts against the skin, not against the
   world, so fur keeps up with a run; the air of the run pushes it back like wind does. Gusts travel with the wind.
4. *Body.* A guide's particles stay on the outer side of the skin at their root, and the outer one stays out of capsules around
   the bones. These come from the skinned mesh by itself (`bodyCapsules`): an axis through the vertices each joint moves. The limb
   a strand grows on is never taken as thicker than up to its root.
5. *The other strands.* Each blends its three nearest guides whose skin faces the same way (`linkFur`, 8 bytes per strand, made
   while growing). A guide stores how far its points are from the pose in strand lengths; a strand adds that to its own pose,
   restores its lengths and keeps out of the skin. Culling, raster, density volume and shading all use the bent curve, and last
   frame's values give the motion vectors.

The order of root, wind, length and collision comes from Acheron v15's `HairSim`.

**Decision: capsules, no SDF.** The step asks for both. The plane at the root keeps strands out of the skin they grow on, and
capsules keep them out of other limbs; a distance field per skinned body would add memory and a pass for the small rest.

### Authoring

On the **Fur** component: **Simulate**, **Stiffness** (34 per second: how fast a strand of 3 cm swings back), **Damping** (0.4; 1 does not
swing over) and **Wind Strength**. `--no-fur-sim` (editor and game) and the checkbox **Fur Simulation** switch it off everywhere:
strands stand on the skin and only nod in the wind. `--creature-run` sends the creature of the demo around in a circle in a breeze.
A guide starts from the pose when its fur comes into view, and when its body jumps.

### Code map

- `Shaders/World/FurSim.hlsl` `FurSimCS`: one step. `Fur.hlsli` `FurRest` (pose), `FurBend` (guides), `FurSway`.
- `World/Fur.cpp` `linkFur`, `bodyCapsules`, tested in `checkFur`. `Render/FurSystem.cpp`: guide state per fur and view, pass "Fur Simulation".

### Cost

`--creature-demo --viewport-size 2560,1440 --render-scale 0.67 --deterministic`, averages over 270 frames with and without `--no-fur-sim`:

| Pass | with | without |
|---|---:|---:|
| Fur Simulation (31,250 guides, 2 creatures) | 0.146 | – |
| Fur Raster | 0.207 | 0.163 |
| Material Resolve | 4.448 | 3.843 |
| Sum of all passes | 14.66 | 13.86 |

Frame span, three rounds of 300 frames: +0.93, +0.92 and +0.55 ms against `--no-fur-sim`; fur as a whole +1.82, +2.49 and +2.25 ms against
`--no-fur` (target 3 ms). The difference in the resolve is not explained: both cases run the same shader on as many bytes. It sits at
one of two levels, and also did so in a run without simulation (`--view 8`: 4.41 against 4.52 ms).

Until this step the pass list of a `--frames` run showed the last frame only, which made single passes look up to twice as
expensive as they are. It now shows averages over the same frames as the line `GPU averages`, and their sum matches the frame.

### Verification

Looked at: standing close up in a breeze, and three moments of a run in a circle (`--creature-run`) seen from the side and from behind.
Limbs stay covered and no strand was seen through the body. Whether tips stay calm over many seconds was not looked at in motion.
`checkFur` tests links and capsules.
The debug layer reports no errors. The validation row `gbv_creature` covers the passes.

### Known limitations

- Two particles per guide suit fur and short hair. Long braids need more, and a real twist constraint.
- Guides do not collide with each other, with cloth or with the ground.
- A creature out of sight is not simulated; it starts from its pose when it comes back.

![Coat in a breeze](img/t13-4-fur-motion.png)

## T13.5 Cloth

### Technique

A **Cloth** component makes the mesh of its entity hang, fold and blow in the wind. On a skinned mesh the cloth hangs from the pose of
the skeleton; any other mesh (flags, curtains) hangs from its own place.

1. *From mesh to particles* (`makeCloth`, once per mesh and paint). Vertices at one place become one particle, so a sheet with a front
   and a back moves as one. Every edge is a stretch link; the two far corners across an edge are a bending link. Links are sorted
   into colours in which no two share a particle (12 for a grid), so a colour is solved at once.
2. *Steps.* Extended position based dynamics (Macklin et al., MIG 2016) with many small steps and a single pass over the links
   each ("Small Steps in Physics Simulation", SCA 2019): 12 steps per 1/60 s. A longer frame gets more steps, not longer ones.
3. *Tethers.* Each particle knows the nearest pinned one along the cloth and never gets further away than that way is long (long
   range attachments, Kim et al., SCA 2012). A single pass over the links could not hold a long cape; the tethers do.
4. *Wind.* Air pushes along the normal and slips past along the cloth. Gusts travel with the wind of the **Environment**. A run
   makes its own wind, because the speed of the cloth counts against that of the air.
5. *Bodies.* The capsules of T13.4 (`bodyCapsules`), here with four fifths of the skin inside, of every skinned mesh in reach. They move
   within the frame like the pinned particles do, and rub. At the start of a frame each particle notes the capsules it can meet.
6. *Back into the mesh.* The result goes into the vertices the skinning pass wrote for this entity, front and back moved apart by the
   thickness, with normals from the triangles. Everything later sees a skinned mesh: culling, virtual shadow maps, raytracing,
   motion vectors and the forward path need no code of their own.

**Decision: one thread group per cloth.** Particles stay in the shared memory of one group with 1024 threads for all steps (2048 of them fill
its 32 KB). A dispatch and a barrier per colour and step would be about 170 round trips per cloth. The price is the limit of 2048 particles;
a mesh with more stays stiff and says so in the log.

**Decision: capsules, no SDF**, for the reasons given in T13.4.

**Decision: stability before accuracy.** Tethers, speeds of at most 40 m/s, a restart from the pose when a body jumps or a value is not a
number: a cloth may look wrong for a frame, it does not explode.

### Authoring

- **Create > Creature with Cape** and **Create > Cloth Banner**. For another mesh add **Cloth**; without paint the top of the mesh (**Pinned Top**)
  keeps its place.
- **Paint What Hangs** in the Inspector: a brush on the mesh in the viewport. Red keeps the pose, green hangs freely, between them the
  cloth is on a leash of **Leash** metres times its paint. Undo works per stroke. The paint is saved with the scene, one letter per vertex.
- **Stretch Stiffness**, **Bend Stiffness** (silk to leather), **Damping**, **Air Drag** (1 heavy wool, 10 silk), **Wind Strength**, **Gravity**,
  **Thickness**, **Body Margin** (give fur its room), **Friction**, **Backstop** (for tight clothes), **Steps per 1/60 s**.
- Checkbox **Cloth** and `--no-cloth` (editor and game): cloth keeps the shape of its pose. `--cloth-demo` is the creature demo with capes and
  banners; with `--creature-run` one of them runs in a circle.

### Code map

- `World/Cloth.h/.cpp`: particles, links, tethers, paint, brush, sheet mesh. Tested in `checkCloth`.
- `Shaders/World/Cloth.hlsl`: `ClothStepCS` (normals included since T23.2), `ClothWriteCS`. `Render/ClothSystem.*`: state per entity, pass "Cloth Simulation",
  between "GPU Skinning" and "Skinned Bounds" in `WorldRenderer.cpp`.
- `World/CreatureGenerator.cpp` `makeCreatureCape`: the hull of trunk and shoulders in each direction around the neck, then straight down; a
  slit lets the tail out. Tested in `checkCreatureCape`. The woven materials are made there too.

### Cost

`--cloth-demo --viewport-size 2560,1440 --render-scale 0.67 --deterministic`: two capes and two banners.

- The pass "Cloth Simulation" takes 0.32 to 0.42 ms for the four of them; the higher value is with one creature running.
- Frame span, three rounds of 250 frames against `--no-cloth`: +0.50, +0.85 and +1.11 ms (on average +0.82; 16.30 against 15.48 ms).
  What the pass does not explain was not taken apart. A cloth that moves also needs its raytracing structure and its shadow pages
  updated, which a banner that stands still does not.
- An earlier measurement, with other programs on the machine, gave +1.12, +1.20 and 0.00 ms.

### Verification

- `checkCloth` and `checkCreatureCape` in `--selftest`.
- Looked at: from behind, from the side, close up, and frames 400, 900 and 1500 of a run in a circle. Capes fold and stream behind the
  runner, banners swing, nothing explodes. The forward path and the motion vectors show the same cloth.
- No validation errors in the debug layer, in the forward path and with GPU validation. Rows `gbv_cloth` and `dbg_cloth`.
- Not tried by hand: the paint brush in the viewport. Its functions (`raycastCloth`, `brushCloth`, packing) are what `checkCloth` tests.

### Known limitations

- 2048 particles per cloth.
- A cloth does not collide with itself or with other cloth: a robe in several layers can pass through itself.
- Bodies are capsules. Single hairs of thick fur come through; **Body Margin** gives them room.
- Rigid bodies and the ground do not touch the cloth.
- A cloth out of sight is simulated as well.

![Cape from behind](img/t13-5-cape.png)
![Running with a cape](img/t13-5-run.png)

## T13.6 Morph targets and facial animation

### Technique

A **morph target** is a shape a mesh can blend to: for each vertex it moves, a change of position and of normal.

1. *Storage.* Targets are sparse. On the GPU the changes are sorted by vertex: a table says where each vertex's entries begin, an entry
   is 16 bytes (six half floats and the number of its target). A vertex that no target moves costs one read of that table.
2. *Blending.* `SkinningCS` adds the weighted changes before it applies the bones, so targets, bones, cloth, fur roots, shadows,
   raytracing and motion vectors all see the same surface, and there is no pass of its own. Tangents are turned with the normal.
3. *Normals.* Targets without normals get them from the triangles of the full shape (`computeMorphNormals`), vertices at one place
   counted as one, so seams stay closed.
4. *Weights.* Three sources are added up by name: tracks in the animation clips, the **Morph Targets** component, and scripts.
5. *Look-at.* Chest, neck, head and eyes share the way to a place, each with a limit; the eyes take the rest.
6. *The creature's face.* Eleven expressions are written as displacements of landmarks: Blink L and R, Squint, Brow Up and Down, Smile,
   Frown, Snarl, Jaw Open, Pucker, Wide. Lids travel over the eyeball on an arc and overlap when shut. Teeth and tongue are meshes of their
   own that carry the target Jaw Open as well. The idle clip blinks.

### Authoring

- **Morph Targets** component: a slider per target of the mesh. Saved as text with the scene (`Smile 0.5; Blink L 1`).
- glTF: `targets` with `extras.targetNames`, animated `weights`, and sparse accessors, which exporters use for shape keys. All of it is
  kept by the cooker (`.achmesh`, `.achanim`).
- AcheronScript: `setMorph(name, weight)`, `getMorph(name)`, `lookAt(place, weight)`. They reach every mesh below the entity of the script, so
  one call opens the jaw of skin, teeth and tongue.
- Skinned Mesh component: **Look At**, **Look At Target**, **Look At Weight**.
- Checkbox **Morph Targets** and `--no-morphs` (editor and game). `--face-demo`: a script drives the face, moods, speech, blinks and glances.
  `--face "Smile_1;Blink_L_1"` holds an expression (`_` stands for a space).

### Code map

- `Content/Phase3Assets.h` `MorphTarget`, `MorphTrack`. `AssetDatabase.cpp` `uploadMorphs`, `computeMorphNormals`. `GltfImporter.cpp`, `AssetCooker.cpp`.
- `World/Morph.*`: weights, tests. `Anim/AnimSystem.cpp`: tracks, `solveLookAt`. `Shaders/World/Skinning.hlsl`: blending.
- `World/CreatureGenerator.cpp`: `kExpressions`, `lids`, `withJaw`, `makeCreatureMouth`, `checkCreatureFace`.

### Cost

RTX 4070 Laptop, 1440p output at 67 %, GPU frame span in ms, three rounds of 250 frames:

| Scene | Off | On |
|---|---|---|
| `--face-demo` (off: `--no-morphs`) | 11.06 / 10.91 / 11.14 | 11.11 / 11.12 / 11.13 |

0.06 ms by the medians, less than the runs differ among themselves. The blending runs inside GPU Skinning: 0.51 ms with
and without it for the whole creature.


### Verification

- `--selftest`: `checkMorphs` (weights, sums, normals of a bent sheet), `checkMorphImport` (a glTF file with a full and a sparse target and
  a clip that moves both), `checkCreatureFace` (no vertex moves more than 35 mm, at most 2 % of the normals of an expression turn over, shut
  lids leave no gap).
- Looked at from the front and close up: rest, blink, smile, snarl, open jaw, pucker, frown, and the script-driven face.
- No validation errors in the debug layer, in the forward path and with GPU validation. Row `gbv_face`.
- Not tried by hand: the sliders in the Inspector, and a face exported from Blender or Maya.

### Known limitations

- Weights are added up; there are no corrective shapes for combinations (snarl with a wide open jaw stretches the upper lip).
- Wrinkles do not appear with an expression: there is one normal map.
- In spline animations of weights the tangents are dropped; keys are joined by straight lines.
- The bounds of a mesh grow by the furthest reach of all its targets together, which is more than any face needs.

![Snarl with jaw a third open](img/t13-6-snarl.png)
![The face demo, driven by a script](img/t13-6-face-demo.png)

## T13.7 Many animated characters

### Technique

Until now an animated mesh was always drawn, skinned, shadowed and traced in full detail. The creature has 500,000 triangles.

1. *Levels of detail.* `makeSkinnedLods` simplifies the rest pose with the engine's own simplifier, halving down to about 1000 to 4000
   triangles. The level is chosen like that of any mesh, by its error in pixels. The levels of large meshes are kept in the derived data
   cache (`SkinnedLods`), because half a million triangles take seconds.
2. *Skinning by level.* The vertices are stored in the order of the coarsest level that uses them. A level then needs the first n
   vertices and nothing behind them, so skinning a distant character is one shorter dispatch, with no list of vertices. Its room in the
   vertex pool shrinks with it: current pose, last frame's positions for motion vectors, bounds of the meshlets.
3. *Rays.* Rays meet one fixed level, the first with at most 12,000 triangles (`MeshAsset::rayLod`, bits 16 to 19 of the instance flags). As
   its triangles never change, its hierarchy is **refitted**, not rebuilt. Refitted boxes grow loose, so each is built anew every 120
   to 183 frames, spread over the characters. A pose that stands still is not touched. All builds of a frame run side by side in pieces of one
   scratch buffer, where each used to wait for the one before.
4. *Shadow pages.* A moving character used to invalidate every page its bounding sphere touches. Now the joints are taken in eight groups,
   and only the pages under those spheres are drawn again, where the limbs are and where they were in the last frame. The latter is also a
   correction: the old place of a limb was not always invalidated.
5. *Room.* The vertex pool grows when the poses of a scene do not fit (`growVertexPool`, up to 8 million vertices, 366 MiB). Before, a character
   that found no room stood in its rest pose, eyes and body apart; with 2 million vertices that began with the seventh creature.
6. *Fur.* Eight coats can be drawn. The characters nearest to the camera get them, not the first in the scene.
7. *Poses.* Body, eyes, teeth and clothes of a character play the same clip at the same time; the pose is computed once for all of them.

Meshlets of a posed mesh were already culled with bounds of the current pose (`SkinBoundsCS`); these are now made for the level in use.

### Authoring

Nothing to set. Every skinned mesh gets its levels on import. `--no-character-lod` (editor and game) and the checkbox **Character LODs** switch
all of it off. **LOD Error (px)** applies to characters as well. `--crowd N`: N creatures on a wet floor.

### Code map

- `Content/AssetDatabase.cpp` `makeSkinnedLods`, `addLod`. `Render/WorldRenderer.cpp`: `pickLod`, `skinLod`, `furNearest`, `limbs`.
- `Render/RaytracingWorld.cpp`: refits, scratch pieces, removal of characters that are gone. `WorldShared.hlsli`: `RayMesh`, `SkinCapacity`.
- `Anim/AnimSystem.cpp` `updateSceneAnimations`: shared poses.

### Cost

RTX 4070 Laptop, 1440p output at 67 %, GPU frame span in ms, three rounds of 250 frames, coats off:

| Scene | `--no-character-lod` | On |
|---|---|---|
| `--crowd 50` | 65.72 / 66.17 / 66.55 | 19.46 / 19.57 / 19.62 |

| Pass (ms, one run each) | `--no-character-lod` | On |
|---|---|---|
| RT Acceleration Structures | 35.56 | 0.37 |
| VSM Render Pages | 9.83 | 5.18 |
| GPU Skinning | 4.75 | 2.33 |
| Skinned Bounds | 3.92 | 1.36 |

The levels make the crowd 3.4 times as fast. 50 furry creatures close to each other still miss the budget of 14 ms: shadow pages,
skinning with its bounds and fur are what is left.


### Verification

- `--selftest`: `checkSkinnedLods` (triangles keep their vertices, every level uses the first ones, morph targets move along, the vertex pool
  grows and stays in one piece).
- Looked at: 50 creatures from the front, from between them and from just above the wet floor, motion vectors, levels of detail, the forward path
  and four viewports. Everyone moves, has a shadow and a reflection. The close-up of one creature is the same with and without the feature.
- No validation errors in the debug layer in any of these. Rows `gbv_crowd` and `dbg_crowd`.

![Fifty characters](img/t13-7-crowd-50.png)
![Between them](img/t13-7-crowd.png)

### Known limitations

- Only eight characters have strands of fur; the others wear the coat of T13.8.
- The levels are made from the rest pose. A joint that bends far could show the coarser triangles earlier than the error says.
- In several viewports all follow the level of the first one.
- A shadow and a reflection do not come from the same level: rays always meet the coarse one, whose surface lies up to a few millimetres
  beside the drawn one.
- Meshes with simulated cloth keep full detail.

## T13.8 A coat for distant characters

### Technique

Strands are drawn for the eight nearest characters (T13.3, T13.7). All others wear a *coat*, and so does everyone in the rays.

1. *Baked fur.* `furCoat` asks the fur style of the mesh for colour, density, direction and length at every vertex. Eight bytes each, made together
   with the strands.
2. *Lift.* The skinning pass moves a vertex along its normal by 30 % of the length of its fur; most of a strand lies flat. Outline, shadow maps, ray
   hierarchies and motion vectors follow from the vertices and need nothing else.
3. *Light.* The material resolve lights a coat with the function that lights strands (`ShadeFur`: Marschner's three paths, scattering, clustered and area
   lights, probes). A strand looks up how much fur lies between it and the light in a density volume; a coat works it out: hair above the visible point,
   divided by the cosine to the light. How much hair there is follows from the number of strands, their width and length and the area they grow on
   (`furArea`), so a coat follows the settings of the Fur component.
4. *Locks.* Noise in the rest pose, drawn out along the direction of the hair (three taps, after Cabral and Leedom, "Imaging Vector Fields Using Line
   Integral Convolution", SIGGRAPH 1993), decides how deep the eye sees into the fur, how dark that place is and how the hair turns there. It is never
   finer than about half a pixel: two octaves are blended with the distance, and contrast fades far away. It does not swim, being fixed to the body.
5. *Bare skin.* Where the style grows little fur, a pixel shows either hair or skin by chance, and the temporal filter blends them. Skin stays in the
   Subsurface permutation, which now knows coats as well, so faces and hands keep their scattering. Other materials go to the hair permutation.
6. *Transition.* A character's strands thin out when its distance comes within 12 % of the distance of the nearest character without strands, while
   its coat rises by the same share. When two characters swap ranks, both wear only the coat, so nothing jumps. This needs no memory of earlier frames.
7. *Rays.* Reflections and probes see the colour of the coat on every furry character. Until now they met brown skin, also on those with strands.

### Authoring

Nothing to set. `--no-fur-coat` (editor and game) and the checkbox **Fur Coats** switch it off. `--fur-strands N` (0 to 8, `furStrandCharacters`): how many
characters get strands. 0 is a cheap setting for slow machines.

### Code map

- `World/Fur.cpp` `furCoat`, `furArea`. `Render/FurSystem.cpp` `coat`, `addCoat`. `Render/WorldRenderer.cpp`: `m_furShares`, `coatLift`.
- `Shaders/World/FurCoat.hlsli`: data, rays, noise. `FurShading.hlsli`: `ShadeCoat`. `Skinning.hlsl`: lift. Number of the coat: bits 20 to 31 of the
  instance flags of skinned instances.

### Cost

RTX 4070 Laptop, 1440p output at 67 %, GPU frame span in ms, three rounds of 250 frames:

| Scene | `--no-fur-coat` | On | Difference of the medians |
|---|---|---|---|
| `--crowd 50`, 8 with strands | 19.53 / 19.57 / 19.52 | 19.98 / 19.93 / 20.06 | +0.45 |
| `--crowd 50 --fur-strands 0`, coats only | 15.93 / 15.57 / 16.09 | 16.28 / 15.88 / 15.73 | -0.05, noise |
| `--creature-demo`, one creature close by | 11.05 / 10.88 / 12.00 | 11.97 / 12.06 / 11.12 | not decidable, single runs jump by 1 ms |

The goal, at most 0.5 ms for the coats of a crowd, is met. Strands for the nearest eight cost about 4 ms here, so `--fur-strands 0` is the
switch that saves time. In the crowd the coats add 0.49 ms to Material Resolve and 0.18 ms to GPU Skinning (one run each).


### Verification

- `--selftest`: colour and length of the coat are within 8 % of those of the strands around it, and its area is that of a body.
- Matched by numbers: the same creature with strands and with a coat, lit from the front and the side, on chest and legs. Mean colour (0 to 255) and
  standard deviation of brightness:

  | Part | Strands | Coat |
  |---|---|---|
  | Chest, front | 154 120 80, 41 | 156 122 76, 43 |
  | Legs, front | 151 116 79, 39 | 139 105 73, 46 |
  | Side of the trunk | 174 133 82, 30 | 180 135 78, 33 |
  | Legs, side | 156 111 63, 30 | 155 108 60, 35 |

- `--no-fur-coat` gives the picture of T13.7: 1.1 % of the pixels differ, by 5 of 255 at most, and two runs of the same build differ by as much (0.9 to
  1.3 %). No validation errors in the forward path, in four viewports, with a moving camera, or with
  one character with strands and one without. The static mesh with a coat has not been looked at: no demo has one.
- Rows `gbv_coat` (all coats) and `gbv_crowd` (both).

![Strands near, coats behind](img/t13-8-crowd.png)
![Left: strands. Right: the same creatures with coats](img/t13-8-match.png)

### Known limitations

- The outline of a coat is smooth. Close up it looks like felt; it is made for characters that are smaller than the nearest eight.
- A coat does not move by itself: no wind, no lag. At that distance the thinning of the strands hides this.
- In a dense crowd many of the eight nearest are at nearly the same distance and show more coat than strands.
- Meshes without a skeleton need a posed copy for the lift, which is skinned every frame.
