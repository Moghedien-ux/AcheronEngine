# Phase 20 — Living light

General tools every scene gains from. What flies or floats through a scene is the game designer's.

## T20.1 — God rays (2026-12-23)

Shafts of sunlight between leaves, trunks and pillars.

![Forest at 6:20 in the morning, off and on](img/t201_forest.png)
![The hero scene at 6:35](img/t201_hero.png)

### Technique

The froxel fog scatters the sun too, but a froxel is about 16 pixels wide, so gaps between leaves vanish in it. This is a
separate, thin mist that only the sun lights, marched per pixel at half resolution through the sun's shadow maps.

- **March** (`GodRayMarchCS`): 12 jittered steps up to the surface or the range, denser near the camera. Each step asks the
  shadow map whether the sun is there. It keeps two numbers: the light of the lit mist and what it would be without shadows.
  The froxel fog in front dims both; the cloud shadow is read once, at the middle of the lit part.
- **Filter** (`GodRayFilterCS`): 5x5 by depth, then 92 % of the last frame, moved along with the camera and held to the
  range of the neighbours. Nothing is reused where an edge has moved away.
- **Apply** (`GodRayApplyCS`): full resolution, four neighbours by depth, times the phase function (the fog's anisotropy)
  and the sun colour.
- **Shade makes a ray.** The light is scaled by how much of the ray lies in shadow. Air that is lit all along gets none, so
  open landscapes keep the clearness the fog gave them. That is why the froxel fog's sun term stays as it is: the rays are
  added where shadows cross the air. The step planned to correct the froxel term instead. That could show only as much as
  the height fog holds, which is nothing in a highland forest.
- **Shadow pages in mid-air** (`VsmMarkAirCS`): the virtual shadow map draws only the pages some visible surface needs.
  One ray per 16x16 pixels asks for 8 more points of level 6 (texels of 6 cm, pages of 8 m), other ones every frame. Pages
  stay for 240 frames after their last use, so all that is needed is there after a few frames. Until then a step counts as unknown and is left out.
- With `--csm` the march reads the cascades. It works in the forward path as well.

Sources: Toth & Umenhoffer 2009 (interleaved sampling of single scattering); Vos, GPU Pro 5 (Killzone Shadow Fall).

### Fields and switches

| Where | What |
|---|---|
| Environment: God Ray Density | extinction of the mist in 1/m, default 0.004, the same at any height; 0 = none |
| Environment: God Ray Range | metres from the camera, default 60; fades out over the last 30 % |
| Rendering panel: God Rays, `--no-god-rays` (editor and game) | off = the picture and cost before |

Rain-wet air (weather wetness) doubles the density. No rays without volumetric fog, without a sun, or in orthographic views.

### Cost

2560x1440 out, render scale 0.67, mean of three rounds on and off in turn (ms):

| Scene | march | filter | apply | shadow pages drawn | graphics frame span |
|---|---|---|---|---|---|
| Hero, `--time 6.6` | 0.108 | 0.037 | 0.067 | 1.89 -> 2.39 | 14.87 -> 15.34 (+0.47) |
| Forest, `--time 6.3` | 0.107 | 0.036 | 0.067 | 0.71 -> 0.92 | 11.60 -> 11.99 (+0.39) |
| `--phase3-demo` | 0.118 | 0.032 | 0.045 | 0.04 -> 0.05 | 5.19 -> 5.46 (+0.27, rounds 0.15 to 0.44) |

The three passes cost 0.2 ms. The rest is shadow pages in the air: moving leaves make them be drawn again. The hero scene was over its
14 ms before and is further over with rays; fewer or coarser pages in the air are the first thing to try.

### Code

`Shaders/World/GodRays.hlsl`; `VsmMarkAirCS` in `Vsm.hlsl`; `AtmosphereRenderer::addGodRayPasses`; the call and the page
marking in `WorldRenderer.cpp`; fields in `Components.h` and `Scene.cpp`.

### Verification

- 24 runs with the debug layer: 0 errors (forest, hero, creature, combat, phase3, four views, forward, cascades).
- Off against the build before: RMSE 0.016 (phase3) and 0.072 (forest) of 255, no 8x8 block over 6.
- Steadiness, frame N to N+1: phase3 3.167 with rays and 3.211 without; forest in wind 4.67 and 6.02; forest while the
  camera moves 5 cm per frame 32.74 and 32.98. The rays add no flicker.

### Limits

- Only the main sun or moon; lamps light the froxel fog only.
- Shadows come from 6 cm texels: the shaft of a single twig is not seen.
- Glass and water lie in front of the rays: translucent surfaces are drawn after them and do not receive them.

## T20.2 — Beauty pass over the renderer (2026-12-24)

Pictures of the hero, creature and forest scenes at 7:00, 12:30, 18:36 and 22:00, then a list of what looked poor and is not one scene's fault.

![Before: hero, creature, forest at 7, 12:30, 18:36, 22](img/t202_before.png)
![After](img/t202_after.png)
![Sunset to moonlight: 19:36, 20:12, 20:48, 22:00](img/t202_dusk.png)

| What looked poor | What was done |
|---|---|
| Night was black: moonlight had no shadow and no sky, the exposure stopped at its minimum | the moon becomes the main light, the sky glows, the eye adapts further |
| No twilight: the sky was lit by a sun that had already been faded out | the sky keeps the full sun until it is 9 degrees below the horizon |
| A sun behind the planet still lit air and clouds deep red | bug: the transmittance table knows no planet; its horizon is applied where the table is read |
| Shade under trees nearly black beside bright grass and sky | local exposure |
| The hero scene over its 14 ms | cheaper shadow pages in the air, occlusion and metering |

### Technique

- **Night and Twilight.** Above -9 degrees the sun is the main light as before. Below, the moon takes its place in the same slot: virtual shadow map,
  fog, clouds, god rays and sky all follow it without code of their own. Direct light of the sun is zero before that and moonlight
  starts from zero, so nothing jumps: the mean of the forest picture is 23.7 at 20:46.5 and 23.7 at 20:47.1. A faint glow of the sky (`nightSky`)
  lights moonless nights.
- **The eye in the dark** (`ExposureCS`): below the minimum luminance the exposure keeps up at first, then less and less, at most 4 stops. Twilight is
  readable and night stays darker than day. Once used to the dark, dim colours lose saturation and shift to blue (Purkinje); lamps and fire keep theirs.
- **Local exposure** (`LocalExposure.hlsl`): log luminance at an eighth of the resolution, split into regions and detail by a guided filter
  (He et al. 2010), so no halos at edges. Regions darker or brighter than the exposure are moved towards it by a share; detail is untouched.
- **Planet shadow** (`SampleSunTransmittance` in `Atmosphere.hlsli`): the transmittance table times a smooth step around the horizon seen from that height. Always on, a bug fix.

### Cheaper in every scene

- **Shadow pages only god rays read** follow moving leaves every 4th frame. A request carries a bit "only air" which any surface overwrites. Coarser pages
  (level 7) were tried first and saved nothing: fewer pages, but each with more trees.
- **Ambient occlusion**: steps farther than 12 pixels read a depth picture thinned out 4x4 (one pixel as it is, another one every frame) instead of jumping
  through the full one. Mean of the occlusion view 190.1 against 190.0 (hero), 231.4 against 231.4 (phase3).
- **Metering** reads one pixel of 2x2.

### Fields and switches

| Where | What |
|---|---|
| Rendering panel: Night and Twilight, `--no-night-light` (editor and game) | off = night, exposure and sky as before, except the planet's shadow |
| Rendering panel: Local Exposure, `--no-local-exposure` | off = no pass, the picture as before |
| Environment: Moon Brightness, Night Sky Glow | factors, default 1; 0 = none |
| Environment: Lift Dark Regions (0.25), Lower Bright Regions (0.2) | share of the distance to the exposure that is taken away |

### Cost

2560x1440 out, render scale 0.67, mean of three rounds in turn, graphics frame span in ms. "Before" is the build of T20.1.

| Scene | before | after | after, both switches off |
|---|---|---|---|
| Hero, 12:30 | 15.30 | 14.57 | 14.54 |
| Hero, 22:00 | 17.71 | 15.98 | 17.34 |
| Forest, 12:30 | 5.58 | 5.55 | 5.43 |
| `--phase3-demo` | 5.69 | 5.80 | 5.64 |
| Creature | 10.24 | 10.03 | 9.97 |

Rounds differ by up to 0.8 ms (a build and shader checks ran on the CPU at times), so differences under 0.2 ms say nothing. By pass, hero scene: Local Exposure 0.075;
GTAO 0.730 + denoise 0.087 -> far depth 0.045 + 0.380 + denoise 0.092; VSM Render Pages 1.87 -> 1.56, with rays off 1.42.
**The hero scene is still over its 14 ms** (0.6 ms at noon, 2.0 ms at night). Material Resolve, 3.9 ms, is the largest pass; that is work for T16.5.


### Code

Time of day block and passes in `WorldRenderer.cpp`; `Atmosphere.hlsli` (`NightGlow`, `SampleSunTransmittance`), `Exposure.hlsl`, `LocalExposure.hlsl`, `Post.hlsl`,
`Gtao.hlsl` (`GtaoFarDepthCS`), `Vsm.hlsl` (`VsmMarkAirCS`, `VsmAllocCS`), `AtmosphereRenderer::addGtaoPasses`; view constants `trueSun`, `moonDisk`, `nightSky`.

### Verification

- Both switches off at noon: mean of the hero picture 91.5 / 97.3 / 54.4, the same as before the step (before the changes to occlusion and metering).
- Debug layer: hero at night, forward with cascades at dusk, four views, time flowing through the change from sun to moon, all off, dawn: 0 errors. Self-test passed.
- Validate row `dbg_night`.

### Limits

- From about 20:00 to 20:50 the ground is much darker than the sky. That is how twilight is, but a game that plays then wants lamps, or a higher Night Sky Glow.
- Only one light casts through the virtual shadow map: no moon shadows while the sun is above -9 degrees.
- Not done from the list of the step: mist that gathers in hollows. Height fog and fog volumes (T7.9) let a designer place it; doing it by itself needs a map of
  how deep each place lies in its surroundings.
- Leaves let light through since T8.2 and plants darken the ground by occlusion and contact shadows; the pictures showed nothing to add there.
