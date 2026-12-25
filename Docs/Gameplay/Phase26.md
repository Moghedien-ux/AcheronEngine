# Phase 26: Closing the gaps

The gaps that a walk through the whole engine found, closed one after the other. Everything here is a tool for
any game; the names and files are our own, the techniques come from public talks and papers.

## T26.1 — Weather made in data

![Four kinds of weather](img/t261_weather.png)

*One level, four files: snow, sandstorm, a strike of lightning in a thunderstorm, northern lights.*

Before, there were five fixed states on a line from clear to storm. They are still there and look the same. New are **kinds of weather as files**
(`.achweather`): any number, each with its own sky, air, things that fall, covers, lightning, northern lights and sounds, going from any one to any other.

### Using it

- *Create > Weather*: choose a kind, make a new one, or **Weather Cycle** (one after the other while the game runs, by chance and never the same twice in a
  row). Twelve kinds lie in `Content/Weather`: Clear, Cloudy, Overcast, Rain, Storm, Snow, Blizzard, Fog, Ash, Sandstorm, Thunderstorm, Northern Lights.
- *Inspector*, on a kind in the Content Browser or below the Environment: every value, seen at once in the level. *Copy* makes a new kind out of it,
  *Undo All* goes back to the file. A kind can also be dragged onto the field **Weather Kind** of the Environment.
- What a kind says: clouds, their type and density, cirrus; brightness and color of the sun, how gray the light is, brightness of the picture; fog, its
  height and color; wind; rain; **flakes** (snow, ash, sand, embers: how many, color, size, how fast they fall and drift, whether they glow); **covers** of
  snow and dust and the minutes they take; strikes of lightning per minute, how near, how many reach the ground; northern lights; a loop and a thunder of its own.
- Scripts and graphs: `setWeather("Snow", 20)`, `weather()`, `strikeLightning(point)`. The five states work too: `setWeather("Rain")` when the project has no kind of that name.
- Command line, Studio and game: `--weather "northern lights"`, `--no-flakes`, `--no-lightning`, `--no-aurora`; for pictures `--strike 1200` (a strike that
  does not end, so many metres ahead). The same switches are in the Rendering panel.

### How it works

**From kind to kind.** All values go together over the seconds of the Environment, from what is seen at the moment, not from the kind before: a change in the
middle of a change does not jump. Covers have their own pace: snow comes in minutes, melts to water when it gets warm (the ground is wet for a while) and stays
under dry weather.

**Gray light.** Under closed clouds the sun has no color of its own any more. The kind says how gray the light is; sun, sky, haze and clouds then keep their
brightness and lose their color, so that snow in the evening is not beige. The disc of the sun disappears behind it.

**What falls.** One small compute pass per frame puts the flakes into a box of 12 x 8 x 12 m around the camera, and bigger, fewer ones into one of 40 x 20 x
40 m. A flake that leaves the box comes in on the other side, so there is nothing to create or delete. They are lit by the sun with its shadow, by the sky and
the lights of the light grid, and are drawn as soft quads that stretch along their way.

**Roofs.** Two pictures of the height from above, 64 m wide around the camera: one of everything (rain, wetness), one without plants and without whoever moves
(snow, dust and flakes). With one for both, trees kept the snow off the ground under them and a person walking by left a green spot. They are only drawn anew when
something in them changed.

**Covers** are part of the material: snow and dust lie on what looks up and is open to the sky, first in patches, then closed. Rays see them too, so reflections and bounced light fit. People and other moving bodies get less.

**Lightning.** Strikes come by chance at the rate of the kind. Each has one to four strokes; a bolt is made from its number by splitting its way again and
again with side branches, the same on every computer. The light is one of the scene's lights with its own place in the list, bright as 0.16 suns one kilometre
away, and the clouds and the fog around it glow. The thunder comes after distance / 343 m/s; far away only its rumble is left.

**Northern lights** are curtains between 100 km and the top the kind says, thin enough that the light along the ray through them can be written down as a formula
(16 steps per pixel, moved each frame, joined by the temporal upscaler). They are part of the sky, so water shows them and the ground gets a quarter of their light.

**Sound.** Rain and wind are made by the engine and mixed by strength; under a roof all of it is quieter and duller.

### Cost

Three alternating rounds at 1440p 67 % in the valley, village street (graphics card, average): clear 17.24 ms; snow 17.19 ms, without flakes 17.38 ms;
thunderstorm 19.65 ms, without lightning 19.90 ms. Flakes and lightning are within noise; the 2.4 ms of the storm are its rain: wet surfaces and thicker clouds and fog, as with
the old kinds. Northern lights over an empty yard: 3.71 ms, without 3.68 ms.

### Verified

`--selftest`, "T26.1": files read as they were written; from an old state to a kind and back without a jump; a cycle never plays the same twice in a row; strikes at the rate
of the kind, at the right distance, the same bolt from the same number; snow comes, melts and leaves the ground wet for a while; rain gets louder with its
strength and stops; thunder from 686 m is heard after 2.05 s; a script changes the weather, stops the cycle and calls a strike.

Found by these checks: a strike called by a script took its distance from an audio listener component. Without one in the scene the thunder came at once. Now
the renderer measures it from the camera.

By eye, in the large test world: snow in a village, a street and from the air, blizzard, ash, sandstorm, fog, a strike by day and by night, northern lights,
and snow with `--forward`. In a packaged game (`AcheronGame.exe --weather snow`, `--weather thunderstorm`): the same picture, 0 validation errors.

### Limits

- The pictures of the roofs reach 32 m around the camera. Further away every place that looks up counts as open, also under a roof.
- Covers change color and roughness, not the shape: no drifts. Prints in deep snow are still a matter of the terrain (Phase 11).
- Northern lights stand still in the captured sky for 4 s at a time; the sky one sees moves all the time.
- The sounds were checked by their numbers, not by ear. One graphics card was tested.

### Code

`World/WeatherKind.h/.cpp` (kinds, files, strikes, bolts), `Render/WeatherSystem.*` (blending, covers, roofs, flakes), `Flakes.hlsl`, `Weather.hlsli`,
`Atmosphere.hlsli` (`GreyLight`, `NorthernLights`), `Audio/BuiltinSounds.cpp`, `SpatialAudio::updateWeather`, `Editor/WeatherPanel.cpp`,
`Render/WeatherTest.cpp`.

## T26.2 — Look zones

![A street with and without its zone, a village at dusk and in danger](img/t262_looks.png)

One Environment used to count for a whole level. A **Look Zone** changes values of it by place, by hour and by the story.

### Using it

- *Create > Look Zone*. Shape (box, sphere, everywhere), a soft edge in metres, a priority, hours of the day, seconds to come and go. The selected zone shows its
  rim and the place where it counts fully.
- **Changes**, any number: pick a value of the Environment, *Set to*, *Add* or *Times*, and how much. The brightness and the tint of the sun can be changed too. In
  the scene file a change is a line: `exposure + 0.5`, `gradeSaturation * 0.8`, `clouds = false`, `fogAlbedo = (0.8, 0.9, 1)`.
- **Hours**: from 18 to 20 with one hour of fade is a dusk of its own; 22 to 5 goes over midnight. *Everywhere* with hours makes a day out of several looks.
- **When**: a condition of facts, such as `alarm == true && enemies > 2`. While nothing is played such a zone only counts while it is selected.
- **Weather**: a kind of weather (T26.1) while the viewer is inside. It comes before the weather of the level and before a Weather Cycle.
- Switch: *Look Zones* in the Rendering panel, `--no-look-zones` in Studio and game.

### How it works

Each view has its own list of the zones it is in. The weight of a zone is its place (depth / fade), times its hour, and it follows that at 1 / *seconds*; after a
cut and while nothing is played it is there at once. The zones are applied from the lowest priority to the highest, each on what the ones below it left: the
value moves from what it is towards what the change makes of it, by the weight. Switches and choices change over at one half.

What the weather writes too (clouds, fog, wind) is changed after the weather, all else before time of day and weather are worked out. So a foggy cellar stays
foggy in any weather, and a dusk tints the sun before twilight is made of it. The names come from the reflection of the Environment: a value that is added to it
later can be changed by zones without another line of code.

### Cost

No GPU work of its own. Processor: 4 us per view with 200 zones in the level, two of them active. In the valley 17.38 ms with zones and 17.15 ms without (three rounds, other
colours and fog included).

### Verified

`--selftest`, "T26.2": every value that can be changed is read back as it was written, wrong lines are refused with a reason; hours, also over midnight; half inside
is half of it; zones in each other; coming, going and cuts; a deleted zone; facts switch a zone on and off. By eye: a cold street with and without its zone, a dusk,
a village in danger.

### Limits

- Zones follow the eye of the view, not what it looks at: from outside, a foggy street is only foggy once one is in it.
- The outdoor light is one for the whole view. A dark cellar gets its darkness from its walls, not from the zone.
- Time of day, latitude and the shadow distance cannot be changed by a zone.

### Code

`World/LookZones.h/.cpp`, `LookZoneComponent`, first lines of the environment in `WorldRenderer.cpp`, `StorySystem::update`, `Editor/LookPanel.cpp`.

## T26.3 — One air for everything

![A jet of air and a walker in a meadow](img/t263_air.png)

*Top left a wind zone blows from left to right: grass, bushes, smoke and banner follow. Top right the same with `--no-shared-air`. Bottom left a character stands in
a bush and parts it; bottom right without them.*

Before, plants, grass, cloth, fur, loose bones and effects each had gusts of their own, and a force zone only pushed bodies. Now all of them ask the same air.

### Using it

- Nothing has to be set up: the wind of the Environment, of a kind of weather or of a look zone is what everything gets.
- **Force Zone** has a new field *Air Speed (m/s)*: how fast plants, cloth, hair and effects feel the zone. Below 0 it follows from the strength, 0 means that
  only bodies feel it. Wind, pull and whirl, in boxes and balls, turned as they stand.
- `explode` sends a wave of air through grass, bushes, trees, smoke and capes, 2.5 times as far as the blow reaches.
- Bodies faster than 5 m/s drag air along. Characters do not: their own cape hangs where the wake would be.
- Characters and moving bodies part bushes and the low branches of trees they walk through.
- Effects: the block *Wind* takes all of it.
- Switch: *Shared Air* in the Rendering panel, `--no-shared-air` in Studio and game.

### How it works

**The gust** is two layers of value noise, 32 m and 8 m wide, that travel downwind 1.3 times as fast as the mean wind; a third one, 16 m wide, turns the air aside.
What is stored is the way the gusts have come, not a clock, so a change of the wind never makes them jump. The noise repeats after 4,096 m, which keeps
it steady when the render origin moves. The same few lines exist in C++ (`Air.cpp`) and HLSL (`Air.hlsli`).

**The map.** A plant asks once per vertex and once more per pixel, for this and for the last frame; noise and a loop over all zones there would be too dear. So a small
pass writes a map of 256 x 256 texels of 4 m around the camera: gust, swirl, and what pushes the air. The last map is kept for motion vectors. Things that are small and
few (cloth, fur, effects) and the grass, with its finer map of 2 m, work the pushes out where they are.

**Pushes** (at most 32, the nearest): zones, waves of explosions (45 m/s, gone after 12 m), fast bodies.

**Plants.** Trees put gust and pushes into the sway of T11.5. A bush leans with the square of its height, against a push three times as easily as against the wind it lives in, and never
more than 0.6 of its height. Bounds for culling and shadows grow by that only while something pushes.

**Parting.** The eight nearest bodies within 45 m move the points of a plant out of their way, up to 0.6 m, more the higher above the root. It follows from where
the body is, so a plant closes behind it by itself.

### Cost

Three alternating rounds at 1440p 67 % in the valley (herd view): 15.40 ms of the graphics card with it, 15.57 ms without: within noise. The passes: Air Map 0.015 ms, Grass Wind
0.009 ms (it was a part of Grass Maps before).

**Correction of 2026-12-25.** The numbers above miss a cost that every scene paid, plants or not: `Material Resolve` works out each corner of a triangle again, now and one
frame earlier, and the parting of plants put ten copies of its loop over the bodies into that shader. In the showcase (`--hero-demo`, 2560 x 1440, 67 %) the pass went from 3.4 ms (T16.8)
to 4.5 - 5.1 ms (T26.7). Two loops do the same work now (`AirPart3`, `AirPartChange`). Every version of this shader runs slower until the driver has seen it for some runs, so like is
compared with like: freshly changed 5.4 -> 4.5 ms, settled 4.2 - 4.7 -> 3.6 - 4.0 ms; the whole frame 14.9 -> 14.0 ms fresh. The pictures are the same (at most 0.008 % of the pixels differ).

`bench.ps1 showcase` (95 % of the frames, limit 16.67 ms), three times: noon 16.07 - 16.13 ms, night 16.64 - 16.69 ms: within the limit by day, on it at night. What is left of the slow
frames is the shadow map following the sun: one level of it is drawn in one frame (`VSM Render Pages` 0.5 ms, in those frames up to 4 - 6 ms). More frames between the levels do not
help, a level would have to be drawn in parts while its old pages stay in use.

### Verified

`--selftest`, "T26.3": a wind of 10 m/s is 10 m/s on average and between under 7 and over 13; a gust is found again 26 m downwind after 2 s; no jump where the noise repeats, where the way
wraps or when the wind changes; wind, pull, whirl, box and blast; zones, blasts and fast bodies of a scene arrive and end; an explosion of the physics reaches the air. The graphics card
gives the same answer as the processor at 512 places (within 0.02 m/s).

By eye, in the large test world: a jet and a whirl over grass, bushes, smoke and a banner; a row of seven flags that lean by different amounts at the same moment; a character in a bush. That a gust arrives at one thing after the other was checked by numbers, not by eye.

### Limits

- The map has 4 m per texel: a zone smaller than that reaches trees and bushes only in part. Grass, cloth, fur and effects see it exactly.
- A parted plant follows the body at once, without swinging after it.
- Loose bones and hair feel one gust per character, plus the fine flutter each strand had before.
- Rain, ocean, clouds and fog still only take the mean wind. Rigid bodies feel force zones, not the wind.
- A wave of an explosion goes through walls.
- Shadows that plants throw on the ground still do not follow the wind (T16.8). Their own sunny sides are right again since 2026-12-25.

### Code

`World/Air.h/.cpp`, `Air.hlsli`, `Air.hlsl`, `Render/AirSystem.*`, `WorldShared.hlsli` (`AirMapAt`, `AirPushesAt`, `AirPart`, `FoliageLean`, `MakeTreeSway`), `Grass.hlsl` (`GrassWindCS`),
`Cloth.hlsl`, `FurSim.hlsl`, `DynamicBones.cpp`, `Effect.cpp`.

## T26.4 Bodies in the world

A clip is made on an even floor. Three things bring it into the world: feet that find the ground, a spine that aims, and moves that are bent so
that they end where they should. All three work with any skeleton.

### What there is

- **Feet On The Ground** (component, on a character or a skinned mesh): the feet of the animation stand on stairs, slopes and rocks, for any number of legs.
  *Foot Bones* may stay empty: legs are found by the shape of the skeleton (bones that end near the ground and have at least two joints above them; a tail
  that hangs down is not a leg). *Reach Up / Down*, *Body Leans Along* (three legs or more), *Feet Lie Flat*, *Weight*, *Up To (m)* from the camera.
- **Aim** (component): the spine turns so that a bone points at an entity or a place. *Pointing Bone* (the hand with the weapon; empty = upper end of the
  spine), the direction it points in, limits sideways and up, speed. What is farther off is let go.
- **Bent moves**: the action or one-shot that plays ends its way at a given place, at a given time of its clip, and turned as wanted. One clip of a jump
  serves ledges of any height within reason. `anim::bendMove`, `anim::findLedge`.
- Scripts and logic nodes: `aimAt(point, weight)`, `stopAiming()`, `aimed(degrees)`, `ledgeAhead(reach, lowest, highest)`, `bendTo(point, degrees, from, to)`.

      let edge = ledgeAhead(1.8, 0.4, 2.2)
      if edge != nil { playOneShot("Content/Vault.achanim")  bendTo(edge, nil, 0.1, 0.8) }

- Switch: *Render Settings > Feet And Aim*, `--no-body-placement` (Studio and game). Off = poses as the clips made them; bent moves still are bent.

### How it works

- **Feet.** A foot's height over the plane of the clip says how much it stands (contact). Its ground is looked up below ankle and toes (terrain, colliders);
  what is higher than the slope the foot lies on lifts it. A foot on its way goes for the ground where it will be in 0.08 s, and does not sink before its
  heel has left the step. A foot that stands keeps its ground until it slides, so a millimetre at a rim is not a whole step.
- **The body.** On two legs it goes as low as its lower foot asks for; on three or more it lies over the plane through the ground of its feet (least squares) and
  leans with it. When a controller jumps up a stair, feet and body stay where they were in the world and follow; what a lift does is taken out of that.
- **Legs** of two bones are solved exactly, longer ones with FABRIK (Aristidou and Lasenby 2011) from the pose they are in, so each joint goes on bending its way.
- **Aim.** The turn is shared by the bones of the spine, limited in speed; the last bit is found by three rounds of going closer.
- **Bent moves.** Each frame moves what the clip moves plus the same share of what would be missing at the end. On the way neither weight nor walls act.
- Order: clip and layers, feet, aim, look-at, hands (T22.3), ragdoll, loose bones. The heroes of T22.4 keep the foot placement of their own.

![Left with, right without: stairs and a slope](img/t264_feet.png)

### Cost

Processor only: 7 us per character and frame for the feet of a two-legged body on stairs of 12 boxes (12 us of animation instead of 5). On a level with many
colliders the rays cost more: two to four per foot. Beyond *Up To (m)* nothing is done.

### Verified

Self-test, at 30, 60 and 144 frames per second, 8 m each on stairs up, stairs down, a slope of 20 degrees and rocks, on two legs (the creature) and four
(a made-up skeleton with four-bone legs and a tail): feet that rest are 0.0 - 1.5 cm over the ground at 60 fps and never more than 5 cm at any rate, no foot is
more than 1.5 cm in it (0.1 cm at 60 fps). Even ground changes nothing. Aim: 0.02 degrees off in 15 directions, never faster than allowed, lets go of what is behind.
One jump clip onto ledges of 0.6, 1.0 and 1.6 m: on the spot, on time, turned as asked. The whole way with controller and colliders: the lower foot 3.9 cm
off in 95 of 100 frames (the clip lifts it that much itself), 16.5 cm without. Pictures of a four-legged machine and the creature on stairs, slope and rocks were looked at.

### Known limitations

- Feet are points with toes: a broad foot can hang over a rim sideways. Hands and knees do not look for the ground.
- A body that goes down stairs very steeply can still overstretch a leg for a frame.
- A clip that slides its feet still slides them; feet are not pinned. Motion matching (T26.11) is the answer to that.
- Bent moves go straight through what is in the way, and are not predicted for players of a network game.
- Legs whose upper bones lie flat (crabs, spiders) are found only by name.

## T26.5 Places for AI

Plans (T24.2) decide *what* to do; this says *where*. Off with the minds: *Render Settings*' AI switch, `--no-ai`.

### Asking for the best place

`bestPlace(question, a, b, c)` in scripts and logic graphs gives a point or nil. The question is a line of parts with `;` between them. The first says where to look:

| First part | Points |
|---|---|
| `around WHO metres` | 72 spread evenly over the walkable ground |
| `ring WHO metres` | 32 on a circle |
| `walls WHO metres` | where the walkable ground ends, every 0.9 m: at walls and drops |
| `places KIND WHO metres` | the free *Place To Use* of this kind |

The others are wishes. WHO is `self`, `enemy` (where it *believes* the enemy to be), `player`, `group` (the middle of its group) or `a`, `b`, `c` (points or entities given with the question).

| Wish | |
|---|---|
| `near WHO m`, `far WHO m` | the more the better; `m` is how quickly it stops to matter. `* 0.5` behind it halves its weight |
| `behind WHO`, `beside WHO` | as WHO looks; with a weight too |
| `within WHO m`, `beyond WHO m` | has to be |
| `apart m` | not where somebody else is on the way to, for 12 s |
| `hidden WHO`, `seen WHO` | has to be; seen or not standing (and crouched for `hidden`) |
| `cover WHO` | something solid within 1.6 m that hides a crouched body; add `low` for one that can be looked over |
| `reachable n` | there is a way, not longer than n times the straight one |

    let place = bestPlace("walls self 14; cover enemy; near self 6; beyond enemy 4; apart 2; reachable 3")

Wishes without rays come first, then rays and ways for the best places, one after the other until one holds (72 rays and 12 ways at most). People do not count as cover.
The last question of the selected entity is drawn with its other thoughts: green was taken, red did not hold, white was not tried, taller is better.

### Components

- **Place To Use** (*Create*): kind, where one stands, which way, a clip, how long, hours. `claimPlace(kind, metres)` takes the nearest free one for itself, `placeSpot(place)`,
  `usePlace()` goes into it, plays the clip and gives the seconds to stay, `leavePlace()`, `myPlace()`. Who dies or is destroyed gives it back.
- **Patrol**: a spline or anything with children, around, back and forth or once, with a rest at each point. Walks by itself or answers `patrolPlace(next)`.
- **Formation**: a leader and a shape (line, column, wedge, circle). Everybody keeps a number of their own; a gap closes when one falls. A column follows the way the leader
  went. Behind a wall one falls in behind the leader. Walks by itself or answers `formationPlace()`.
- **Population** (*Create*): how many of a class are around here while somebody is near, at which hours. They appear and vanish where no viewer sees it, at
  places to use if a kind is given; the dead are replaced after a while. Who is there is saved with the game.
- `hour()` for scripts: of the Environment.

### Classes

`Content/Classes/Library`: **Guard** (child of Hunter: walks its Patrol or in Formation, takes cover, goes around, strikes in turn) and **Villager** (works, meets, sleeps by the
hour at Places To Use, strolls when there is none, runs from fights). Each is a plan and a page of script to copy and change.

![Four moments of five guards: one strikes, the others wait behind the walls, then they change](img/t265_places.png)

### Cost

Processor only: 14 us for a question for cover with rays and a way, once every few seconds per mind. A leader and four in formation 0.8 us a frame. Few rays a frame
for a population, spread over its members.

### Verified

Self-test: questions read and mistakes told; a yard where the right answers are known (hidden, seen, cover, low cover, behind, apart, none). A patrol around four corners with four behind it:
on average 0.89 m (line), 0.55 m (column), 0.76 m (wedge), 0.68 m (circle) from their places, corners included. A population of eight comes only behind a wall or a back, never nearer than allowed, replaces a dead one, goes at its
hour and with the distance. Three guards of the library: 0.51 m from their places on the round; in a fight they take cover, go around and strike, and stand behind something in 90 - 95 of 100 looks in ten fights.
Three villagers live a day at work, on benches and in bed, never two in one place. Pictures of all of it in the Studio were looked at.

### Known limitations

- Points, not bodies: a big machine needs `NavSettings::agentRadius` of its own size, and there is one walkable mesh for everybody.
- Cover is judged for one enemy; for two, ask with `a` and `b`.
- Nobody leans out of cover or crouches in it: the library has no clips for that. Neither has it one for sitting; give the *Place To Use* a clip.
- Formations do not keep their shape through a door; they fall in behind and spread out again.

## T26.6 Ways through air and water

A **Nav Agent** with the component **Flies Or Swims** finds its way through the air or below the surface instead of over the ground. All that works for walkers works for
it: `moveTo`, `stopMoving`, `isMoving`, `on arrived`, `on pathFailed`, Patrol (points at any height), Formation (at the height of the leader), minds. Off with `--no-navigation`; costs nothing when nobody flies.

- *In*: Air or Water; how fast it turns, how far it leans. Size, speed, acceleration and stop distance are those of the Nav Agent. No Character Controller, no gravity.
- `land(point)`: goes down to the ground below there and sits (`landed()`); the next `moveTo` takes off again. False when there is nothing flat to sit on.
- Class **Flyer** in `Content/Classes/Library`: roams about its home and sits down now and then; give it another mesh, or *In: Water* for a fish.

### How it works

- **Free space** is kept per tile of 32 m as the largest cubes that fit, a sparse octree (Brewer, "3D Flight Navigation Using Sparse Voxel Octrees", Game AI Pro 3, 2017). It is made by the jobs from
  the columns of solid that the walkable ground is made from (landscape, colliders of all shapes), widened by the radius first. So a middle that stays in free cubes
  never brings a body to a wall. There are four sizes (0.5, 1, 2, 4 m) in air and water; only tiles somebody needs exist, and go again after a while.
- **Water**: free is what lies between the ground and the still surface of sea, lakes and rivers, a radius below it.
- **The search** is A* over the cubes; each is entered where the straight line to the goal comes nearest. It is spread over frames (2500 cubes a frame for all). The way is pulled
  straight along lines of sight, and corners get a little air so that nobody flies along an edge.
- **Flying**: to the next corner that is seen, around it in a curve, no faster than the curve allows; leans by its turning, points its nose along its way. Others are avoided by the time
  until they would meet (Karamouzas et al., "Universal Power Law Governing Pedestrian Interactions", 2014, as an idea). What would lead to a wall fades before it, and the last word has the free cube.
- What is built or taken away makes its tiles again; who has it in the way asks again.

![Fifty flyers over and through a town](img/t266_flyers.png)

### Cost

Processor only. 50 flyers in the town of the test: 0.24 ms a frame at 60 fps, 0.86 ms in the worst one, searches included; a tile takes a job 0.6 ms.

### Verified

Self-test. 80,000 random places in the town: no free one is nearer to a wall than the radius, for all four sizes. Through a gate in 33.2 m where 31.3 m is the shortest way. Not into a room without a door. Around a wall
that is built in the way. Down on a roof, to the centimetre, and off again. A swimmer around a reef, never above the surface. 50 flyers for 60 s across a town of 49 houses, half of them with arches: 266 goals reached, none failed, nearest wall
0.50 m for a radius of 0.5 m, no two touch, 0.06 hard changes of speed per flyer and minute; the same at 30 and 144 fps. Pictures in the Studio were looked at.

### Known limitations

- Gaps narrower than the body and about 1.5 m (small sizes; 4 m for the largest) count as shut.
- Bodies that move are not avoided, only other flyers; what comes to rest is.
- The inside of a closed mesh counts as free, but nobody finds a way in.
- No flapping or fins: play a clip by `NavAgent.velocity`. Currents of rivers do not carry swimmers.

## T26.7 Faces that speak

The component **Face**, on a character or on its mesh: the mouth follows what the character says, eyes blink, glance about and look at who speaks, moods show. Nobody sets a key.
Off with `--no-faces` (Studio: *Faces*).

- **Speaking**: the lines of conversations (`say npc: "..." voice "x.wav"`), sounds at an entity that have a subtitle or go to the bus *Voice* (cutscenes too), and `speak(sound, to)` in scripts.
  A line that nobody has recorded moves the mouth by its letters (*Speaks Without A Recording*). When the player goes on, the recording ends as well (before, it was heard to its end).
- **Mood**: Neutral, Happy, Sad, Angry, Afraid, Surprised, Disgusted, and how much; `setMood("sad", 0.7)`. It blends over; while it speaks the mouth keeps a part of it.
- **Looking**: at who speaks, and the speaker at whom it speaks to; the eyes go first, the head follows. `watch(entity)` or *Looks At* fixes it. What is behind is let go.
- **Any head**: meshes with named shapes (the 52 of face tracking on phones, one shape per sound, plain words like *Smile*), skeletons with bones in the face, or both; also meshes without a skeleton.
  Other names go into *Other Names*: `jawOpen = Mouth_A; blinkL = Lid_7`.

### How it works

- **The voice** is read when it is first said, by a job, and kept (`Audio/Voice.h`). Every 20 ms the resonances of the throat are taken from the sound by linear prediction (Atal and Hanauer, 1971) and compared
  with those of ten vowels (Peterson and Barney, 1952) for throats of nine lengths; the length that fits the whole recording best is the speaker's. That gives jaw, width and rounding. Short gaps
  that do not end in a hiss close the lips (p, b, m), hisses show the teeth (s, f). Louder words than those around them raise the brows and nod the head. No words, no language and no data are needed.
- **37 moves** of a face stand between voice, mood, eyes and the mesh, after the Facial Action Coding System (Ekman and Friesen, 1978); jaw and lips are apart as in JALI (Edwards et al., SIGGRAPH 2016).
- **Bones** are found by their names, and by the rest pose where the face points, how large it is, and which side is left. Lids turn around the middle of the eye by as much as they are apart.
- **Eyes** jump, rest and come before the head, blinks go with large jumps (Lee, Badler and Badler, "Eyes Alive", SIGGRAPH 2002).

![Moods, and a spoken line](img/t267_faces.png)

### Cost

Processor only. 100 faces: 0.1 ms a frame on one thread. A second of voice takes a job 0.6 ms once. Faces farther than 30 m from the camera rest and cost nothing.

### Verified

Self-test: three made voices (deep, high and soft, stereo; 22, 44 and 48 kHz) with known vowels, gaps and hisses; a head with odd bone axes in four mirrorings; three kinds of shape names; a conversation with one written
and one recorded line at 30, 60 and 144 fps: mouth, brows, blinks, both look at each other within 5 degrees, silence after the line.
Against the truth: eight sentences of two artificial voices of Windows, which tell their mouth shapes: jaw r = 0.66, width r = 0.58, rounding r = 0.26; lips close at 66 % of p, b, m on average, 6-25 % at vowels; teeth 75 % at s, z.
Seven moods and eight moments of a spoken line were looked at on two of the valley's people.

### Known limitations

- Rounded lips ("oo") are found poorly; t, d and k are sometimes taken for p. Sound alone does not tell them apart well.
- Tested with artificial voices only, not with actors, music behind the voice or shouting.
- Shapes were tested with made meshes; no scanned head with the 52 shapes was at hand.
- No wrinkles, and no corrective shapes. `lookAt()` (T13.6) still wants a bone called *Head* and a face along +z; `watch()` does not.

## T26.8 Lights with patterns

A window pattern on the floor, a torch, a street lamp as it was measured: all of it is in the *Light* component, without a script. Off with `--no-light-patterns` (Studio: *Light Patterns*).

- **Pattern**: a picture that a spot light throws across its cone, or a point light all around itself (a map of all directions). *Whole Picture* makes the beam a pyramid with the picture's edges, as a
  projector or a window has. It can repeat, move (water, leaves) and be blurred. In colour.
- **Measured Profile**: an `.ies` file (LM-63, types A, B and C), as makers of lamps publish them. Straight down in the file is the way the light points. *Intensity* is its brightest direction;
  the list shows what was measured, in candela.
- **Changes**: *Flame*, *Pulse*, *Faulty Tube* or *Own Curve* ("0 1, 0.5 0.2, 1 1": seconds and brightness, over and over), how much and how fast. Every light goes its own way, or all with *Changes Together* at once.
  *Flame Moves* lets the light and its shadows dance.
- Files: *From File...* in the Inspector, or put them into `Content/Lights`. Examples there and the scene `Lights.achscene` are made by `Tools/samples/make_lights.js`; its profiles are made up, not measured.

### How it works

- One function, `LightBeam` (`WorldShared.hlsli`), gives cone, picture and profile. Surfaces, fur, particles, fog, ReSTIR, bounced light and the forward path all ask it.
- A profile becomes a picture of 64 x 256: around the lamp, and away from its axis by the square root of the angle, so that narrow beams keep their shape. 8 bits as sRGB: fine steps where it is dark.
- A picture is blurred by its mips: as large as a pixel, a fog cell, or what *Pattern Blur* says. The streamer keeps it at 1024 or below in memory while a light throws it.
- Changes are functions of time and the light's id. Nothing is stored: the same in every view, every player's game, and after loading.
- **Fog without dots.** Each fog cell looked at one point of its depth; near a lamp that made a grid of dots, for all lights since Phase 9. Now falloff and phase are averaged along the cell: with the angle seen
  from the ray's point nearest to the lamp, `dx / (h^2 + x^2)` is `d(angle) / h` (the variable of Kulla and Fajardo, EGSR 2012), so the falloff is exact, the phase has three Gauss points, cone and picture three points
  that change each frame.

Found on the way: things with *Cast Shadows* off still stopped rays towards lights (ReSTIR, reflections, bounced light); they are left out now by the instance mask. Cut-outs were solid for rays when the ray world was built without
its GPU path. Pictures that only a component or an effect names (flipbooks, patterns) were missing in packages.

![Patterns on; below, off](img/t268_lights.png)

### Cost

`Lights.achscene`, 2560x1440 at 67 %, seven local lights, six of them with something of it, three rounds: graphics 5.03 / 4.83 ms (with / without; busy 5.07 on average against 4.81), async 0.74 / 0.67 ms.
Fog for every scene: async 0.56 against 0.49 ms in the sample scene, 0.60 against 0.49 with 200 lights; graphics within noise.

### Verified

Self-test: profiles with a tilt table, one angle, a quarter, a half (90 - 270) and a flood light (type B), lumens against the exact numbers, eight broken files; flames, pulse, tube, curves, swaying.
Looked at: visibility buffer, forward, upscaled, ReSTIR, and a packaged game away from the project.

### Known limitations

- Rectangle and disk lights take the changes, not pictures or profiles. The sun takes neither.
- The glow of a lamp's own mesh does not follow its light's changes.
- No published profile of a real lamp was at hand; the reader was checked with files written for the test.
- *Flame Moves* draws the light's shadow maps anew in every frame.

## T26.9 Pictures in the picture

Films, cameras and things in 3D, on surfaces of the world and in menus. Off with `--no-live-pictures` (Studio: *Live Pictures*).

![A camera on monitors, a film on the wall and through a projector, things in a menu](img/t269_screens.png)

- **Screen** (component, *Add > Lights... > Screen*): the thing it is on shows a *Camera* of the scene, a *Film*, or what another screen shows. Resolution, pictures a second, brightness, *Reach* (further away it holds still).
  *Plain Picture* shows the picture as it is; without it the surface is lit as well. A light can throw a screen's picture (T26.8, pattern `live://Name`): that is a projector.
- **Films**: `.mp4`, `.m4v`, `.mov`, `.wmv`, `.avi`, whatever Windows can decode, with their sound (3D on a screen, plain in full screen). `Film.srt` beside `Film.mp4` holds lines to read, `Film.de.srt` those of a language.
- **Before the first level**: panel *Game > Films before the First Level*. Any key goes on. From a script: `playFilm("Content/Films/End.mp4", false)` waits until the film is over (`false`: cannot be skipped), `stopFilm()`,
  `filmPlaying()` or `filmPlaying("Screen")`; a button of an interface has the action `film:Content/Films/End.mp4`.
- **Thing** (part of an interface): a mesh, a class, or `entity:Name` / `entity:player` as it stands in the game now, clothes and pose included. Turn, tilt, zoom, light, turning by itself, and by mouse or right stick.
  *Thing*, *Turn* and *Zoom* can be bound, so one menu shows whatever is selected. An *Image* has the binding *Texture*, and shows a screen with `live://Name`.
- **Making a film with the engine**: `AcheronStudio --scene X --play N --frames N --capture-film out.mp4 [--capture-res 1920x1080]` writes H.264 with the game's sound.
- Example: `Content/Scenes/Screens.achscene` (`Tools/samples/make_screens.js`), menu `Content/Interface/Examples/Items.achui`.

![The film before the first level in a packaged game](img/t269_film.png)

### How it works

- `Render/LivePictures`: every live picture is a texture with a name; materials, lights and interfaces hold the name and never learn what fills it.
- Cameras are drawn by the same renderer as a second view, before the main one. *Camera Pictures a Frame* (1) is what a frame may spend: ten monitors share it in turn. A screen seen in its own camera shows the picture before.
- `Render/Film`: Media Foundation (part of Windows) decodes on a thread of its own, a few pictures ahead. The sound's clock leads; a late picture is left out. NV12 becomes colour on the GPU, with the film's own matrix and range.
- A thing in a menu has a small scene of its own, two lights, the engine's materials, twice the resolution, and a transparent background.
- Packages carry the films that components, scripts, interfaces and the game name, as files beside the package: films are compressed already and are read as they play.

### Cost

`Screens.achscene`, 2560x1440 at 67 %, with four screens, a film, a projector and four pictures in a menu, three rounds, while another program kept the processor busy: graphics 5.71 / 4.69 ms (with / without). CPU 0.27 ms a frame.
A film alone 0.02 ms on the GPU. A scene without any of it: 5.83 / 5.85 ms, noise.

### Verified

Self-test: a film of 96 pictures is written, read back in three rounds, each picture at its time and in its colours (within 3 of 255); lines of `.srt` files; slots; what a *Thing* asks for, its bindings, turning by itself and by mouse.
Seen: visibility buffer, forward, upscaled, switched off, the player in a menu, and a packaged game with the film, its lines, the level after it and a film that is missing (a warning, the game goes on).
`--ui` script: a key skips the first film, not the second.

### Found on the way

- Pictures of interfaces were shown too dark: colour textures were read as numbers. Menus with pictures look different now, and right.
- Textures were mirrored on the sides of the built-in cube and on the sphere.
- In split screen and other second views textures stayed blurred; every view asks for its own now.
- The edge between grass and soil on small terrains depended on how many textures were loaded before; it holds still now.
- The five reference pictures (`Tools/golden`) are new for these reasons and for the shared air of T26.3.

Repaired on 2026-12-25: the Studio built its interface before the two textures of a picture took turns, so a menu shown in the Studio read
the texture that was drawn in the same frame (found by GPU validation, `gbv_screens`; games were right). `LivePictures::turn()` now runs
before the Studio's interface.

### Known limitations

- Films are decoded on the processor. Their size is best kept at that of the screen.
- Pictures of cameras have cascaded shadows and no ray tracing, as every second view.
- Things on the menu's stage do not play animations by themselves: use an entity of the game. Glass is clear there.
- The level is still drawn behind a film in full screen.
- Sound was checked by numbers, not by ear.

### Code

`Render/LivePictures.*`, `Render/Film.*`, `Render/ThingWish.h`, `Shaders/World/LivePicture.hlsl`, `UI/InterfaceRuntime.cpp` (Thing), `Game/GameScreens.cpp` (full screen), `Content/GamePackager.cpp`.

## T26.10 Holes in the land

Entrances to caves, cellars and tunnels in a **Large Terrain**. Off with `--no-terrain-holes` (Studio: *Terrain Holes*): the picture is closed then; feet, rays and ways know the holes anyhow.

![Two stairs and a shaft in a meadow](img/t2610_meadow.png)
![The room below it](img/t2610_cave.png)

- **Making one**: *Large Terrain > Sculpt / Paint Mode*, brush **Hole** or **Fill Hole**, radius 1 to 150 m. Holes are saved with the sculpted tiles beside the scene and go into the package.
  What is below (walls, stairs, a ceiling) is built from anything: blocks (T25.3), meshes, classes. `--cut-land x,z,radius+x,z,radius` cuts them from the command line, for tools.
- **What knows them**: the picture in both paths, sun and lamp shadows, ray tracing, bodies, characters, wheels, ragdolls, cloth, foot placement, cameras, blows, rays of scripts, ways of agents, plants and grass.
- **Below the land** more than 1 m deep nothing is lifted to the surface any more: a character walks under a meadow another one stands on.
- **Light in caves**: neither the sky nor the wide light probes, which stand outside, reach below the land; what remains comes through the holes, from lamps and from the near probes.
- Example: `Content/Scenes/Cave.achscene` (`Tools/samples/make_cave.js`).

### How it works

- A tile holds an optional field: the distance to the edge of the nearest hole, 1/32 m, at every height sample. Tiles without a hole have none, on disk and in memory; old files read as before.
- For the GPU the height itself says it: 16384 m lower for each third of a quad that a sample lies in the hole. No new texture and no new read. Samples just inside are drawn into to the edge, triangles with three samples inside are left out.
- The ray tracing ground is made of 4 m quads; those at a hole are cut into 0.5 m ones whose border stays on the large quad.
- `groundFor(feet)` is what bodies ask instead of the height: the ground, or none in a hole and in a cave.

### Cost

`Cave.achscene`, 2560x1440 at 67 %, three rounds with / without, while another program kept the processor busy: meadow 7.83, 8.62, 8.10 / 8.51, 8.51, 8.56 ms, cave 5.56, 5.56, 5.65 / 5.38, 5.51, 5.68 ms: within noise.
A first version slowed the first seconds down by 1 ms a frame, as the ray tracing ground asked for a hole at every half metre; it looks at the distances first now.

### Verified

- Self-test of the tiles: the edge of a hole across four tiles is round within 5 cm, coarser levels know it, rays pass down and up through it and stop at the land from below, saving, reading, filling.
- Self-test of bodies: a ball and a character fall in, a ball beside it stays up, a ball and a character in the cave stay down, the brush fills the hole.
- The sample's walker goes down one stair, through the room, up the other and back over the room, again and again; the same in Debug without a message. A packaged game of it runs clean.
- Seen: visibility buffer, forward, cascades, without ray tracing, snow, holes without any walls. The five reference pictures are unchanged.

### Found on the way

- `--package` on the command line failed for terrains made from a height map: the terrain was not opened yet. It is now.

### Known limitations

- A hole without walls has an edge of straight pieces of about half a metre. Stones, a frame or walls belong there.
- Only large terrains have holes, not the small *Terrain*. A hole goes through the surface; overhangs are meshes.
- Above ground, rooms more than about 8 m away still get too much light from outside through the wide probes; only what lies below the land is corrected.
- Water does not know caves: a cave below the level of the sea or a lake is drawn flooded.

### Code

`Content/TerrainTiles.*` (field, `hole`, `editHoles`), `World/Terrain.cpp` (`groundFor`), `World/LargeTerrain.cpp` (brush), `Render/TerrainSystem.cpp`, `Shaders/World/Terrain.hlsli` (`TerrainHeld`, `TerrainGone`, `TerrainUnderLand`), `DdgiCommon.hlsli`.

## T26.11 Motion matching

A state of an animation graph that is given a heap of clips and no transitions. Several times a second it looks in all of them for the moment whose pose and further path fit the body and the wish best, and goes on from there.
Off with `--no-motion-matching` (Studio: *Motion Matching*): the state plays the going clip with the nearest speed and the controller moves the character.

![Led by its clips, followed by its clips, and the player](img/t2611_walkers.png)
![The graph: one state](img/t2611_graph.png)

- **Making one**: *A.Graph*, right click, *New Motion Matching State*, then **+ All Clips Of That File** or clips one by one. While the game plays, the panel names the clip and the moment.
- **Clips Move The Character** on: root motion leads, the controller only says where to. Feet are truest, starts and turns take the time they take. Off: the controller moves as always and the clips follow; quickest answer to the keys.
- **Follow The Path** against **Keep The Pose**: more of the first answers sooner, more of the second is smoother. **Hold Standing Feet** keeps a foot that stands in the clip where it is.
- The wish comes from the *Character Controller* by itself: keys, `move(...)` and `moveTo(...)` of scripts, agents. Without a controller the way the entity is moved counts.
- Clips need nothing marked. Useful is a set of idle, walk and run in the wanted speeds, starts, stops and turns. glTF animations may carry `extras` `{"looping", "rootMotion", "rootBone"}`; `Tools/samples/convert_moves.py` puts a root bone on the ground below clips that have none.
- Example: `Content/Scenes/MotionMatching.achscene` (`Tools/samples/make_walkers.js`), 28 clips of Microsoft Rocketbox (MIT, `Content/Valley/People/LICENSE.md`). Two people walk the same round, one led, one followed by its clips; the third is played with W A S D.

### How it works

- Clavet, *Motion Matching and The Road to Next-Gen Animation* (GDC 2016); numbers, normalisation and bounds after Holden and others, *Learned Motion Matching* (SIGGRAPH 2020), without the learned part.
- Every 1/30 s of every clip is a row: place and facing in 0.2, 0.4 and 0.7 s, speed of the hips, place and speed of each foot. Blocks of 16 rows have bounds, whole blocks are left out. The search is exact: the self-test compares it with looking at every row.
- It looks when the wish changes, when a clip ends, and ten times a second, but stays where it is unless another moment is clearly better. Jumps are blended by inertia (Bollo, T22.1).
- What the clips lack is added in small doses: up to 160 degrees/s of turning, 0.85 to 1.2 times the pace.
- A standing foot is held with a two-bone solve in the space of the ground, also on lifts, and let go within 0.06 s when it is lifted.

### Cost

0.013 ms a frame and character with pose and feet, 0.002 ms a search in 1524 moments; the set is built once in 8 to 10 ms (self-test, processor).
The scene at 2560x1440 with 67 %, three rounds on / off: 4.83, 4.86, 4.90 / 4.99, 4.82, 4.87 ms graphics: within noise, as expected.

### Verified

- Self-test, both ways of moving: stand, walk, right angle, stop, turn back, run, slant, stop. Every wished speed is reached within 1.13 s (walk 0.47 s, right angle 0.45 s, stop 0.88 s, turn back 1.13 s, run 0.32 s, stop from a run 0.80 s), within 7 degrees. Feet that stand slide 0.06 m/s on average led by clips and 0.09 m/s followed by them; without holding them it was up to 0.45 and 0.67 m/s on turns.
- A graph file keeps all settings; switched off it plays a going clip.
- The scene, over and over for 50 s; the player by keys; the packaged game; the debug layer: no message. The five reference pictures are unchanged.

### Found on the way

- Root motion and bent moves ignored that a mesh is turned inside its character, as imported people are: they went backwards. Corrected; and if clips go the other way than the character looks, the log says to turn the mesh.
- *Feet On The Ground* took people who look along -z for hoofed: their toes were not looked at.
- A clip or skeleton as the first thing asked of a glTF file gave a wrong warning.

### Known limitations

- It is as good as its clips. These have no curves and no steps to the side: curves are walked by turning, and a character that has to look somewhere else while it goes needs such clips.
- Led by clips a character goes only as fast as they do, times 1.2.
- A single frame of a jump can still move a standing foot by a few centimetres.
- The scale of the mesh is not taken into account, nor is what a network game predicts: there, let clips follow.
- The people are old models with few triangles; they show motion, not looks.

### Code

`Anim/MotionMatch.*`, `Anim/MotionMatchCheck.cpp`, `Anim/AnimGraphAsset.*` (state `Match`), `Anim/AnimSystem.cpp` (`wishOf`, `turnInside`), `Physics/SimPhysics.cpp` (wish of a controller), `Editor/AnimGraphPanel.cpp`.

## T26.12 Crowds

Characters get new poses as often as one can see it, and nobody has to set anything up for it.
Off with `--no-crowd-lod` (Studio: *Crowd Animation*): everybody gets a pose every frame, as before.

![500 people who walk to places of their own](img/t2612_crowd.png)

- **Near**: a pose every frame, always for the player, for heroes, for whoever aims, is hit, held, falls or speaks close by, and for characters with moving cloth bones.
- **Farther away**: fewer poses, blended in between, so that they still move in every frame.
- **Farther still**: what is shown stays for a few frames, because a step of the body would be less than a pixel.
- **A few pixels tall** (26 and less): characters with the same meshes, graph, state, inputs and pace show the pose of one of them. Four of them are never in step. One whose game asks something of its graph gets its own pose in the next frame; its steps and other events are still sent.
- **New Poses A Frame** (`--crowd-poses n`, 200) is the limit. When more are due, all wait longer by the same factor.
- It goes by pixels: a tele lens or a larger window makes poses more frequent by itself; with several players the nearest view counts.
- The game reports its average processor time by part at the end of a run with `--frames`; the Studio adds a line *Crowd*.
- Example: `Content/Scenes/Crowd.achscene`, 500 people with agents and motion matching (`node Tools/samples/make_crowd.js [people]`).

### How it works

- The error of a line between two poses is a t² / 8 with a = 25 m/s² for hands and feet of a walker, that of a pose that stays is 1.4 m/s times t. Both are kept below half a pixel (`CrowdSettings::error`), which gives the two times. Similar budgets by size on the screen are described by Ubisoft for *Assassin's Creed Unity* (GDC 2015); the rule here is my own.
- Blends are made of finished matrices, for skin and bones, by the threads that also make the poses. Time that no pose was made for is given to the graph with the next one, so clips and transitions keep their speed.
- A clip that moves its character does so evenly until the next pose.
- Those that share a pose share the skinned vertices and the shape for ray tracing, too; the level of detail is that of the nearest of them.
- The renderer leaves alone what stands still: no palette, no skinning, no bounds. Shapes for ray tracing follow once a limb is about two pixels off.

### Cost

500 people, packaged game, 1600x900 with 67 %, 900 frames; the same square without people is subtracted. RTX 4070 Laptop, while a validation ran beside it.

| | on | off | empty square |
|---|---|---|---|
| Processor, work a frame | 3.91, 4.02 ms | 6.80 ms | 1.10, 1.04 ms |
| of it the people | **2.8 to 3.0 ms** | 5.7 ms | |
| Graphics | 5.2 ms | 8.1 ms | 2.1 ms |
| Frames per second | 176 | 115 | 400 |

Studio at 2560x1440 with 67 %, three rounds on / off: 10.06, 7.57, 7.55 / 9.28, 9.31, 9.30 ms graphics, 95, 123, 124 / 100, 100, 101 frames per second. The first round is an outlier: the validation beside it uses the same graphics card.

### Verified

- Self-test: against a pose every frame a limb is at most 0.63 pixels off at 12 m (87 poses in 240 frames), 0.47 at 30 m (54), 0.33 at 60 m (38). 3000 people stay within the number of poses. 56 of 60 share a pose at 85 m, one of them hears its game after one frame, and nothing moves more than 7.4 cm in a frame when they come near.
- Pictures with and without it next to each other: as sharp, with the same shadows; people are at other moments of their steps.
- The five reference pictures are unchanged; debug layer: no message.

### Found on the way

- More than 8192 changed shadow casters throw away every shadow page. Eight spheres for each part of a person reached that with 260 people. Small ones now have one: shadows of the crowd 1.5 to 1.2 ms.
- Agents got past each other on one thread, now on several: 0.43 to 0.2 - 0.3 ms.

### Known limitations

- What is seen between two poses is up to one pose late: at 30 m about 0.08 s.
- Characters with *Dynamic Bones*, inverse kinematics or a bone that aims always get every pose, also far away.
- While somebody shares a pose, its own graph stands still. A state that ends by its own time is only shared if it loops.
- People are not drawn as pictures; each one keeps its meshes, 2 or 3 here.

### Code

`Anim/Crowd.*`, `Anim/CrowdCheck.cpp`, `Anim/AnimSystem.cpp` (`updateSceneAnimations`, `poseShown`), `Render/WorldRenderer.cpp` (`InstancePrep::from`, `SkinSlice`), `World/Navigation.cpp` (`walk`).

## T26.13 Feel and loudness

![Mixer with its loudness window](img/t2613_mixer.png)

**Loud sounds make room.** A game has louder and quieter things than speakers can play next to each other. Once something louder than *Loudest* (-8 dB) is heard, everything that is in the window goes down by as much as it lies above; what is then more than *Range* (36 dB) under the loudest is not heard, and is not mixed. Afterwards it opens again with *Back* (20 dB/s). Give an explosion a volume of 8 or 16 and it is one, and the wind is gone for a moment.

- *Sound > Mixer*: *Make Room* with its three values, and *Yields* for each bus. World, Ambience and Music are in it, Voice and UI are not.
- Off with `--no-loudness-window` (Studio: *Loudness Window*). A project with nothing louder than -8 dB sounds as before.

**Gamepads vibrate.**

- Script and graph: `vibrate(low, high, seconds, radius)`, the heavy and the light motor. With a radius those near the entity feel it, weaker with the way; without one the player that it is, or everybody.
- **Camera Shake**: *Vibration* (0.7) gives part of the shaking to the hands.
- Effect: *Gamepads Feel It* with both motors, seconds and radius.
- With several players each pad gets what its own player feels. Several at once: the strongest counts. It stops in the pause, without focus and at the end.
- The menu has *Vibration of the gamepad*. Off with `--no-vibration` (Studio: *Gamepad Vibration*).

**Voices by language.** `Line.de.wav` beside `Line.wav` is what is heard in German; a line without one is heard as it is. It holds for sounds, dialogues, cutscenes and faces. Scripts and stories name only `Line.wav`. The menu shows *Spoken language* once there are lines in a second one; *As the texts* is the standard. *Languages* in the Studio says how many are recorded.

### How it works

- The window works in blocks of the mixer, with the level each voice has right now at the ear (its sound, volume, distance and buses). The idea is from Anders Clerwall, *How High Dynamic Range Audio Makes Battlefield: Bad Company Go BOOM* (GDC 2009); code and numbers are my own.
- Vibrations are a list in the scene, like the blasts of the air (T26.3). `Players::feel` finds for each pad what reaches it; the window sends it on through XInput only when it changes.

### Verified

- Self-test: a loud sound 18 dB above the window lowers a quiet one by as much and itself comes out unchanged, and the quiet one comes back exactly; a voice is not lowered; which pad feels what at which distance; one line with and without a German recording.
- In a running game: a bang 6 m away gives 0.63 on the heavy and 0.28 on the light motor. In the recorded sound it lowers the others by 13.1 dB, with the window off by nothing. With `--language de` the German file is heard, with `en` the other.
- Menu looked at in English and German. Debug layer: no message.
- Cost: sound 0.014 ms a frame with and without the window. Nothing on the graphics card.

### Found on the way

- The test of a pack that searches for the player failed once in six: the search has some chance in it, and once they found the player behind the wall. The player now leaves the place.

### Known limitations

- **No gamepad was connected**: what is sent is tested, not how it feels. The motors in the triggers of some pads are not used.
- The window was judged by numbers, not by ear.
- Loudness is the measured level, not weighted by how ears hear low and high tones.

### Code

`Audio/Mixer.*` (`windowed`), `Audio/Sounds.*` (`spokenPath`, `spoken`), `World/Vibration.*`, `Game/Players.cpp` (`feel`), `Platform/AppWindow.cpp` (`sendVibration`), `Game/GameScreens.cpp`, `Editor/SoundPanel.cpp`, `Editor/EffectPanel.cpp`.

## T26.14 Patches and add-ons

![An add-on is gone: the menu says which one the saved game needs](img/t2614_needs.png)

A game that was given out can be changed and grow with small files that lie beside its package.

- **Patch**: *File > Make a Patch for a Packaged Game...*, or `--package <folder> --patch-for <folder of the game>`. It holds what is new or different, and names what is gone. The player puts `Data/Patch1.achpatch` beside `Data/game.achpak`. Every patch holds everything since the game was given out, so only the newest that fits is used, and one for another version of the game is left out.
- **Add-on**: *Game > Levels and Saves > Add-ons* gives it a name and levels; *Make It...*, or `--package <folder> --patch-for <folder of the game> --addon <name>`. It holds only what the game does not have and goes into `AddOns/`. Changed things of the game itself are left out and named: those belong in a patch. Materials and lines of a language it brings are added to those of the game.
- **In the game**: `addOns()` gives a list of [name, first level] for `loadLevel()`; interfaces have the list *addOns* with `name` and `level`. A package without add-ons does not contain their levels.
- **Saved games** name the add-ons whose levels were visited. Without one of them the save stays where it is, the list says *(needs: ...)*, and loading opens the menu with the reason, also for the quick key. The same place now says why a save cannot be loaded for other reasons.
- `--no-parts` starts the game without patches and add-ons.
- Keep the folder of what you gave out: patches are made against it.

### How it works

- Each package has a number of its own. To make a part, the whole project is cooked once more and compared entry by entry, byte by byte, with the one that was given out. That needs the same project to give the same bytes each time; the self-test packs twice to be sure.
- A part is a package like the other, compressed in the same blocks. Pages of meshes and tiles of textures keep their place within a block of 64 KiB, so they are streamed from it as from the game.
- When the game starts the lists are put together: an entry of a patch takes the place of the old one, one of an add-on never does.
- Terrain tiles and films lie beside the package; a part brings those that are new or different.

### Verified

- Self-test: packed twice without a difference; a patch for one text and one level holds these two; an add-on brings one level and one line and leaves two changed things of the game; a patch is refused by another build.
- With packaged games, debug layer without a message: a game of 115 MB gets a tower in its second level by a patch of **2.4 KB**. The add-on *Lights* has 0.17 MB; its level opens, is saved, is refused without the add-on in English and German, and loads again with it.
- `Cove.achscene` as an add-on of a small game: 406 entries, 2.4 GB, streamed; the picture is that of the Cove packaged alone.
- Making a part takes as long as packaging: 1 minute for the Cove.
- No cost while the game runs.

### Found on the way

- Two prefabs of the engine got new ids at each start and would have been in every patch.
- The test of the faces failed once: one who speaks may look aside for as long as is measured. It now always begins the same.

### Known limitations

- The program, its shaders and `GameModule.dll` are not in a patch. A patch made with another version of the engine works only if the formats are the same; give out the whole game then.
- A changed thing is there as a whole: one new line in a large level brings the level, though not its other cells.
- An add-on knows the game as it was given out, not a patch that came after it.
- Nothing is downloaded, signed or encrypted, and shops are not connected.
- In a game on several computers everybody needs the same parts; that is not checked yet.
- Only levels tie a save to an add-on; a thing of an add-on that is carried into a level of the game does not.

### Code

`Content/AssetCooker.cpp` (`PackageInfo`, `writePart`, `PakReader::add`, `checkParts`), `Content/GamePackager.cpp`, `Editor/GamePanel.cpp` (`packageGame`), `Game/GameSession.cpp` (`missing`, `trouble`), `Game/GameScreens.cpp`.

## T26.15 World map

![The valley with the small map, and the full map with places, the player and a mark set by logic](img/t2615_map.png)

- **World Map** (*Create > World Map*) says which part of the level is on the map: size, picture, whether the unknown is hidden, how far a player sees, and how finely it is remembered. A height other than 0 makes it one storey; the map with the player in it is shown.
- **The picture** is taken from above by the engine: the button *Take the Picture from Above* in the Inspector, *File > Take the Map of This Level*, or `--make-map` with `--frames`. It goes to `Content/Maps/<Level>.png`; height lines on request. Any other picture (a drawn one) works as well.
- **Map Mark** on any entity: label, kind, icon, colour, shown or not, known from the start, held at the rim when it is outside.
- **The widget** *Map* in interfaces: follows somebody, metres across, zoom, drag, turning with the view, which kinds of marks, colour of the unknown. Mouse, wheel, right stick and triggers. Events: `chosen` on a mark, `clicked` on the land, with `temp.mapMark`, `temp.mapLabel`, `temp.mapX`, `temp.mapZ`.
- **Ready-made**: `Content/Interface/Map.achui` (M or the pad's Back button, the *Map* action) and `MiniMap.achui`, which the HUD shows bottom right. In a level without a World Map neither appears.
- **Logic**: `markOnMap(entity, shown, label, kind)`, `revealMap(place, radius)`, `mapSeen(place)`. What was seen is saved with the game.

### How it works

- A camera with a view of 12 degrees looks straight down on one piece of 440 m at most after the other. Each piece is a finished frame of the renderer without fog, clouds, weather and shadows. They are put together by the height of the ground, so that hills do not shift at the rims.
- The ground is as fine as if seen from near (`RenderView::groundFromNear`): from far above, the coarse bed of a river lies higher than its water.
- Clear water from straight above shows its bed. Rivers, lakes and the sea are tinted from their curves and levels instead.
- What was seen is a grid of at most 512 x 512 cells. The widget draws the unknown as a soft grid over the picture, whole rows as one piece.

### Verified

- Self-test: places, storeys, what was seen, saving; the widget's following, zoom, drag, choosing a mark, and a level without a map.
- The valley (4096 m): 100 pieces, 2048 x 2048 pixels, half a minute, no seams visible.
- Packaged valley: small and full map, English and German, a mark set by logic, what was seen after loading a saved game; no message of the debug layer about it.
- Cost of the small map, three rounds at 1440p: 17.38 ms with, 17.41 ms without, which is noise.

### Found on the way

- The list of clusters to clear was longer than one dispatch may be in the first frames of the valley, so it was not cleared. It is now cleared in rows.
- **Short of video memory the pool of cluster pages changed its size every second and dropped all pages each time**: while it grew, the old pool counted as memory of others. Both pools count now, and after a shortage it waits longer each time before it grows.
- A picture in an interface vanished when its finest mip map had to go. Now it is drawn from the finest one that is there.

### Known limitations

- Trees near the rim of a piece lean by up to 6 degrees.
- Only the ground of terrains is used to put pieces together; on tall buildings rims can show.
- No round map; the opening of the unknown shows its cells of 16 m when zoomed in.
- Marks were not tried with a real gamepad.
- A picture taken again keeps the memory of the old one until the Studio is closed.

### Code

`World/WorldMap.*`, `Editor/MapMaker.*`, `Editor/GamePanel.cpp` (`takeMap`, `keepMap`), `UI/InterfaceRuntime.cpp` (`drawMap`), `Game/GameScreens.cpp`, `Content/ClusterStreamer.cpp` (`wantedPoolPages`).
