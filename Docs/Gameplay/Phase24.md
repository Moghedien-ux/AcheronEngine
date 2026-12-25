# Phase 24: world, AI and stories

## T24.1 Navigation

Give an entity a **Nav Agent** and a goal, and it walks there: around walls, up stairs, over jumps and ladders, through doors that open, past other people. The walkable ground is worked out in the background, only around agents, from the terrain and the colliders of the scene. Nothing has to be baked, and what moves is looked at again. All of it is written from scratch.

![Walkable ground at a door of the demo](img/t24_1_nav.png)

*`--nav-demo`: green = polygons, yellow = ways between tiles; the door stands open. The path of the selected walker is drawn in cyan.*

### Using it

| Component | Fields |
|---|---|
| **Nav Agent** | speed, radius (room among other agents), acceleration, *Stops at*, goal, state, avoidance |
| **Nav Link** | jump, ladder or door between two points; cost in seconds, *Waits First* (while the door opens), both ways |
| **Nav Area** | a box that is costly (a metre counts as so many) or closed |

- An agent with a Character Controller walks with physics, one without is moved directly.
- Scripts and graphs: `moveTo(point)`, `stopMoving()`, `isMoving()`, `reachable(point)`, `pathDistance()`. Messages: `onArrived`, `onPathFailed`, and `onNavLink` to the agent and to the link (a door opens itself on it).
- *Render Settings*: **Navigation** (off = no ground, no paths, agents stand; CLI `--no-navigation`, editor and game) and **Show Walkable Ground**. `--nav-demo` loads 100 characters that cross 1 km.
- `Navigation::settings()`: size of an agent (0.4 m radius, 1.8 m high), highest step, steepest slope, cell size (0.2 m), streaming radius, budgets.

### How it works

**Ground.** Tiles of 32 m around agents, least recently used ones go first. A job turns terrain and colliders into columns of up to 8 floors (as Recast does), keeps the places with head room, and takes away everything nearer to a wall or a drop than the agent's radius. A strip of the neighbouring tiles is rasterised too, so the clearance is right at a border. What is thinner than a cell still counts as a wall. Cells on one plane become rectangles, their common edges portals. A tile is built again only when something in it changed.

**What moves.** A body on the move is not part of the ground: agents steer around it. After 18 frames at rest it is, and its tiles are built again. So a rolling crate costs nothing, and a door that has closed makes a detour.

**Paths.** A* over the polygons finds out whether there is a way and about how long it is, and a funnel (Mononen) pulls it tight. A* guesses where a polygon is entered, so it can choose the wrong side of a building. A second search over what a corner can see (Cui, Harabor, Grastien: *Compromise-free Pathfinding on a Navigation Mesh*, 2017) then finds the shortest way, if there is a shorter one. The second search covers open ground only: ways over links and through costly areas stay as A* found them. Searches run a few steps per frame. Without a way the agent walks as near as it gets, tries again a few times, then fails.

**Walking.** Avoidance is ORCA (van den Berg et al., 2011) with walls as hard limits. In a stream of people coming the other way everybody keeps a little to the right. Whoever cannot get on asks for a new path. Whoever finds its place taken has arrived. An agent never leaves the ground.

### Cost (main thread, `Navigation::update`; other builds were running)

| Scene | Average |
|---|---|
| `--nav-demo`, 20,000 frames: 100 characters cross 1 km, 4,689 tiles built on the way (goal: 0.5 ms) | **0.12 ms** |
| the same, first 3,350 frames, everybody walking | 0.22 ms |
| 10,000 colliders, 100 agents (self-test) | 0.15–0.26 ms, single frames to 1.4 ms |

A tile takes 1.5 ms on a job thread (3.6 ms at most). A path in a scene with 40 buildings takes 0.02 ms.

### Verification

`--selftest`, checks named T24.1:

- Avoidance: 4,000 random meetings, no chosen velocity leads into the other one, no safe course is changed.
- Ground: over and under a bridge, up stairs, not up 60 degrees; thin and turned walls; a wall just behind a tile border; ten gaps of 1 m, all open.
- Change: a door closes (43 m become 56 m), a crate rolls through a hall and stops, a moved wall rebuilds exactly its tiles, every portal has two sides.
- Paths: 1,000 random ones stay on the ground, the worst is 2.2 % longer than the shortest way for somebody one cell thicker.
- Links and areas, a goal inside a wall, no way at all, a child of another entity, a tree in the way, a goal that moves, a box that comes towards the agent.
- Crowds: 16 gather around one goal, 20 against 20 get through a gap of 4 m in 46 s and come no nearer than 0.79 m, 20 in a corridor stay on the ground.
- A large terrain whose tiles are not there yet.

By hand: all 100 characters of the demo arrive; with half of them on Character Controllers in play mode both halves get equally far. **Not tried:** a level made by a designer, and navigation in a packaged game beyond the general validation run.

### Limits

- One size of agent for the ground. Large creatures need a second set of tiles.
- Physics has no mesh collider, so a mesh without a box, sphere or capsule is not seen.
- Curved walls make steps of 0.2 m, and many small polygons.
- Water is not known: put a Nav Area there.
- A jump is an arc that the agent is moved along; there is no animation for it yet.

### Code

`World/NavMesh` (tiles, walking on them), `World/NavAvoid` (avoidance), `World/Navigation` (streaming, searches, agents), `World/NavigationImpl.h`, `World/NavigationCheck.cpp` (self-test). Next: T24.2 (AI) builds on `moveTo`, `nearestReachable` and the events.

## T24.2 AI: senses, plans and groups

Give an entity **Senses** and it sees, hears and remembers. Give it a **Mind** with a plan and it decides what to do; how it does it are functions of its script or graph. Minds with the same group name tell each other what they notice, surround the enemy and take turns attacking.

![Four hunters around the player](img/t24_2_why.png)

*`Content/Scenes/Pack.achscene` with **Show AI**: what each one does, over its head; red = whom it sees, white = the edge of its view. On the right the Inspector says why.*

### Using it

| Component | Fields |
|---|---|
| **Senses** | sight, angle, *notices everything this near*, seconds until it is sure, hearing, memory, eyes, team, enemies (teams, `;` between them) |
| **Noticeable** | team, visibility (0.3 = high grass), loudness of its steps, height of the head. Characters are noticed without it; the player's team is `player` |
| **Mind** | plan, group, *Attack at Once*, pause between turns, how far it hears its group, how often it thinks |

A plan is a text file, `.achplan`. **New Plan** in the Inspector makes one that explains itself; changes take effect while the game runs. The whole plan of the `Hunter` class:

```
live:
    when enemy && turn && unseen < 1.5  -> approach, strike, back off
    when enemy && unseen < 1.5          -> circle
    when enemy                          -> search
    when noise                          -> look after it
    else                                -> patrol

approach:       closeIn(reach)      sets distance = reach
strike:         strike()            needs distance < reach + 0.7  uses turn  finishes  rests pause
back off:       backOff()           while enemy
circle:         circle()
...
```

- A task is either made of others (`when condition -> tasks`, the first line that fits; important things come first) or calls one function. The function may wait. If it returns `false` the task has failed and rests for at least 0.5 s.
- `needs` a condition to be chosen, `while` ends it, `sets` says what is different afterwards (so the tasks behind it can be checked beforehand), `uses turn` asks the group, `finishes` cannot be interrupted, `rests` keeps it from coming again too soon.
- Known by itself: `enemy`, `sees`, `distance`, `unseen` (s), `noise`, `turn`, `group`. Everything else is a value given with `know(name, value)`, a variable or a property of the script or graph.
- Something more important interrupts. The first task of a plan goes as soon as its reason is gone; the later ones are the end of something it has begun and go on.
- Script and graph functions: `enemy`, `enemyPlace`, `canSee`, `sameTeam`, `noisePlace`, `makeNoise`, `know`, `alert`, `forget`, `circleSpot`, `groupMembers`, `currentTask`. Messages: `noticed(entity)`, `lostSight(entity)`, `forgot(entity)`, `heardNoise(place, from, metres)`. A function `endTask(task, how)` is called after every task ("done", "failed", "stopped").
- What a task started with `every` ends with it. What it started with `after` still happens, so functions like the Fighter's `dodge()`, which put something right a moment later, can be called from a task.
- *Render Settings*: **AI (Senses, Plans)** (`--no-ai`, editor and game: nobody notices or decides anything) and **Show AI** (`--show-ai`).
- *Inspector while playing*: **Why It Does This** (the task, the reason, every line of the plan that was looked at and what was wrong with it), **What It Knows**, **What It Did**.

### How it works

**Sight.** Distance, angle and speed of noticing first, then one ray to the head or, every other time, to the chest. All eyes together share 48 rays per frame; who has waited longest comes first. It knows for a moment longer where somebody went who has just gone behind a wall, then only the last place.

**Hearing.** Steps by their speed, and `makeNoise`. Through a wall half as far. Teammates do not alarm each other.

**Planning.** A hierarchical task network with total order and backtracking (Nau et al., *SHOP*, 1999; Humphreys, *Exploring HTN Planners through Example*, Game AI Pro 2013). The way through the plan (which line of which task) is also its importance: a new plan replaces the running one if it is smaller in that order. Limits: 2,000 looks and 64 tasks, so a plan that never ends is given up with a message.

**Groups.** What one notices the others know 0.4 s later. The turn goes to the one who waited longest and is near; it is over when the task that uses it ends. In the circle everyone gets the place that makes nobody cross another's way.

**Rays.** `SimPhysics::raycast` leaves out a collider whose bounding ball the ray does not touch.

### Cost

Main thread, release build, while other programs were running:

| | |
|---|---|
| Random plans of 4 to 12 tasks | 1.5 µs each |
| The pack of 4 in the packaged game | 0.010 to 0.014 ms per frame |
| 100 hunters in a fight, 300 colliders | 0.26 to 0.33 ms per frame, 16.7 rays and 11.2 decisions |

That is without what their functions do (walking, animation, scripts).

### Verification

Self-test: 19 wrong plans are refused with the right line, 1,500 damaged ones give a message or a plan; 2,000 random plans equal those of a slow planner that tries every order from the start (1,013 have a solution, 556 of these need backtracking); sight, memory and hearing with and without walls; 4,000 rays with and without the bounding ball; tasks that wait, fail, are interrupted, are saved and loaded, change while they run; a graph function as a task; and the pack: calm, noticing, surrounding, one and then two at once, everyone gets a turn, searching, giving up, going home. The pack moves at random, so it was run 20 times: 20 of 20.

Repeating it was worth it: at first 13 checks failed in 20 runs. Hunters that hit each other became enemies (now `sameTeam`), and one interrupted in a dodge stood there forever, because the end of the dodge ended with its task (now `after` survives).

Eight parts were broken on purpose (walls, angle, number of attackers, telling the group, teammates, `after`, backtracking, the bounding ball); each is noticed by a test.

By hand: the scene in the editor and in a packaged game, creating a plan with the buttons, undo. **Not tried:** a level made by a designer, more than one player, guns or other ranged attacks.

### Found on the way

Characters stood in a jump in the editor while nothing played, since nothing had told them about the ground. They stand now.

### Limits

- One plan per entity, and it thinks for one entity: a group has turns and places, no common plan.
- What it knows about enemies is not saved; after loading it has to notice them again.
- A cone and rays, no light: it sees as well in the dark. Use *Visibility* of **Noticeable** from a script.
- Cover and ranged attacks need places to be found; only the circle exists.
- Saved games from before this step lose waiting `every` blocks of their scripts (with a warning).

### Code

`Mind/Mind.h`, `Mind/Mind.cpp` (senses, groups, deciding, why), `Mind/Plan.cpp` (reading, planning), `Mind/MindCheck.cpp` and `Mind/PackCheck.cpp` (self-test); tasks in `Script/ScriptVm.cpp` (`beginTask`, `endTask`). Classes: `Hunter` (`.achclass`, `.achplan`, `.achscript`). Next: T24.3 can give quests to minds through `know`.

## T24.3 Quests, conversations and cutscenes

The engine's tools for telling a story: quest files that follow what happens in the game, two statements for conversations, and cutscenes made on a timeline. What a game tells with them is up to its designers. The files in folders called `Examples` are a small sample for trying the tools; they are packed only with a scene that uses them.

![A cutscene in the Story tab](img/t24_3_editor.png)

*The Story tab: keys of the camera, of entities and of a light, lines, sounds and a fade. The viewport shows the scene at the orange line.*

### Quests

A text file, `.achquest`, in `Content/Stories`. **New Quest** in the *Story* tab makes one that explains itself; changes take effect while the game runs.

```
title "The Dry Well"
about "The well is shut and its key is lost."

find: "The key may lie behind the wall."
    goal "Find the gold key" when well.key
    optional "Pick up coins" count coins of 3

bring: "Bring the key to Alda."
    goal "Give Alda the key" when well.given

done: "The water runs again."
    sets coins = coins + (well.paid ? 10 : 5)
```

- When all goals of a stage are reached, the next stage begins. `if condition -> stage` leaves it at any time, `then stage` names another successor. The ends are `done` and `failed`.
- Before the first stage: `starts when condition` (begins by itself), `repeats` (can begin again when it is over).
- Conditions ask the facts of the game (T21.7); one that nobody has set counts as 0. The stage is a fact too, `quest.Well`, so saved games, interfaces and other quests know it.
- Scripts and graphs: `beginQuest`, `setQuest`, `questStage`; message `questChanged(quest, stage, before)`. The class `Pickup` has a property *Fact* that counts what was taken.
- Interfaces: lists `quests` and `goals`, fact `temp.goals`. `Goals.achui` shows the goals in the HUD.

**Decision:** the roadmap wanted quests as graphs. Text is faster to write, compare and merge, like the plans of T24.2, and the tab draws the graph from it. Conversations can be made as graphs.

### Conversations

Two statements, in scripts and as nodes (group *Story*):

```
on interact(from) {
    say "The well has been shut for days."
    say from: "Can nobody open it?"
    choice "Would you look for the key?" {
        "I will find it."        { beginQuest("Well") }
        "What is it worth?" if !fact("well.paid") { setFact("well.paid", true) }
        "Not my business."       { say "Then go thirsty." }
    }
}
```

- The script waits in the line until the player goes on. `say "..." for 3` goes on by itself, `voice asset` plays a recording at the speaker. Before the colon: an entity or any name; a property `speakerName` replaces an entity's name.
- An answer with `if` is there only while that is true. Keys: Interact or a click for the next line, 1 to 9 for an answer.
- One conversation at a time; a second one waits. If the speaker is destroyed, its line ends.
- The class `Talker` makes any character somebody to talk to. `isTalking(entity)` tells others to keep still. How it looks is `Talk.achui`.

### Cutscenes

`.achcut`, JSON, the format of the camera sequencer of T16.4 with tracks:

| | |
|---|---|
| Camera | position, look-at, field of view, cuts, hour, weather, depth of field; glides from and to the player's view |
| Entities | place, rotation, scale (or *faces* where it goes), any number, colour or switch of its components, animations |
| Lines, sounds, messages, fade | subtitles, sounds at an entity, messages to scripts, black |

- **Story tab:** *Key Camera* (C) takes the view of the viewport, *Key Entity* (K) the place of the selected entity, *Add* the rest. Drag keys and the time (0.05 s steps, Shift: free), wheel zooms, Space plays, Ctrl+Z / Ctrl+Y / Ctrl+S, *Its Camera* looks through its camera, *In the Game* plays it with everything. `--story <file>` opens one.
- Scripts: `playCutscene`, `stopCutscene`, `isCutscene`; message `cutsceneOver(name, skipped)`, fact `temp.cutscene`. The packaged game has `--cutscene <file>` for tests.
- Skipped or watched, everything is left the same: places, fields, poses that stay, all messages.
- The preview never gets into the scene: what is saved, undone or played is the scene without it.

*Render Settings*: **Stories** (`--no-story`, editor and game: lines and cutscenes are over at once, the first open answer is taken, quests stand still).

### How it works

**Quests** look at a condition only when one of its facts has changed. `Facts` remembers the last 256 names that changed, and an index says which quests read them. Conditions with functions (`time()`) are looked at in every frame. A quest that runs in a circle is stopped after 32 stages with a warning, until a fact from outside changes.

**Conversations** have no state of their own: `say` is a variable and `wait until lineOver(...)`, `choice` the same with an answer. The script asks in every frame, so a script that is saved, loaded, stopped or destroyed takes its conversation along.

**Cutscenes** run on game time. Between two keys the curves are monotone (Fritsch, Carlson: *Monotone Piecewise Cubic Interpolation*, 1980), so a door does not swing through its frame.

### Cost

Main thread, release build, other programs running:

| | |
|---|---|
| 200 quests with 1,000 goals, nothing changed | 0.006 ms per frame |
| the same, a fact changed | 0.008 ms (0.43 ms before the index) |
| The sample cutscene in the packaged game | 0.009 ms per frame |

### Verification

Self-test: 22 wrong quests are refused with the right line; 1,000 damaged quests and 1,000 damaged cutscenes give a message or something usable; 500 random quests go where a slow reference says over 60 steps and 10 saved games; a conversation is the same with 1, 60 and 240 frames per second and when it is saved and loaded in every frame; two at once, speakers that disappear, answers that open and close; the same as nodes; a cutscene leaves the same behind watched, with long frames, skipped, skipped later, saved every seventh frame and switched off; 300 random curves stay between their keys; a preview puts everything back.

The random quests found a mistake that would have been hard to see: when two stages had a goal with the same text and only the first was optional, the second could be skipped.

Nine parts were broken on purpose (noticing a changed fact, the *optional* mark, the stop for circles, one conversation at a time, very short frames, messages when skipping, the weather afterwards, a saved cutscene, the fields of the preview). Eight were noticed at once; for the circle there was no test, now there is one.

By hand, with scripted keys and mouse: the sample from the first word to the reward; opening, keying, dragging and playing a cutscene in the tab; saving a scene with and without a preview (everything the cutscene moves is saved the same); packaged games with the sample (its files are in it) and with another scene (they are not). **Not tried:** a gamepad, recorded voices, a level made by a designer.

### Limits

- The preview shows places and fields; animations, sounds, lines and fades only play in the game.
- Quests are written as text; the picture of one cannot be edited.
- One language: there are no tables for translated texts yet.
- A cutscene finds its entities by name.
- A track moves with the entity's parent; there is no attaching to something else during a scene.

### Code

`Story/Quest` (reading), `Story/Sequence` (cutscenes: reading, curves, preview), `Story/Story` (running all three), `Story/StoryCheck.cpp` (self-test); `say` and `choice` in `Script/ScriptParser.cpp` and `Script/LogicGraph.cpp`; `Editor/StoryPanel.cpp`. Interfaces: `Talk`, `Cutscene`, `Goals`.

## T24.4 Interface editor

![A menu in the Interface tab](img/t24_4_editor.png)

Everything a player sees over the picture (health bar, prompts, menus, markers, shops) is an asset: a tree of widgets, tied to properties of the game without code. The *Interface* tab makes them. The menu of a packaged game is one of these assets now, no longer C++.

![The same menu in the packaged game](img/t24_4_game.png)

### Using it

**Files.** Content Browser: **New Interface** (`.achui`), **New Style** (`.achstyle`), double-click opens one; `--interface <path>` does it at the start. Several can be open. A file that cannot be read is shown with the reason and never written.

**The tab.** Left the tree (drag to move a widget), in the middle the canvas, right the properties.

| | |
|---|---|
| Canvas | click selects, drag moves, handles resize, edges snap to neighbours; in a row or column a drag changes the order. Wheel zooms, middle button moves the view |
| Keys | arrows, Del, Ctrl+Z / Y / C / X / V / D / S, Esc |
| **Try It** | the interface runs in the canvas: buttons, focus, animations |
| **Values to Try** | stand-ins for what is not in the scene, such as `Player.health` |
| **Scene Behind It** | the viewport behind the widgets |
| Screen size | 1280x720 to 2560x1440, 21:9, 4:3 |

**In a game.** Game panel, *Interface*: the **HUD** opened with every level and the **menu** (Esc, gamepad Start). Play mode in the Studio shows both. Scripts and logic graphs: `showUi(name)`, `hideUi`, `isUiOpen`, `playUi(name, animation)`, `setUiValue(name, value name, value)`, `setUiList(list, [columns], [rows])`. CLI: `--no-hud` (Studio and game), `--menu`, `--menu-page 0..3` (game).

**Widgets.** Panel, overlay, row, column, grid, scroll; image (nine-slice, tint), text, button, bar (with the part just lost), check box, slider, choice, list, spacer, marker (follows an entity, stays at the edge of the screen with an arrow) and nested interfaces with parameters. A widget without a size is as large as its content.

**Bindings.** Any property of a widget can follow:

| Text | Value |
|---|---|
| `Player.health`, `Player.health.max` | an attribute, or a variable of the logic, of the entity with this name |
| `fact.quest.bell` | a fact |
| `setting.vsync` | a setting of the program; check boxes, sliders and choices change it |
| `param.page` | a value of this interface |
| `row.name` | the row of the list it is in |
| `key.Interact` | the key or button that does this, for what the player holds |
| `title`, `fps`, `time` | of the game |
| `= Player.health < 20 && !fact.safe` | an expression in the script language |

**Events.** `clicked`, `changed`, `focused`, `opened`, `closed` do one or more actions, separated by `;`: `close`, `play:name`, `toggle:param.x`, `set:param.page=2`, `open:Shop`, `message:Player.buy(3)` (reaches `on buy(n)`), `load:slot`, `save:slot`, `level:path`, `restart`, `quit`, `rebind:Jump 0 key`, `stick:Move`, `standardKeys`. `{row.name}` in an action is replaced by the value.

**Styles.** A style sheet holds named looks. One called like a kind (`Button`) is for all of that kind; a widget can override single values. The tab shows a sample of everything while a style is edited.

### How it works

- **Layout** in two passes: sizes from the content upwards, places downwards. It is done again only when something changed that matters for it. An interface is made for a reference size; it is scaled by the smaller side and gets the rest of a wide screen as room.
- **Bindings** are resolved once. A fact is read again when `Facts::revision()` changes; expressions are compiled by the script compiler and may not wait or send.
- **Screens** lie above each other. The file says whether one pauses the game, takes the input, shows the mouse. Only the highest that takes input gets it.
- **Focus** goes to the nearest widget in the direction of the arrow key, D-pad or stick, and scrolls it into view.
- **Text** has one atlas per size, so it is sharp at every resolution. The menu's sizes are made while the level loads.
- **Pictures** are packed because an interface names them, and use their mip levels.
- **A missing or damaged menu** is replaced by a plain built-in one, so a game can always be left.

### Cost

| | |
|---|---|
| 200 widgets, 100 bindings, update and draw (self-test, goal 0.1 ms) | **0.040–0.044 ms** |
| HUD of the packaged Duel, 7 widgets | 0.006 + 0.004 ms |
| HUD and menu, 117 widgets, 110 bindings | 0.034–0.046 + 0.036–0.074 ms |

CPU, RTX 4070 laptop; the GPU draws it in the interface pass that was there before.

### Verification

`--selftest`, checks named T24.4:

- 1,000 random trees against a slow reference layout; 47,236 places of rows, columns and grids against a second one; 1,500 rectangles written by the editor come back where they were drawn.
- Seventeen rules, one test each: what is hidden cannot be used, focus, wheel, lists, nested files, wide screens, messages, ...
- 4,000 damaged files: 881 can still be shown, no crash.
- A game: HUD and menu open and close, a held Esc does not flicker, settings and keys are taken, kept and read again, a damaged settings file, `showUi` with a list, messages with values, a game without a menu.
- Nine faults put in on purpose, one at a time (facts or rows read only once, a turned button hit where it was not, no scrolling to the focus, no built-in menu, ...): each is noticed. Two more changed nothing, because a second place guards the same.
By hand, with scripted input: a menu built from an empty file, moved, resized, reordered, undone; style sheet; Try It; menu pages and HUD in play mode and in the packaged game (0 D3D12 errors with the debug layer). GPU validation runs with the interface editor open in `gbv_combat`.

**Not tried:** a real gamepad, and a designer who has not seen it before.

### Review (lead)

Nearly all of the first version was rewritten. What was wrong: buttons of a hidden page could still be pressed; nothing had a size from its content; one arrow key moved two widgets; the wheel did nothing over a button; the focus left the screen; nested files were looked for in the wrong folder; wide screens got black borders; five nested levels became 111,111 widgets; colours had red and blue swapped; Quit used a reference that no longer existed; a damaged file counted as loaded and could be overwritten; the handles in the editor did nothing; the pages of the menu were still C++; the prompt wrote a fact into every saved game; pictures were missing in the package.

### Limits

- Markers are not hidden behind walls.
- No text entry for the player, no right-to-left text.
- Nested files are edited in their own tab, not in place.
- Animations move, scale, turn and fade; there is no curve editor.

### Code

`UI/Interface.h`; `Interface.cpp` (files, editor model), `InterfaceRuntime.cpp` (layout, bindings, input, drawing, screens), `Script/Expression` (expressions), `Game/GameScreens` (settings, keys, saves, HUD and menu; same in Studio and game), `Editor/InterfacePanel.cpp`, `Content/Interface/*`. Tests: `InterfaceCheck`, `InterfaceRulesCheck`, `InterfaceFlowCheck`, `checkScreens` in `GameCheck.cpp`.
