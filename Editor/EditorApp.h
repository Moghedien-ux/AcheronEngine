#pragma once

#include "AnimGraphPanel.h"
#include <Acheron/Story/Sequence.h>
#include <Acheron/Game/NewProject.h>
#include <future>
#include <set>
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
    using story::CinematicKey, story::CinematicSample, story::CinematicSequence;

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
        bool psoReport{ false };   // log PSOs compiled on the render thread after frame 10
        bool noPsoWarmUp{ false }; // skip the start-up compile of ShaderCache/pso_cache.bin
        bool selfTest{ false };   // exercises undo/redo, duplicate, save/load and play mode
        bool noWorld{ false };    // diagnostics: skip the world renderer
        bool noUi{ false };       // diagnostics: skip UI drawing (clear only)
        u32 lights{ 0 };          // add a grid of N point lights (clustered lighting stress test)
        u32 objects{ 0 };         // add a field of N objects behind a wall (culling stress test)
        f32 cameraSpin{ 0.0f };          // radians of yaw per frame (temporal stability tests)
        f32 cameraStrafe{ 0.0f };        // metres along +x per frame (parallax in temporal tests)
        bool cameraOnGround{ false };      // --camera-on-ground: the height in --camera counts from the terrain
        u32 textureBudgetMB{ 0 };        // texture streaming pool budget override
        u32 debugView{ 0 };              // initial viewport view mode (render::DebugView index)
        bool noLod{ false };             // disable mesh LOD selection
        bool binning{ false };           // enable material binning
        bool noForwardBinning{ false };  // forward path draws with one dynamic PSO (A/B)
        bool forwardPrepass{ false };    // depth-only prepass before the forward shading
        bool noForwardPrepass{ false };  // force it off (it may become the default)
        bool specularAa{ false };        // force geometric specular AA on
        bool noTaa{ false };             // no temporal antialiasing or upscaling (A/B)
        bool vsync{ false };             // vsync also with --frames
        i32 latencyMode{ -1 };           // gfx::LatencyMode, -1 = keep the setting
        f32 fpsLimit{ -1.0f };           // -1 = keep the setting
        bool noAdaptiveShading{ false }; // A/B
        bool noLeanShading{ false };     // A/B
        bool noFastFoliageGi{ false };   // A/B
        f32 shadingContrast{ -1.0f };    // -1 = keep the setting
        bool noSpecularAa{ false };      // force it off (A/B)
        bool noRaytracing{ false };      // disable DDGI + RT reflections (A/B perf runs)
        bool noIncrementalRt{ false };   // --no-incremental-rt (disable BLAS compaction / incremental TLAS / GPU descs)
        bool noAtmosphere{ false };      // legacy gradient sky + distance fog (A/B)
        bool noFog{ false };             // disable volumetric fog (A/B)
        bool noRivers{}, noOcean{}, noWaterShading{}, noUnderwater{};
        bool noClouds{ false };          // disable the volumetric cloud layer (A/B)
        std::string project;             // the folder of a project; empty: the engine's own content
        f32 autosave{ -1.0f };           // seconds, 0 off; < 0: 3 minutes, and none in runs of so many frames
        std::string language;            // to play in
        i32 crashTest{ 0 };              // at frame 30
        std::string passLog;             // --pass-log "<GPU pass>": its time in every frame, in the summary
        f32 brightness{ 1.0f };
        i32 colorVision{ 0 };
        bool noHud{ false };             // play mode without the project's HUD
        bool noStory{ false };        // --no-story
        std::string story;            // --story Content/Stories/Well.achquest: opens the Story tab with it
        std::string effect;              // --effect path
        bool noMinds{ false }, showMinds{ false };  // --no-ai, --show-ai
        bool noNavigation{ false };      // navigation off in editor and game (A/B)
        net::NetStart net;               // --host, --join ...: play starts at once
        bool autoPlay{ false };          // --auto-play
        std::string sprite;              // --sprite <file>: the Sprites tab with it
        std::string sound;               // --sound <file>: the Sound tab with it
        bool soundCard{ false };         // --sound-card: the sound card is used in a --frames run too, with nothing to hear
        std::string recordSound;         // --record-sound <file.wav>: what is heard, worked out frame by frame
        bool noCloudBilateral{ false };  // bilinear instead of depth-aware cloud upsample (A/B,
        bool noCloudFlyThrough{ false }; // clouds only from below the layer, fixed 32 km aerial perspective (A/B,
        bool noFogVolumes{ false };      // A/B: no local fog volumes
        bool noLocalShadows{ false };    // A/B: unshadowed spot/point lights
        bool localShadows{ false };      // --local-shadows: force local-light VSM on (it is on by default; kept for scripts)
        bool noFogNoiseTex{ false };     // A/B: ALU value noise instead of the 64^3 fog noise texture
        bool noFogAmortize{ false };     // A/B: every fog froxel every frame
        bool noGodRays{ false };         // A/B
        bool noNightLight{ false }, noLocalExposure{ false };  // A/B
        bool noCirrus{ false };          // no high-altitude cirrus layer (A/B,
        bool noCloudShadowFar{ false };  // near cloud shadow map only (A/B,
        bool noAdaptiveClouds{ false };  // atmosphere async passes always on async compute (A/B,
        bool noTerrainShadow{ false };   // no swept-heightfield terrain sun shadow (A/B,
        bool noTimeOfDay{ false };       // --no-time-of-day: directional light rotation drives the sun
        f32 timeOverride{ -1.0f };       // --time <h> (forces time of day on); < 0 = scene's
        f32 daySpeed{ 1.0f };            // --day-speed <x>
        bool noWeather{ false };         // --no-weather: disable weather overrides, wetness and rain
        i32 weatherOverride{ -1 };       // --weather clear|cloudy|overcast|rain|storm (-1 = scene's)
        std::string weatherKind;         // --weather <name>: another name is a kind in Content/Weather
        bool noFlakes{ false }, noLightning{ false }, noAurora{ false };  // --no-flakes, --no-lightning, --no-aurora
        bool noBodyPlacement{ false };   // --no-body-placement
        bool noCrowdLod{ false };        // --no-crowd-lod
        bool noVibration{ false }, noLoudnessWindow{ false };
        u32 crowdPoses{ 0 };             // --crowd-poses n: new poses a frame, at most; 0 = as set
        bool noMotionMatching{ false };  // --no-motion-matching
        bool noLivePictures{ false };    // --no-live-pictures
        bool noLightPatterns{ false };   // --no-light-patterns
        bool noFaces{ false };           // --no-faces
        bool noSharedAir{ false };       // --no-shared-air
        bool noLookZones{ false };       // --no-look-zones
        f32 strike{ 0.0f };              // --strike <m>: a strike of lightning ahead that does not end, for pictures
        bool weatherCycle{ false };       // --weather-cycle: scripted 60 s Clear -> Storm -> Clear cycle
        bool rainOnCamera{ false };      // --rain-on-camera: optional lens drops while raining (off by default)
        bool noAo{ false };              // disable GTAO (A/B)
        bool noContactShadows{ false };  // disable screen-space contact shadows (A/B)
        bool noBentNormals{ false };     // GTAO bent normals + cone specular occlusion off (A/B)
        bool noProbeRelocation{ false }; // DDGI probe relocation + classification off (A/B)
        bool noDdgiCascades{ false };    // base DDGI volume only (A/B)
        bool noSsgi{ false };            // short-range diffuse GI off (A/B)
        bool noSsgiRays{ false };        // short-range GI from the screen only, no ray fallback (A/B)
        u32 playFrames{ 0 };             // play for N frames from the start, then pause (motion tests, --play)
        bool noRestir{ false };          // clustered lights + local VSM at any light count (A/B)
        bool restir{ false };            // ReSTIR at any light count (threshold 0)
        bool noEmissiveLights{ false };  // emissive meshes light the scene through GI only (A/B)
        bool restirReference{ false };   // every light with its own shadow ray (ground truth, very slow)
        bool noHybridReflections{ false };  // the ray-only reflection pass from before (A/B)
        bool noScreenReflections{ false };  // every reflection ray goes to DXR (A/B)
        bool cookClusterHierarchies{ true };  // --no-cluster-hierarchy cooks .achmesh v2 without the cluster DAG
        u32 clusterPoolMB{ 0 };            // --cluster-pool MiB (0 = default; the gallery uses a quarter of its pages)
        u32 vramBudgetMB{ 0 };             // --vram-budget MiB
        bool noVramBudget{ false };        // --no-vram-budget
        u32 vramFrom{ 0 }, vramTo{ 0 };    // --vram-budget-frames A,B: test, the forced budget holds only for these frames
        bool noPakTextures{ false };       // --no-pak-textures
        bool noDirectStorage{ false };     // --no-direct-storage: one thread reads for the streamers
        bool noPakCompression{ false };    // --no-pak-compression: packages are written plain
        bool noClusterStreaming{ false };  // --no-cluster-streaming: every cluster page stays resident
        bool noLargeTerrain{ false };      // --no-large-terrain
        bool noTerrainHoles{ false };      // --no-terrain-holes
        std::string cutLand;               // --cut-land x,z,radius[+...]: holes in the scene's large terrain, saved next to the scene
        bool noGroundTextures{ false };    // --no-ground-textures
        f32 foliageLod{ 0.0f };            // --foliage-lod x; 0 = as set
        bool noTerrainVt{ false };         // --no-terrain-vt
        bool noAntiTiling{ false };        // --no-antitiling
        u32 terrainVtPages{ 0 };           // --terrain-vt-pages N
        bool noBiomes{ false };            // --no-biomes
        bool noGrass{ false };             // --no-grass
        bool noTreeWind{ false };          // --no-tree-wind
        bool noGroundDeform{ false };      // --no-ground-deform
        bool noTextureTiles{ false };      // --no-texture-tiles: very large textures stream whole mips
        bool textureTilesToggle{ false };  // --texture-tiles-toggle: test, tiles off at frame 100, on at 200, half the budget at 300
        bool noTextureFeedback{ false };   // --no-texture-feedback: every streamed texture wants full detail (reference images)
        bool noImpostors{ false };         // --no-impostors
        bool noImpostorCards{ false };     // --no-impostor-cards
        bool noImpostorFade{ false };      // --no-impostor-fade: hard swap (A/B)
        bool clusterStreamingToggle{ false };  // --cluster-streaming-toggle: test, streaming off at frame 100, on at 200, half the pool at 300
        bool exactCoverage{ false };       // --exact-coverage: covered pixels in the stats
        bool noClusterLod{ false };        // --no-cluster-lod: hierarchy meshes draw their full-detail meshlets
        f32 clusterLodPixels{ 1.0f };      // --cluster-lod-px x
        bool noCutouts{ false };           // --no-cutouts: cut-out materials are solid
        bool noSwRaster{ false };          // --no-sw-raster: micro-triangle clusters stay on the mesh shader
        f32 swRasterPixels{ 2.0f };        // --sw-raster-px x
        u32 swRasterMinTriangles{ 1000000 };  // --sw-raster-min-tris N (0 = always on)
        bool noCameraRelative{ false };     // GPU data in absolute float world space (A/B, previous path)
        bool noShadowSpread{ false };       // all shadow levels in one frame when the sun has moved (A/B)
        bool noClothPages{ false };         // moving cloth redraws every shadow page it could reach (A/B)
        bool noShadowPlants{ false };       // swaying plants are drawn again with every mover (A/B)
        bool noShadowCache{ false };        // shadow pages redraw every caster when one moves (A/B)
        bool noCascadeCache{ false };       // disable CSM static cascade cache and sub-texel shadow culling (A/B)
        bool noAreaLights{ false };         // rectangle / disk lights shade as wide spot lights (A/B)
        bool showProbes{ false };        // start with the DDGI probe debug view on (--ddgi-probes)
        bool noAsync{ false };           // run async compute passes on the graphics queue (A/B)
        bool noExtendedBrdf{ false };    // force every material to Standard PBR
        int translucency{ -1 };          // -1 = RenderSettings default, 0 = --no-translucency, 1 = --translucency
        int decals{ -1 };                // -1 = default (on), 0 = --no-decals
        bool noPom{ false };             // --no-pom (parallax occlusion + height blend off)
        bool noSkin{ false };            // --no-skin
        bool noEyes{ false };            // --no-eyes
        bool noFur{ false };             // --no-fur
        bool noFurSim{ false };          // --no-fur-sim
        bool noFurCoat{ false };         // --no-fur-coat
        i32 furStrands{ -1 };            // --fur-strands N
        std::string preset;              // --preset low|medium|high|ultra|cinematic
        bool noMtFrame{ false };         // --no-mt-frame
        std::string saveDir, loadSave;   // --save-dir <folder> of the saves; --load-save <name>: as soon as play began
        bool noUpdateRates{ false };     // --no-update-rates: every entity every frame
        u32 entityBench{ 0 };            // --entity-bench N
        bool scriptBench{ false };       // --script-bench N: the same with a script that never sleeps
        std::string editClass;           // --edit-class path
        std::string openGraph;           // --open-graph path
        std::string openAnimGraph;       // --open-anim-graph path
        std::string breakAt;             // --break-at node, in that graph
        std::string uiScript;            // --ui "steps", see UiScript.h
        bool noGraphDebug{ false };      // graphs run as in a game: no values on wires, no breakpoints
        u32 windowWidth{ 1680 }, windowHeight{ 980 };  // --window-size w,h (runs with --frames)
        i32 frameThreads{ 0 };           // --frame-threads N
        bool noCloth{ false };           // --no-cloth
        bool noDynamicBones{ false };    // --no-dynamic-bones
        bool noRagdoll{ false };         // --no-ragdoll
        bool noInertialBlend{ false };   // --no-inertial-blend
        std::string retargetGltf;        // --retarget <file.gltf> <target skeleton path>
        std::string retargetTarget;
        bool noMorphs{ false };          // --no-morphs
        bool noCharacterLod{ false };    // --no-character-lod
        f32 furPixels{ 0.0f };           // --fur-pixels x: narrowest strand (0 = default)
        bool noLayers{ false };          // --no-layers (detail + moss/dust/snow layers off)
        f32 snow{ 0.0f }, dust{ 0.0f }, moss{ 0.0f };  // --snow/--dust/--moss 0..1 weather hooks
        bool particleOit{ false };       // weighted blended OIT for premultiplied particles
        bool noSss{ false };             // disable screen-space SSS & thin-object transmission (A/B)
        u32 viewportWidth{ 0 };          // optional primary viewport width override (e.g. 2560 for 1440p perf)
        u32 viewportHeight{ 0 };         // optional primary viewport height override (e.g. 1440 for 1440p perf)
        std::vector<f32> camera;         // x, y, z, yaw, pitch (radians) start pose
        std::vector<f64> worldOffset;    // --world-offset x,y,z: added to every root entity and the start cameras (large-world test)
        f32 renderScale{ 1.0f };
        bool forwardPath{ false };  // force the vertex-shader forward path
        bool cascadedShadows{ false };  // force cascaded shadow maps instead of VSM
        u32 viewports{ 1 };         // 1 = single, 2 = split, 4 = quad multi-viewport
        std::string packageDir;     // CLI: package standalone game into this directory and continue
        bool makeMap{ false };                 // --make-map, the picture of the level's World Map
        std::string packageFor, packageAddOn;  // only a part for the game in this folder
        bool openMatGraphTab{ false }; // start with the Node-Based Material Graph tab open
        std::string openInterface;    // --interface path of an .achui/.achstyle to open
        // golden-image regression: --deterministic freezes dt (1/60) and the shader clock,
        // --compare <golden.bmp> checks the --screenshot output against a golden image and exits
        // with code 3 when more than --tolerance percent of pixels differ.
        bool deterministic{ false };
        bool pauseAnim{ false };  // --pause-anim: skinned animation dt = 0 (cached-shadow timing)
        bool spotLights{ false }; // --spot-lights: the --lights grid spawns tilted spot lights (local VSM spot path)
        std::string compare;
        f32 compareTolerancePct{ 0.5f };
        // Perf baseline: --bench <name> pins the camera, forces --deterministic, renders
        // 600 frames (unless --frames overrides) and writes Tools/logs/bench/<name>.json with
        // per-pass GPU ms (mean/p95), frame span, VRAM and meshlets drawn.
        std::string bench;
        // --shader-cache <dir> redirects the DXC disk cache and the PSO library +
        // pso_cache.bin into <dir> (for measuring a cold start).
        std::string shaderCacheDir;
        // Cinematic camera sequencer + offline capture.
        std::string cinematic;        // --cinematic <file.json | "default">: play a spline camera sequence
        bool noCinematic{ false };    // --no-cinematic: sequencer off even if requested
        std::string captureDir;       // --capture-dir <dir>: offline PNG-sequence capture (implies fixed 1/60 s timestep)
        std::string captureFilm;      // --capture-film <file.mp4>: the same as a film with sound
        u32 captureFps{ 30 };         // --capture-fps N: one PNG every 60/N frames
        u32 captureWidth{ 1920 }, captureHeight{ 1080 };  // --capture-res WxH: window/output size in capture mode
        // per-object + camera motion blur
        bool noMotionBlur{ false };      // --no-motion-blur: disable motion blur (A/B)
        bool motionBlur{ false };        // --motion-blur: explicit opt-in (also overrides --deterministic)
        f32 shutterAngle{ -1.0f };       // --shutter-angle deg (0..360); < 0 = RenderSettings default (180)
        f32 mbCameraScale{ -1.0f };      // --mb-camera-scale x (0..2); < 0 = default
        f32 mbObjectScale{ -1.0f };      // --mb-object-scale x (0..2); < 0 = default
        // Physical bokeh depth of field
        bool noDof{ false };             // --no-dof: disable depth of field globally (A/B)
        bool dofOverride{ false };       // --dof focusDistance,fstop,focalLengthMm: force DoF on for tests
        f32 dofFocusDistance{ 10.0f };
        f32 dofFStop{ 2.8f };
        f32 dofFocalLengthMm{ 50.0f };
        bool dofCinematic{ false };      // --dof-cinematic: enable 4-ring 61-tap cutscene DoF mode
        i32 dofBlades{ -1 };             // --dof-blades N: override aperture blade count (0=circle, 6=hex); < 0 = default
        // Color pipeline (3D LUT grading, physical camera exposure, filmic curve, lens effects)
        bool noColorGrading{ false };    // --no-color-grading: bypass LUT, filmic curve, physical exposure & lens (A/B)
        std::string gradePreset;         // --grade neutral|sunset|storm
        std::string tonemap;             // --tonemap aces|filmic
        bool lensEffects{ false };       // --lens: enable lens flare, chromatic aberration, vignette, film grain
        bool physicalExposure{ false };  // --physical-exposure [fStop,shutter,iso]
        f32 physFStop{ -1.0f };
        f32 physShutter{ -1.0f };
        f32 physIso{ -1.0f };
        // Temporal upscaler quality + dynamic resolution scaling
        bool legacyTaau{ false };        // --legacy-taau: bit-exact previous TAAU
        bool drs{ false };               // --drs [targetMs]: dynamic resolution scaling (off by default)
        f32 drsTargetMs{ 16.6f };        // the frame time to hold, in ms
        f32 drsRoom{ 0.12f };            // --drs-room: share of it kept free
        // Lit and volumetric particles
        bool noLitParticles{ false };    // --no-lit-particles: disable particle lighting (A/B)
        bool noParticleFog{ false };     // --no-particle-fog: disable particle froxel fog coupling (A/B)
        // Particle features (ribbons, collisions, 3D curl/vortex, particle lights, events, flipbooks, mesh particles)
        bool noParticleFeatures{ false };// --no-particle-features: disable features (A/B)
        // Combat VFX moment (--no-combat-vfx)
        // A playable hero in whatever scene is loaded; Play starts by itself.
        bool noCombatVfx{ false };       // --no-combat-vfx: disables combat VFX layers for A/B comparison
    };

    enum class GizmoMode : u8 { Translate, Rotate, Scale };
    enum class ViewportLayout : u8 { Single = 0, Split2 = 1, Quad4 = 2 };
    enum class ViewportProjection : u8 { Perspective = 0, Top = 1, Front = 2, Right = 3 };

    struct EditorCamera
    {
        DVec3 position{ -5.5, 4.0, -7.5 };  // double (large worlds)
        f32 yaw{ 0.62f };
        f32 pitch{ -0.30f };
        f32 fovDegrees{ 60.0f };
        f32 clear{ 0.0f };  // world::CameraView::clear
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
        std::string classHead;  // of the class on the stage
        u64 selection{ 0 };
        std::string label;
    };

    class EditorApp : NonCopyable
    {
    public:
        explicit EditorApp(const EditorOptions& options);
        ~EditorApp();
        int run();
        void endsProcess(int code) { m_device->endsProcess(code); }

    private:
        // frame
        void frame(f32 dt);
        void buildUi(f32 dt);
        void renderFrame();
        void captureScreenshot();
        void writeFramePng();                            // one PNG of the viewport render (capture mode)
        [[nodiscard]] int compareWithGolden() const;  // 0 = match, 3 = over tolerance
        void writeBenchReport();                      // Tools/logs/bench/<name>.json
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
        f64 m_physicsMsSum{ 0.0 };
        f32 m_physicsMsMost{ 0.0f };
        u32 m_physicsFrames{ 0 };
        void drawClipRetargetSection(u64 clipId);  // (Editor/RetargetPanel.cpp)
        void runRetargetCli();                     // (Editor/RetargetPanel.cpp)
        ecs::EntityId createClothBanner(const Vec3& position, f32 yawDegrees, const char* material);
        void createForestScene(u32 trees);
        void createMegatextureScene();
        void createLargeTerrainScene(u32 km);
        ecs::EntityId createBiome(ecs::EntityId parent);  // the example species
        ecs::EntityId createGrass(ecs::EntityId parent);
        bool saveScene(const std::string& path);
        bool loadScene(const std::string& path);
        void importGltf(const std::string& path);

        // entity classes (ClassEditor.cpp)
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
        void reloadGameCode();       // changed scripts and the game module
        void buildGameModule();
        enum class LogicFile : u8 { Script, Graph, Cpp, Plan };
        [[nodiscard]] std::string newLogicFile(const std::string& className, LogicFile kind);  // its name for ClassSettings::logic
        void scanClasses();
        u64 createClass(const std::string& name, u64 parent, std::string json);
        void placeClass(u64 classId, const DVec3& position);
        EntityId spawnPlayer(const DVec3& position, f32 yawDegrees, bool cape);  // the class Player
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
        void drawMindSection();
        void openTextFile(const std::string& path);  // of the project, in the program Windows has for it
        void drawClassHead();
        void drawStageBar();
        void drawClassTree();
        void checkClassEditor(const std::function<void(bool, const char*)>& check);  // self-test

        // logic graphs (LogicGraphPanel.cpp)
        static constexpr i32 kGraphTab = 4;  // of the bottom dock
        static constexpr i32 kRigTab = 2;    // of the right panel
        static constexpr i32 kClothTab = 3;  // Clothing tool tab of the right panel
        static constexpr i32 kBuildTab = 4;
        static constexpr i32 kGameTab = 5;
        static constexpr i32 kClipTab = 6;
        static constexpr i32 kAnimGraphTab = 7;  // Animation Graph editor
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
        static constexpr i32 kInterfaceTab = 8;
        std::string m_pickSearch;
        // StoryPanel.cpp: quests and cutscenes.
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
        // LanguagePanel.cpp and ProjectPanel.cpp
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

        // SpritePanel.cpp: sheets of frames, animations, tile maps.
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

        // SoundPanel.cpp: sounds, music, the mixer.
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
        [[nodiscard]] bool soundHasKeys() const;

        // EffectPanel.cpp: particle effects.
        static constexpr i32 kEffectTab = 10;
        struct EffectEdit;
        std::shared_ptr<EffectEdit> m_effectEdit;
        void drawEffectPanel(const ui::Rect& r);
        bool drawEffectValue(EffectEdit& e, const vfx::Effect& doc, const vfx::Layer& layer, vfx::Stage stage, const vfx::FieldInfo& info, vfx::Value& v);
        void drawEffectSection(world::EffectComponent& c);
        void openEffect(u64 id);
        void createEffect(const std::string& sample);
        void saveEffects();
        // WeatherPanel.cpp: kinds of weather. Unsaved ones with the text of their file.
        std::map<u64, std::string> m_weatherUnsaved;
        void drawWeatherIcon(u64 id, const ui::Rect& r);
        bool drawWeatherKind(u64 id);
        void drawWeatherSection(world::EnvironmentComponent& env);
        bool drawLookChanges(std::vector<std::string>& lines);
        void createWeather(u64 from);
        void useWeather(u64 id);
        void saveWeather();
        void holdStrike(const render::RenderView& view);
        ecs::EntityId placeEffect(u64 id, const DVec3& at);
        [[nodiscard]] bool effectHasKeys() const;
        // InterfacePanel.cpp: the asset being edited, its preview and its undo.
        struct InterfaceEdit;
        std::shared_ptr<InterfaceEdit> m_interfaceEdit;
        void drawInterfacePanel(const ui::Rect& r);
        void openInterface(u64 assetId);
        void createInterfaceAsset(bool styleSheet);
        void saveInterfaces();                          // every open file with changes
        [[nodiscard]] bool interfaceHasKeys() const;    // the keyboard is for it
        [[nodiscard]] bool interfaceIsLarge() const;
        void refreshInterface(InterfaceEdit& e, const ui::Rect& view);
        void interfaceWishes(std::vector<render::ThingWish>& things, std::vector<u64>& seen);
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
        // GamePanel.cpp
        void setUpGame();
        void drawGamePanel(const ui::Rect& r);
        bool drawGameInput();  // true = the project changed
        bool drawGameFacts();
        bool drawGamePhysics();
        void drawPhysicsOverlay(ecs::EntityId selected);
        std::string m_newLayer;
        bool drawGameLevels();
        [[nodiscard]] std::string levelPath() const;  // of the open scene, as saves and packages name it
        [[nodiscard]] std::filesystem::path levelFile(const std::string& level) const;
        void packageLevels(content::PackageOptions& options, std::vector<std::unique_ptr<world::Scene>>& keep);
        // `given`: the folder of a game that was given out; then only a patch for it is written, or, with a name, that add-on.
        content::PackageResult packageGame(const std::string& folder, const std::string& name, const std::string& given = {}, const std::string& addOn = {});
        void makePart(const std::string& addOn);  // asks for both folders
        MapMaker m_mapMaker;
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
        std::unique_ptr<gfx::FramePacer> m_pacer;
        std::unique_ptr<gfx::RenderGraph> m_graph;
        std::unique_ptr<content::AssetDatabase> m_assets;
        std::unique_ptr<render::WorldRenderer> m_renderer;
        std::unique_ptr<render::LivePictures> m_live;
        std::unique_ptr<ui::UiRenderer> m_uiRenderer;
        ui::Font m_font;
        ui::Context m_ui;
        world::Scene m_scene;
        physics::SimPhysics m_physics;
        world::Navigation m_navigation;
        world::BuildMeshes m_build;
        world::Breakables m_breaks;
        f64 m_breakMsSum{ 0.0 };
        u32 m_breakFrames{ 0 };
        world::SpriteSystem m_sprites;
        game::Players m_players;
        bool m_vibrates{ true };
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
        audio::SpatialAudio m_audio;
        audio::BuiltinAudioIds m_builtinAudio{};
        script::ScriptRuntime m_scripts;
        mind::MindSystem m_minds;
        std::vector<mind::MindSystem::DebugText> m_mindTexts;
        f64 m_mindMsSum{ 0.0 }, m_mindMsMost{ 0.0 };
        u32 m_mindFrames{ 0 };
        entity::EntityRuntime m_entities;
        std::unique_ptr<game::GameSession> m_game;  // play mode is one run of it
        std::unique_ptr<net::NetGame> m_net;
        std::string m_joinAddress{ "127.0.0.1" };
        platform::AutoPlayer m_autoPlayer;
        platform::InputState m_handsFree;
        void drawMultiplayer();
        void startSecondPlayer();
        std::string m_playLanguage{ "-" };
        render::RenderSettings m_playSettings;      // the editor's, while the game's menu can change them
        bool m_gameKeys{ false }, m_gameStands{ false }, m_gameInput{ false };
        i32 m_gameTab{ 0 }, m_newFactKind{ 0 };
        bool m_gameDirty{ false };
        std::string m_newAction, m_newFact, m_newFactNote, m_factSearch;
        std::vector<game::SaveInfo> m_saveList;
        u32 m_saveCount{ 0 };
        entity::GameModule m_module;
        std::atomic<u32> m_moduleBuild{ 0 };  // 0 nothing, 1 runs, 2 done, 3 failed
        std::jthread m_moduleBuildThread;
        std::vector<entity::Viewer> m_entityViewers;
        std::unique_ptr<ClassStage> m_stage;  // null = the scene is being edited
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
        std::vector<anim::CrowdView> m_crowdViews;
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
        // Painting what of a cloth hangs. The entity it is on, or none.
        ecs::EntityId m_clothPaint{ ecs::kNullEntity };
        f32 m_clothBrushRadius{ 0.12f }, m_clothBrushValue{ 1.0f }, m_clothBrushStrength{ 0.35f };
        bool paintCloth(u32 viewport, bool hovered);  // true = the mouse is on the cloth
        // Clothing tool tab (ClothPanel.cpp)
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

        // Building levels (BuildPanel.cpp)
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

        // ---- LevelPanel.cpp ----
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
        [[nodiscard]] std::string checkLevelTools();
        std::map<std::string, LevelFile> m_levelFiles;
        u32 m_levelLook{ 0 };
        [[nodiscard]] std::string checkBuildTools();
        std::vector<u64> m_rows;                        // of the Outliner, as drawn last
        std::vector<u64> m_rowsNow;
        bool m_pickMore{ false };

        // The Rig tab (RigPanel.cpp)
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
        void drawRigJoint(const content::SkeletonAsset& skel, const std::string& bone);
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
        // animations (ClipPanel.cpp)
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
            // The control rig and saved poses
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
        const anim::RigHandle* clipControl(i32 bone) const;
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
        // Bone tree selection & clip baking UI state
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
        world::HeroCamera m_heroCamera{};
        EntityId m_heroSeen{ ecs::kNullEntity };
        world::GameCamera m_gameCamera;
        world::CameraView m_ownView{};        // of the first viewport while another camera has it
        bool m_viewTaken{ false };
        bool m_heroLook{ false };
        [[nodiscard]] EntityId playedHero() const { return m_playing ? world::findPlayerHero(m_scene) : ecs::kNullEntity; }
        // Live RT AS mutation self-test state (runs across frames 4..11 during --selftest).
        struct RtSelfTestState
        {
            ecs::EntityId entity{ ecs::kNullEntity }, second{ ecs::kNullEntity };
            u32 baseInstances{ 0 };
            u64 lastBuilds{ 0 }, lastUpdates{ 0 };
            bool addOk{ false }, hideOk{ false }, showOk{ false };
            bool moveSmallOk{ false }, moveFarOk{ false }, swapOk{ false }, deleteOk{ false };
            bool ran{ false };
        } m_rtSelfTest{};
        f32 m_simDt{ 1.0f / 60.0f };
        f32 m_statusTime{ 0 };
        std::array<f32, 240> m_frameTimes{};
        u32 m_frameTimeHead{ 0 };
        f32 m_fpsSmoothed{ 60.0f };
        bool m_quit{ false };
        bool m_showIcons{ true };
        std::wstring m_title;
        u32 m_editorFrame{ 0 };
        u32 m_impostorShadowFrames{ 0 };    // frames in which impostors drew into shadow pages
        u64 m_terrainHoles{ 0 };       // hole pixels seen so far (--exact-coverage), and frames with any
        u32 m_terrainHoleFrames{ 0 };
        f32 m_terrainUpdateMs{ 0.0f };  // slowest streaming update
        f32 m_terrainVtMs{ 0.0f };      // slowest page update
        f32 m_biomeMs{ 0.0f };
        f64 m_gpuGfxSum{ 0.0 }, m_gpuSpanSum{ 0.0 }, m_gpuAsyncSum{ 0.0 }, m_gpuSkySum{ 0.0 }, m_gpuSkyCaptureSum{ 0.0 }; // sky upkeep passes
        struct PassSum { std::string name; f64 sum{ 0.0 }; u32 seen{ 0 }; bool barrier{ false }; };
        std::vector<f32> m_passLog;            // --pass-log: one pass, every frame
        std::vector<PassSum> m_gpuPassSums;     // of every GPU pass over the frames of the summary
        f64 m_gpuGfxBarrierSum{ 0.0 }, m_gpuAsyncBarrierSum{ 0.0 };  // barrier/wait time per queue
        u32 m_gpuSamples{ 0 };
        // --bench: steady-state (frame >= 30) per-frame/per-pass GPU timing samples.
        std::unordered_map<std::string, std::vector<f64>> m_benchPasses;  // key "<name>|<queue>"
        std::vector<f64> m_benchSpan, m_benchGfx, m_benchAsync, m_benchMeshlets;
        f64 m_cpuFrameMs{ 0 };
        // Real wall-clock CPU frame times + hitch attribution (only for --frames runs,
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
        // Spline camera sequencer + offline PNG-sequence capture
        std::optional<CinematicSequence> m_cinematic;
        f32 m_cinematicTime{ 0.0f };
        render::DepthOfFieldParams m_cinematicDof{};  // keyframed DoF from the cinematic sequencer
        bool m_captureActive{ false };
        u32 m_captureEvery{ 2 };                 // capture one frame every m_captureEvery rendered frames
        u32 m_captureCount{ 0 };
        std::unique_ptr<render::FilmWriter> m_filmWriter;
        usize m_filmSound{ 0 };                            // of the recorded sound that is in it
        gfx::BufferHandle m_frameCaptureBuffer{};
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT m_frameCaptureFootprint{};
        bool m_frameCapturePending{ false };
        render::DynamicResolutionController m_drs{};  // dynamic resolution controller
    };
}
