// Acheron Studio — the Acheron Engine editor.
//
//   AcheronStudio.exe [--scene file.achscene] [--import model.gltf] [--select "Entity Name"]
//                     [--debug] [--gpu-validation] [--frames N] [--screenshot out.bmp] [--selftest]
//                     [--streaming-gallery] [--flythrough] [--texture-budget MiB] [--view N] [--no-lod] [--binning] [--no-rt]
//                     [--camera x,y,z,yaw,pitch] [--world-offset x,y,z] [--no-camera-relative] [--camera-spin rad_per_frame] [--camera-strafe m_per_frame] [--no-atmo] [--no-fog] [--no-fog-amortize] [--no-god-rays] [--no-update-rates] [--entity-bench N] [--edit-class f.achclass] [--window-size w,h] [--no-clouds] [--no-cloud-bilateral] [--no-cloud-flythrough] [--no-fog-volumes] [--no-local-shadows] [--local-shadows] [--pause-anim] [--spot-lights] [--no-fog-noise-tex] [--no-cirrus] [--no-cloud-shadow-far] [--no-adaptive-clouds] [--no-terrain-shadow] [--far-mountains] [--no-ao] [--no-bent-normals] [--no-contact-shadows] [--no-probe-relocation] [--no-ddgi-cascades] [--gi-hills] [--no-ssgi] [--no-ssgi-rays] [--gi-room] [--play N] [--restir] [--no-restir] [--no-emissive-lights] [--restir-reference] [--night-city N] [--no-hybrid-reflections] [--no-screen-reflections] [--reflection-lab] [--no-area-lights] [--no-shadow-cache] [--area-light-lab] [--cook-ltc file] [--cluster-test n [file]] [--cluster-lab [n]] [--no-cluster-hierarchy] [--cluster-field [n]] [--cluster-copies N] [--cluster-no-floor] [--statue-gallery [n]] [--cluster-pool MiB] [--no-cluster-streaming] [--no-direct-storage] [--no-pak-compression] [--cluster-streaming-toggle] [--large-terrain [km]] [--terrain-speed m_per_s] [--no-large-terrain] [--no-terrain-vt] [--no-antitiling] [--terrain-vt-pages N] [--biome] [--no-biomes] [--grass] [--no-grass] [--trails] [--trails-mud] [--no-ground-deform] [--no-tree-wind] [--camera-on-ground] [--forest [n]] [--no-impostors] [--no-impostor-fade] [--exact-coverage] [--no-cluster-lod] [--cluster-lod-px x] [--no-sw-raster] [--sw-raster-px x] [--sw-raster-min-tris N] [--ddgi-probes] [--no-async]
//                     [--no-extended-brdf] [--no-sss] [--specular-aa] [--polished] [--no-taa] [--vsync] [--low-latency] [--fps-limit N] [--no-frame-pacing] [--no-lean-shading] [--no-fast-foliage-gi] [--no-adaptive-shading] [--shading-contrast x] [--hero-demo] [--hero-auto] [--material-lab] [--sss-lab] [--creature-demo] [--no-skin] [--no-eyes] [--no-fur] [--no-fur-sim] [--no-fur-coat] [--fur-strands N] [--preset low|medium|high|ultra|cinematic] [--no-mt-frame] [--frame-threads N] [--no-cloth] [--cloth-demo] [--no-character-lod] [--crowd N] [--no-morphs] [--face-demo] [--face "Smile 1; Blink L 1"] [--creature-run] [--fur-pixels x] [--pom-lab] [--no-pom] [--no-layers] [--snow x] [--dust x] [--moss x] [--translucency-lab] [--no-translucency] [--translucency] [--white-furnace] [--viewport-size W,H]
//                     [--deterministic] [--compare golden.bmp [--tolerance pct]]   (T6.2 golden-image compare; exit code 3 on mismatch)
//                     [--pso-report] [--no-pso-warmup]   (T6.4 PSO warm-up from ShaderCache/pso_cache.bin)
//                     [--shader-cache dir]   (T17.5: redirect DXC cache + PSO library/pso_cache.bin into dir; bench.ps1 cold pass)
//                     [--bench name]   (T6.3 perf baseline: fixed camera + --deterministic, 600 frames, writes Tools/logs/bench/<name>.json)
//                     [--cinematic file.json|default] [--no-cinematic]   (T16.4 spline camera sequencer: keyframed time of day + weather)
//                     [--capture-dir dir] [--capture-fps N] [--capture-res WxH]   (T16.4 offline capture: fixed 1/60 s step, PNG sequence)
#include "EditorApp.h"
#include <algorithm>
#include <Acheron/Content/AssetCooker.h>
#include <Acheron/Content/LtcFit.h>
#include <Acheron/Core/CrashReport.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Game/NewProject.h>
#include <Acheron/Render/WeatherSystem.h>
#include <objbase.h>
#include <sstream>

#if defined(ACHERON_AGILITY_SDK_VERSION)
ACHERON_D3D12_AGILITY_SDK(ACHERON_AGILITY_SDK_VERSION, ".\\D3D12\\")
#endif

int main(int argc, char** argv)
{
    using namespace acheron;
    // File dialogs and WIC need an STA COM apartment on the UI thread.
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    editor::EditorOptions opt{};
    bool smokeTest = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        // T10.5, on their own: MSVC limits the length of an else-if chain (C1061).
        if (a == "--statue-gallery") { opt.statueGallery = i + 1 < argc && argv[i + 1][0] != '-' ? static_cast<u32>(std::stoul(next())) : 128u; continue; }
        if (a == "--cluster-pool") { opt.clusterPoolMB = static_cast<u32>(std::stoul(next())); continue; }
        if (a == "--vram-budget") { opt.vramBudgetMB = static_cast<u32>(std::stoul(next())); continue; }  // T15.5
        if (a == "--no-cutouts") { opt.noCutouts = true; continue; }  // T16.7
        if (a == "--weather")  // T7.7: a state; T26.1: or a kind of the project
        {
            const std::string name = next();
            if (auto ws = render::parseWeatherState(name)) opt.weatherOverride = static_cast<i32>(*ws);
            else opt.weatherKind = name;
            continue;
        }
        if (a == "--no-flakes") { opt.noFlakes = true; continue; }
        if (a == "--no-lightning") { opt.noLightning = true; continue; }
        if (a == "--no-aurora") { opt.noAurora = true; continue; }
        if (a == "--no-live-pictures") { opt.noLivePictures = true; continue; }  // T26.9
        if (a == "--no-light-patterns") { opt.noLightPatterns = true; continue; }  // T26.8
        if (a == "--no-faces") { opt.noFaces = true; continue; }  // T26.7
        if (a == "--no-body-placement") { opt.noBodyPlacement = true; continue; }  // T26.4
        if (a == "--no-vibration") { opt.noVibration = true; continue; }  // T26.13
        if (a == "--no-loudness-window") { opt.noLoudnessWindow = true; continue; }
        if (a == "--no-crowd-lod") { opt.noCrowdLod = true; continue; }  // T26.12
        if (a == "--crowd-poses") { opt.crowdPoses = static_cast<u32>((std::max)(std::atoi(next().c_str()), 1)); continue; }
        if (a == "--no-motion-matching") { opt.noMotionMatching = true; continue; }  // T26.11
        if (a == "--no-shared-air") { opt.noSharedAir = true; continue; }  // T26.3
        if (a == "--no-look-zones") { opt.noLookZones = true; continue; }
        if (a == "--strike") { opt.strike = std::stof(next()); continue; }
        if (a == "--no-vram-budget") { opt.noVramBudget = true; continue; }
        if (a == "--vram-budget-frames") { (void)sscanf_s(next().c_str(), "%u,%u", &opt.vramFrom, &opt.vramTo); continue; }
        if (a == "--no-direct-storage") { opt.noDirectStorage = true; continue; }
        if (a == "--no-pak-compression") { opt.noPakCompression = true; continue; }
        if (a == "--no-cluster-streaming") { opt.noClusterStreaming = true; continue; }
        if (a == "--forest") { opt.forest = i + 1 < argc && argv[i + 1][0] != '-' ? static_cast<u32>(std::stoul(next())) : 50000u; continue; }  // T10.6
        if (a == "--megatexture") { opt.megatexture = true; continue; }  // T10.7
        if (a == "--large-terrain") { opt.largeTerrain = i + 1 < argc && argv[i + 1][0] != '-' ? static_cast<u32>(std::stoul(next())) : 16u; continue; }  // T11.1
        if (a == "--river") { opt.river = true; continue; }
        if (a == "--no-rivers") { opt.noRivers = true; continue; }
        if (a == "--ocean") { opt.ocean = true; continue; }
        if (a == "--ocean-wind") { opt.oceanWind = std::stof(next()); continue; }
        if (a == "--no-water-shading") { opt.noWaterShading = true; continue; }
        if (a == "--no-underwater") { opt.noUnderwater = true; continue; }  // T12.4
        if (a == "--ocean-overcast") { opt.oceanOvercast = true; continue; }
        if (a == "--no-ocean") { opt.noOcean = true; continue; }
        if (a == "--terrain-speed") { opt.terrainSpeed = std::stof(next()); continue; }
        if (a == "--no-large-terrain") { opt.noLargeTerrain = true; continue; }
        if (a == "--no-terrain-holes") { opt.noTerrainHoles = true; continue; }  // T26.10
        if (a == "--cut-land") { opt.cutLand = next(); continue; }
        if (a == "--no-ground-textures") { opt.noGroundTextures = true; continue; }  // T16.8
        if (a == "--foliage-lod") { opt.foliageLod = std::stof(next()); continue; }  // T16.8
        if (a == "--no-terrain-vt") { opt.noTerrainVt = true; continue; }  // T11.2
        if (a == "--no-antitiling") { opt.noAntiTiling = true; continue; }  // T19.3
        if (a == "--biome") { opt.biome = true; continue; }  // T11.3
        if (a == "--no-biomes") { opt.noBiomes = true; continue; }
        if (a == "--grass") { opt.grass = true; continue; }  // T11.4
        if (a == "--no-grass") { opt.noGrass = true; continue; }
        if (a == "--no-tree-wind") { opt.noTreeWind = true; continue; }  // T11.5
        if (a == "--trails") { opt.trails = true; continue; }  // T11.6
        if (a == "--trails-mud") { opt.trails = opt.trailsMud = true; continue; }
        if (a == "--no-ground-deform") { opt.noGroundDeform = true; continue; }
        if (a == "--no-skin") { opt.noSkin = true; continue; }
        if (a == "--no-eyes") { opt.noEyes = true; continue; }
        if (a == "--no-fur") { opt.noFur = true; continue; }  // T13.3
        if (a == "--no-fur-sim") { opt.noFurSim = true; continue; }  // T13.4
        if (a == "--no-fur-coat") { opt.noFurCoat = true; continue; }  // T13.8
        if (a == "--preset") { opt.preset = next(); continue; }  // T15.3
        if (a == "--no-mt-frame") { opt.noMtFrame = true; continue; }  // T15.1
        if (a == "--no-update-rates") { opt.noUpdateRates = true; continue; }  // T21.1
        if (a == "--save-dir") { opt.saveDir = next(); continue; }  // T21.7
        if (a == "--load-save") { opt.loadSave = next(); continue; }
        if (a == "--entity-bench") { opt.entityBench = static_cast<u32>(std::stoul(next())); continue; }  // T21.1
        if (a == "--script-bench") { opt.entityBench = static_cast<u32>(std::stoul(next())); opt.scriptBench = true; continue; }  // T21.3
        if (a == "--edit-class") { opt.editClass = next(); continue; }  // T21.2
        if (a == "--open-graph") { opt.openGraph = next(); continue; }  // T21.4
        if (a == "--open-anim-graph") { opt.openAnimGraph = next(); continue; }  // T22.4
        if (a == "--break-at") { opt.breakAt = next(); continue; }
        if (a == "--ui") { opt.uiScript = next(); continue; }
        if (a == "--no-graph-debug") { opt.noGraphDebug = true; continue; }
        if (a == "--window-size")
        {
            std::string v = next();
            for (char& ch : v) if (ch == ',') ch = ' ';
            std::istringstream(v) >> opt.windowWidth >> opt.windowHeight;
            opt.windowWidth  = (std::clamp)(opt.windowWidth, 640u, 7680u);
            opt.windowHeight = (std::clamp)(opt.windowHeight, 400u, 4320u);
            continue;
        }
        if (a == "--frame-threads") { opt.frameThreads = std::atoi(next().c_str()); continue; }
        if (a == "--fur-strands") { opt.furStrands = std::atoi(next().c_str()); continue; }
        if (a == "--no-cloth") { opt.noCloth = true; continue; }  // T13.5
        if (a == "--no-ai") { opt.noMinds = true; continue; }  // T24.2
        if (a == "--no-story") { opt.noStory = true; continue; }  // T24.3
        if (net::netArgument(a, next, opt.net)) continue;         // T25.8
        if (a == "--auto-play") { opt.autoPlay = true; continue; }
        if (a == "--sprite") { opt.sprite = next(); continue; }   // T25.7: the Sprites tab with this file
        if (a == "--make-example-sprites") { (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED); return acheron::editor::makeExampleSprites("../") ? 0 : 1; }
        if (a == "--sound") { opt.sound = next(); continue; }     // T25.6: the Sound tab with this file
        if (a == "--sounds-demo") { opt.soundsDemo = true; continue; }
        if (a == "--sound-card") { opt.soundCard = true; continue; }
        if (a == "--record-sound") { opt.recordSound = next(); continue; }
        if (a == "--make-example-sounds") return acheron::editor::makeExampleSounds("../") ? 0 : 1;
        if (a == "--effect") { opt.effect = next(); continue; }   // T25.5: the Effect tab with this file
        if (a == "--effects-demo") { opt.effectsDemo = 1; if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') opt.effectsDemo = std::clamp(static_cast<u32>(std::atoi(argv[++i])), 1u, 64u); continue; }
        if (a == "--effects-by-hand") { opt.effectsByHand = true; continue; }
        if (a == "--story") { opt.story = next(); continue; }     // T24.3: the Story tab with this file
        if (a == "--show-ai") { opt.showMinds = true; continue; }
        if (a == "--no-navigation") { opt.noNavigation = true; continue; }  // T24.1
        if (a == "--no-hud") { opt.noHud = true; continue; }  // T24.4
        if (a == "--project") { std::error_code ec; opt.project = std::filesystem::absolute(next(), ec).generic_string(); while (opt.project.size() > 3 && opt.project.back() == '/') opt.project.pop_back(); continue; }  // T25.10
        if (a == "--new-project")  // <folder> <starting point>: makes it and ends
        {
            std::error_code ec;
            const std::filesystem::path to = std::filesystem::absolute(next(), ec);
            const std::string from = next();
            std::string error = std::format("There is no starting point '{}'", from);
            for (const auto& s : game::startingPoints("..")) if (s.folder == from) (void)game::createProject("..", s, to.parent_path(), to.filename().string(), error);
            if (!error.empty()) ACH_LOG_ERROR("Project", "{}", error);
            return error.empty() ? 0 : 1;
        }
        if (a == "--autosave") { opt.autosave = std::stof(next()); continue; }
        if (a == "--make-map") { opt.makeMap = true; continue; }  // T26.15
        if (a == "--patch-for") { opt.packageFor = next(); continue; }  // T26.14
        if (a == "--addon") { opt.packageAddOn = next(); continue; }
        if (a == "--language") { opt.language = next(); continue; }
        if (a == "--brightness") { opt.brightness = std::stof(next()); continue; }
        if (a == "--color-vision") { opt.colorVision = std::atoi(next().c_str()); continue; }
        if (a == "--crash-test") { opt.crashTest = std::atoi(next().c_str()); continue; }
        if (a == "--no-shadow-spread") { opt.noShadowSpread = true; continue; }
        if (a == "--no-cloth-pages") { opt.noClothPages = true; continue; }
        if (a == "--pass-log") { opt.passLog = next(); continue; }
        if (a == "--world-demo") { opt.worldDemo = 24; if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') opt.worldDemo = std::clamp(std::atoi(next().c_str()), 2, 200); continue; }  // T25.4
        if (a == "--breaking-demo") { opt.breakingDemo = 140; if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') opt.breakingDemo = std::atoi(next().c_str()); continue; }  // T25.9
        if (a == "--building-demo") { opt.buildingDemo = 0; if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') opt.buildingDemo = std::atoi(next().c_str()); continue; }  // T25.3
        if (a == "--vehicle-demo")  // T25.2: with a number: 1 car, 2 boat, 3 glider has the camera
        {
            opt.vehicleDemo = 0;
            if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') opt.vehicleDemo = std::atoi(next().c_str());
            continue;
        }
        if (a == "--physics-demo")  // T25.1: with a number: so many bricks
        {
            opt.physicsDemo = 200;
            if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') opt.physicsDemo = static_cast<u32>(std::atoi(next().c_str()));
            continue;
        }
        if (a == "--nav-demo") { opt.navDemo = true; continue; }            // T24.1
        if (a == "--no-dynamic-bones") { opt.noDynamicBones = true; continue; }  // T23.1
        if (a == "--no-ragdoll") { opt.noRagdoll = true; continue; }  // T23.4
        if (a == "--dynamic-bones-demo") { opt.dynamicBonesDemo = true; opt.heroDemo = true; opt.heroAuto = true; continue; }  // T23.1
        if (a == "--clothing-demo") { opt.clothingDemo = true; opt.heroDemo = true; opt.heroAuto = true; continue; }  // T23.2
        if (a == "--clothing-5k") { opt.clothingMeshVerts = 5000; opt.heroDemo = true; opt.heroAuto = true; continue; }  // T23.2
        if (a == "--clothing-50k") { opt.clothingMeshVerts = 50000; opt.heroDemo = true; opt.heroAuto = true; continue; }  // T23.2
        if (a == "--clothing-lod") { opt.clothingLodDemo = true; opt.heroDemo = true; opt.heroAuto = true; continue; }  // T23.2
        if (a == "--no-inertial-blend") { opt.noInertialBlend = true; continue; }  // T22.1
        if (a == "--anim-wave-demo") { opt.animWaveDemo = true; opt.heroDemo = true; opt.heroAuto = true; continue; }  // T22.1
        if (a == "--retarget") { opt.retargetGltf = next(); opt.retargetTarget = next(); continue; }  // T22.5
        if (a == "--retarget-demo") { opt.retargetDemo = true; continue; }  // T22.5
        if (a == "--no-character-lod") { opt.noCharacterLod = true; continue; }  // T13.7
        if (a == "--crowd") { opt.crowd = static_cast<u32>(std::atoi(next().c_str())); opt.creatureDemo = true; continue; }
        if (a == "--no-morphs") { opt.noMorphs = true; continue; }  // T13.6
        if (a == "--face-demo") { opt.faceDemo = opt.creatureDemo = true; if (opt.playFrames == 0) opt.playFrames = 1000000; continue; }
        if (a == "--face") { opt.face = next(); std::replace(opt.face.begin(), opt.face.end(), '_', ' '); opt.creatureDemo = true; continue; }  // Smile_1;Blink_L_1 for scripts
        if (a == "--cloth-demo") { opt.clothDemo = opt.creatureDemo = true; continue; }
        if (a == "--creature-run") { opt.creatureRun = opt.creatureDemo = true; continue; }
        if (a == "--fur-pixels") { opt.furPixels = std::stof(next()); continue; }
        if (a == "--creature-demo") { opt.creatureDemo = true; continue; }
        if (a == "--grass-full") { opt.grass = true; opt.grassFull = std::stof(next()); continue; }
        if (a == "--camera-on-ground") { opt.cameraOnGround = true; continue; }
        if (a == "--terrain-vt-pages") { opt.terrainVtPages = static_cast<u32>(std::stoul(next())); continue; }
        if (a == "--no-texture-tiles") { opt.noTextureTiles = true; continue; }
        if (a == "--texture-tiles-toggle") { opt.textureTilesToggle = true; continue; }
        if (a == "--no-texture-feedback") { opt.noTextureFeedback = true; continue; }
        if (a == "--no-impostors") { opt.noImpostors = true; continue; }
        if (a == "--no-impostor-cards") { opt.noImpostorCards = true; continue; }  // T16.8
        if (a == "--drs-room") { opt.drsRoom = std::stof(next()); continue; }  // T16.8
        if (a == "--no-impostor-fade") { opt.noImpostorFade = true; continue; }
        if (a == "--no-motion-blur") { opt.noMotionBlur = true; continue; }  // T14.3
        if (a == "--motion-blur") { opt.motionBlur = true; continue; }
        if (a == "--forward-prepass") { opt.forwardPrepass = true; continue; }     // T17.1
        if (a == "--no-forward-prepass") { opt.noForwardPrepass = true; continue; }
        if (a == "--no-specular-aa") { opt.noSpecularAa = true; continue; }         // T17.2
        if (a == "--polished") { opt.statuePolished = true; continue; }
        if (a == "--specular-aa") { opt.specularAa = true; continue; }
        if (a == "--no-taa") { opt.noTaa = true; continue; }
        if (a == "--vsync") { opt.vsync = true; continue; }  // T15.6
        if (a == "--low-latency") { opt.latencyMode = 2; continue; }
        if (a == "--no-frame-pacing") { opt.latencyMode = 0; opt.fpsLimit = 0.0f; continue; }
        if (a == "--fps-limit") { opt.fpsLimit = std::stof(next()); continue; }
        if (a == "--no-lean-shading") { opt.noLeanShading = true; continue; }  // T19.1
        if (a == "--no-fast-foliage-gi") { opt.noFastFoliageGi = true; continue; }  // T19.1
        if (a == "--no-adaptive-shading") { opt.noAdaptiveShading = true; continue; }  // T15.4
        if (a == "--no-incremental-rt") { opt.noIncrementalRt = true; continue; }      // T18.4
        if (a == "--shading-contrast") { opt.shadingContrast = std::stof(next()); continue; }
        if (a == "--shutter-angle") { opt.shutterAngle = std::stof(next()); continue; }
        if (a == "--mb-camera-scale") { opt.mbCameraScale = std::stof(next()); continue; }
        if (a == "--mb-object-scale") { opt.mbObjectScale = std::stof(next()); continue; }
        if (a == "--no-dof") { opt.noDof = true; continue; }  // T14.4
        if (a == "--dof-cinematic") { opt.dofCinematic = true; continue; }
        if (a == "--dof-blades") { opt.dofBlades = std::stoi(next()); continue; }
        if (a == "--dof")
        {
            std::string spec = next();
            for (char& ch : spec) if (ch == ',') ch = ' ';
            std::istringstream ss(spec);
            f32 focusD = 10.0f, fStop = 2.8f, focalMm = 50.0f;
            if (ss >> focusD >> fStop)
            {
                if (!(ss >> focalMm)) focalMm = 50.0f;
                opt.dofOverride      = true;
                opt.dofFocusDistance = focusD;
                opt.dofFStop         = fStop;
                opt.dofFocalLengthMm = focalMm;
            }
            continue;
        }
        if (a == "--no-color-grading") { opt.noColorGrading = true; continue; }
        if (a == "--no-lit-particles") { opt.noLitParticles = true; continue; }  // T14.1
        if (a == "--no-particle-fog") { opt.noParticleFog = true; continue; }    // T14.1
        if (a == "--no-fog-amortize") { opt.noFogAmortize = true; continue; }    // T17.4
        if (a == "--no-local-exposure") { opt.noLocalExposure = true; continue; }  // T20.2
        if (a == "--no-night-light") { opt.noNightLight = true; continue; }      // T20.2
        if (a == "--no-god-rays") { opt.noGodRays = true; continue; }            // T20.1
        if (a == "--smoke-demo") { opt.smokeDemo = true; continue; }             // T14.1
        if (a == "--no-particle-features") { opt.noParticleFeatures = true; continue; } // T14.2
        if (a == "--magic-demo") { opt.magicDemo = true; continue; }                    // T14.2
        if (a == "--hero-demo") { opt.heroDemo = true; continue; }                      // T16.2
        if (a == "--hero-view") { std::stringstream ss(next()); std::string v; while (std::getline(ss, v, ',')) opt.heroView.push_back(std::stof(v)); continue; }
        if (a == "--hero-auto") { opt.heroDemo = opt.heroAuto = true; continue; }
        if (a == "--combat-demo") { opt.combatDemo = true; continue; }                  // T16.3
        if (a == "--no-combat-vfx") { opt.noCombatVfx = true; continue; }               // T16.3
        if (a == "--grade") { opt.gradePreset = next(); continue; }
        if (a == "--tonemap") { opt.tonemap = next(); continue; }
        if (a == "--lens") { opt.lensEffects = true; continue; }
        if (a == "--physical-exposure")
        {
            opt.physicalExposure = true;
            if (i + 1 < argc && argv[i + 1][0] != '-')
            {
                std::string spec = next();
                for (char& ch : spec) if (ch == ',') ch = ' ';
                std::istringstream ss(spec);
                f32 fStop = 2.8f, shutter = 120.0f, iso = 100.0f;
                if (ss >> fStop)
                {
                    opt.physFStop = fStop;
                    if (ss >> shutter) opt.physShutter = shutter;
                    if (ss >> iso)     opt.physIso     = iso;
                }
            }
            continue;
        }
        if (a == "--cluster-streaming-toggle") { opt.clusterStreamingToggle = true; continue; }
        if (a == "--cook-ltc") return acheron::content::cookLtcTables(next()) ? 0 : 1;  // T9.9: area-light tables, no window
        if (a == "--cluster-test")  // T10.2: cluster hierarchy build + validation, no window
        {
            const u32 n = static_cast<u32>(std::stoul(next()));
            const std::string file = i + 1 < argc && argv[i + 1][0] != '-' ? next() : std::string();
            return acheron::content::runClusterHierarchyTest(n, file);
        }
        if (a == "--no-cascade-cache") { opt.noCascadeCache = true; continue; }
        if (a == "--frames") { opt.frames = static_cast<u32>(std::stoul(next())); smokeTest = true; }
        else if (a == "--screenshot") opt.screenshot = next();
        else if (a == "--scene") opt.openScene = next();
        else if (a == "--import") opt.importGltf = next();
        else if (a == "--select") opt.select = next();
        else if (a == "--debug") opt.debugLayer = true;
        else if (a == "--gpu-validation") { opt.debugLayer = true; opt.gpuValidation = true; }
        else if (a == "--selftest") opt.selfTest = true;
        else if (a == "--pso-report") opt.psoReport = true;        // T6.4
        else if (a == "--no-pso-warmup") opt.noPsoWarmUp = true;   // T6.4 A/B
        else if (a == "--shader-cache") opt.shaderCacheDir = next();  // T17.5 cold-cache bench pass
        else if (a == "--no-world") opt.noWorld = true;
        else if (a == "--no-ui") opt.noUi = true;
        else if (a == "--forward") opt.forwardPath = true;
        else if (a == "--csm") opt.cascadedShadows = true;
        else if (a == "--no-lod") opt.noLod = true;
        else if (a == "--binning") opt.binning = true;
        else if (a == "--no-forward-binning") opt.noForwardBinning = true;
        else if (a == "--no-rt") opt.noRaytracing = true;
        else if (a == "--no-atmo") opt.noAtmosphere = true;
        else if (a == "--no-fog") opt.noFog = true;
        else if (a == "--no-clouds") opt.noClouds = true;
        else if (a == "--no-cloud-bilateral") opt.noCloudBilateral = true;
        else if (a == "--no-cloud-flythrough") opt.noCloudFlyThrough = true;
        else if (a == "--no-fog-volumes") opt.noFogVolumes = true;
        else if (a == "--no-local-shadows") opt.noLocalShadows = true;
        else if (a == "--local-shadows") opt.localShadows = true;
        else if (a == "--no-fog-noise-tex") opt.noFogNoiseTex = true;
        else if (a == "--no-cirrus") opt.noCirrus = true;
        else if (a == "--no-cloud-shadow-far") opt.noCloudShadowFar = true;
        else if (a == "--no-adaptive-clouds") opt.noAdaptiveClouds = true;
        else if (a == "--no-terrain-shadow") opt.noTerrainShadow = true;
        else if (a == "--far-mountains") opt.farMountains = true;
        else if (a == "--fog-cave") opt.fogCave = true;
        else if (a == "--no-time-of-day") opt.noTimeOfDay = true;
        else if (a == "--time") opt.timeOverride = std::stof(next());
        else if (a == "--day-speed") opt.daySpeed = std::stof(next());
        else if (a == "--no-weather") opt.noWeather = true;
        else if (a == "--weather-demo") opt.weatherDemo = true;
        else if (a == "--rain-on-camera") opt.rainOnCamera = true;
        else if (a == "--no-ao") opt.noAo = true;
        else if (a == "--no-bent-normals") opt.noBentNormals = true;
        else if (a == "--no-contact-shadows") opt.noContactShadows = true;
        else if (a == "--no-probe-relocation") opt.noProbeRelocation = true;
        else if (a == "--no-ddgi-cascades") opt.noDdgiCascades = true;
        else if (a == "--gi-hills") opt.giHills = true;
        else if (a == "--no-ssgi") opt.noSsgi = true;
        else if (a == "--no-ssgi-rays") opt.noSsgiRays = true;
        else if (a == "--gi-room") opt.giRoom = true;
        else if (a == "--play") opt.playFrames = static_cast<u32>(std::stoul(next()));
        else if (a == "--no-restir") opt.noRestir = true;
        else if (a == "--restir") opt.restir = true;
        else if (a == "--no-emissive-lights") opt.noEmissiveLights = true;
        else if (a == "--restir-reference") opt.restirReference = true;
        else if (a == "--night-city") opt.nightCity = static_cast<u32>(std::stoul(next()));
        else if (a == "--cluster-lab") opt.clusterLab = i + 1 < argc && argv[i + 1][0] != '-' ? static_cast<u32>(std::stoul(next())) : 160u;
        else if (a == "--no-cluster-hierarchy") opt.cookClusterHierarchies = false;
        else if (a == "--cluster-field") opt.clusterField = i + 1 < argc && argv[i + 1][0] != '-' ? static_cast<u32>(std::stoul(next())) : 409u;
        else if (a == "--cluster-copies") opt.clusterCopies = static_cast<u32>(std::stoul(next()));
        else if (a == "--no-cluster-lod") opt.noClusterLod = true;
        else if (a == "--no-sw-raster") opt.noSwRaster = true;
        else if (a == "--sw-raster-px") opt.swRasterPixels = std::stof(next());
        else if (a == "--sw-raster-min-tris") opt.swRasterMinTriangles = static_cast<u32>(std::stoul(next()));
        else if (a == "--cluster-no-floor") opt.clusterFloor = false;
        else if (a == "--exact-coverage") opt.exactCoverage = true;
        else if (a == "--cluster-lod-px") opt.clusterLodPixels = std::stof(next());
        else if (a == "--no-hybrid-reflections") opt.noHybridReflections = true;
        else if (a == "--no-screen-reflections") opt.noScreenReflections = true;
        else if (a == "--reflection-lab") opt.reflectionLab = true;
        else if (a == "--no-area-lights") opt.noAreaLights = true;
        else if (a == "--no-shadow-cache") opt.noShadowCache = true;
        else if (a == "--no-shadow-plants") opt.noShadowPlants = true;
        else if (a == "--no-camera-relative") opt.noCameraRelative = true;
        else if (a == "--world-offset")
        {
            std::string v = next();
            for (char& ch : v) if (ch == ',') ch = ' ';
            std::istringstream ss(v);
            f64 f = 0.0;
            while (ss >> f) opt.worldOffset.push_back(f);
        }
        else if (a == "--area-light-lab") opt.areaLightLab = true;
        else if (a == "--ddgi-probes") opt.showProbes = true;
        else if (a == "--no-async") opt.noAsync = true;
        else if (a == "--no-extended-brdf") opt.noExtendedBrdf = true;
        else if (a == "--no-sss") opt.noSss = true;
        else if (a == "--no-translucency") opt.translucency = 0;
        else if (a == "--no-decals") opt.decals = 0;
        else if (a == "--decals") opt.decals = 1;
        else if (a == "--decal-lab") { opt.decalLab = true; opt.decals = 1; }
        else if (a == "--pom-lab") opt.pomLab = true;
        else if (a == "--no-pom") opt.noPom = true;
        else if (a == "--no-layers") opt.noLayers = true;
        else if (a == "--snow") opt.snow = std::stof(next());
        else if (a == "--dust") opt.dust = std::stof(next());
        else if (a == "--moss") opt.moss = std::stof(next());
        else if (a == "--translucency") opt.translucency = 1;
        else if (a == "--particle-oit") opt.particleOit = true;
        else if (a == "--material-lab") opt.materialLab = true;
        else if (a == "--sss-lab") opt.sssLab = true;
        else if (a == "--translucency-lab") opt.translucencyLab = true;
        else if (a == "--white-furnace") opt.whiteFurnace = true;
        else if (a == "--viewport-size")
        {
            std::string v = next();
            for (char& ch : v) if (ch == ',' || ch == 'x' || ch == 'X') ch = ' ';
            std::istringstream ss(v);
            ss >> opt.viewportWidth >> opt.viewportHeight;
        }
        else if (a == "--camera")
        {
            std::string v = next();
            for (char& ch : v) if (ch == ',') ch = ' ';
            std::istringstream ss(v);
            f32 f = 0.0f;
            while (ss >> f) opt.camera.push_back(f);
        }
        else if (a == "--streaming-gallery") opt.streamingGallery = true;
        else if (a == "--view") opt.debugView = static_cast<u32>(std::stoul(next()));
        else if (a == "--flythrough") opt.flythrough = opt.streamingGallery = true;
        else if (a == "--camera-spin" && i + 1 < argc) opt.cameraSpin = std::stof(argv[++i]);
        else if (a == "--camera-strafe" && i + 1 < argc) opt.cameraStrafe = std::stof(argv[++i]);
        else if (a == "--texture-budget") opt.textureBudgetMB = static_cast<u32>(std::stoul(next()));
        else if (a == "--objects") opt.objects = static_cast<u32>(std::stoul(next()));
        else if (a == "--lights") opt.lights = static_cast<u32>(std::stoul(next()));
        else if (a == "--render-scale") opt.renderScale = std::stof(next());
        // Break the long else-if chain here so MSVC stays well below C1061 (128 nested blocks).
        if (a == "--legacy-taau") opt.legacyTaau = true;  // T14.7 A/B
        else if (a == "--drs")
        {
            opt.drs = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') opt.drsTargetMs = std::stof(argv[++i]);
        }
        else if (a == "--viewports") opt.viewports = static_cast<u32>(std::stoul(next()));
        else if (a == "--phase3-demo") opt.phase3Demo = true;
        else if (a == "--no-pak-textures") opt.noPakTextures = true;
        else if (a == "--package") opt.packageDir = next();
        else if (a == "--matgraph-tab") opt.openMatGraphTab = true;
        else if (a == "--interface") opt.openInterface = next();  // T24.4
        else if (a == "--deterministic") opt.deterministic = true;
        else if (a == "--pause-anim") opt.pauseAnim = true;  // T9.1: still scene for cached-shadow timing
        else if (a == "--spot-lights") opt.spotLights = true;  // T9.1: --lights grid of tilted spots
        else if (a == "--compare") opt.compare = next();
        else if (a == "--tolerance") opt.compareTolerancePct = std::stof(next());
        else if (a == "--bench")
        {
            // T6.3: canonical benchmark run — deterministic, fixed camera, 600 frames by default.
            opt.bench = next();
            opt.deterministic = true;
            if (opt.frames == 0) opt.frames = 600;
            smokeTest = true;
        }
        // T16.4 — cinematic sequencer + offline capture
        else if (a == "--cinematic") opt.cinematic = next();
        else if (a == "--no-cinematic") opt.noCinematic = true;
        else if (a == "--capture-dir") { opt.captureDir = next(); smokeTest = true; }
        else if (a == "--capture-film") { opt.captureFilm = next(); smokeTest = true; }  // T26.9: an .mp4 with its sound
        else if (a == "--capture-fps") opt.captureFps = (std::max)(1u, static_cast<u32>(std::stoul(next())));
        else if (a == "--capture-res")
        {
            std::string v = next();
            for (char& ch : v) if (ch == 'x' || ch == 'X' || ch == ',') ch = ' ';
            std::istringstream ss(v);
            f32 w = 0.0f, h = 0.0f;
            if (ss >> w >> h) { opt.captureWidth = static_cast<u32>(w); opt.captureHeight = static_cast<u32>(h); }
        }
    }

    watchForCrashes({ std::filesystem::absolute(opt.project.empty() ? std::filesystem::path("Saved") : std::filesystem::path(opt.project) / "Saved") / "Crashes", "Acheron Studio", "", 10, opt.frames == 0 });  // T25.10
    int rc = 0;
    try
    {
        if (opt.heroDemo && !opt.phase3Demo && opt.largeTerrain == 0 && opt.openScene.empty())  // T16.2: a landscape to run through
        {
            opt.largeTerrain = 2;
            opt.biome = opt.grass = opt.cameraOnGround = true;
            if (opt.camera.empty()) opt.camera = { 2.0f, 1.7f, 5.0f, 0.2f, 0.0f };
        }
        editor::EditorApp app(opt);
        rc = app.run();
        app.endsProcess(rc);
    }
    catch (const std::exception& e)
    {
        ACH_LOG_CRIT("Studio", "Fatal: {}", e.what());
        if (const auto report = reportCrash(std::string("an exception: ") + e.what()); !report.empty()) ACH_LOG_WARN("Studio", "A report is in {}", report.string());
        if (!smokeTest) MessageBoxA(nullptr, e.what(), "Acheron Studio - fatal error", MB_OK | MB_ICONERROR);
        rc = 1;
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return rc;
}
