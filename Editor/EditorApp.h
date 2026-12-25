#pragma once

#include "AnimGraphPanel.h"
#include <Acheron/Story/Sequence.h>
#include <Acheron/Game/NewProject.h>
#include <future>
#include <set>
#include "CombatDemo.h"
#include "LogicGraphPanel.h"
#include "MapMaker.h"
#include "UiScript.h"
#include <Acheron/Anim/ClipEdit.h>
#include <Acheron/Anim/ControlRig.h>
#include <Acheron/Anim/Retarget.h>
#include <Acheron/Audio/SpatialAudio.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Content/Garment.h>
#include <Acheron/Content/MaterialGraph.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/Gfx/Gfx.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/Render/DynamicResolution.h>
#include <Acheron/Render/LivePictures.h>
#include <Acheron/Render/WorldRenderer.h>
#include <Acheron/Script/ScriptRuntime.h>
#include <Acheron/UI/Ui.h>
#include <atomic>
#include <thread>
#include <Acheron/UI/UiRenderer.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Content/GamePackager.h>
#include <Acheron/Game/GameScreens.h>
#include <Acheron/Game/GameSession.h>
#include <Acheron/Net/NetGame.h>
#include <Acheron/Game/Players.h>
#include <Acheron/World/Sprites.h>
#include <Acheron/Entity/GameModule.h>
#include <Acheron/VFX/Effect.h>
#include <Acheron/World/Building.h>
#include <Acheron/World/Breaking.h>
#include <Acheron/World/Prefab.h>
#include <Acheron/World/GameCamera.h>
#include <Acheron/World/Hero.h>
#include <Acheron/Anim/Ragdoll.h>
#include <Acheron/World/Navigation.h>
#include <Acheron/Mind/Mind.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/Levels.h>
#include <Acheron/Anim/Crowd.h>
#include <array>
#include <deque>
#include <filesystem>
#include <map>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>

namespace acheron::editor
{
    bool makeExampleSounds(const std::string& root);  // T25.6: Content/Audio/Examples
    bool makeExampleSprites(const std::string& root);  // T25.7: Content/Sprites/Examples and the levels and classes that use them
    bool writeImagePngWic(const std::string& path, const u8* rgba, u32 width, u32 height, u64 rowPitch);

    using ecs::EntityId;

    struct EditorOptions
    {
        u32 frames{ 0 };          // smoke test: exit after N frames
        std::string screenshot;   // smoke test: capture the last frame as BMP
        std::string openScene;
        std::string importGltf;
        std::string select;       // select an entity by name on startup
        bool debugLayer{ false };
        bool gpuValidation{ false };
        bool psoReport{ false };   // log PSOs compiled on the render thread after frame 10 (T6.4)
        bool noPsoWarmUp{ false }; // skip the start-up compile of ShaderCache/pso_cache.bin (T6.4)
        bool selfTest{ false };   // exercises undo/redo, duplicate, save/load and play mode
        bool noWorld{ false };    // diagnostics: skip the world renderer
        bool noUi{ false };       // diagnostics: skip UI drawing (clear only)
        u32 lights{ 0 };          // add a grid of N point lights (clustered lighting stress test)
        u32 objects{ 0 };         // add a field of N objects behind a wall (culling stress test)
        bool streamingGallery{ false };  // add the texture streaming gallery and look down it
        bool flythrough{ false };        // move the camera down the gallery during the run
        f32 cameraSpin{ 0.0f };          // radians of yaw per frame (temporal stability tests)
        f32 cameraStrafe{ 0.0f };        // metres along +x per frame (parallax in temporal tests)
        bool cameraOnGround{ false };      // --camera-on-ground: the height in --camera counts from the terrain
        u32 textureBudgetMB{ 0 };        // texture streaming pool budget override
        u32 debugView{ 0 };              // initial viewport view mode (render::DebugView index)
        bool noLod{ false };             // disable mesh LOD selection
        bool binning{ false };           // enable material binning
        bool noForwardBinning{ false };  // T8.6: forward path draws with one dynamic PSO (A/B)
        bool forwardPrepass{ false };    // T17.1: depth-only prepass before the forward shading
        bool noForwardPrepass{ false };  // T17.1: force it off (it may become the default)
        bool specularAa{ false };        // T17.2: force geometric specular AA on
        bool noTaa{ false };             // no temporal antialiasing or upscaling (A/B)
        bool vsync{ false };             // T15.6: vsync also with --frames
        i32 latencyMode{ -1 };           // T15.6: gfx::LatencyMode, -1 = keep the setting
        f32 fpsLimit{ -1.0f };           // T15.6: -1 = keep the setting
        bool noAdaptiveShading{ false }; // T15.4 A/B
        bool noLeanShading{ false };     // T19.1 A/B
        bool noFastFoliageGi{ false };   // T19.1 A/B
        f32 shadingContrast{ -1.0f };    // T15.4: -1 = keep the setting
        bool noSpecularAa{ false };      // T17.2: force it off (A/B)
        bool noRaytracing{ false };      // disable DDGI + RT reflections (A/B perf runs)
        bool noIncrementalRt{ false };   // T18.4: --no-incremental-rt (disable BLAS compaction / incremental TLAS / GPU descs)
        bool noAtmosphere{ false };      // legacy gradient sky + distance fog (A/B)
        bool noFog{ false };             // disable volumetric fog (A/B)
        bool river{}, noRivers{}, ocean{}, noOcean{}, noWaterShading{}, noUnderwater{}, oceanOvercast{};
        f32 oceanWind{10};
        bool noClouds{ false };          // disable the volumetric cloud layer (A/B)
        std::string project;             // T25.10: the folder of a project; empty: the engine's own content
        f32 autosave{ -1.0f };           // seconds, 0 off; < 0: 3 minutes, and none in runs of so many frames
        std::string language;            // to play in
        i32 crashTest{ 0 };              // at frame 30
        std::string passLog;             // --pass-log "<GPU pass>": its time in every frame, in the summary
        f32 brightness{ 1.0f };
        i32 colorVision{ 0 };
        bool noHud{ false };             // T24.4: play mode without the project's HUD
        bool noStory{ false };        // T24.3: --no-story
        std::string story;            // --story Content/Stories/Well.achquest: opens the Story tab with it
        std::string effect;              // T25.5: --effect path
        bool noMinds{ false }, showMinds{ false };  // T24.2: --no-ai, --show-ai
        bool noNavigation{ false };      // T24.1: navigation off in editor and game (A/B)
        u32 physicsDemo{ 0 };            // T25.1 --physics-demo [bricks]
        i32 vehicleDemo{ -1 };           // T25.2 --vehicle-demo [whose camera]
        u32 effectsDemo{ 0 };            // T25.5 --effects-demo [of each]
        bool soundsDemo{ false };        // T25.6: --sounds-demo
        net::NetStart net;               // T25.8: --host, --join ...: play starts at once
        bool autoPlay{ false };          // T25.8: --auto-play
        std::string sprite;              // T25.7: --sprite <file>: the Sprites tab with it
        std::string sound;               // --sound <file>: the Sound tab with it
        bool soundCard{ false };         // --sound-card: the sound card is used in a --frames run too, with nothing to hear
        std::string recordSound;         // --record-sound <file.wav>: what is heard, worked out frame by frame
        bool effectsByHand{ false };     // --effects-by-hand: the same with emitters
        u32 worldDemo{ 0 };              // T25.4 --world-demo [cells along a side]
        i32 breakingDemo{ -1 };          // T25.9 --breaking-demo [pieces of the wall]
        i32 buildingDemo{ -1 };          // T25.3 --building-demo [so many blocks more]
        bool navDemo{ false };           // T24.1 --nav-demo: 100 characters crossing a changing 1 km square
        bool noCloudBilateral{ false };  // bilinear instead of depth-aware cloud upsample (A/B, T7.2)
        bool noCloudFlyThrough{ false }; // clouds only from below the layer, fixed 32 km aerial perspective (A/B, T7.6)
        bool noFogVolumes{ false };      // T7.9 A/B: no local fog volumes
        bool noLocalShadows{ false };    // T9.1 A/B: unshadowed spot/point lights
        bool localShadows{ false };      // T9.1 --local-shadows: force local-light VSM on (it is on by default; kept for scripts)
        bool noFogNoiseTex{ false };     // T7.9 A/B: ALU value noise instead of the 64^3 fog noise texture
        bool noFogAmortize{ false };     // T17.4 A/B: every fog froxel every frame
        bool noGodRays{ false };         // T20.1 A/B
        bool noNightLight{ false }, noLocalExposure{ false };  // T20.2 A/B
        bool noCirrus{ false };          // no high-altitude cirrus layer (A/B, T7.3)
        bool noCloudShadowFar{ false };  // near cloud shadow map only (A/B, T7.4)
        bool noAdaptiveClouds{ false };  // atmosphere async passes always on async compute (A/B, T7.5)
        bool noTerrainShadow{ false };   // no swept-heightfield terrain sun shadow (A/B, T7.4)
        bool farMountains{ false };      // add a 50 km terrain around the scene (T7.4 test geometry)
        bool fogCave{ false };           // T7.9 test geometry: cave mouth with a fog volume at z = 30
        bool noTimeOfDay{ false };       // --no-time-of-day: directional light rotation drives the sun
        f32 timeOverride{ -1.0f };       // --time <h> (forces time of day on); < 0 = scene's
        f32 daySpeed{ 1.0f };            // --day-speed <x>
        bool noWeather{ false };         // --no-weather: disable T7.7 weather overrides, wetness and rain
        i32 weatherOverride{ -1 };       // --weather clear|cloudy|overcast|rain|storm (-1 = scene's)
        std::string weatherKind;         // --weather <name>: another name is a kind in Content/Weather (T26.1)
        bool noFlakes{ false }, noLightning{ false }, noAurora{ false };  // --no-flakes, --no-lightning, --no-aurora
        bool noBodyPlacement{ false };   // --no-body-placement (T26.4)
        bool noCrowdLod{ false };        // --no-crowd-lod (T26.12)
        bool noVibration{ false }, noLoudnessWindow{ false };  // T26.13
        u32 crowdPoses{ 0 };             // --crowd-poses n: new poses a frame, at most; 0 = as set
        bool noMotionMatching{ false };  // --no-motion-matching (T26.11)
        bool noLivePictures{ false };    // --no-live-pictures (T26.9)
        bool noLightPatterns{ false };   // --no-light-patterns (T26.8)
        bool noFaces{ false };           // --no-faces (T26.7)
        bool noSharedAir{ false };       // --no-shared-air (T26.3)
        bool noLookZones{ false };       // --no-look-zones (T26.2)
        f32 strike{ 0.0f };              // --strike <m>: a strike of lightning ahead that does not end, for pictures
        bool weatherDemo{ false };       // --weather-demo: scripted 60 s Clear -> Storm -> Clear cycle
        bool rainOnCamera{ false };      // --rain-on-camera: optional lens drops while raining (off by default)
        bool noAo{ false };              // disable GTAO (A/B)
        bool noContactShadows{ false };  // T9.2 disable screen-space contact shadows (A/B)
        bool noBentNormals{ false };     // T9.3: GTAO bent normals + cone specular occlusion off (A/B)
        bool noProbeRelocation{ false }; // T9.4: DDGI probe relocation + classification off (A/B)
        bool noDdgiCascades{ false };    // T9.5: base DDGI volume only (A/B)
        bool noSsgi{ false };            // T9.6: short-range diffuse GI off (A/B)
        bool noSsgiRays{ false };        // T9.6: short-range GI from the screen only, no ray fallback (A/B)
        bool giRoom{ false };            // T9.6 test scene: white floor between a red and a green wall, a turning block (--gi-room)
        u32 playFrames{ 0 };             // T9.6: play for N frames from the start, then pause (motion tests, --play)
        bool noRestir{ false };          // T9.7: clustered lights + local VSM at any light count (A/B)
        bool restir{ false };            // T9.7: ReSTIR at any light count (threshold 0)
        bool noEmissiveLights{ false };  // T9.7: emissive meshes light the scene through GI only (A/B)
        bool restirReference{ false };   // T9.7: every light with its own shadow ray (ground truth, very slow)
        u32 nightCity{ 0 };              // T9.7 test scene: night city blocks with N local lights and 400 emissive signs (--night-city N)
        bool noHybridReflections{ false };  // T9.8: the ray-only reflection pass from before (A/B)
        bool noScreenReflections{ false };  // T9.8: every reflection ray goes to DXR (A/B)
        u32 clusterLab{ 0 };               // T10.2 test scene: a sculpture's cluster hierarchy, one statue per level (--cluster-lab [n], 12 n^2 triangles)
        bool cookClusterHierarchies{ true };  // T10.2: --no-cluster-hierarchy cooks .achmesh v2 without the cluster DAG
        u32 clusterField{ 0 };             // T10.3 test scene: copies of a sculpture drawn through its cluster DAG (--cluster-field [n], 12 n^2 triangles each)
        u32 clusterCopies{ 100 };          // --cluster-copies N
        bool clusterFloor{ true };         // --cluster-no-floor (triangle density measurements)
        u32 statueGallery{ 0 };            // T10.5 test scene: 50 different streamed sculptures, 12 n^2 triangles each (--statue-gallery [n])
        bool statuePolished{ false };      // T17.2 --polished: metal sculptures (--statue-gallery) or wet stones (--pom-lab), the worst cases for flickering highlights
        u32 clusterPoolMB{ 0 };            // --cluster-pool MiB (0 = default; the gallery uses a quarter of its pages)
        u32 vramBudgetMB{ 0 };             // T15.5 --vram-budget MiB
        bool noVramBudget{ false };        // T15.5 --no-vram-budget
        u32 vramFrom{ 0 }, vramTo{ 0 };    // --vram-budget-frames A,B: test, the forced budget holds only for these frames
        bool noPakTextures{ false };       // --no-pak-textures (T15.7)
        bool noDirectStorage{ false };     // --no-direct-storage: one thread reads for the streamers (T15.2)
        bool noPakCompression{ false };    // --no-pak-compression: packages are written plain (T15.2)
        bool noClusterStreaming{ false };  // --no-cluster-streaming: every cluster page stays resident
        bool megatexture{ false };         // T10.7 test scene: 1 km terrain with a 16384^2 baked texture (--megatexture)
        u32 largeTerrain{ 0 };             // T11.1 test scene: N km of streamed terrain (--large-terrain [2|4|8|16])
        f32 terrainSpeed{ 300.0f };        // --terrain-speed m/s with --flythrough
        bool noLargeTerrain{ false };      // --no-large-terrain
        bool noTerrainHoles{ false };      // --no-terrain-holes (T26.10)
        std::string cutLand;               // --cut-land x,z,radius[+...]: holes in the scene's large terrain, saved next to the scene (T26.10)
        bool noGroundTextures{ false };    // --no-ground-textures (T16.8)
        f32 foliageLod{ 0.0f };            // --foliage-lod x (T16.8); 0 = as set
        bool noTerrainVt{ false };         // --no-terrain-vt (T11.2)
        bool noAntiTiling{ false };        // --no-antitiling (T19.3)
        u32 terrainVtPages{ 0 };           // --terrain-vt-pages N
        bool biome{ false };               // --biome (T11.3): species on the --large-terrain scene
        bool noBiomes{ false };            // --no-biomes
        bool grass{ false };               // --grass (T11.4): blades on the --large-terrain scene
        f32 grassFull{ 0.0f };             // --grass-full m: distance with every blade (0 = the component's default)
        bool noGrass{ false };             // --no-grass
        bool noTreeWind{ false };          // --no-tree-wind (T11.5)
        bool trails{ false };              // --trails (T11.6): somebody walks and balls roll in circles on the --large-terrain scene
        bool trailsMud{ false };           // --trails-mud: the same on bare earth
        bool noGroundDeform{ false };      // --no-ground-deform
        bool noTextureTiles{ false };      // --no-texture-tiles: very large textures stream whole mips
        bool textureTilesToggle{ false };  // --texture-tiles-toggle: test, tiles off at frame 100, on at 200, half the budget at 300
        bool noTextureFeedback{ false };   // --no-texture-feedback: every streamed texture wants full detail (reference images)
        u32 forest{ 0 };                   // T10.6 test scene: N trees plus rocks and props (--forest [n], default 50000)
        bool noImpostors{ false };         // --no-impostors
        bool noImpostorCards{ false };     // --no-impostor-cards (T16.8)
        bool noImpostorFade{ false };      // --no-impostor-fade: hard swap (A/B)
        bool clusterStreamingToggle{ false };  // --cluster-streaming-toggle: test, streaming off at frame 100, on at 200, half the pool at 300
        bool exactCoverage{ false };       // --exact-coverage: covered pixels in the stats
        bool noClusterLod{ false };        // --no-cluster-lod: hierarchy meshes draw their full-detail meshlets
        f32 clusterLodPixels{ 1.0f };      // --cluster-lod-px x
        bool noCutouts{ false };           // --no-cutouts: cut-out materials are solid (T16.7)
        bool noSwRaster{ false };          // --no-sw-raster: micro-triangle clusters stay on the mesh shader (T10.4)
        f32 swRasterPixels{ 2.0f };        // --sw-raster-px x
        u32 swRasterMinTriangles{ 1000000 };  // --sw-raster-min-tris N (0 = always on)
        bool reflectionLab{ false };        // T9.8 test scene: wet street, metal balls, a mirror, a turning block (--reflection-lab)
        bool noCameraRelative{ false };     // T10.1: GPU data in absolute float world space (A/B, previous path)
        bool noShadowSpread{ false };       // T16.5: all shadow levels in one frame when the sun has moved (A/B)
        bool noClothPages{ false };         // T16.5: moving cloth redraws every shadow page it could reach (A/B)
        bool noShadowPlants{ false };       // T16.8: swaying plants are drawn again with every mover (A/B)
        bool noShadowCache{ false };        // T9.10: shadow pages redraw every caster when one moves (A/B)
        bool noCascadeCache{ false };       // T17.3: disable CSM static cascade cache and sub-texel shadow culling (A/B)
        bool noAreaLights{ false };         // T9.9: rectangle / disk lights shade as wide spot lights (A/B)
        bool areaLightLab{ false };         // T9.9 test scene: rectangle / disk panels over floor strips of rising roughness (--area-light-lab)
        bool giHills{ false };           // T9.5 test geometry: hills around the demo out to 500 m
        bool showProbes{ false };        // T9.4: start with the DDGI probe debug view on (--ddgi-probes)
        bool noAsync{ false };           // run async compute passes on the graphics queue (A/B)
        bool noExtendedBrdf{ false };    // force every material to Standard PBR (Phase 8 A/B)
        int translucency{ -1 };          // T8.3: -1 = RenderSettings default, 0 = --no-translucency, 1 = --translucency
        int decals{ -1 };                // T8.4: -1 = default (on), 0 = --no-decals
        bool decalLab{ false };          // T8.4: 512 decals over a floor + walls (--decal-lab)
        bool pomLab{ false };            // T8.5: cobblestone floor for parallax occlusion (--pom-lab)
        bool noPom{ false };             // T8.5: --no-pom (parallax occlusion + height blend off)
        bool noSkin{ false };            // T13.1: --no-skin
        bool noEyes{ false };            // T13.2: --no-eyes
        bool noFur{ false };             // T13.3: --no-fur
        bool noFurSim{ false };          // T13.4: --no-fur-sim
        bool noFurCoat{ false };         // T13.8: --no-fur-coat
        i32 furStrands{ -1 };            // T13.8: --fur-strands N
        std::string preset;              // T15.3: --preset low|medium|high|ultra|cinematic
        bool noMtFrame{ false };         // T15.1: --no-mt-frame
        std::string saveDir, loadSave;   // T21.7: --save-dir <folder> of the saves; --load-save <name>: as soon as play began
        bool noUpdateRates{ false };     // T21.1: --no-update-rates: every entity every frame
        u32 entityBench{ 0 };            // T21.1: --entity-bench N
        bool scriptBench{ false };       // T21.3: --script-bench N: the same with a script that never sleeps
        std::string editClass;           // T21.2: --edit-class path
        std::string openGraph;           // T21.4: --open-graph path
        std::string openAnimGraph;       // T22.4: --open-anim-graph path
        std::string breakAt;             // T21.4: --break-at node, in that graph
        std::string uiScript;            // T21.4: --ui "steps", see UiScript.h
        bool noGraphDebug{ false };      // T21.4: graphs run as in a game: no values on wires, no breakpoints
        u32 windowWidth{ 1680 }, windowHeight{ 980 };  // --window-size w,h (runs with --frames)
        i32 frameThreads{ 0 };           // T15.1: --frame-threads N
        bool noCloth{ false };           // T13.5: --no-cloth
        bool noDynamicBones{ false };    // T23.1: --no-dynamic-bones
        bool noRagdoll{ false };         // T23.4: --no-ragdoll
        bool dynamicBonesDemo{ false };  // T23.1: --dynamic-bones-demo (hero running with 8-chain skinned coat)
        bool clothingDemo{ false };      // T23.2: --clothing-demo (3 heroes: plain | dynamic bones | GPU cloth)
        u32 clothingMeshVerts{ 0 };      // T23.2: --clothing-5k / --clothing-50k (single hero with 5k/50k GPU cloth coat)
        bool clothingLodDemo{ false };   // T23.2: --clothing-lod (single hero with 8 m far-LOD handoff)
        bool noInertialBlend{ false };   // T22.1: --no-inertial-blend
        bool animWaveDemo{ false };      // T22.1: --anim-wave-demo (running hero waving with upper-body layer)
        std::string retargetGltf;        // T22.5: --retarget <file.gltf> <target skeleton path>
        std::string retargetTarget;      // T22.5
        bool retargetDemo{ false };      // T22.5: --retarget-demo (hero walking with retargeted clip)
        bool noMorphs{ false };          // T13.6: --no-morphs
        bool noCharacterLod{ false };    // T13.7: --no-character-lod
        u32  crowd{ 0 };                 // T13.7: --crowd N, that many creatures walking over a wet floor
        bool faceDemo{ false };          // T13.6: --face-demo, the creature demo with a face driven by a script
        std::string face;                // T13.6: --face "Smile 1; Blink L 1", weights for the creature of that demo
        bool clothDemo{ false };         // T13.5: --cloth-demo, the creature demo with capes and banners
        bool creatureRun{ false };       // T13.4: --creature-run, the walking one of the creature demo runs in a circle in the wind
        f32 furPixels{ 0.0f };           // --fur-pixels x: narrowest strand (0 = default)
        bool creatureDemo{ false };      // T13.1: --creature-demo, the procedural creature in a studio
        bool noLayers{ false };          // T8.7: --no-layers (detail + moss/dust/snow layers off)
        f32 snow{ 0.0f }, dust{ 0.0f }, moss{ 0.0f };  // T8.7: --snow/--dust/--moss 0..1 weather hooks
        bool particleOit{ false };       // T8.3: weighted blended OIT for premultiplied particles
        bool noSss{ false };             // disable screen-space SSS & thin-object transmission (T8.2 A/B)
        bool materialLab{ false };       // load the Phase 8 extended BRDF sphere sweep lab
        bool sssLab{ false };            // load the Phase 8 (T8.2) screen-space SSS & backlit transmission lab
        bool translucencyLab{ false };   // load the Phase 8 (T8.3) glass sphere + tinted window lab (fog, clouds, sky)
        bool whiteFurnace{ false };      // load the white-furnace energy conservation test scene
        u32 viewportWidth{ 0 };          // optional primary viewport width override (e.g. 2560 for 1440p perf)
        u32 viewportHeight{ 0 };         // optional primary viewport height override (e.g. 1440 for 1440p perf)
        std::vector<f32> camera;         // x, y, z, yaw, pitch (radians) start pose
        std::vector<f64> worldOffset;    // T10.1 --world-offset x,y,z: added to every root entity and the start cameras (large-world test)
        f32 renderScale{ 1.0f };
        bool forwardPath{ false };  // force the vertex-shader forward path
        bool cascadedShadows{ false };  // force cascaded shadow maps instead of VSM
        u32 viewports{ 1 };         // 1 = single, 2 = split, 4 = quad multi-viewport
        bool phase3Demo{ false };   // load the full Phase 3 World & Simulation showcase scene
        std::string packageDir;     // CLI: package standalone game into this directory and continue
        bool makeMap{ false };                 // T26.15: --make-map, the picture of the level's World Map
        std::string packageFor, packageAddOn;  // T26.14: only a part for the game in this folder
        bool openMatGraphTab{ false }; // start with the Node-Based Material Graph tab open
        std::string openInterface;    // T24.4: --interface path of an .achui/.achstyle to open
        // T6.2 golden-image regression: --deterministic freezes dt (1/60) and the shader clock,
        // --compare <golden.bmp> checks the --screenshot output against a golden image and exits
        // with code 3 when more than --tolerance percent of pixels differ.
        bool deterministic{ false };
        bool pauseAnim{ false };  // T9.1 --pause-anim: skinned animation dt = 0 (cached-shadow timing)
        bool spotLights{ false }; // T9.1 --spot-lights: the --lights grid spawns tilted spot lights (local VSM spot path)
        std::string compare;
        f32 compareTolerancePct{ 0.5f };
        // T6.3 perf baseline: --bench <name> pins the camera, forces --deterministic, renders
        // 600 frames (unless --frames overrides) and writes Tools/logs/bench/<name>.json with
        // per-pass GPU ms (mean/p95), frame span, VRAM and meshlets drawn.
        std::string bench;
        // T17.5: --shader-cache <dir> redirects the DXC disk cache and the PSO library +
        // pso_cache.bin into <dir> (bench.ps1 cold-start pass points it at a wiped temp dir).
        std::string shaderCacheDir;
        // T16.4 — cinematic camera sequencer + offline capture.
        std::string cinematic;        // --cinematic <file.json | "default">: play a spline camera sequence
        bool noCinematic{ false };    // --no-cinematic: sequencer off even if requested
        std::string captureDir;       // --capture-dir <dir>: offline PNG-sequence capture (implies fixed 1/60 s timestep)
        std::string captureFilm;      // --capture-film <file.mp4>: the same as a film with sound (T26.9)
        u32 captureFps{ 30 };         // --capture-fps N: one PNG every 60/N frames
        u32 captureWidth{ 1920 }, captureHeight{ 1080 };  // --capture-res WxH: window/output size in capture mode
        // T14.3 — per-object + camera motion blur
        bool noMotionBlur{ false };      // --no-motion-blur: disable motion blur (A/B)
        bool motionBlur{ false };        // --motion-blur: explicit opt-in (also overrides --deterministic)
        f32 shutterAngle{ -1.0f };       // --shutter-angle deg (0..360); < 0 = RenderSettings default (180)
        f32 mbCameraScale{ -1.0f };      // --mb-camera-scale x (0..2); < 0 = default
        f32 mbObjectScale{ -1.0f };      // --mb-object-scale x (0..2); < 0 = default
        // T14.4 — physical bokeh depth of field
        bool noDof{ false };             // --no-dof: disable depth of field globally (A/B)
        bool dofOverride{ false };       // --dof focusDistance,fstop,focalLengthMm: force DoF on for tests
        f32 dofFocusDistance{ 10.0f };
        f32 dofFStop{ 2.8f };
        f32 dofFocalLengthMm{ 50.0f };
        bool dofCinematic{ false };      // --dof-cinematic: enable 4-ring 61-tap cutscene DoF mode
        i32 dofBlades{ -1 };             // --dof-blades N: override aperture blade count (0=circle, 6=hex); < 0 = default
        // T14.5 — color pipeline (3D LUT grading, physical camera exposure, filmic curve, lens effects)
        bool noColorGrading{ false };    // --no-color-grading: bypass LUT, filmic curve, physical exposure & lens (A/B)
        std::string gradePreset;         // --grade neutral|sunset|storm
        std::string tonemap;             // --tonemap aces|filmic
        bool lensEffects{ false };       // --lens: enable lens flare, chromatic aberration, vignette, film grain
        bool physicalExposure{ false };  // --physical-exposure [fStop,shutter,iso]
        f32 physFStop{ -1.0f };
        f32 physShutter{ -1.0f };
        f32 physIso{ -1.0f };
        // T14.7 — temporal upscaler quality + dynamic resolution scaling
        bool legacyTaau{ false };        // --legacy-taau: bit-exact previous TAAU
        bool drs{ false };               // --drs [targetMs]: dynamic resolution scaling (off by default)
        f32 drsTargetMs{ 16.6f };        // the frame time to hold, in ms
        f32 drsRoom{ 0.12f };            // T16.8 --drs-room: share of it kept free
        // T14.1 — lit and volumetric particles
        bool noLitParticles{ false };    // --no-lit-particles: disable particle lighting (A/B)
        bool noParticleFog{ false };     // --no-particle-fog: disable particle froxel fog coupling (A/B)
        bool smokeDemo{ false };         // --smoke-demo: smoke column between sun & camera next to dusk campfire
        // T14.2 — particle features (ribbons, collisions, 3D curl/vortex, particle lights, events, flipbooks, mesh particles)
        bool noParticleFeatures{ false };// --no-particle-features: disable T14.2 features (A/B)
        bool magicDemo{ false };         // --magic-demo: looping arcane sword slash + bouncing sparks + smoke burst + crystal shards
        // T16.3 — combat VFX moment (--combat-demo / --no-combat-vfx)
        // T16.2: a playable hero in whatever scene is loaded; Play starts by itself.
        bool heroDemo{ false };          // --hero-demo
        bool heroAuto{ false };          // --hero-auto: it runs a route of its own (always in measured runs)
        std::vector<f32> heroView;       // --hero-view yaw,pitch,distance: looks at the hero from a fixed side (degrees, m); a fourth number leaves the cape away
        bool combatDemo{ false };        // --combat-demo: looping 9 s procedural creature staff-strike combat VFX showcase
        bool noCombatVfx{ false };       // --no-combat-vfx: disables combat VFX layers for A/B comparison
    };

    enum class GizmoMode : u8 { Translate, Rotate, Scale };
    enum class ViewportLayout : u8 { Single = 0, Split2 = 1, Quad4 = 2 };
    enum class ViewportProjection : u8 { Perspective = 0, Top = 1, Front = 2, Right = 3 };

    struct EditorCamera
    {
        DVec3 position{ -5.5, 4.0, -7.5 };  // T10.1: double (large worlds)
        f32 yaw{ 0.62f };
        f32 pitch{ -0.30f };
        f32 fovDegrees{ 60.0f };
        f32 clear{ 0.0f };  // T25.7: world::CameraView::clear
        f32 speed{ 8.0f };
        Vec3 orbitPivot{ 0, 0, 0 };

        [[nodiscard]] Vec3 forward() const { return { std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw) }; }
        [[nodiscard]] Vec3 right() const { return Vec3::cross({ 0, 1, 0 }, forward()).normalized(); }
        [[nodiscard]] Vec3 up() const { return Vec3::cross(forward(), right()); }
    };

    struct ViewportPane
    {
        ViewportProjection projection{ ViewportProjection::Perspective };
        EditorCamera camera{};
        Vec3 orthoTarget{ 0.0f, 0.0f, 0.0f };
        f32 orthoHeight{ 24.0f };
        gfx::TextureHandle texture{};
        u32 width{ 0 }, height{ 0 };
        ui::Rect rect{};
        bool hovered{ false };
        bool cameraCut{ true };
    };

    struct Snapshot
    {
        std::string scene;      // compact JSON document (entities + materials)
        std::string classHead;  // T21.2: of the class on the stage
        u64 selection{ 0 };
        std::string label;
    };

    class EditorApp : NonCopyable
    {
    public:
        explicit EditorApp(const EditorOptions& options);
        ~EditorApp();
        int run();
        void endsProcess(int code) { m_device->endsProcess(code); }  // T16.6

    private:
        // frame
        void frame(f32 dt);
        void buildUi(f32 dt);
        void renderFrame();
        void captureScreenshot();
        void writeFramePng();                            // T16.4: one PNG of the viewport render (capture mode)
        [[nodiscard]] int compareWithGolden() const;  // T6.2: 0 = match, 3 = over tolerance
        void writeBenchReport();                      // T6.3: Tools/logs/bench/<name>.json
        void runSelfTest();

        // layout & panels (EditorPanels.cpp)
        void drawMenuBar(const ui::Rect& r);
        void drawToolbar(const ui::Rect& r);
        void drawOutliner(const ui::Rect& r);
        void drawOutlinerNode(EntityId e, const std::string& filter);
        void drawInspector(const ui::Rect& r);
        void drawComponent(const reflect::TypeInfo& type, void* data, bool removable, bool& removed);
        bool drawField(const reflect::FieldInfo& f, void* data, u64 ownerKey);
        bool drawAssetPicker(const std::string& label, reflect::AssetRef& ref, reflect::AssetKind kind);
        void drawMaterialEditor(u64 materialId);
        void drawRenderSettings(const ui::Rect& r);
        void drawContentBrowser(const ui::Rect& r);
        void drawConsole(const ui::Rect& r);
        void drawProfiler(const ui::Rect& r);
        void drawMaterialGraphPanel(const ui::Rect& r);
        void drawViewport(const ui::Rect& r);
        void drawStatusBar(const ui::Rect& r);
        void drawCreateMenuItems(EntityId parent);

        // viewport interaction
        [[nodiscard]] u32 viewportCount() const noexcept { if (const u32 n = playerViews()) return n; return m_viewportLayout == ViewportLayout::Single ? 1u : (m_viewportLayout == ViewportLayout::Split2 ? 2u : 4u); }
        void drawViewportPane(u32 idx, const ui::Rect& r);
        void updateCamera(u32 idx, f32 dt, bool hovered);
        void updateGizmo(u32 idx, bool hovered);
        void buildOverlay();
        [[nodiscard]] render::RenderView currentView(u32 idx = 0) const;
        [[nodiscard]] bool screenRay(u32 idx, f32 mx, f32 my, Vec3& origin, Vec3& dir) const;
        [[nodiscard]] bool worldToScreen(u32 idx, const Vec3& p, Vec2& out) const;
        void focusSelection();
        void ensureViewportTarget(u32 idx, u32 width, u32 height);

        // scene operations
        void newScene();
        void createDefaultScene();
        void createPhase3DemoScene();
        void createPhysicsDemoScene(u32 bricks);  // T25.1
        void createVehicleDemoScene(u32 view);    // T25.2
        f64 m_physicsMsSum{ 0.0 };
        f32 m_physicsMsMost{ 0.0f };
        u32 m_physicsFrames{ 0 };
        void createSmokeDemoScene();
        void createMagicDemoScene();
        void updateMagicDemo(f32 dt);
        void createCombatDemoScene();
        void createMaterialLabScene();
        void createSssLabScene();
        void createCreatureDemoScene();
        void createRetargetDemoScene();  // T22.5 (Editor/RetargetPanel.cpp)
        void drawClipRetargetSection(u64 clipId);  // T22.5 (Editor/RetargetPanel.cpp)
        void runRetargetCli();                     // T22.5 (Editor/RetargetPanel.cpp)
        ecs::EntityId createClothBanner(const Vec3& position, f32 yawDegrees, const char* material);  // T13.5
        void createPomLabScene();
        void createTranslucencyLabScene();
        void createDecalLabScene();
        void createGiRoomScene();
        void createNavDemoScene();  // T24.1
        void createNightCityScene(u32 lightCount);
        void createReflectionLabScene();
        void createAreaLightLabScene();
        void createClusterLabScene(u32 n);
        void createClusterFieldScene(u32 n, u32 copies);
        void createStatueGalleryScene(u32 n);
        void createForestScene(u32 trees);  // T10.6
        void createMegatextureScene();      // T10.7
        void createLargeTerrainScene(u32 km);  // T11.1
        ecs::EntityId createBiome(ecs::EntityId parent);  // T11.3: the example species
        ecs::EntityId createGrass(ecs::EntityId parent);  // T11.4
        void moveTrailMakers();            // T11.6 --trails
        void createWhiteFurnaceScene();
        bool saveScene(const std::string& path);
        bool loadScene(const std::string& path);
        void importGltf(const std::string& path);

        // entity classes (T21.2, ClassEditor.cpp)
        struct ClassStage  // the class being edited, and the scene put aside meanwhile
        {
            entity::ClassDraft draft;
            world::Scene scene;
            Snapshot clean;
            std::deque<Snapshot> undo, redo;
            std::string scenePath;
            bool dirty{ false };
            u64 selection{ 0 };
            std::array<EditorCamera, 4> cameras{};
            std::vector<u64> furniture;  // light and floor: not part of the class
        };
        static constexpr i32 kClassFilter = 8;  // of the content browser
        void reloadGameCode();       // T21.3: changed scripts and the game module
        void buildGameModule();
        enum class LogicFile : u8 { Script, Graph, Cpp, Plan };
        [[nodiscard]] std::string newLogicFile(const std::string& className, LogicFile kind);  // its name for ClassSettings::logic
        void scanClasses();
        u64 createClass(const std::string& name, u64 parent, std::string json);
        void placeClass(u64 classId, const DVec3& position);
        EntityId spawnPlayer(const DVec3& position, f32 yawDegrees, bool cape);  // T21.5: the class Player
        void makeClassFromEntity(EntityId e, const std::string& name);
        void createStarterScene();
        void openClass(u64 classId);
        bool saveClass();
        void closeClass(bool save);
        void adoptStageEntities();
        void updateClassStage();
        void askClassName(u64 parent, u64 fromEntity, std::string name);
        bool drawTrackedField(const reflect::TypeInfo& type, const reflect::FieldInfo& f, void* data, u64 owner);
        void drawClassSection();
        void drawMindSection();  // T24.2
        void openTextFile(const std::string& path);  // of the project, in the program Windows has for it
        void drawClassHead();
        void drawStageBar();
        void drawClassTree();
        void checkClassEditor(const std::function<void(bool, const char*)>& check);  // self-test

        // logic graphs (T21.4, LogicGraphPanel.cpp)
        static constexpr i32 kGraphTab = 4;  // of the bottom dock
        static constexpr i32 kRigTab = 2;    // of the right panel
        static constexpr i32 kClothTab = 3;  // T23.2: Clothing tool tab of the right panel
        static constexpr i32 kBuildTab = 4;  // T25.3
        static constexpr i32 kGameTab = 5;   // T21.7
        static constexpr i32 kClipTab = 6;   // T22.2
        static constexpr i32 kAnimGraphTab = 7;  // T22.4: Animation Graph editor
        AnimGraphView m_animGraph;
        void openAnimGraph(const std::string& path);
        void applyAnimGraph();
        void animGraphEdited(bool newStep = true);
        void animGraphUndo(bool back);
        void saveAnimGraph();
        u64 createNewAnimGraph(const std::string& wantedName);
        void drawAnimGraphPanel(const ui::Rect& r);
        void drawAnimBlendSpaceCanvas(const ui::Rect& canvas, anim::AnimGraphStateDef& state, const anim::AnimGraphPlayer* livePlayer);
        void drawAnimGraphSide(const ui::Rect& side, const anim::AnimGraphPlayer* livePlayer, world::SkinnedMeshComponent* liveMesh);
        static constexpr i32 kInterfaceTab = 8;  // T24.4
        std::string m_pickSearch;
        // T24.3, StoryPanel.cpp: quests and cutscenes.
        static constexpr i32 kStoryTab = 9;
        struct StoryEdit;
        std::shared_ptr<StoryEdit> m_storyEdit;
        bool m_storySeen{ false }, m_effectSeen{ false }, m_soundSeen{ false }, m_spriteSeen{ false };
        void drawStoryPanel(const ui::Rect& r);
        void drawQuestView(StoryEdit& e, const ui::Rect& r);
        void drawCutsceneEditor(StoryEdit& e, const ui::Rect& r);
        void openStory(u64 assetId);
        void createStory(bool quest);
        void saveStories();
        void removeCutKey();
        [[nodiscard]] JsonValue cameraKey(f32 time) const;  // from the view of the first viewport
        [[nodiscard]] bool storyHasKeys() const;
        void previewCutscene(f32 dt);
        void dropCutPreview();     // the scene is as it was
        void forgetCutPreview();   // without touching the scene
        void withoutCutPreview(const std::function<void()>& fn) const;
        // T25.10, LanguagePanel.cpp and ProjectPanel.cpp
        static constexpr i32 kLanguageTab = 13;
        struct LanguageEdit;
        std::shared_ptr<LanguageEdit> m_languageEdit;
        std::set<u32> m_editorLetters;     // beyond those every typeface has
        std::vector<u32> m_newLetters;
        void drawLanguagePanel(const ui::Rect& r);
        void readLanguages();
        void useLanguage(const std::string& code);
        void saveLanguages();
        [[nodiscard]] bool languagesHaveKeys() const;
        struct NewProject { bool open{ false }; std::vector<game::StartingPoint> from; usize which{ 0 }; std::string name{ "My Game" }, parent, error; } m_newProject;
        struct Recover { std::string file, scene, time; bool ask{ false }; } m_recover;
        std::chrono::steady_clock::time_point m_autosavedAt{};
        usize m_autosaved{ 0 };            // hash of the last copy; 0: there is none
        std::future<void> m_autosaving;
        [[nodiscard]] bool mayEnd();       // asks about changes that are not saved
        void openProject(const std::string& folder);
        void askForProject();
        void drawProjectWindows();
        void autosave();
        void forgetAutosave();
        void lookForAutosave();
        void recover(bool open);

        // T25.7, SpritePanel.cpp: sheets of frames, animations, tile maps.
        static constexpr i32 kSpriteTab = 12;
        struct SpriteEdit;
        std::shared_ptr<SpriteEdit> m_spriteEdit;
        void drawSpritePanel(const ui::Rect& r);
        void openSprite(u64 id);
        struct SpritePicture { u64 hash{ 0 }, texture{ 0 }; };
        std::unordered_map<u64, SpritePicture> m_spritePictures;
        // A frame for the editor's own drawing: the image as it is in the file. 0: it has none.
        u32 spritePicture(const content::SpriteAsset& a, i32 frame, Vec2& uv0, Vec2& uv1);
        void createSprite(const std::string& image);
        std::string importImage(const std::string& file, const std::string& folder);  // into the project when it is elsewhere
        std::string importSpriteImage(const std::string& file);
        void saveSprites();
        ecs::EntityId placeSprite(u64 id, const DVec3& at, bool map);
        bool paintTilesInView(u32 viewport, bool hovered);
        [[nodiscard]] bool spriteHasKeys() const;

        // T25.6, SoundPanel.cpp: sounds, music, the mixer.
        static constexpr i32 kSoundTab = 11;
        struct SoundEdit;
        std::shared_ptr<SoundEdit> m_soundEdit;
        void drawSoundPanel(const ui::Rect& r);
        bool drawSoundDoc(audio::Sound& d, const ui::Rect& work);
        bool drawMusicDoc(audio::Music& d, const ui::Rect& work);
        bool drawMixDoc(audio::MixDocument& d, const ui::Rect& work);
        bool drawSoundCurve(audio::SoundCurve& c);
        bool drawSoundFile(const std::string& label, std::string& path);
        bool drawBus(const std::string& label, std::string& bus);
        void openSound(u64 id);
        void openMixer();
        void createSound(bool music, const std::vector<std::string>& files = {});
        std::string importSoundFile(const std::string& file);
        void saveSounds();
        ecs::EntityId placeSound(u64 id, const DVec3& at);
        void createSoundsDemoScene();
        [[nodiscard]] bool soundHasKeys() const;

        // T25.5, EffectPanel.cpp: particle effects.
        static constexpr i32 kEffectTab = 10;
        struct EffectEdit;
        std::shared_ptr<EffectEdit> m_effectEdit;
        void drawEffectPanel(const ui::Rect& r);
        bool drawEffectValue(EffectEdit& e, const vfx::Effect& doc, const vfx::Layer& layer, vfx::Stage stage, const vfx::FieldInfo& info, vfx::Value& v);
        void drawEffectSection(world::EffectComponent& c);
        void openEffect(u64 id);
        void createEffect(const std::string& sample);
        void saveEffects();
        // T26.1, WeatherPanel.cpp: kinds of weather. Unsaved ones with the text of their file.
        std::map<u64, std::string> m_weatherUnsaved;
        void drawWeatherIcon(u64 id, const ui::Rect& r);
        bool drawWeatherKind(u64 id);
        void drawWeatherSection(world::EnvironmentComponent& env);
        bool drawLookChanges(std::vector<std::string>& lines);  // T26.2
        void createWeather(u64 from);
        void useWeather(u64 id);
        void saveWeather();
        void holdStrike(const render::RenderView& view);
        void createEffectsDemoScene(u32 count, bool byHand);
        ecs::EntityId placeEffect(u64 id, const DVec3& at);
        [[nodiscard]] bool effectHasKeys() const;
        // T24.4, InterfacePanel.cpp: the asset being edited, its preview and its undo.
        struct InterfaceEdit;
        std::shared_ptr<InterfaceEdit> m_interfaceEdit;
        void drawInterfacePanel(const ui::Rect& r);
        void openInterface(u64 assetId);
        void createInterfaceAsset(bool styleSheet);
        void saveInterfaces();                          // every open file with changes
        [[nodiscard]] bool interfaceHasKeys() const;    // the keyboard is for it
        [[nodiscard]] bool interfaceIsLarge() const;
        void refreshInterface(InterfaceEdit& e, const ui::Rect& view);
        void interfaceWishes(std::vector<render::ThingWish>& things, std::vector<u64>& seen);  // T26.9
        void updateLivePictures();
        void drawInterfaceTree(InterfaceEdit& e, const ui::Rect& r);
        void drawInterfaceCanvas(InterfaceEdit& e, const ui::Rect& r);
        void drawInterfaceProperties(InterfaceEdit& e, const ui::Rect& r);
        void drawInterfaceStyles(InterfaceEdit& e, const ui::Rect& list, const ui::Rect& properties);
        bool pickText(std::string_view id, const std::vector<std::string>& choices, std::string& out);  // "..." with a list to search in
        bool editUiColor(const char* label, u32& color);
        LogicGraphView m_logicGraph;
        std::unordered_map<std::string, std::string> m_unsavedGraphs;  // left without saving: by path
        void openGraph(const std::string& path);
        void applyGraph();
        void graphEdited(bool newStep = true);
        void graphUndo(bool back);
        void saveGraph();
        void graphChoices();
        void drawLogicGraphPanel(const ui::Rect& r);
        // T21.7, GamePanel.cpp
        void setUpGame();
        void drawGamePanel(const ui::Rect& r);
        bool drawGameInput();  // true = the project changed
        bool drawGameFacts();
        bool drawGamePhysics();  // T25.1
        void drawPhysicsOverlay(ecs::EntityId selected);
        std::string m_newLayer;
        bool drawGameLevels();
        [[nodiscard]] std::string levelPath() const;  // of the open scene, as saves and packages name it
        [[nodiscard]] std::filesystem::path levelFile(const std::string& level) const;
        void packageLevels(content::PackageOptions& options, std::vector<std::unique_ptr<world::Scene>>& keep);
        // T26.14: `given`: the folder of a game that was given out; then only a patch for it is written, or, with a name, that add-on.
        content::PackageResult packageGame(const std::string& folder, const std::string& name, const std::string& given = {}, const std::string& addOn = {});
        void makePart(const std::string& addOn);  // asks for both folders
        MapMaker m_mapMaker;                      // T26.15
        void takeMap(ecs::EntityId map);          // null: the one of the level, made if there is none
        void keepMap();                           // the picture is complete
        void drawGraphSide(const ui::Rect& side);
        UiScript m_uiScript;
        void drawClassMenuItems(EntityId e);
        EntityId instantiate(const content::ImportedScene& imported, u32 node, EntityId parent);
        EntityId createPrimitive(const std::string& name, u64 mesh, u64 material, EntityId parent = ecs::kNullEntity);
        EntityId createLight(world::LightType type, EntityId parent = ecs::kNullEntity);
        EntityId createLightGrid(u32 count);
        EntityId createObjectField(u32 count);
        EntityId createStreamingGallery();
        void deleteSelection();
        void duplicateSelection();
        void select(EntityId e);
        [[nodiscard]] EntityId entityFromPickId(u32 pickId) const;

        // undo / play
        void beginEdit(const char* label);
        [[nodiscard]] std::string serializeDocument(bool pretty) const;
        bool loadDocument(const std::string& text);
        void endFrameTransactions();
        [[nodiscard]] Snapshot takeSnapshot(const char* label) const;
        void restoreSnapshot(const Snapshot& s, const world::TerrainStores* terrains = nullptr);  // terrains: other than those of the scene now
        void undo();
        void redo();
        void play();
        void stop();
        void notify(std::string msg);

        EditorOptions m_options;
        std::unique_ptr<platform::AppWindow> m_window;
        mutable JobSystem m_jobs{};
        std::unique_ptr<gfx::GfxDevice> m_device;
        std::unique_ptr<gfx::SwapChain> m_swapChain;
        std::unique_ptr<gfx::FramePacer> m_pacer;  // T15.6
        std::unique_ptr<gfx::RenderGraph> m_graph;
        std::unique_ptr<content::AssetDatabase> m_assets;
        std::unique_ptr<render::WorldRenderer> m_renderer;
        std::unique_ptr<render::LivePictures> m_live;  // T26.9
        std::unique_ptr<ui::UiRenderer> m_uiRenderer;
        ui::Font m_font;
        ui::Context m_ui;
        world::Scene m_scene;
        physics::SimPhysics m_physics;
        world::Navigation m_navigation;  // T24.1
        world::BuildMeshes m_build;      // T25.3
        world::Breakables m_breaks;      // T25.9
        f64 m_breakMsSum{ 0.0 };
        u32 m_breakFrames{ 0 };
        void createBreakingDemoScene(u32 bricks);
        world::SpriteSystem m_sprites;   // T25.7
        game::Players m_players;
        bool m_vibrates{ true };  // T26.13
        struct OwnPane { EditorCamera camera; ViewportProjection projection; };
        std::vector<OwnPane> m_ownPanes;  // while the cameras of the players have the viewports
        ui::Rect m_viewportRect{};
        f64 m_spriteMsSum{ 0.0 };
        u32 m_spriteFrames{ 0 }, m_mostPlayers{ 0 };
        [[nodiscard]] u32 playerViews() const noexcept { return m_playing && !m_ownPanes.empty() ? static_cast<u32>(m_players.views().size()) : 0u; }
        void drawGameUi(const ui::Rect& r);
        void updateSprites(f32 dt);
        void showPlayers(f32 dt);
        f64 m_navMsSum{ 0.0 };
        u32 m_navFrames{ 0 };
        f32 m_navTime{ 0.0f };
        std::vector<EntityId> m_navDoors, m_navBoxes;  // the nav demo's swinging doors and moving boxes
        std::vector<DVec3> m_navBoxHome;
        audio::SpatialAudio m_audio;
        audio::BuiltinAudioIds m_builtinAudio{};
        script::ScriptRuntime m_scripts;
        mind::MindSystem m_minds;          // T24.2
        std::vector<mind::MindSystem::DebugText> m_mindTexts;
        f64 m_mindMsSum{ 0.0 }, m_mindMsMost{ 0.0 };
        u32 m_mindFrames{ 0 };
        entity::EntityRuntime m_entities;  // T21.1
        std::unique_ptr<game::GameSession> m_game;  // T21.7: play mode is one run of it
        std::unique_ptr<net::NetGame> m_net;        // T25.8
        std::string m_joinAddress{ "127.0.0.1" };
        platform::AutoPlayer m_autoPlayer;
        platform::InputState m_handsFree;
        void drawMultiplayer();
        void startSecondPlayer();
        std::string m_playLanguage{ "-" };  // T25.10
        render::RenderSettings m_playSettings;      // T24.4: the editor's, while the game's menu can change them
        bool m_gameKeys{ false }, m_gameStands{ false }, m_gameInput{ false };
        i32 m_gameTab{ 0 }, m_newFactKind{ 0 };
        bool m_gameDirty{ false };
        std::string m_newAction, m_newFact, m_newFactNote, m_factSearch;
        std::vector<game::SaveInfo> m_saveList;
        u32 m_saveCount{ 0 };
        entity::GameModule m_module;       // T21.3
        std::atomic<u32> m_moduleBuild{ 0 };  // 0 nothing, 1 runs, 2 done, 3 failed
        std::jthread m_moduleBuildThread;
        std::vector<entity::Viewer> m_entityViewers;
        std::unique_ptr<ClassStage> m_stage;  // T21.2: null = the scene is being edited
        struct NewClass { u64 parent{ 0 }, fromEntity{ 0 }; std::string name; bool open{ false }; } m_newClass;
        u64 m_openClassNext{ 0 };
        u32 m_closeClassNext{ 0 };  // 1 = save, 2 = discard
        f64 m_entityMs{ 0.0 };  // for the summary, from frame 30 on
        u64 m_entityUpdates{ 0 }, m_entityFrames{ 0 };
        script::BuiltinScriptIds m_builtinScripts{};
        world::BuiltinPrefabIds m_builtinPrefabs{};
        content::BuiltinMatGraphIds m_builtinMatGraphs{};

        // Material Graph Editor UI state
        u64 m_activeMatGraph{ 0 };
        u32 m_selectedGraphNode{ 0 };
        u32 m_graphDragNode{ 0 };
        u32 m_graphDragPinNode{ 0 };
        u32 m_graphDragPinSlot{ 0 };
        Vec2 m_graphPan{ 8.0f, 4.0f };
        f32 m_graphZoom{ 0.58f };
        bool m_showGraphHlsl{ false };

        // viewports (multi-viewport: Single / Split2 / Quad4)
        std::array<ViewportPane, 4> m_viewports{};
        std::vector<anim::CrowdView> m_crowdViews;  // T26.12
        ViewportLayout m_viewportLayout{ ViewportLayout::Single };
        u32 m_activeViewport{ 0 };
        bool m_flying{ false };
        u32 m_flyingViewport{ 0 };
        render::RenderSettings m_renderSettings{};
        render::EditorOverlay m_overlay{};
        render::EditorOverlay m_brushOverlay{};  // of the brushes, which draw while the panels are made: before buildOverlay() starts anew

        // layout
        f32 m_leftWidth{ 250.0f }, m_rightWidth{ 330.0f }, m_bottomHeight{ 220.0f };
        i32 m_bottomTab{ 0 };
        i32 m_rightTab{ 0 };
        i32 m_contentFilter{ 0 };
        std::string m_outlinerFilter;
        std::string m_contentSearch;
        u64 m_selectedAsset{ 0 };
        u64 m_dragAsset{ 0 };
        f32 m_dt{ 0.016f };
        bool m_consoleInfo{ true }, m_consoleWarn{ true }, m_consoleError{ true };
        std::string m_consoleFilter;

        // selection & gizmo
        EntityId m_selected{ ecs::kNullEntity };
        GizmoMode m_gizmoMode{ GizmoMode::Translate };
        bool m_gizmoLocal{ false };
        bool m_snap{ false };
        i32 m_gizmoHoverAxis{ -1 };
        i32 m_gizmoDragAxis{ -1 };
        Mat4 m_dragStartWorld{};
        Vec3 m_dragStartScale{};
        Vec3 m_dragCenter{};
        Vec3 m_dragAxis{};
        f32 m_dragStartParam{ 0 };
        Vec3 m_dragStartVec{};
        f32 m_dragMouseX{ 0 }, m_dragMouseY{ 0.0f };
        Vec2 m_clickStart{};
        bool m_clickPending{ false };
        EntityId m_dragEntity{ ecs::kNullEntity };  // outliner drag & drop
        std::unordered_map<u64, Vec3> m_eulerCache;
        // T13.5: painting what of a cloth hangs. The entity it is on, or none.
        ecs::EntityId m_clothPaint{ ecs::kNullEntity };
        f32 m_clothBrushRadius{ 0.12f }, m_clothBrushValue{ 1.0f }, m_clothBrushStrength{ 0.35f };
        bool paintCloth(u32 viewport, bool hovered);  // true = the mouse is on the cloth
        // T23.2: Clothing tool tab (ClothPanel.cpp)
        struct ClothToolSnapshot
        {
            content::GarmentRecipe recipe;
            std::vector<f32> freedom, stiffness, distance, selected;
        };
        struct ClothToolState
        {
            ecs::EntityId entity{ ecs::kNullEntity };
            content::GarmentRecipe recipe;
            std::vector<f32> freedom, stiffness, distance, selected;
            std::vector<f32> baseFreedom, baseStiffness, baseDistance;  // initial paint from bones (for sparse diff capture)
            std::vector<ClothToolSnapshot> undo, redo;
            std::set<std::string> unsaved;
            bool painting{ false }, stroke{ false };
            content::GarmentPaintChannel channel{ content::GarmentPaintChannel::Freedom };
            bool smooth{ false }, mirrored{ true }, livePreview{ true };
            f32 radius{ 0.10f }, value{ 1.0f }, strength{ 0.45f };
            content::WeightSurface surface;
            u64 surfaceMesh{ 0 };
            std::vector<Vec3> rest;
        } m_clothTool;
        EntityId clothToolEntity();
        void followClothTool();
        void pushClothUndo();
        void syncClothComponentFromTool(EntityId e);
        void undoClothTool(bool forward);
        void saveGarments();
        void drawClothPanel();
        bool paintClothTool(u32 viewport, bool hovered);

        // T25.3: building levels (BuildPanel.cpp)
        enum class CurveKind : u32 { Empty, Road, Path, Fence, Wall, Rail };
        std::vector<u64> m_also;                        // selected besides m_selected, uuids
        struct Make
        {
            // Snapping
            f32 moveStep{ 0.5f }, turnStep{ 15.0f }, scaleStep{ 0.1f };
            bool toGrid{ false }, toThings{ false }, turnToSurface{ false };
            // A drag of the gizmo
            struct Other { u64 uuid; Mat4 world; Vec3 scale; };
            std::vector<Other> others;
            std::vector<AABB> things;                   // neighbours to snap to
            AABB moved, lead;
            std::unique_ptr<world::SurfaceRays> dragRays;
            // A side of a block
            i32 side{ -1 }, sideHover{ -1 };
            Vec3 sideAt{}, sideWay{}, sideSize{};
            f32 sideFrom{ 0.0f };
            Mat4 sideWorld{};
            std::vector<std::pair<u64, DVec3>> sideKids;
            bool drawing{ false };                      // points of a spline
            bool frame{ false };                        // around things to select
            // The brush
            bool painting{ false }, stroke{ false };
            f32 radius{ 4.0f }, amount{ 0.5f }, owed{ 0.0f };
            u32 chance{ 0x2A5F31u };
            std::vector<u64> brushOn;
            std::unique_ptr<world::SurfaceRays> rays;
            u64 raysRevision{ 0 }, stateRevision{ UINT64_MAX };
            bool statePlaying{ false }, anyHidden{ false };
        } m_make;
        [[nodiscard]] bool isSelected(EntityId e) const;
        [[nodiscard]] std::vector<EntityId> selection() const;
        void selectAll(std::span<const EntityId> list);
        void selectMore(EntityId e);
        [[nodiscard]] bool stateAbove(EntityId e, bool world::EditorStateComponent::* flag) const;
        [[nodiscard]] EntityId pickable(EntityId e) const;
        world::EditorStateComponent& editorState(EntityId e);
        void applyEditorState();
        void groupSelection();
        void ungroupSelection();
        void hideSelection();
        void dropSelection();
        void drawLayers();
        bool outlinerEye(EntityId e, const ui::ItemState& row);
        [[nodiscard]] AABB boundsBelow(EntityId e) const;
        const world::SurfaceRays& surfaces();
        void placeNew(EntityId e, f32 x = -1.0f, f32 y = -1.0f);
        [[nodiscard]] DVec3 placeBelow(u32 viewport, f32 x, f32 y);
        void beginMove();
        [[nodiscard]] f32 snapToThings(const Vec3& axis, f32 delta, f32 reach) const;
        void moveSelected(const Mat4& how);
        bool moveOverSurface(const Vec3& from, const Vec3& way, bool steps);
        bool pullBlock(u32 viewport, bool hovered);
        EntityId addSplinePoint(EntityId spline, const DVec3& world, usize index);
        bool drawSpline(u32 viewport, bool hovered);
        void drawSplineOverlay();
        void drawSplineSection();
        EntityId createBlock(const std::string& name, world::BlockShape shape, const Vec3& size, EntityId parent = ecs::kNullEntity, const DVec3& at = {});
        EntityId createOpening(EntityId wall, const std::string& name, const Vec3& at, f32 width, f32 height);
        EntityId createRoom(const std::string& name, const Vec3& size, f32 wall, EntityId parent = ecs::kNullEntity);
        EntityId createCurve(CurveKind kind, EntityId parent = ecs::kNullEntity, std::span<const Vec3> points = {});
        EntityId createPlant(const std::string& kind);
        void drawBuildMenus(EntityId parent);
        void drawSnapMenu();
        void drawBuildPanel();
        bool paintPlantsInView(u32 viewport, bool hovered);
        void createBuildingDemoScene(u32 blocks);

        // ---- LevelPanel.cpp (T25.4) ----
        struct LevelFile { std::filesystem::file_time_type time{}; std::shared_ptr<const JsonValue> document; bool made{ false }; };  // made: there is no file
        using LevelStream = game::LevelStream;
        [[nodiscard]] std::shared_ptr<const JsonValue> levelPiece(const std::string& level);
        [[nodiscard]] std::string levelName(const std::string& file) const;
        void updateLevelPreviews();
        void dropLevelPreviews();
        EntityId createLevelPart(const std::string& level, EntityId parent = ecs::kNullEntity);
        bool levelOfSelection(const std::string& level);
        void drawLevelMenus(EntityId parent);
        void drawLevelSection();
        void drawCellGrid();
        void drawStreamStats();
        void createWorldDemoScene(u32 side);
        [[nodiscard]] std::string checkLevelTools();
        std::map<std::string, LevelFile> m_levelFiles;
        u32 m_levelLook{ 0 };
        [[nodiscard]] std::string checkBuildTools();
        std::vector<u64> m_rows;                        // of the Outliner, as drawn last
        std::vector<u64> m_rowsNow;
        bool m_pickMore{ false };

        // T23.3: the Rig tab (RigPanel.cpp)
        struct RigEdit
        {
            u64 skeleton{ 0 };
            i32 page{ 0 }, item{ -1 };                 // which socket or group
            bool end{ false };                         // of a body: the other one
            f32 startRadius{ 0.05f };
            content::RigAsset clean;                   // as it was before the change that is being made
            std::vector<content::RigAsset> undo, redo;
            bool open{ false };                        // a change is being made
            std::set<u64> unsaved;                     // skeletons
            // Painting of weights
            bool painting{ false }, stroke{ false }, stroked{ false };
            ecs::EntityId paintEntity{ ecs::kNullEntity };
            content::WeightBrush brush;
            i32 brushKind{ 0 };                        // weight, smooth, from the other skin, the model's own
            std::vector<content::SkinWeight> towards;  // of this stroke
            content::WeightSurface surface;
            u64 surfaceMesh{ 0 };
            std::vector<Vec3> rest;                    // by vertex
            std::vector<i32> mirror;
            f32 facing{ 1.0f };
            i32 under{ -1 };                           // a joint below the gizmo
            Vec2 pressed{};
            i32 copyFrom{ 0 };
            f32 copyReach{ 0.1f };
        } m_rig;
        [[nodiscard]] EntityId rigEntity() const;      // the skinned mesh the tab is about
        content::RigAsset* editRig();                  // before every change
        void undoRig(bool forward);
        void saveRigs();
        void followRig();
        void drawBoneTree(const content::SkeletonAsset& skel, const std::function<std::string(i32)>& mark, f32 height);
        void drawRigPanel();
        void drawRigSockets(const content::SkeletonAsset& skel, EntityId e, const std::string& bone);
        void drawRigJoint(const content::SkeletonAsset& skel, const std::string& bone);  // T23.4
        void drawRigBodies(const content::SkeletonAsset& skel, const content::MeshAsset* mesh, const std::string& bone);
        void drawRigGroups(const content::SkeletonAsset& skel, const std::string& bone);
        void drawRigWeights(const content::SkeletonAsset& skel, EntityId e, const content::MeshAsset* mesh, const std::string& bone);
        void keepWeights(u64 meshId);
        std::vector<EntityId> otherSkins(EntityId e) const;  // of the same character and skeleton
        u32 copiedWeights(EntityId e, const content::MeshAsset& mesh, std::vector<content::SkinWeight>& weights) const;
        void stopWeightPaint();
        bool paintWeights(u32 viewport, bool hovered); // true = the mouse is on the skin
        bool rigHandle(Mat4& world);                   // what the gizmo moves instead of the entity
        void moveRigHandle(const Mat4& world, f32 scale);
        bool pickBone(u32 viewport, bool hovered);
        void drawRigOverlay();
        // animations (T22.2, ClipPanel.cpp)
        struct ClipView
        {
            enum class Drag : u8 { None, Frame, Keys, Value, Box };
            u64 id{ 0 };                               // the clip; `source` is what its keys are now
            content::ClipSource source;
            EntityId entity{ ecs::kNullEntity }, lastSelected{ ecs::kNullEntity };
            u32 version{ 1 }, poseVersion{ 0 }, wayVersion{ 0 };
            f32 frame{ 0.0f }, poseFrame{ -1.0f };
            bool playing{ false }, onScene{ false }, seen{ false };
            i32 speed{ 3 };
            // posing: `loose` is a pose without keys, `held` lasts as long as a mouse button is down, `start` is the pose before that
            anim::Pose pose, start;
            std::vector<Mat4> model;
            std::shared_ptr<const anim::Pose> shown;
            bool autoKey{ true }, feetStay{ true }, loose{ false }, held{ false };
            i32 refused{ -1 };
            // T22.3: the control rig and saved poses
            std::vector<anim::RigHandle> controls;
            bool handles{ true }, poseMirrored{ false }, poseBelow{ false };
            i32  savedPose{ 0 };
            f32  poseStrength{ 1.0f };
            std::string poseName{ "Pose" };
            anim::Limbs limbs;
            std::vector<i32> mirror;
            u64 limbsOf{ 0 };
            // changes
            std::vector<content::ClipSource> undo, redo;
            bool open{ false };
            std::set<u64> unsaved;
            anim::KeySet selected, dragKeys;
            content::ClipSource copied;
            bool hasCopied{ false };
            // the picture
            bool ghosts{ true }, path{ false }, ground{ true }, curves{ false }, showPlaces{ false }, everyBone{ false };
            std::vector<Vec3> way;
            i32 wayBone{ -1 };
            f32 first{ 0.0f }, pixels{ 8.0f }, scroll{ 0.0f }, low{ 0.0f }, high{ 1.0f };
            bool fit{ true }, panning{ false }, hasKeys{ false }, showRow{ false }, copying{ false };
            Vec2 lastMouse{}, dragStart{};
            Drag drag{ Drag::None };
            i32 dragged{ 0 };
            anim::KeyRef grabbed;
            anim::RowKind rowKind{ anim::RowKind::Bone };
            std::string rowName, eventName, curveName, newName;
            bool focusName{ false }, makeNew{ false };
            u32  slideVersion{ 0 };  // when the feet were measured
            u64  slideOf{ 0 };
            anim::FootSlideMetrics slide;
            world::EntityId offered{};
            i32 lastBone{ -1 }, morph{ 0 }, stretchTo{ 60 }, barRows{ 1 }, fitted{ 0 };
        } m_clip;
        [[nodiscard]] const content::SkeletonAsset* clipSkeleton() const;
        [[nodiscard]] std::vector<EntityId> clipSkins() const;
        [[nodiscard]] bool clipEditing() const;        // the gizmo and the keyboard belong to it
        void editClip(u64 id);
        void newClip(std::string name, content::ClipSource source);
        bool changeClip();                             // before every change
        void clipChanged();                            // after it
        void undoClip(bool forward);
        void saveClips();
        void previewClip(f32 dt);                      // before the scene's animations are worked out
        void releaseClipPose();
        void setClipPose(const anim::Pose& pose, const anim::Pose& before, i32 moved);
        const anim::RigHandle* clipControl(i32 bone) const;  // T22.3
        void holdClipLimb();
        void drawClipHandles();
        void drawClipPoses(f32 whole);
        u64  addClipFile(std::string name, const char* folder, content::ClipSource source);
        bool writeClip(u64 id);
        bool clipHandle(Mat4& world);
        void moveClipHandle(const Mat4& world);
        void keyNow();
        void drawClipOverlay();
        void drawClipPanel(const ui::Rect& r);
        void drawClipSide(const ui::Rect& side, bool wide, const content::SkeletonAsset& skel);
        // T23.1: bone tree selection & clip baking UI state
        std::string m_boneSearch;
        i32 m_selectedBone{ -1 };
        f32 m_bakeDuration{ 2.0f };
        i32 m_bakeFps{ 30 };
        bool m_bakeAssignClip{ false };
        bool m_terrainBrushValid{ false };
        Vec3 m_terrainBrushHit{};
        f32 m_terrainBrushRadius{ 6.0f };

        // undo / play
        std::deque<Snapshot> m_undo, m_redo;
        Snapshot m_clean{};
        bool m_transactionOpen{ false };
        bool m_playing{ false }, m_paused{ false };
        Snapshot m_playSnapshot{};

        // status & frame
        std::string m_scenePath;
        bool m_dirty{ false };
        std::string m_status;
        ecs::EntityId m_wader{ecs::kNullEntity}, m_float{ecs::kNullEntity};
        f32 m_wadeTime{};
        // T14.2 --magic-demo deterministic loop state
        ecs::EntityId m_magicSword{ ecs::kNullEntity };
        ecs::EntityId m_magicRibbon{ ecs::kNullEntity };
        ecs::EntityId m_magicSparks{ ecs::kNullEntity };
        ecs::EntityId m_magicSmoke{ ecs::kNullEntity };
        ecs::EntityId m_magicFlash{ ecs::kNullEntity };
        ecs::EntityId m_magicShards{ ecs::kNullEntity };
        f32 m_magicTime{ 0.0f };
        u32 m_magicCycle{ 0 };
        bool m_magicImpactFired{ false };
        bool m_magicDemoActive{ false };
        CombatDemo m_combatDemo{};
        world::HeroCamera m_heroCamera{};  // T16.2
        EntityId m_heroSeen{ ecs::kNullEntity };
        world::GameCamera m_gameCamera;       // T21.5
        world::CameraView m_ownView{};        // of the first viewport while another camera has it
        bool m_viewTaken{ false };
        bool m_heroLook{ false };
        [[nodiscard]] EntityId playedHero() const { return m_playing ? world::findPlayerHero(m_scene) : ecs::kNullEntity; }
        // T18.4 live RT AS mutation self-test state (runs across frames 4..11 during --selftest).
        struct RtSelfTestState
        {
            ecs::EntityId entity{ ecs::kNullEntity }, second{ ecs::kNullEntity };
            u32 baseInstances{ 0 };
            u64 lastBuilds{ 0 }, lastUpdates{ 0 };
            bool addOk{ false }, hideOk{ false }, showOk{ false };
            bool moveSmallOk{ false }, moveFarOk{ false }, swapOk{ false }, deleteOk{ false };
            bool ran{ false };
        } m_rtSelfTest{};
        render::DepthOfFieldParams m_combatDof{};
        f32 m_simDt{ 1.0f / 60.0f };
        f32 m_statusTime{ 0 };
        std::array<f32, 240> m_frameTimes{};
        u32 m_frameTimeHead{ 0 };
        f32 m_fpsSmoothed{ 60.0f };
        bool m_quit{ false };
        bool m_showIcons{ true };
        std::wstring m_title;
        u32 m_editorFrame{ 0 };
        f64 m_terrainFlight{ 0.0 };         // T11.1 --flythrough over a large terrain: metres flown
        f32 m_terrainFlightHeight{ 0.0f };
        u32 m_impostorShadowFrames{ 0 };    // T10.6: frames in which impostors drew into shadow pages
        u64 m_terrainHoles{ 0 };       // hole pixels seen so far (--exact-coverage), and frames with any
        u32 m_terrainHoleFrames{ 0 };
        f32 m_terrainUpdateMs{ 0.0f };  // slowest streaming update
        f32 m_terrainVtMs{ 0.0f };      // T11.2: slowest page update
        f32 m_biomeMs{ 0.0f };
        f64 m_gpuGfxSum{ 0.0 }, m_gpuSpanSum{ 0.0 }, m_gpuAsyncSum{ 0.0 }, m_gpuSkySum{ 0.0 }, m_gpuSkyCaptureSum{ 0.0 }; // T7.1: sky upkeep passes
        struct PassSum { std::string name; f64 sum{ 0.0 }; u32 seen{ 0 }; bool barrier{ false }; };
        std::vector<f32> m_passLog;            // --pass-log: one pass, every frame
        std::vector<PassSum> m_gpuPassSums;     // of every GPU pass over the frames of the summary
        f64 m_gpuGfxBarrierSum{ 0.0 }, m_gpuAsyncBarrierSum{ 0.0 };  // T18.2: barrier/wait time per queue
        u32 m_gpuSamples{ 0 };
        // T6.3 --bench: steady-state (frame >= 30) per-frame/per-pass GPU timing samples.
        std::unordered_map<std::string, std::vector<f64>> m_benchPasses;  // key "<name>|<queue>"
        std::vector<f64> m_benchSpan, m_benchGfx, m_benchAsync, m_benchMeshlets;
        f64 m_cpuFrameMs{ 0 };
        // T17.5: real wall-clock CPU frame times + hitch attribution (only for --frames runs,
        // so the interactive editor pays no per-frame allocation).
        struct CpuHitch
        {
            u32 frame{ 0 };
            f64 ms{ 0.0 };
            std::vector<ProfileSample> causes;  // CPU scopes of that frame, aggregated at print time
        };
        std::vector<f64> m_cpuFrameTimes;
        std::vector<CpuHitch> m_cpuHitches;          // frames over 50 ms
        std::vector<ProfileSample> m_startupCauses;  // scopes recorded during app construction
        f64 m_timeToFirstFrameMs{ -1.0 };            // process start -> end of frame 0
        bool m_captureNextFrame{ false };
        gfx::BufferHandle m_captureBuffer{};
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT m_captureFootprint{};
        // T16.4 — spline camera sequencer + offline PNG-sequence capture
        std::optional<CinematicSequence> m_cinematic;
        f32 m_cinematicTime{ 0.0f };
        render::DepthOfFieldParams m_cinematicDof{};  // T14.4: keyframed DoF from the cinematic sequencer
        bool m_captureActive{ false };
        u32 m_captureEvery{ 2 };                 // capture one frame every m_captureEvery rendered frames
        u32 m_captureCount{ 0 };
        std::unique_ptr<render::FilmWriter> m_filmWriter;  // T26.9
        usize m_filmSound{ 0 };                            // of the recorded sound that is in it
        gfx::BufferHandle m_frameCaptureBuffer{};
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT m_frameCaptureFootprint{};
        bool m_frameCapturePending{ false };
        render::DynamicResolutionController m_drs{};  // T14.7: dynamic resolution controller
    };
}
