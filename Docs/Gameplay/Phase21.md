# Phase 21: gameplay classes

## T21.1 Entity classes, messages and update rates

A **class** describes a kind of thing once: its parts, their values, its own properties, what it does and how often it
updates. Classes inherit from each other. The scene holds **instances**, and an instance stores only what differs from its
class. Changing a class changes every instance, except where an instance had its own value.

![Two doors, one class](img/t211_classes.png) ![The inspector of an instance](img/t211_inspector.png)

### A class file (`.achclass`, JSON)

```json
{ "format": "AcheronClass", "version": 1, "name": "HeavyDoor", "parent": "Classes/Door.achclass",
  "settings": { "logic": "DoorLogic", "updateNear": 25, "updateSleep": 150, "updateInterval": 0 },
  "properties": [ { "name": "openAngle", "type": "Float", "default": 90, "min": 0, "max": 180 },
                  { "name": "handle", "type": "Entity", "default": "node:Panel/Handle" } ],
  "values": { "speed": 0.5 },
  "components": { "Rotator": { "degreesPerSecond": 10 } }, "removed": [ "Light" ],
  "children": [ { "id": "Panel", "components": { "Transform": { "scale": [ 1.8, 2.4, 0.3 ] } } },
                { "id": "Lamp", "class": "Classes/Lamp.achclass", "values": { "power": 3 } } ],
  "removedChildren": [ "Sign" ] }
```

| Key | Meaning |
|---|---|
| `parent` | the class this one inherits from; everything below is the difference from it |
| `abstract` | only a base for others, cannot be placed |
| `settings` | `logic` (name in the `LogicRegistry`), `updateNear`, `updateSleep` (m; 0 = never sleeps), `updateInterval` (s) |
| `properties` | new properties: Bool, Int, Float, Vec3, Color, Rotation, Position, String, Enum, Asset, Entity; `array`, `min`, `max`, `label`, `tooltip` |
| `values` | other values for inherited properties |
| `components`, `removed` | changed fields only; components of the parent this class does without |
| `children`, `removedChildren` | parts by `id`; a part can be an instance of another class |

An instance in a scene file has the same difference keys plus `uuid`, `name`, `class`, and `extra` for entities that were added
to it by hand.

### How it works

- **Resolving** (`ClassLibrary::find`): parent first, then the difference. Component templates are shared between the classes
  that do not change them. The result never changes; a changed file gives a new one. A class inside of itself, a missing parent
  or a broken text is refused with a warning.
- **Properties** are a reflected type made at run time (`reflect::makeDynamicType`, `DynamicObject`), so the inspector, saving
  and comparing are the same code as for components. A derived class keeps the offsets of its parent.
- **References** (`reflect::EntityRef`, a uuid) inside of a class are stored against a template and turned into the instance's
  entities when it is made. The uuid of a part is a hash of the instance's uuid and the part's path, so it is the same after
  every load and needs no space in the file. References inside of a copied tree now point into the copy, also for plain entities.
- **Changing a class** (`setClassJson`, `refresh`): field by field, a value that equals the old class value takes the new one;
  everything else stays. Entities keep their ids, so references and running logic survive.
- **Missing class**: the instance keeps its saved text, is written back unchanged and comes back when the class does.
- `Scene::findByUuid` is a hash lookup now (it searched every entity).

### Messages

`declareMessage(name, order)`, `send(from, to, type, {up to four values}, delay)`, `listen(type, order, fn)`. All messages of a
frame are sorted by the order of their type, then by when they were sent. Systems that listen hear a message before its receiver.
Answers sent while messages are delivered arrive in the same frame, up to 8 rounds; the rest follows in the next frame.

### Update rates

Every frame up to `updateNear` metres from the nearest viewer, then every 2nd, 4th, 8th, 16th and 32nd frame, one step slower
outside of the picture, asleep beyond `updateSleep`. Each rate has as many lists as frames in its period and one is walked per
frame, so the work is spread evenly (self-test: 1000 entities, 209 to 238 per frame). Sleepers are looked at every 64 frames. A
message wakes its receiver for at least a second. `update` gets the time since its own last call.

The idea of a shared class resource with light entities, ordered messages and rates by distance is public knowledge about large
open-world engines; the code is our own.

### Cost

`--entity-bench 10000 --frames 300` (one entity every 10 m, each turns itself), mean over 270 frames, one run each:

| | updated per frame | asleep | CPU |
|---|---|---|---|
| update rates on | 89 | 9291 | **0.052 ms** (goal 0.3 ms) |
| `--no-update-rates` | 10000 | 0 | 1.662 ms |

No GPU cost. A scene without classes: one comparison per frame.

### Switches

Editor: *Render Settings > Entity Update Rates*. Editor and game: `--no-update-rates`. Editor: `--entity-bench N`.
Summary line: `Entities: ...`.

### Code

`Engine/Include/Acheron/Entity/EntityClass.h` (classes, library), `EntityRuntime.h` (logic, messages, rates),
`EntityCheck.h` (self-test, bench); `Reflect.h` (arrays, `EntityRef`, run-time types); `Scene.cpp` (instances in scene files);
`AssetCooker.cpp` (`PakEntryKind::EntityClass`).

### Verification

- 16 checks in `--selftest`: three-level chain, nested classes, references, save/load with changed, added and removed parts,
  class changes in place, copies, a class made from an instance, a missing class, loops, message order, delays, waking, spreading.
- Class files from disk, inspector and packaged game looked at: 0 debug-layer errors.

### Limits and next

- Logic is C++ for now; scripts and own C++ modules come with T21.3, graphs with T21.4.
- A new entity makes the runtime look through all instances once. Thousands of spawns in one frame are fine, a few spawns
  in every frame with 100,000 instances would need a list of new entities instead.
- Prefabs stay as they are. New content should use classes.

## T21.2 The class editor

A class is edited as an instance of it on a small **stage**: a scene of its own with light and floor. Outliner, inspector, gizmos,
undo and Play are the ones designers know; saving writes only what differs from the parent class.

![A class on the stage](img/t212_stage.png)

**Making a class.** *Content Browser > Classes > New Class*, or right-click an entity in the Outliner > *Make Class...* (the entity
becomes the first instance), or right-click a class > *New Child Class*. Files go to `Content/Classes` in the project folder and
are read from there when the Studio starts.

**Placing.** Drag a class into the viewport, or right-click > *Place in Scene*.

**Editing.** Double-click a class, or *Edit Class* on an instance. *Save Class* (Ctrl+S), *Done* (save and back), *Discard*.
Everything created on the stage becomes a part of the class; light and floor do not. *Class Settings* holds logic and update
distances, *Properties of this Class* adds, renames, retypes and removes properties. The value shown for a property is its default.

**What comes from where.** In the inspector, an orange bar marks a value that differs from the class: click it, or right-click the
value, to take the class's value again. A green bar marks a component the class does not have. No bar: inherited.

**How it works.** The stage holds an instance of a hidden class (`edit://...`, `ClassDraft`) that only has the head of the real
one: parent, settings, properties. So "differs from the class" on the stage means "differs from the parent", and saving is the
same code that saves an instance. The open scene is put aside as a whole, with its undo history, terrain edits and cameras.
Undo steps on the stage also hold the head. New parts keep their id through undo and renaming, so instances find them again.
Files are written next to the old one and then swapped, so a crash while saving cannot damage a class.

**CLI:** `--edit-class Content/Classes/Door.achclass`, `--window-size w,h` (for pictures of the whole Studio with `--frames`).
**Code:** `Editor/ClassEditor.cpp`, `ClassDraft` in `EntityClass.h`. **Cost:** none in the game; the inspector of an instance
compares the shown fields with the class.

**Verification.** 9 more checks in `--selftest`; five of them run the editor's own functions: class from an entity, child class,
stage edits with undo and redo, saving into instances of the class and of its child, discarding. Pictures looked at. Popups and
dragging were not clicked through by hand.

**Limits.** Saving a class is not an undo step of the scene. Classes cannot be renamed or deleted in the Studio yet, since scenes
refer to them by file path. A class shows as an icon, not as a picture.

**Fixed on the way:** the self-test of the job system counted with a plain number from several threads and failed now and then
("a loop waited for busy workers"); the job system itself was right.

## T21.3 Own classes in script and in C++

The logic of a class is a script (`.achscript`) or a C++ class from the game module. Both see the same things: properties of the
class, messages, timers, parts, components. A class runs the logic of its parents first and its own on top of it, and the two
kinds can be mixed: a script below C++ and C++ below a script.

![The Logic section of a class with an error in its script](img/t213_logic.png)

**In the Studio:** open a class; under *Class Settings*, **New Script** writes `Content/Classes/<Name>.achscript` and
**New C++ Class** writes `Game/<Name>.cpp`, each with a small working example; **Open Code** opens it, **Build C++** builds the
module. Saved scripts and new modules are used at once, also while playing: entities keep their variables. An error is shown
under the logic with its line, and the last version that worked goes on.

**Examples:** `Content/Classes/Library/Door` (`Door.achscript`) and `Content/Classes/Examples/CppDoor` (`Game/Door.cpp`) are the same
door, both made from `Interactable`.

### The script language

```
property seconds : Float = 0.8 (min 0.05, max 10, tooltip "How long it takes to open")
var open = false

on interact(from) {              // a message; also: start, stop, update(dt), collision(other, speed)
    open = !open
    wait 0.5                     // only this handler waits
    Leaf.Transform.rotation = vec3(0, open ? 90 : 0, 0)
    send from.doorMoved(open) after 1
}
every 2 s { ... }                // inside a handler; break ends it
fn isOpen() { return open }      // other scripts call door.isOpen()
```

| | |
|---|---|
| Properties | `property name : Type = default (min, max, label, tooltip)`; Bool, Int, Float, Vec3, Color, Rotation, Position, String, Entity, `Enum(A, B)`, `Asset(Kind)`; `Type[]` for a list |
| Handlers | `on message(args)` runs after that of the parent class; `override on` replaces it, `super(args)` calls it |
| Functions | `fn name(args)`; a later class replaces the function of an earlier one, `super.name()` calls that |
| Time | `wait seconds` (the unit `s` may follow), `wait` (one frame), `wait until condition`, `after s { }`, `every s { }` |
| Messages | `send target.message(args) after s`; `send message(args)` goes to those who listen |
| Statements | `var`, `if`/`else`, `while`, `for (x in list or number)`, `break`, `continue`, `return`, `a ? b : c`, `+= -= *= /=` |
| Names | the class's properties and variables, its parts by name (`Leaf`), components and their fields (`Transform.position.y`), `self`, `sender` |

A `var` inside braces ends with them. Names are checked when the script is compiled, together with the class it belongs to;
`f(a, b)` and `a.f(b)` are the same, and functions about an entity mean `self` when none is given. The table in
`ScriptNatives.cpp` lists every function with a line of help. Classes are found by name or path; by name, `isA` and `findAll`
accept every class of that name. Component scripts from before (`ScriptComponent`) run on the same machine with their old rules.

**Limits:** 64 calls deep, 1,000,000 loop turns and calls per run, 1024 waiting handlers per entity. Reaching one, or any other error, stops
that handler and is logged once per line.

### C++ in the game module

Every `.cpp` in `Game/` becomes `GameModule.dll`. `ACHERON_LOGIC(Type, "Name", .field(...))` registers a class: visible fields are
properties, `.hidden()` fields are state that survives a reload. The Studio loads a copy of the DLL, so it can be built while
the Studio runs. Building the example took 4.9 s from a changed line to the finished DLL.

The module links the engine library itself. What may exist only once (type registry, logic registry, log, component numbers) is
handed over when it is loaded; component numbers therefore come from the type's name now, not from the order of first use. The
functions of `EntityRuntime` that logic calls are virtual and run in the program. A module built with another compiler or
against another engine version is refused with a message; the check compares the compiler version and the sizes of the main types,
so **rebuild the module after every engine change**, even if it is still accepted. Old versions stay in memory until the program
ends. Fields that are not registered start anew after a reload.

### How it works

Source → syntax tree → register bytecode (8 bytes per instruction). All scripts of a class and its parents are compiled as one
program; properties, parts and component fields become numbers or pointers to the reflected field, so nothing is looked up by
name while running, except on entities of another class. A handler that waits keeps its registers in a *fiber*; an entity whose handlers all
wait is not updated at all until the next one is due. When a script changes, the new program takes over variables by name, and
handlers that were waiting end. In the class editor the stage tells the compiler which parts the class has at the moment.

### Cost

`--script-bench 1000`: 1,000 entities, a script with `update` in each, none asleep, 27 instructions per call on average:
**0.33–0.34 ms** per frame for the whole entity update (two runs, goal 1 ms). A loop of 1,000,000 turns takes about 4 ms.

### Code, checks, limits

`Engine/Source/Script`: `ScriptParser`, `ScriptCompiler`, `ScriptVm`, `ScriptNatives`, `ScriptLogic` (scripts as class logic),
`ScriptRuntime` (component scripts). `Engine/*/Entity/GameModule.*`, `ModuleEntry.cpp`, `Tools/build_game.bat`.
Switches: a class without logic costs nothing; there is no global switch.

`--selftest` covers the language, limits and error lines, inheritance in both directions, override and super, waiting, reloading,
parts of a class being edited, and the module: the same door in C++ under a script and over one, exchanged while it moves. Also
run: both doors opened by a third script in the Studio and in a packaged game (0 debug-layer errors), and the module rebuilt with
a new field while the Studio was playing. The buttons were not clicked by hand; their functions run in other ways, except
opening the external editor.

No completion in an editor, and no debugger for text; graphs have one (T21.4).

## T21.4: The visual logic graph

A class can have a graph of nodes (`.achgraph`) in every place that takes a script: **Class Settings > Logic > New Graph**. A graph
becomes the same syntax tree as text and is compiled to the same bytecode, so inheritance, messages, reloading while the game runs
and packages work as for scripts, and a class can have a graph on top of a parent with a script or the other way round.

![Values on the wires of a new graph](img/t214_values.png)

**Technique.** `graphToScript` (`Engine/Source/Script/LogicGraph.cpp`) turns the flow into nested blocks. Where the ways of a Branch meet
again is found with post-dominators (the standard compiler analysis); what cannot be nested is reported with its node. Value nodes
have no place in the flow: they are worked out where they are used, each time. **Keep** works a value out once and holds it. Results of
calls that act are held by themselves. The JSON file names wires by node number and pin name.

**The tab "Logic Graph"** (bottom dock; *Larger* gives it the window, with the game next to it):

| | |
|---|---|
| Add a node | right-click, *Add Node*, or let go of a wire over an empty place; type a part of the name, Enter |
| What there is | events, flow, time, messages, operators, the graph's variables and functions, the class's properties and parts, every script function, every field of every component |
| Move about | right or middle drag, wheel; F shows the selection or everything |
| Wires | drag from pin to pin; pull at the end of a value wire to take it off; right-click a pin to cut |
| Edit | Shift+click, box, Delete, Ctrl+C/X/V/D/A, Ctrl+Z/Y (the graph has its own undo), Ctrl+S |
| Look | while playing: nodes that just ran and wires in use are lit, with the last values; the selected entity is watched, else the first that has this graph |
| Stop | F9 or *Stop here* sets a breakpoint; *Continue* F5, *Step* F10 |

An edit is in use at once, also while playing. With a mistake in the graph itself (a circle, a missing value) the last good version stays in use; an unknown name
stops the logic of the class until it is right, as in a script. Either way the node is marked.
Breakpoints stop before the node. In a function that has to give its result at once (called from C++, or inside of an expression) the
game stops behind the event instead; the panel says which.

![A breakpoint in the door](img/t214_breakpoint.png)

**Cost.** Watching and stopping need two extra instructions, which are only compiled in while the Studio is used by hand. Games, benchmarks (`--frames`) and
`--no-graph-debug` have none of them. `Examples/GraphDoor` is the library's door as a graph: 200 doors that open and close for
3 s take 657,200 instructions as text and 657,200 as a graph; 7.1 to 8.5 ms and 7.3 to 8.6 ms over six runs, no difference beyond the noise.

**CLI:** `--open-graph <path>`, `--break-at <node>` (in that graph), `--no-graph-debug`, and `--ui "<steps>"`, which plays mouse and
keyboard from a line of text (`Editor/UiScript.h`), for tests of any tool: exit code 4 when a label is not found.

**Code:** `Script/LogicGraph.h/.cpp` (model, pins, compiler), `ScriptVm.cpp` (`Op::Node`, `Op::Watch`, `stopsAt`), `ScriptLogic.cpp`
(`graphTrace`), `Editor/LogicGraphPanel.*`, `Editor/UiScript.*`, self-test `Script/GraphCheck.cpp`.

**Verified.** Self-test: saving and loading, one graph with every way of the flow, results used behind their block, eleven kinds of mistakes,
a node for every function, the door's angle in every frame against the script door, breakpoint, step and values. In the Studio with `--ui`:
new graph from the class editor, adding and joining nodes, typing a value, saving (the file differs by that node and wire only), delete, undo,
breakpoint, continue, step. The gameplay scene with a graph door packaged: 0 errors in 300 frames. Validation row `dbg_graph`.

**Limits.** One graph is shown at a time. The panel shows a class's properties but adds them in the class editor. Text cannot be
turned into a graph. Editing a graph that waits inside of an event starts its logic anew. Copying between graphs works inside of one Studio only.

## T21.5: Predefined classes

`Content/Classes/Library`: ordinary class and script files. Place one from the content browser, or make your own class from it and
change what you need. `Content/Scenes/Gameplay.achscene` has most of them in one place.

![The gameplay scene in a packaged game: Player, Npc, crates, a locked door, its key, lever and lift](img/t215_library.png)

| Class | What it does | Properties and messages |
|---|---|---|
| Interactable (abstract) | something a player can use | Prompt, Reach, Enabled; gets `interact(from)`; levers and triggers send it `activate(on)` |
| Door | part `Leaf` turns | Open Angle, Seconds, Close After, Key (an item), Sound; sends `moved(on)`, `locked(from)` |
| Lever | sends `activate(on)` to its targets | Targets, On at the Start, Only Once |
| Chest | opens once, puts an instance above itself | Contents (a class), Seconds |
| Trigger | targets on while somebody is inside | Targets, Only the Player, Only Once; a child class replaces `entered` and `left` |
| Checkpoint | the player comes back here | sends `checkpoint(place)` |
| CameraZone | the view of its part `View` | Priority, Look at the Player; angle and blend time are on the camera |
| LightZone | fades its part `Lamp` | Intensity, Fade |
| WeatherZone | other weather inside | Weather |
| Pickup | collected by touch | Item, Amount, Returns After, Sound; sends `pickedUp(item, amount)` |
| MovingPlatform | to and fro, carries who stands on it | Travel, Seconds One Way, Pause, Runs at the Start |
| Spawner | makes instances around itself | Class, Count, At Once, Interval, Radius, Runs at the Start |
| Weapon | fires from its part `Muzzle` | Projectile, Shots per Second, Spread, Sound; `fire(from)`, `activate(on)` |
| Projectile | flies and hits | Speed, Drop, Damage, Lives, Owner; sends `damage(amount, from, point)` |
| Destructible, Debris | breaks into pieces that vanish | Health, Breaks at Impact, Pieces, Piece Class, Force, Sound |
| Character, FurredCharacter (abstract) | `goTo(target, speed, near)`; the second has the hero's body and movement | |
| Player | uses the closest thing in front (E), carries items, respawns | Use Key, Fall Depth; its cape is a part like any other |
| Npc | strolls around its place, looks at the player | Walk Speed, Radius, Rest, Notices the Player |
| Creature | follows the player at a distance | Walk Speed, Run Speed, Sight, Keeps Away |

### New for every class and script

- **Volumes:** a collider marked as trigger sends `enter(other)` and `leave(other)` to the nearest entity above it that has logic. Any
  message to a part without logic climbs the same way, so `damage` on a crate's part reaches the crate.
- **Cameras in the game:** `GameCamera` shows the primary camera with the highest *Priority* and blends to it in its *Blend Seconds*;
  without one, the player's own view.
- **Script functions:** `trace(from, direction, length)`, `move`, `jump`, `isGrounded`, `teleport`, `player()`, `isPlayer(entity)`,
  `environment()`, `vectorTo(point or entity)`, `worldRot()`, `instance()`.
- **Create menu:** *Player* (it was "Hero") and *Class...*. The creature's mesh, skin and skeleton are made when a class first asks for them.

### Physics

The library needed more than the solver could do. Changed for every scene:

- Colliders of child entities are placed by their world transform (they used the local one), and rays pass through trigger volumes.
- Characters are carried and turned by what they stand on.
- Boxes touch in up to 8 points instead of one. Impulses are clamped by their sum and start from those of the last step
  (E. Catto, *Fast and Simple Physics using Sequential Impulses*, GDC 2006). What takes bodies out of each other also turns them and
  adds no energy. A stack of crates used to fall over.
- Bodies that touch fall asleep together. They wake when something awake touches them, when a velocity or force is set, or when a
  collider beside them moves or disappears. Before, a body lying on a static collider was woken every step.

Cost (self-test log, one CPU thread, other work running on the machine): 500 crates in 125 stacks on 1,000 static colliders take about
3 ms per step while they settle (2,542 contact points) and 0.44 ms once all are asleep. The old solver was not timed on this
scene. The sweep still visits every collider each step; large worlds will want a separate static tree.

### Checks

`--selftest`: every library class compiles; the table above played with real physics steps, except WeatherZone, which is only
compiled; six stacked crates stand still, fall when the lowest is taken away, and 125 stacks fall asleep. The gameplay scene ran
240 frames in the Studio and as a packaged game with the debug layer (0 errors), and both pictures were looked at.
The hero demo is made from the class `Player` now: same picture as before (RMSE 0.061, no pixel off by more than 12 of 255).

### Not done

- The combat demo is still its own code (`Editor/CombatDemo.cpp`): it is a fixed film for looking at effects. The fight made of classes is `Content/Scenes/Duel.achscene` (T21.6).
- The creature demo stays as it is: it is a stage for looking at fur and skin, and its creature walks on the spot.
- Nobody has played the scene with keyboard and mouse yet; the checks send the messages themselves.
- Player, Npc and Creature share one body, because it is the only character in the engine so far.

## T21.6: Health, damage and combat

Everything a fight needs, as parts any class can use. `Content/Scenes/Duel.achscene` puts them together: a player and an opponent
with staffs, made only of components, animation events and three short scripts.

![A swing with its step, a slam, a blow while winding up, both blows landing](img/t216_duel.png)

**Controls** (`PlayerFighter`): left mouse, J or X swing (again for the next blow) · K, middle mouse or Y slam · Alt, C or B dodge in the
direction of the keys or stick · Q, Tab or right stick click look at an opponent · Space or A jump · Shift or left stick click run.

### Parts

| Component | What it does |
|---|---|
| Attach to Bone | an entity follows a bone of the character above it; the other hand can hold on to it (IK, lets go when it is out of reach). With a RigidBody it is dropped, without it is back in the hand |
| Hit Volume | a capsule on a weapon or a limb. Active while the window of the character's action is open (or always), swept from frame to frame, hits each target once per action. Sends `hit(target, point, bone, direction)` to the logic above it; the target is `nil` for the ground |
| Hurt Body | the character is hit on its limbs (capsules from the skin weights, so `bone` is known). Without it: its controller capsule |
| Attributes | a list like `health 100; stamina 60 +20 after 0.8` (most, per second, seconds of rest). Sends `attributeEmpty(name)` once |

**Effects** change an attribute for a time: per second (poison, healing), added, multiplied. An effect without an attribute is a mark
(`"untouchable"` while dodging). The end sends `effectEnded(name)`.

**Actions and stances** play on top of what the character does (`AnimLayer`): from one bone downwards or the whole body, blended in and
out; a new one covers the old one before that goes. The legs keep walking while the arms strike.

**Attack windows** are events in the clip: `hit_start` and `hit_end` (another name is possible). They are computed from the time of the
action, so an attack that is cut short closes its window by itself, and a slow frame cannot jump over it.
All events of actions reach scripts as `animEvent(name, value)`, once per character.

**Reactions:** `hitStop(seconds)` freezes both for a moment; `jolt(bone, direction, degrees)` pushes the body out of its pose, a spring brings it back. With a Ragdoll component: `pushBody`, `fallDown`, `standUp` ([Phase 23](Phase23.md), T23.4).

### New for scripts and graphs

`playAction(clip, rate, from bone, fade in, stays)`, `stopAction`, `actionTime`, `setStance`, `dash(way, seconds)`, `face(target)`, `root(on)`,
`hitStop`, `jolt`, `attribute`, `attributeMost`, `changeAttribute`, `addEffect`, `removeEffect`, `hasEffect`, `lockCamera(entity)`, `wishDirection()`,
`stick("left" or "right")`. `keyDown` and `keyPressed` know mouse and gamepad buttons, several at once: `"MouseLeft|J|PadX"`.

**Gamepad:** XInput, loaded from Windows when it is there. Left stick walks, right stick looks, in the Studio and in the game.

### Classes

| Class | What it does |
|---|---|
| Fighter (abstract) | attacks in a row, slam, dodge, being hit, falling, dropping its staff; `attack(kind)`, `dodge(way)`, `setTarget(entity)`; gets `struck(by, amount, point, direction)`, `damage(...)`, `revive()`; sends `died(self)` |
| PlayerFighter | asks the player. To open doors with it too, make a child class with the logic `Player.achscript` |
| Duelist | asks its own head: comes closer, circles, attacks, follows up, dodges some attacks. Sight, Reach, Pause, Courage, Caution |
| Staff, HitEffect | the weapon with its trail; sparks, dust and a flash |

The moves (`World/FighterClips.cpp`) are written down as the path of the staff and the turn of the back; arms and hands follow by IK and are
baked into ordinary clips. They are placeholders for real animations, which work the same way once they carry the events.

### Walking and physics

A character that faces something walks sideways and backwards: its steps turn with the way it goes, its hips by about half of that.
Characters push each other apart. Nothing of this runs while `face` is not used, and the hero demo looks as before.

### Cost

One thread, self-test log: 100 swinging weapons among 100 characters 0.094 ms a frame, their attributes 0.003 ms. Closed volumes only remember
where they were. The duel in a packaged game at its default size: 129 fps, GPU 5.9 ms with the debug layer on (one run, no A/B). There is no switch: without these
components nothing runs.

### Checks

`--selftest`: attributes, effects and their messages; windows also when a frame jumps over them; events exactly once; a rod that jumps
across a character in one step hits it once; every move swings its staff far enough and not faster than 40 m/s.
`dbg_duel` in `validate.ps1`: 690 frames with keys and gamepad buttons. A fight of 25 s was logged and looked at: 6 of the player's blows landed (4 swings, 2 slams),
the opponent hit back five times, dodged, ran out of stamina and fell. Pictures of the other demos: no change in the 3D view.

### Limits and next

- Played with scripted keys and a scripted gamepad only. Nobody has held a real one yet.
- No blocking or parrying. Health bars are interfaces since T24.4 ([Phase 24](Phase24.md)).
- A dodge is a fast step without its own animation. The arm below a fallen body sinks a little into the ground (ragdolls: T23.4).
- A window belongs to the action, not to a hand: two weapons need two window names.
- An opponent walks straight towards the player and does not find a way around walls (T24.1).

## T21.7: Input actions, facts, saved games and the rules of a level

![Facts in the Game panel](img/t217_facts.png) ![The player changes the keys](img/t217_controls.png)

The project has one file of its own, `Content/Game.achgame`: name, version, input actions, facts, levels. The **Game** tab of the Studio edits it
and writes it at once. A package takes it along.

### Input actions

Scripts ask for what the player does, not for a key: `keyPressed("Interact")`, `keyDown("Sprint")`, `axis("Move")`. An action has up to four keys,
mouse or gamepad buttons; one marked as a stick has keys for four directions and a gamepad stick. `actionLabel("Interact")` gives the name of
the key to show, for the device that was used last. Lists of keys as in T21.6 (`"MouseLeft|J|PadX"`) still work.

In the packaged game the player changes keys in the menu (Esc, **Controls**). Only what differs from the project is stored, in `controls.json`, so a new
version of the game can bring new actions and new standard keys.

### Facts

Small named values that the whole game remembers: `quest.bridge.done`, `coins`. `setFact`, `addFact`, `fact(name, otherwise)`, `hasFact`; after
`watchFact("quest.*")` a script gets `factChanged(name, value)`. Values are yes/no, numbers or text. Facts come along into the next level and
into saved games. Names that begin with `temp.` are not saved. Quests, dialogue and scenes (T24.3) are meant to build on them.

### Saved games

`saveGame(slot, note)`, `loadGame(slot)`, `hasSave(slot)`; `loadLevel(path)`, `restartLevel()`, `currentLevel()`, `quitGame()`. F5 and F9 save and load
quickly, the menu has eight places. "The Player May Save" in the Game panel turns the player's own saving off. Whoever asked for a save gets
`gameSaved(slot, worked)`; after loading, everyone who called `listen("gameLoaded")` gets `gameLoaded(slot, version)`.

A save holds the **difference** between the level as it was made and as it is now, never a copy of the level:

- entities that are new, gone or changed, down to the single field, found by their ids and not by their place in a list;
- the running state of components: velocity of bodies and characters, health and effects, animation times, what a platform swings around;
- of each script its variables, its random numbers, and every handler that waits, in the middle of a loop too. A door that was half open goes on closing;
- messages that are still on their way, facts, the time played, and how other levels were left.

**An older save in a newer game.** What the player did stays, everything else comes from the new level: entities added later are there, removed
ones are not, changed values hold unless the player had changed the same one. If a script was changed, its variables are kept by name but its waits
cannot be: the lines they stood in may no longer exist. Then `on interrupted()` runs so that it can begin its loops again; a script without this
handler gets `start` again. The same applies to classes in C++ (`save`, `load`, `interrupted`).

![A save of version 1 opened in version 2, which has a new tower](img/t217_old_save.png)

**The file.** One line with format, version, slot, note, level, time and checksum, then the state as JSON. It is written under another name first and then
exchanged; the save before it stays as `.bak`. A damaged file is noticed and the backup is opened. A save made by a newer engine is refused with a
message. Folder: `Saved Games\<name of the game>` of the Windows user; `--save-dir` for tests.

### Classes

| Class | What it does |
|---|---|
| GameMode | the rules of a level, one per level: brings the player in at a PlayerStart, brings it back after a death (or loads the last save), saves at checkpoints and every few minutes. A child class replaces `spawnPlayer()` or `playerDied(who)` |
| PlayerStart | where the player begins, and which way it looks |

Checkpoint now sends `checkpointReached(who)`. PlayerFighter comes back to the last checkpoint too; before, checkpoints ignored it and it never heard that it died.

`listen("name")` is new: messages sent without a target (`send died(self)`) reach every script that listens. Before, only C++ could.

### Cost

12,000 entities, 1,000 of them doors with logic (self-test, other builds running at the same time): 8 ms in the frame that saves, about 85 ms in the
background, 150 KiB, 28 ms to load. The part within the frame was 68 ms on one thread and is now shared by all of them. The scene Gameplay: 0.4 ms in the
Studio, 2 to 3 ms in the packaged game, 8.5 KiB; loaded in 1 to 6 ms. Without a save nothing runs.

### Switches and options

Nothing changes in the picture, so there is no A/B switch. `--save-dir <folder>`, `--load-save <slot>` (Studio and game); in the game also
`--save-game <slot>` (with `--frames`: ten frames before the end) and `--menu-page 0..3`. The summary has a line `Game: ...`.

### Code

`Platform/InputMap` (actions), `Game/Facts`, `Game/SaveGame` (differences, files, components), `Game/GameSession` (levels, saving, loading; used by the Studio
and the game alike), `Game/GameProject`, `Script/ScriptSave.cpp`, `Editor/GamePanel.cpp`, `Game/GameScreens` (since T24.4).

### Checks

`--selftest` (`Game/GameCheck.cpp`): 4,000 random documents and their differences; damaged, cut and newer files; a level is saved while a door
swings, a crate falls and scripts wait, and is loaded elsewhere: both must have the same state 80 frames later. Then the same save with a changed script and
a changed level; leaving a level and coming back; GameMode with a death and a checkpoint. Taking out one part (what a platform swings around) makes it fail.
`validate.ps1`: `packaged_save`, `packaged_load`. By hand: a packaged game saved and quit, a new process went on from there, and a
package with another version, another level and one more fact opened the same save (picture above).

### Limits and next

- Collecting happens within one frame. Levels with far more than 12,000 entities will need it spread over several.
- Old `ScriptComponent` scripts (not classes) begin anew after loading. Cloth, particles and sounds that were playing do too.
- Only facts and the player's own choices come along into another level, not the player's health or items. A game that wants this keeps it in facts.
- Changes in the Game panel cannot be undone with Ctrl+Z.
- Changing keys in the menu was only looked at, not tried by a person with a real gamepad.
