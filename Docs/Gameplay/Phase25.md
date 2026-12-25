# Phase 25: any type of game

## T25.1 Physics for every game

Things fall, roll, hang, swing, break off and get blown away, whatever their shape. The solver is new; what used the old one (characters, volumes,
ragdolls, navigation, saved games, scripts) runs on it.

![The physics demo](img/t251_physics.png)

*`--physics-demo`: a wall and the ball that breaks it, a plank bridge with a load, a hinged door, a mill with a motor, a lamp on a chain, hulls in a ring
made of triangles, a shaft of wind.*

### Using it

| Component | What it does |
|---|---|
| **Collider** | box, sphere, capsule, **hull** (the convex skin of a mesh, up to 32 points) or **mesh** (its triangles, for what does not move); layer; material |
| **Rigid Body** | dynamic or kinematic, mass (0 = from size and material), damping, gravity, no turning. Fast things are swept by themselves, so they do not jump through walls |
| **Joint** | to another body or to the world: fixed, hinge, slider, ball, distance (spring or rope). Limits, spring to a rest position, motor or brake, breaks at a force |
| **Force Zone** | wind, pull or whirl inside a trigger volume; falloff, drag, by mass or as a plain force |

- *Create* menu: **Physics Door (Hinge)**, **Hanging Chain (Ball Joints)**, **Force Zone (Wind)**. The selection shows its colliders, joints and zones.
- *Game* panel, tab **Physics**: 16 named layers and which of them touch; materials with friction, bounce and density. They belong to the game project.
- Scripts and graphs: `addImpulse(v, point)`, `explode(point, radius, impulse, upward)`, `setSpin`, `getSpin`, `getMass`, `entitiesIn(point, radius, layer)`,
  `traceBall(from, direction, radius, length)`, `setJointMotor(speed, force)`, `setJointTarget(value, hertz)`, `jointPosition()`, `breakJoint()`. Message:
  `jointBroken(joint)`.
- C++: `SimPhysics::push`, `mass`, `raycast`, `shapecast`, `overlap`, `explode`; checks in `checkPhysics`.
- `--physics-demo [bricks]`, also *File, Load Physics Demo*.

### How it works

**Shapes.** A hull keeps the at most 32 points of a mesh that stand out most, with flat neighbours joined to one face. A triangle mesh on a moving body becomes its hull. Triangle meshes get a tree of
boxes; edges between flat neighbours do not catch what slides over them. Hull against hull is the separating axis test over faces and edge pairs (Gregorius,
GDC 2013) and clipping, which gives up to four contact points with names, so impulses are carried over from step to step.

**Broad phase.** A tree of boxes with a margin for bodies that move, and one for what stands still.

**Solver.** Substeps with one pass each (Macklin et al., *Small Steps*, 2019), soft contacts and a relaxing pass (Catto, *Solver2D*, 2024). Contacts are
coloured so that a colour never writes the same body twice, and the colours run on the job system. The result is the same with and without threads.

**Joints** are solved for speed only, and their drift is taken out by moving the bodies afterwards. Pushing them together through their speeds, as contacts do,
fed energy into tight loops: a bridge of 16 planks whipped itself up to 100 m/s.

**Rest.** Bodies that touch or are joined sleep as one group. Balls and capsules have a little rolling resistance, or they would never stop.

### Cost (CPU, i.e. `SimPhysics::step`, RTX 4070 laptop; a validation was running)

| Scene | Average | Most |
|---|---|---|
| 2,000 mixed bodies in a heap, all moving, 6,268 contact points (goal: 4 ms) | **3.3–3.8 ms** | 3.9–5.4 ms |
| the same after 15 s, 40 awake | 0.14 ms | |
| `--physics-demo 2000`: 2,067 bodies, 14,426 contact points | **2.64 ms** | 12.5 ms (one step, when the ball hits the wall) |
| `--physics-demo`: 267 bodies, 32 joints | 0.47–1.0 ms | 2.9 ms |
| phase 3 demo: 3 bodies | 0.014 ms | 0.08 ms |

No GPU cost. There is no switch: without colliders and bodies nothing runs.

### Verification

`--selftest`, "T25.1": hull volume, inertia and closedness; hull against box contacts; a crate that slides over triangles as over one plane; friction and bounce by
material; layers; a hinge with limits and a spring, a slider, a rope, a motor, a brake, breaking; a chain with 50 times the weight of a link (stretches 5.3 % in the
swing); the plank bridge; bullets at 400 m/s against 2 cm of wall, a sheet of triangles and a crate; rays and swept balls on every shape; force zones, explosions; walking on slopes of 5, 20 and 40
degrees; 2,000 bodies with and without threads. Other checks: ragdolls on a slope of hull and of triangles, paths over and under a bridge and up stairs of both, a
gate that swings while the game is saved. The packaged game runs the demo without errors of the debug layer.

Found on the way and fixed: characters slid down slopes while they stood (0.09 m/s at 5 degrees); steps made of triangles were no ground for agents; the edge of one
floor trimmed the walkable ground of the floor above it.

**Not tried:** a level made by a designer, and joints edited by hand with a mouse (only through the Inspector's fields and scripts).

### Limits

- On something that moves, a triangle mesh is taken as its hull. For holes and hollows use several colliders as children.
- A closed mesh is hollow for the navigation: there is walkable ground inside a big box made of triangles. Nobody gets there, but a goal may be set there.
- Very heavy things on light chains stretch them. Give the links more mass.
- A joint is held where its bodies are when play begins.

### Code

`Physics/CollisionShapes` (hulls, triangle trees), `Physics/Collide` (contacts, rays, sweeps), `Physics/World` and `WorldSolve` (bodies, islands, solver),
`Physics/SimPhysics` (components, characters, zones, events), `Physics/PhysicsRules` (layers, materials), `Editor/PhysicsDemo.cpp`.

## T25.2 Vehicles

A vehicle is a rigid body with parts: wheels, wings, thrusters, a hull that floats. Any mixture works, so a hovercraft or a seaplane needs no new code.

![Car, boat, glider and the overlay](img/t252_vehicles.png)

*`--vehicle-demo`: follow camera on the car, the boat and the glider; bottom right the overlay of a selected car (wheels, their travel and load).*

### Using it

| Component | What it does |
|---|---|
| **Vehicle** (on the body) | levers (throttle, brake, hand brake, steer, pitch, roll), engine torque and speed, gears, differential, anti-roll, grip control. `player`: the keys drive it, `flies`: the move keys are a stick |
| **Wheel** (child) | radius, spring travel, how soft, grip, steering angle, share of the engine, brakes |
| **Wing** (child) | span, chord, camber, stall; can follow a lever, so it is also a tail, an aileron, a rudder or a keel, in air and in water |
| **Thruster** (child) | propeller, jet or outboard motor; may push only in water or only in air |
| **Follow Camera** (with a Camera) | stays behind its parent, looks around with the mouse, keeps out of walls, widens with speed |
| **Rigid Body**: floats, water drag, mass offset | every solid body with a collider floats or sinks by its mass and size |

- Classes in `Content/Classes/Library`: **Vehicle** (abstract: seat, view, engine sound, getting in and out), **Car**, **Boat**, **Glider**. *Create* menu or the
  Content Browser. Make a child class of one to get an own vehicle.
- Player: E gets in and out, the move keys steer, Space is the hand brake. Glider: Shift and Ctrl for the throttle, S pulls the nose up, A and D roll.
- Characters swim: `swims`, `swimSpeed` of the Character Controller.
- Scripts and graphs: `drive(throttle, steer, brake, handBrake)`, `setLever(name, value)`, `rideIn(vehicle)`, `leaveRide(point)`, `isSwimming()`, `waterAt(point)`,
  `getUp()`, `getRight()`; the state is readable, as in `self.Vehicle.speed`, `.rpm`, `.gear`, `.wheelsDown`.
- `--vehicle-demo [0-3]`, also *File, Load Vehicle Demo*; the number gives the camera to nobody, the car, the boat or the glider.

### How it works

**Wheels** are swept shapes on implicit springs, solved in the substeps of the physics with the contacts. The tyre has one friction circle for along and across; its
force rises along x(2-x) to the peak and falls to `slideGrip` beyond, always against the direction it slides, and its peak grows with the root of the load. Wheel order
alternates from substep to substep. The engine is a torque curve through clutch, gears and a differential that can lock in part. Brakes are shared by load, and with
`gripControl` they and the throttle stay below sliding and the brakes catch a turn the driver did not ask for.

**Wings** use a lift curve with stall and induced drag by aspect ratio, for the density of what they are in. All wings of a body are solved together with an implicit
6 x 6 system: one after the other, their order rolled the glider.

**Water** is what the renderer shows: the sea as the 640 largest waves of the same spectrum and clock, lakes and rivers by their own level and flow. The water below a
collider is cut into cells, each with buoyancy, drag and the damping by the waves the body makes. Points of the sea are sampled on all cores.

Sources: Pacejka, *Tire and Vehicle Dynamics* (shape of the slip curve); Tessendorf, *Simulating Ocean Water*; Catto, *Soft Constraints* (GDC 2011).

### Cost (CPU, average of 240 steps, a validation was running beside it)

| Scene | Average | Most |
|---|---|---|
| 1 / 50 / 300 cars that turn | 0.008 / 0.44 / 3.6 ms | 0.02 / 0.6 / 4.8 ms |
| 1 / 50 / 300 crates on the sea | 0.05 / 0.64 / 3.3 ms (one core: 0.05 / 2.07 / 12.3) | 0.07 / 1.0 / 4.5 ms |
| 1 / 50 / 300 crates on a lake | 0.004 / 0.11 / 0.61 ms | 0.02 / 0.4 / 2.7 ms |
| `--vehicle-demo`: 15 bodies | 0.08-0.12 ms | 0.33 ms |

No GPU cost. There is no switch: without these components nothing runs.

### Verification

`--selftest`, "T25.2". Physics: the car reaches 100 km/h in 7.1 s and stops from there in 47 m at 30, 60 and 144 fps, stays 1 cm on its line, holds 0.71 g in a curve
with 1.9 degrees of roll to both sides, slides with the hand brake, stands on a slope of 15 degrees; a buoy stays within 0.25 m of a swell of 3 m; the boat makes
10.3 m/s and turns alike to both sides; the glider sinks 3.5 m/s at 35 m/s, 1 to 10. Classes: a player gets into car, boat and glider with the E key, drives with the
keys, the camera follows, and gets out; the glider takes off. A game saved in a curve goes on with the same speed, gear and wheels and the driver inside. The packaged
game runs the demo without errors of the debug layer.

**Not tried:** a real gamepad, the engine sound by ear, a vehicle with a modelled mesh, driving by hand for longer than the scripted tests.

### Limits

- Waves shorter than about 5 m move no bodies: 10 cm on average at wind 10 to 20.
- Bodies make no waves and no wake in the rendered water.
- The collider of a boat counts as a closed block. A boat that fills up and sinks is not simulated.
- Tyres do not heat up or wear; there is no clutch pedal.
- The built-in floor at height 0 of a scene without ground does not exist where there is water.

### Code

`Physics/Vehicles.cpp` (wheels, engine, wings, thrusters, floating), `World/Water` (height and flow of all water for the CPU), `World/FollowCamera`,
`Editor/VehicleDemo.cpp`, `Content/Classes/Library/{Vehicle,Car,Boat,Glider}`.

**Found on the way and fixed:** the job system could hang for ever when it was destroyed: its threads were joined only after their lock was gone.

---

## T25.3 — World building tools

![A road, a fence, a house and a wood made with the tools](img/t253_building.png)

Everything in this picture was made with the tools below (`--building-demo`, *File > Load Building Demo*).

### Curves

An entity with a **Spline** is a smooth curve through its children with a **Spline Point** (width, lean, sharp corner). Things run along it with a **Spline Mesh** on the
spline or on a child:

| Kind | Makes |
|---|---|
| Ribbon | a road, a path, a carpet: width, thickness, metres per texture |
| Bent Mesh | the mesh again and again, bent along the curve: rails, walls, pipes |
| Copies | the mesh at a distance: posts, lamps, trees; random turn and size |

*On the Ground* lays it on the terrain, and where there is none on the surface closest to the curve; not on things that move. The mesh goes to the Mesh Renderer of the
entity, and a Collider of the kind *Mesh* takes it from there. A **Spline Follower** moves its entity along a curve in Play mode (lifts, trains, cameras, guards): speed, what
happens at the end, a place beside the curve. Scripts: `splineLength(spline)`, `splinePoint(spline, distance)`, `splineDirection(spline, distance)`, `splineNearest(spline, point)`.

*Create > Splines*: Road, Path, Fence, Wall along a Curve, Rail, Empty Spline. Then click on the ground to draw; Enter ends it. A click on the curve puts a point between two
others; a click on a point selects it; Ctrl+D on a point makes the next one. The Inspector has *Draw Points in the View*, *Turn Round*, *Points to the Ground*.

### Block-out

**Block**: box, stairs, ramp, gable roof, column, in metres, standing on its origin, with the texture in metres. *Create > Block-Out* has them and walls with a door or a window,
floors and a room, all with colliders. The orange squares on the sides pull them; the other side stays, and so do the doors. A child with a **Block Opening** cuts a hole through
the thin side: doors, windows, stairwells.

### Selecting, moving, tidying

| | |
|---|---|
| Ctrl+click, Shift+click | one more or one less; in the Outliner Shift takes the whole range |
| Drag a frame in the view | everything that is completely inside |
| Ctrl+G, Ctrl+Shift+G | group, ungroup. A click takes the group (also a spline or a class) first, the next click what is in it |
| H, the eye in the Outliner | hidden in the editor, there in the game |
| End | drop to the floor |
| Middle of the move gizmo | drags over surfaces |
| *v* beside *Snap* | steps, world grid, sides of other things, turn to the surface |

Gizmo, duplicate, delete, reparenting and the Inspector work on all that is selected. **Layers** sit at the top of the Outliner once two things are selected: show or hide, lock,
select, rename. New things and dropped assets land on the surface below the mouse, or in the middle of the view.

### Plants and props

The **Build** tab: add a kind of plant or the selected mesh, tick it, *Paint in the View*. Shift takes away. Spacing, size, slope, lean and trunk belong to the kind. The plants
are a Foliage component with *Painted* on; it stores 20 bytes for each in the scene. Characters do not walk through kinds with a trunk radius.

### How it works

Centripetal Catmull-Rom through the points, as cubic Hermite pieces with a table of lengths (16 per piece). Openings: the wall is divided at all edges of the openings and
the cells inside one are left out. `BuildMeshes` looks at every block and spline mesh each frame, makes a mesh again when its values changed, and sends it to the GPU when the
result is another one. The meshes are not saved or packed; the game makes them at the start. `SurfaceRays` casts against the triangles of all visible meshes and terrains, no colliders
needed. A mesh that is edited goes back into its old room in the meshlet buffers; before, every edit added to them.

Source: Yuksel, Schaefer, Keyser, *Parameterization and Applications of Catmull-Rom Curves* (2011).

### Cost

16 pieces 0.034 ms, 2,016 pieces 0.17-0.19 ms CPU per frame when nothing changes. `--building-demo`: 3.9 ms GPU, of which the tools add nothing of their own. There is no switch:
without these components nothing runs.

### Verification

`--selftest`, "T25.3": lengths, even steps and nearest places on a line and a ring; nine blocks are closed, look outwards and have the right volume, with doors, windows that
overlap and a stairwell; a bent rail, posts, a road on a slope; rays 100 km from the origin; a follower that turns back; 1 m between any two painted plants, and all of them back
within 2 mm after saving; in the editor: selecting, groups, locks, hiding, undo and redo, dropping, snapping, dragging onto another thing, points between others, undo of an erased
meadow. Scripted mouse runs, looked at: painting birches, pulling two sides of a wall with a door, drawing a fence, a frame around the house, dragging the group. The packaged game
shows the level without errors of the debug layer.

**Not tried:** walking into a painted tree in the running game (the list of trunks is checked, and the characters use it since T16.2), curves with hundreds of points, painting tens of thousands of plants by hand.

### Limits

- Painted plants move with their entity but do not turn with it.
- Trees meet characters, not rolling bodies.
- A ribbon has no junctions: two roads that meet lie over each other.
- Hidden hides meshes and plants, not lights.
- Rays of the mouse reach 400 m on a small terrain.

### Code

`World/Building` (curves, blocks, meshes, rays, followers), `World/Foliage` (painted plants), `Editor/BuildPanel.cpp` (all tools), `Editor/BuildingDemo.cpp`.

## T25.4 — Levels and large worlds

![The packaged game drives through a world of cells; the houses on the horizon are pictures of cells that are not loaded](img/t254_world.png)

One streamer does two things: a level that is cut into **cells**, and levels that are **parts** of other levels. Demo: `--world-demo [cells along a side]`, *File > Load Large World Demo*.

### Using it

- *Create > Levels > World Cells (Large World)*. That is all: in Play mode and in the packaged game the level comes in cells around the player. While editing, everything is there.
  Fields: size of a cell, distance, how far large things are shown (`Far Distance`) and what counts as large (`Far Size`), and a grid (green here, yellow on its way, blue away).
- *Create > Levels > Level Part...* puts another `.achscene` into this one, as often as you like, turned and scaled, also inside of each other. It shows its level while you edit;
  *Open This Level* goes there. *Make a Level of the Selection...* takes what is selected out into a level of its own.
- *Load* of a part: **Near** (distance), **Always**, or **Logic**: `loadLevelPart(part)`, `unloadLevelPart(part)`, `levelPartLoaded(part)`; the part gets the message `partLoaded`.
- What is looked from: the camera, the player, and every entity with a *Streaming Source* (a remote drone, a train).
- What always stays: sky, terrain, water, roads, plants, cameras, the player, things wider than two cells, *Always Loaded* on a World Partition Tag, and classes with
  nothing to see, hear or touch: they are the logic of the whole level.

### How it works

- Reading, comparing and packing happen on worker threads. Entities are made and removed on the main thread, nearest first, for at most 2 ms per frame. The logic of a piece starts
  when all of it is there. Whoever stands in a piece that is not loaded (a jump, a teleport) gets it in the same frame.
- A piece that goes leaves its **difference** to how it was made, with components and running logic (waits, timers, messages). It is the same form a saved game has, so
  saving takes what is loaded and what is not.
- A thing that was moved belongs to the cell it lies in now, and waits there if that one is not loaded. What the game made goes with its cell. What somebody carries stays.
- Far cells show light copies of their large things, with the changes they were left with.
- A package holds an entry for each cell. Meshes and textures stream as before (T10.5, T15.2).
- A frame that needs more than its 32 MiB of upload memory now gets more. Before, the program ended; 4,096 cells in the editor did that.

This replaces World Partition of Phase 3, which kept hidden copies in memory, forgot changes and could not be saved.

### Cost (RTX 4070 laptop, a validation was running beside it)

| `--world-demo`, driving at 30 m/s | pieces | came on the way | streamer, longest | longest frame | over 20 ms |
|---|---|---|---|---|---|
| 24 x 24, packaged game, 8,000 frames | 635 | 124 | 1.29 ms | 14.2 ms | 0 |
| 64 x 64, editor, 9,000 frames | 4,480 | 177 | 1.77 ms | 11.1 ms | 0 |

Longest frame: after the first 120. Play in the editor cuts the level first: 1.9 s for the 64 x 64 world (3.1 s before entities were removed together), 0.18 s for 24 x 24. The packaged game does not do that.
There is no switch: without the two components nothing runs.

### Verification

`--selftest`, "T21.7 ... pieces": a walk of 900 m through 30 cells and back: a moved crate, a destroyed stone, a crate carried to another cell, something dropped and a running script are
as they were left; the same after loading the saved game into a new session. A tower placed three times, turned by 90 degrees; by logic, away and back with its state; a jump. "T25.4": previews,
a level made of a selection, clicks, saving, what a package needs. Debug layer clean in the editor and in the packaged game.

**Not tried:** characters that find their way (T24.1) across cells that come and go, cells over a large terrain, the file dialogs of the menu by hand, a world of files made by a designer.

### Limits

- Cells are for things on the ground: height does not count.
- Joints between things of two cells break when one goes. Put them under one parent.
- A far picture is the mesh with its own LODs, not a merged one.
- A saved game of a package made with other cells keeps the things, but a cell size that changed starts those cells anew.
- Plants, water and terrain have their own streaming and stay with the main level.

### Code

`World/Levels` (cutting, pictures, placing), `Game/LevelStream` (the streamer), `Entity/EntityRuntime` (`leave`, `arrive`), `Editor/LevelPanel.cpp`, `Content/AssetCooker` (cells in a package).

## T25.5 — Effects editor

![The Effect tab with a magic hit open; its entity plays in the scene above while it is changed](img/t255_effects.png)

A particle effect is an asset (`.achfx`) of **layers**, and a layer is made of **blocks**. Each layer becomes one compute shader. Demo: `--effects-demo [of each]`, *File > Load Effects Demo*.

### Using it

- The **Effect** tab, *New Effect*: empty, or like one of four samples (fire, smoke, sparks, a magic hit). `--effect <file>` opens the tab with a file.
- *Put It in the Scene*, or drag the effect out of the Content Browser, or *Create > Effect*. The entity in the scene is the preview: it shows every change at once.
  *Repeat* starts effects that play once again and again while editing.
- Blocks stand in the order they work, in five columns:
  - **Spawn**: rate, burst, by distance.
  - **Start**: life, size, in a sphere, in a box, on a disc, on a line, offset, speed in a cone, speed outward, speed, speed of the entity.
  - **Move**: gravity, force, drag, turbulence, vortex, pull to a point, wind, top speed, stays with the entity, ends below, collides, own code.
  - **Look**: sprite, trail, strip, mesh, colour, brightness, opacity, size over life, rotation, stretched by speed, size by speed, flicker, lights the scene, in the fog, own code.
  - **Events**: when it ends, when it hits, on its way: particles of another layer.
- The small button beside a number says what it is: `=` one value, `~` random between two, `/` a curve, `P` a parameter. Curve: double-click adds a key, drag moves it, a right click removes it.
- **Parameters** are values that every entity can have its own of (Inspector) and that scripts change.
- Scripts: `playEffect("Content/Effects/MagicHit.achfx", position, parent, scale)` (gone when it is over), `setEffectValue(entity, "colour", vec3)`, `restartEffect(entity)`, `setEmitterPlaying(entity, on)`.
- *Own Code* takes HLSL. An error stands in the tab with its line, and the last version that worked goes on playing.
- Ctrl+S, Ctrl+Z, Ctrl+Y work in the tab when it was clicked last. Saving the scene saves the effects too.

### How it works

- `compileLayer` puts the code of the blocks into three functions (`FxStart`, `FxMove`, `FxLook`) that `Particles.hlsl` calls. Numbers are not in the code but in a buffer, so moving a slider
  compiles nothing. Layers with the same blocks share a shader. Curves are 32 samples in that buffer.
- Shaders compile on worker threads. Until one is ready the layer before it plays; a new effect waits with its first burst.
- `updateEffects` runs rates, bursts, rounds and the end on the CPU. A layer then goes through the same passes as a GPU Particle Emitter: simulation, light, fog, drawing.
- The simulation writes colour, size, angle and stretch of each particle (16 bytes) once, and all passes that draw read that.

### Cost (RTX 4070 laptop, 3 rounds, a validation was running beside it)

`--effects-demo 8`: 32 effects with 80 layers, against `--effects-by-hand`, which makes GPU Particle Emitters with the same rates, lives and sizes.

| ms | effects | emitters |
|---|---|---|
| graphics busy, whole frame | 3.181, 3.164, 3.196 | 3.175, 3.182, 3.200 |
| simulation | 0.785, 0.792, 0.809 | 0.679, 0.694, 0.758 |
| drawing | 0.277, 0.276, 0.285 | 0.326, 0.326, 0.322 |
| light | 0.119, 0.118, 0.118 | 0.114, 0.114, 0.119 |
| recording all passes, one CPU thread | 1.22, 1.26, 1.32 | 0.99, 1.07, 0.96 |

The frame costs the same. Simulation is about 0.09 ms dearer and drawing 0.05 ms cheaper; the CPU needs about 0.26 ms more for the 80 layers. The two are close, not equal: emitters have no curves with
several keys, no stretching and no rounds, so theirs is a simpler picture. Packaged demo at 1600 x 900: 193 fps, longest frame after the first 120: 12.8 ms. There is no switch: without the component nothing runs.

### Verification

`--selftest`, "T25.5": files with every block are read and written without a change, broken ones are refused, a number makes no new shader and a block does, curves, a rate of 30 and a burst in each
round (also with long frames), values of one entity, events between layers, the end of an effect that plays once, and a shader with every block and every kind of value that compiles. A script plays an effect, changes its values, stops and restarts it.
By scripted clicks in the editor: making the four samples, choosing layers, adding a block, undo, a new curve key and dragging it, code that does not compile. Play mode, package and packaged game: debug layer clean.

**Not tried:** a texture or mesh of one's own in a block, a layer with 65,536 particles, dragging out of the Content Browser, own code in a packaged game.

### Limits

- The combat demo keeps its hand-written emitters: it is the picture other steps are compared with. The four samples show the same kinds of effect as assets.
- Blocks cannot read what other blocks of the same particle worked out, except in *Own Code*.
- Particles do not see each other, and collide with what the camera sees (the depth), not with the physics.
- A strip has no compute shader; of the Look blocks it takes colour, brightness, opacity and size.
- A new combination of blocks compiles when it is first seen. A packaged game does that on its first start.

### Code

`VFX/Effect` (assets, blocks, code, running), `VFX/EffectCheck.cpp` (self-test), `Render/ParticleSystem`, `Shaders/World/Particles.hlsl` (`ACHERON_EFFECT`), `Editor/EffectPanel.cpp`.

## T25.6 — Sound tools

![Music with its states, and the mixer while the sample scene plays](img/t256_sound.png)

Three kinds of assets in `Content/Audio`: **sounds** (`.achsound`), **music** (`.achmusic`) and the **mixer** (`Mixer.achmix`). Everything is mixed by the engine's own mixer; Windows only gets the finished sound. Demo: `--sounds-demo`, *File > Load Sounds Demo* (somebody walks over wood, grass and stone into a hall where a fight begins).

### Using it

- **Sound** tab, *Import a File...*: WAV, MP3, FLAC, M4A, WMA, AAC. The file is copied to `Content/Audio` and a sound with it is made.
- **A sound** has layers that play together. A layer has files and picks one of them (never twice the same, random, in order), with chance in volume, pitch and delay.
  - *Chosen by a Word*: the game says a word and that chooses the files: `ground` = Wood, Stone, Grass, Water ...
  - *Curves*: volume, pitch or how muffled it is by a number: `distance`, `speed`, or one of your own (`rpm`).
  - *Most at Once*, *Pause* and *Priority* keep a hundred of them from being heard together.
- **Music** has states with tracks. The first state whose condition (`inFight`, `enemies > 0`) is true plays. It begins at once, on the beat, on the bar or at the end; tracks that both states have go on without a gap. *Go To* tries a change as the game would do it.
- **The mixer** has a strip for each bus with fader and meter, buses that lower others while they sound (voices lower music), and snapshots (*Paused*, *Under Water*). Without the file, the standard mixer is used; it is written with the first save.
- In the scene:
  - **Audio Source** takes a sound or a file.
  - **Sound Zone** (box, ball or everywhere): reverb of the place, ambience, music, snapshot.
  - **Footsteps** plays the sound of steps by what is below: material of the collider, layer of the terrain, water.
  - Library class **FactZone** makes a fact true while somebody is inside: enough to let the music of a fight begin.
- Scripts and graphs: `playSound(asset, volume, word, value)`, `playSoundAt`, `stopSound`, `soundPlaying`, `setSoundValue`, `playMusic`, `setMusic`, `stopMusic`, `musicState`, `mixSnapshot`, `setBusVolume`, `busVolume`, `materialOf`. The music goes into saved games.
- Ctrl+S, Ctrl+Z, Ctrl+Y work in the tab when it was clicked last. Saving the scene saves the sounds too.

### How it works

- Mixer: 48 kHz, blocks of a fixed size, up to 64 voices that are heard; the others only count on and come back at the right place. Each voice: resampling, low pass, place by the angles of the speakers, or for headphones by time and shade between the ears; Doppler, muffled by walls. Buses with low pass and ducking, one reverb (network of delays), a limiter at the end.
- Music is timed in samples on the clock of the mixer, so a change falls exactly on the bar.
- Files are packed to 4 bits per sample (IMA ADPCM) when a game is packaged. Files longer than 12 s are read while they play, from the project or the package, on a thread of their own.
- Who listens is the camera, or the entity with an Audio Listener; a character hears from its head. Without zones, 24 rays say how far the walls are and how closed the place is, and the reverb follows from that.
- The sound card is opened beside the game (it can take 270 ms) and opened again when it was pulled out.

| | |
|---|---|
| 64 heard of 400 voices, with filter and reverb | 38 to 63 ms for a second of sound (4 to 6 % of a core) |
| 300 sources in a scene, with the mixing | 0.40 to 0.67 ms per frame |
| `--sounds-demo` with the sound card | 0.010 ms per frame, 0.26 ms at most; mixer 0.7 % of a core |

### Options

`--sound <file>` opens the tab with a file; `--record-sound file.wav` (editor and game) writes what is heard; `--sound-card` uses the sound card in a `--frames` run without anything to hear; `--make-example-sounds` makes `Content/Audio/Examples` again (arithmetic, no recordings).

### Verified

- Self-test: reading and packing, level, side, pitch, filters, buses, ducking, reverb, limiter; documents; variants, limits, zones, steps by ground; a change of music exact to the sample.
- Editor and packaged game recorded and measured: steps differ by ground, the music of the fight is there from the first bar inside the zone to the bar after leaving it. 9,000 frames of the packaged game at 278 fps with 0 errors of the debug layer.
- The tab by scripted input: new sound, layer, curve, undo, save, music, faders.
- Measured, not listened to: nobody has judged by ear how it sounds yet. Not tried: headphones mode by ear, pulling out a sound card, file dialogs by hand.

### Limits

- One reverb at a time (that of the listener's place). No own effects on buses, no recording inside the editor, no wave editor.
- Packages made before this step must be made again: the format of the sounds in them changed.

### Code

`Audio/Clip` (files, packing, streaming), `Audio/Mixer`, `Audio/Sounds` (documents), `Audio/SpatialAudio` (running), `Audio/SoundCheck.cpp` (self-test), `Editor/SoundPanel.cpp`.

## T25.7 — 2D, split screen and other views

![The Sprites tab, painting a tile map](img/t257_sprites.png)

Sprites and tile maps are cut out along what is opaque and become ordinary meshes, so light, shadows, fog, collision and scripts work on them as on everything else. A game chooses its view per player; two to four players share the screen. Samples, only for trying it: `Content/Scenes/SideView`, `TopDown`, `TwoPlayers` (`--make-example-sprites` writes them again).

### Using it

- **Sprites** tab, *New From Image...*: PNG with transparency. Set frame size, pixels per metre and where the figure stands. Normal map and glow are extra images of the same size.
- **Animations**: make one, click the frames in order (shift: all up to there, right click: takes the last away). A **Sprite** with *By Motion* takes Idle, Walk, Run, Jump, Fall and Swim of its character by these names. Scripts: `playSprite(name, again)`, `spriteFinished()`.
- **Tiles**: choose what is solid (full, slopes, lower half, platform that holds only from above) and the kind of ground for steps. *Edges From Here* declares 4 x 4 frames as one ground whose edges fit themselves to their neighbours while painting, slopes included.
- *Place Tile Map*, then paint in the viewport: left button paints, Shift erases, Ctrl fills a rectangle, Esc ends. Scripts: `tileAt`, `setTile`.
- **Player Camera** (on the entity with the Character Controller): third person, first person, top down, side view; *Flat* shows it without perspective. Distance, room to move before it follows, look ahead, limits of the level.
- **Character Controller**: *Player* 1 to 4 chooses whose pad or keys it follows. Each player with a Player Camera gets a part of the screen. *Moves: Along X And Up* holds it to a plane; Rigid Bodies have the same field. Down and Jump falls through a platform.
- Scripts: `player(number)`, `playerNumber(entity)`, `playerCount()`; keys asked for by a class are those of its player.

### How it works

- The outline of each frame is taken from its pixels (or smoothed), holes included, and cut into triangles; front and back are separate, so it is lit from both sides. Pixel art is sampled so that pixels stay square with one screen pixel of smooth edge. No alpha test, no sorting.
- A tile map is one mesh. Its collision is made from runs of tiles without inner edges, so nothing catches on the seams.
- A flat picture is an ordinary camera with a 5 degree lens from far behind, so every pass works as it is. Fog, haze, shafts of light, probe grids and shadow maps begin where it looks (`RenderView::clear`), not at the lens.
- Each part of a split screen is a full view with its own history. Sounds are heard by the nearest player, effects sleep only when nobody sees them.

### Cost (RTX 4070 laptop, packaged game, 1600 x 900, a validation was running beside it)

| Level | frames per second | graphics busy | longest frame |
|---|---|---|---|
| Side view, 2 tile maps, 1 sprite | 338 / 364 | 2.49 / 2.47 ms | 13.1 / 5.3 ms |
| Two players | 229 / 235 | 3.69 / 3.68 ms | 7.1 / 6.4 ms |

Sprites and maps cost 0.005 ms of CPU per frame here. A level without them and without Player Cameras runs as before.

### Verified

- Self-test: cutting out (random pictures, holes, slivers), sheets, maps, edges, tile collision, input of four players, all four kinds of camera, shares of the screen; walking over tile seams, slope, jump up through a platform and down again, bodies in a plane, a box that holds only from above.
- Editor by scripted input: painting, rectangle, eraser, animation list, running, jumping. Both packages 3,000 frames, 0 errors of the debug layer.
- Not tried: real gamepads, more than two players on screen, large sheets from an artist.

### Limits

- One interface for the whole screen; marks in the world are drawn in the picture where they are seen best.
- A Camera with a priority and *Player* 0 takes the whole screen for all players.
- Grass and other things that end at a distance are measured from the lens: a flat view from far above a large terrain does not show them.
- An animation is a row of frames of one sheet: no skeletons of cut-out pieces.

### Code

`World/Sprites`, `Game/Players`, `Editor/SpritePanel.cpp`, platforms in `Physics/Collide.cpp`, `AirStart()` in `Shaders/World/WorldShared.hlsli`.

## T25.8 — Multiplayer

![The Duel in a packaged game that has joined another one](img/t258_two_games.png)

Several computers play one game over the local network, with an own protocol over UDP (Windows sockets, nothing else). One of them is the server and plays, too; it decides. Up to 16 players. No accounts, no internet services: whoever joins needs the address or finds the game with *Search This Network*.

### Using it

- **Game** tab, *Multiplayer*: *Host*, *Join* an address, *Search This Network*, who plays, how much is sent. *Start a Second Player* opens another window of the Studio that joins. *Delay*, *Uneven* and *Lost* make the connection as bad as wanted. *Only This Computer*: nobody else can reach the game and Windows asks for no permission.
- **Class Settings, Network**: *Shared* (standard: the logic runs at the server, everybody sees the result), *Shared, Logic Everywhere* (`isServer()` tells which computer it is), *Every Computer Its Own* (effects, zones for light, weather and camera). *Sent Within*, *Times per Second*, and *Messages From Others*: the names of the messages other computers may send to it; all others are refused.
- What is shared: every instance of such a class with logic, a body or a character, bodies that are not of a class, and any entity a script changes. All components and class properties are sent when they change; sounds, effects, camera shakes, music, falling, morphs and interfaces that a script asks for are passed on by themselves. An interface shown by a player's character appears at that player's computer.
- **Players**: who joins gets the character with their *Player* number, or a new one of the first player's class at a *PlayerStart* (else beside the first player). Interfaces: `Player.health` is the player at this computer.
- Scripts: `hostGame()`, `joinGame(address)`, `leaveGame()`, `searchGames()`, `foundGames()`, `networkPlayers()`, `networkState()`, `networkError()`, `isServer()`, `isMine()`; `player()` is the one here. Facts go from the server to everybody, except names that begin with `my.`
- Ask for actions (`"Attack"`), not keys: from another computer only keys that belong to an action are known.

### How it works

- **Server decides.** 30 times a second it compares each shared entity with the last look, value by value. Each player gets what changed since that player's last known state, nearest things first, in packets of at most 1,200 bytes. A lost packet is not sent again: the values in it count as unsaid and go out as they are by then. What must arrive (levels, facts, messages) uses a reliable stream on the same packets.
- **The own character does not wait.** Its steps are done at once and sent as numbered commands with their length; the server does exactly the same steps. When its answer differs, the character is put there and the later steps are done again; the jump on screen fades in a tenth of a second.
- **Everybody else** is shown a little in the past, between two known places. How far depends on how evenly packets arrive.
- **Bodies on the ground** fall in their own way on each computer and are drawn to where the server has them.
- **Joining**: a cookie proves the address before anything is kept for it; other games and versions are refused. Pieces of large worlds load on each computer; things in a piece that is not there yet are asked for when it is.
- Levels, saved games and time belong to the server. Its menu does not stop the game while others play.

### Options

`--host`, `--join address`, `--net-port n` (27750), `--net-name x`, `--net-players n`, `--net-rate n`, `--net-local`, `--net-delay ms`, `--net-jitter ms`, `--net-loss %`, `--no-net-prediction`, `--net-log file` (every second where everything is, to compare two computers), `--auto-play` (presses this and that, to try any game without hands). Without `--host`, `--join` or the calls above nothing is opened and nothing is compared.

### Measured (two programs on one RTX 4070 laptop; a validation was running beside them)

| The Duel, packaged, 50 ms and 5 % loss each way | |
|---|---|
| Ping, others shown | 158 ms, 133 ms late |
| Same second of the game, both sides: others | 0.01 to 0.02 m apart on average, 0.2 m at most; health the same but for the moment of a hit |
| Own character against the server at that moment | 0.45 m on average: it is ahead by the time the news takes |
| Walking alone | never put right |
| Fighting (pressing at random) | 318 times in 59 s, 0.11 m on average, 1.5 m at most |
| CPU per frame, server and guest | 0.11 ms and 0.12 ms |
| To one player | 13 KiB/s |
| 400 things that move all the time | 0.15 ms per frame at the server, 194 KiB/s |

### Verified

- Self-test, two whole games in one program with 80 to 120 ms there and back and 5 % loss: joining, walking at once and ending at the same place, wall, moved by the server, logic only at the server, values and movement of a class, a falling body, messages allowed and refused, facts, things made and destroyed, out of reach and back, another level, leaving; 12 times joined with 25 % loss; 476 damaged packets.
- Two packaged games play the Duel (60 and 60, 30 and 87 frames per second), two Studio windows play it, 0 errors of the debug layer.
- Found by these runs and fixed: rounds that arrived before the list of entities were thrown away although the server believed them known (a guest without a character, in one of the first three runs); the guest's health bar showed the server's player; fallen bodies lay up to 2 m apart; attributes recovered twice.
- Not tried: two real computers, more than two players, internet, large worlds in pieces, vehicles, conversations.

### Limits

- Attacks and dodges of the own character start when the server says so, one ping later. Vehicles are not driven ahead either.
- Hits are decided by where things are at the server, not by what the player saw.
- Conversations and cutscene choices are the server's; quests are followed there, the others see their facts.
- Not together with a split screen: one player per computer.
- Packets are not encrypted. For a game among friends in one network, not for the open internet.

### Code

`Net/Link` (packets, stream, bad weather), `Net/NetState` (values, places, movement), `Net/NetGame` (server and guest), `Net/NetCheck.cpp`, `Net/NetServices.h` (what the entity runtime asks), `Script/NativeNet.cpp` (which calls are passed on), `SimPhysics::moveCharacter`, `platform::GivenActions`.

## T25.9 — Things that break

![A brick wall, a stone wall and crates after a few heavy balls, in a packaged game](img/t259_wall.png)

Any closed mesh can be cut into pieces in advance. They hold together until something is stronger than they are.

### Using it

- *Create > Physics > Breakable Wall* and *Breakable Crate*, or *Add Component > Breakable* on anything with a mesh and a Collider. The selected thing shows where it will be cut; the Inspector tells how many pieces it makes.

  ![The cuts of the selected wall](img/t259_cuts.png)
- **Breaks Into** *Chunks* (stone, concrete), *Splinters* (wood, along the longest side), *Bricks*. *Pieces*, *Rough Faces*, *Seed*, *Inside* (material of the new faces) and *Texture Size*.
- **Strength**: damage that knocks one piece off. Less leaves cracks, and blows add up. *From Impacts*: damage for each newton second of what hits it.
- **Without a moving Rigid Body** it stands: it is *Held* below, at the sides, all around or above, and whatever is no longer connected to that falls. *Carries*: how many metres of itself may hang on a place before it gives way, so that a wall on a thin foot comes down. **With one** it falls apart as a whole.
- **Pieces Stay**: seconds until they shrink away, 0 = for good. *Sound* and *Effect* (a class such as *Break Dust*) where something comes off.
- What damages it: impacts, `explode(...)`, every `damage(amount, from, point)` message, so all weapons that work on characters, and scripts: `breakAt(point, damage, radius, push)`, `shatter()`, `brokenShare()`. The logic of the thing, or of what it belongs to, gets `on broken(pieces, point)`.
- A saved game keeps what is broken; pieces that lay about are gone after loading. Multiplayer: the server decides what comes off, everybody sees the same hole.
- Demo: `--breaking-demo [bricks]`.

### How it works

- **Cutting** (`World/Fracture`), on a worker thread when the scene opens: each cell (Voronoi cells, squeezed ones for wood, a brick bond) clips the mesh with its half-spaces and closes every cut with a polygon, so each piece is closed and the volumes add up. Parts that do not touch become pieces of their own. The area that two pieces share is how strong they hold together. The same cuts are shared by all things of the same mesh, size and settings.
- **Breaking** (`World/Breaking`): the whole mesh is drawn and collides until the first piece comes off. Then the pieces take its place, as entities with convex hulls in the usual renderer. A blow weakens the joints near it; what is still connected is looked for once per frame, however many blows there were. A part of several pieces leaves as one body.
- **Weight**: the load of every piece runs through the joints down to where the thing is held (a linear system, solved with conjugate gradients), only after something came off.
- **Those that find their way** (navigation) go around what still stands and through the hole.
- **No long frames**: the meshes and hulls of the pieces are made ahead, and so are their ray tracing structures, 16 in a frame.
- For a second a loose piece slides along its neighbours without friction, or it would jam in its own hole.
- Not more than 600 loose pieces; then the oldest go first.
- Ideas from: Müller, Chentanez, Kim, *Real Time Dynamic Fracture with Volumetric Approximate Convex Decompositions* (SIGGRAPH 2013); talks on destruction in Rainbow Six Siege and Control (GDC). Code is our own.

### Measured (packaged game, 1600 x 900, RTX 4070 laptop, a validation was running beside it)

| Wall of 400 bricks, wall of 70 stones, 6 crates of 24 | |
|---|---|
| Frames per second | 192 to 282 on average |
| GPU | 3.3 to 4.1 ms busy |
| Breaking, CPU | 0.05 to 0.10 ms on average; 9.5 ms once while the level opens |
| Longest frame after the start | 6.6 to 11.9 ms; 52.6 ms before the work above |
| Physics | 1.2 ms on average with 221 bodies and 618 colliders |
| Cutting, in the background | 0.8 to 1.2 s for all of them |

The 50 ms had three reasons: 800 ray tracing structures in one frame (49 ms, now made ahead), one search for connected parts per blow instead of per frame (17 ms), and `Scene::setParent`, which brought every transform of the scene up to date at each call (10 ms); it now does so only when the place in the world is to be kept.

The packaged game now says what its longest frame was spent on ("After the first 120 frames: longest ...").

### Verified

- Self-test: box, wall, mirrored box, ring and hollow box, each in three patterns, 2, 13 and 60 pieces, smooth and rough: closed, same volume, connected, twice the same; cracks that add up, a hole one can shoot through, a wall cut through comes down, save and load, a crate that falls 25 cm and 7 m, the weight of the pieces, a light and a heavy ram, a thin foot, an explosion near and far, a walker that is stopped by the wall and then takes the hole, damage messages at the wall and at a piece, blows where nothing is left.
- Packaged game, `--forward --csm`, two packaged games at 160 ms ping and 5 % loss: same holes on both sides, 0 errors of the debug layer. A run with GPU-based validation is part of `validate.ps1` (`gbv_breaking`).
- **A crash of the physics since T25.1**, found by the guest of a network game: MSVC 14.5x reads a `std::pair` of two indices as one 64-bit number in a loop and then uses all of it as the index. It needed something moved from outside (a platform, a door, a body of another computer) under two bodies that touch. Written differently, with a test that crashes with the old code; the same pattern in the water code was replaced, too.
- Also found and fixed: pieces that had shrunk away were asked for their place by the next blow (a crash); rays hit the whole wall behind a hole in scenes with few colliders; walls without a class were not shared with other computers.

### Limits

- The mesh must be closed for clean pieces; open ones are cut, but their pieces have holes. Characters and cloth cannot break.
- Pieces are not cut again. A piece's collider is a convex hull.
- Loose pieces fall on each computer in their own way: what stands is the same everywhere, rubble is not. Do not build a puzzle on it in a multiplayer game.

### Code

`World/Fracture.cpp`, `World/Breaking.h/.cpp`, `World/BreakingCheck.cpp`, `BreakableComponent`, `EntityRuntime::broke`, `RaytracingWorld` (structures made ahead), `Editor/BreakingDemo.cpp`.

## T25.10 — What a finished game needs

![Four starting points as packaged games](img/t2510_starts.png)
![The menu in two languages, subtitles, the window for a new project](img/t2510_menu.png)

### Using it
- **New project.** *File > New Project...*: a starting point (Third Person, First Person, Top Down, 2D from the Side, Empty), a name, a
  folder. It opens in a Studio window of its own; *Open Project...* takes a `Content/Game.achgame`. A project is a folder with `Content`;
  its saves, copies and reports go to `Saved` in it. A starting point is a folder of `Templates/` with a `Template.json` (what it copies
  from the engine, the scene to open, the HUD), so own ones are made without code.
- **Languages.** The *Languages* tab lists every text a player can see, found in interfaces, stories, scripts, classes, sounds and
  scenes. Type a code (`de`, `pt-BR`), press *New Language*, fill in the fields. *Table for a Translator* writes a CSV, *Read a Table*
  takes it back (commas, semicolons or tabs). The text itself is the key, so nothing has to be prepared; `Open##door` and `Open##shop`
  tell apart what one word cannot. *Play In* sets the language of play mode and of the Interface tab. Files:
  `Content/Languages/<code>.achtext`. A game starts in the language of Windows if it has it.
- **The menu** has pages for picture, sound, controls, general (language, sizes, subtitles, colours, shaking of the camera), load and
  save. Everything is `setting.<name>`, so an own menu shows what it wants: `brightness`, `fullscreen`, `colorVision`,
  `colorVisionStrength`, `subtitles`, `subtitleBack`, `subtitleSize`, `textSize`, `cameraShake`, `language`, `volume.<Bus>`.
  Alt+Enter changes to full screen, too.
- **Subtitles.** *Subtitle* and *Speaker* of a sound show with it, as long as it is heard; `subtitle(text, seconds, speaker)` in scripts
  and graphs. `One. | Two.` are shown one after the other. Look: `Content/Interface/Subtitles.achui`.
- **Crash reports.** A folder per fault in `Saved/Crashes` (games: in the folder of their saves): `report.txt` with what happened, the
  stack, the graphics card and the last 200 lines of the log, and `memory.dmp` for Visual Studio. The last ten stay. Nothing is sent.
- **Copies.** Every 3 minutes the Studio keeps a copy of a scene with changes. If it did not end as it should, the next start offers it.
  Closing with changes asks first.

Scripts: `translated(text)`, `language()`, `setLanguage(code)`, `subtitle(...)`. Command line: Studio `--project <folder>`,
`--new-project <folder> <ThirdPerson|FirstPerson|TopDown|SideView|Empty>`, `--autosave <s>` (0 off), `--language <code>`,
`--brightness`, `--color-vision 0..3`, `--crash-test 1..5`; game `--language`, `--brightness`, `--color-vision`, `--fullscreen`,
`--crash-test`, `--menu-page` (0 picture, 1 controls, 2 load, 3 save, 4 sound, 5 general).

### How it works
- **Letters.** The atlas of a typeface has the Latin letters; others are drawn when a text needs them, from the typefaces Windows has for
  that script, and the atlas grows downwards. Chinese and Japanese break lines between letters.
- **Colours.** On the finished picture and the interface: the deficiency is simulated in linear light (Machado, Oliveira, Fernandes
  2009), and what it hides is added to channels that are seen (Fidaner, Lin, Ozguven 2005). Brightness is a power on top. Both are one
  packed number in a free push constant; 0 skips the code, so the picture and the cost are the old ones.
- **Reports** are written by a thread that waits from the start, because the thread with the fault may have no stack left. Studio and
  player are linked with a `.pdb`, so reports on the developer's computer name functions; a package has none and shows
  `AcheronGame.exe+0x...`, which the `.pdb` of the same build resolves.

### Measured
Third Person as a packaged game, 1600 x 900, three alternating rounds of 1,200 frames, graphics busy, a validation was running beside:

| | off | colours | colours and brightness |
|---|---|---|---|
| ms | 3.308, 3.277, 3.290 | 3.273, 3.220, 3.341 | 3.302, 3.271, 3.353 |

The difference is within the noise.

### Verified
- Self-test: languages (finding, `de-AT` → `de`, damaged files, CSV both ways), settings taken and kept, the language chosen in the menu,
  a translated subtitle that goes away, all five starting points made with every file they name.
- All five were made, opened, packaged and played for 150 frames: 0 validation errors. Pictures looked at: the menu in English and
  German, controls in full screen, subtitles in German, colours for green, brightness 1.6.
- Five kinds of faults (bad address, exception on another thread, endless recursion, abort, fault on another thread): a report each.
- Two deleted blocks, then a fault: the next start offered the copy, opened it with 13 of 15 entities, and the one after offered nothing.

### Limits
- Not from right to left (Arabic, Hebrew), no plural forms, no letters beyond U+FFFF. The Studio itself is in English.
- The German file is a sample made for trying; nobody has proofread it. Names of keys stay in English there.
- A copy holds the scene; open graphs, interfaces, sounds and sprites that were not saved are not in it.
- C++ classes come from the engine's `Game/` folder, not from a project of its own. Scripts and graphs do.
- Full screen covers the monitor at its resolution; there is no list of resolutions, *Render scale* does that.
- Nobody with a colour vision deficiency has tried the colours. The folder dialog and the question at closing were not clicked through.

### Code
`Game/Texts.*`, `Game/NewProject.*`, `Game/GameScreens.*`, `UI/Ui.cpp` (Font), `UI/Interface*.cpp`, `Core/CrashReport.*`,
`Shaders/Gfx/PlayerDisplay.hlsli`, `Platform/AppWindow.*`, `Editor/LanguagePanel.cpp`, `Editor/ProjectPanel.cpp`, `Templates/`.
