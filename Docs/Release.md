# Release notes

Acheron is a game engine written from scratch in C++23 and DirectX 12: an editor (Acheron Studio), a runtime, and a packager that turns a project into a folder that runs on its own.

## Requirements

- Windows 10 or 11 (64 bit).
- A graphics card with DirectX 12, mesh shaders, Shader Model 6.6 and ray tracing. Everything was developed and measured on one computer, an RTX 4070 Laptop. Other cards, and AMD or Intel at all, have not been tried.
- To build it: Visual Studio with C++, CMake and Ninja (see [README](../README.md)).

## Make a game

1. Start `AcheronStudio.exe` and choose **File > New Project**. Five starting points show a small scene each. They are there to try the tools, not games.
2. Build the scene, make classes, scripts and animations ([Studio](Studio/AcheronStudio.md)).
3. Press **Play** and visit everything once. The package then knows which shaders the game needs at its start.
4. **File > Package Standalone Game**. The folder contains everything, nothing has to be installed.

From the command line: `AcheronStudio.exe --hero-demo --frames 60 --package <folder>` makes the hero demo.

## What is in it

| Area | Where to read on |
|---|---|
| Virtual geometry, virtual shadow maps, worlds with double precision | [Phase 10](Graphics/Phase10.md) |
| Terrain up to 16 x 16 km, biomes, grass, trees, snow and mud | [Phase 11](Graphics/Phase11.md) |
| Ocean, rivers, lakes, waterfalls | [Phase 12](Graphics/Phase12.md) |
| Skin, eyes, hair, fur, cloth | [Phase 13](Graphics/Phase13.md) |
| Particles, post-processing, upscaling | [Phase 14](Graphics/Phase14.md) |
| Streaming, quality presets, dynamic resolution, packages | [Phase 15](Graphics/Phase15.md) |
| Hero, cinematic camera, the budget of a frame, this release | [Phase 16](Graphics/Phase16.md) |
| Classes, scripts, C++ modules, levels, saved games | [Phase 21](Gameplay/Phase21.md) |
| Animation: graphs, clips, events, control of the rig | [Phase 22](Gameplay/Phase22.md) |
| Rigs, clothing, ragdolls | [Phase 23](Gameplay/Phase23.md) |
| Navigation, AI, quests and dialogue, interface | [Phase 24](Gameplay/Phase24.md) |
| Physics, vehicles, building, sound, 2D and split screen, multiplayer, destruction, languages | [Phase 25](Gameplay/Phase25.md) |

## Speed

Hero scene at 2560 x 1440 (67 % render scale): 14.0 ms of the graphics card, day and night; 95 % of the frames within 16.1 ms at noon and 16.7 ms at night. Every pass has its own time in the editor and in the `--frames` summary.

## In the finished game

Settings menu with picture, sound, controls (keyboard, mouse, gamepad), general (language, text size, subtitles, colour vision) and saved games. The first start on a computer takes some seconds longer, because the graphics driver translates the shaders for the card; the window says so. If the game crashes, a report stays in the folder of the saved games on that computer and is sent nowhere.

## Known limits

- Tried on one computer. Not tried: other graphics cards, real gamepads, two real computers in one network game, more than two players. Nobody has judged the sound by ear.
- Packages made before this release must be made again (new package format, new sound format).
- Multiplayer is for a local network: no encryption, no lag compensation, no matchmaking.
- Texts run from left to right only.
- No HDR output, no frame generation, no consoles.
- Each phase document ends with the limits of its features.
