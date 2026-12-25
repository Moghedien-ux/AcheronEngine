// Acheron Studio — the Acheron Engine editor.
//
//   AcheronStudio.exe [--scene file.achscene] [--import model.gltf] [--select "Entity Name"]
//                     [--debug] [--gpu-validation] [--frames N] [--screenshot out.bmp] [--selftest]
//                     [--texture-budget MiB] [--view N] [--no-lod] [--binning] [--no-rt]
//                     [--camera x,y,z,yaw,pitch] [--world-offset x,y,z] [--no-camera-relative] [--camera-spin rad_per_frame] [--camera-strafe m_per_frame] [--no-atmo] [--no-fog] [--no-fog-amortize] [--no-god-rays] [--no-update-rates] [--entity-bench N] [--edit-class f.achclass] [--window-size w,h] [--no-clouds] [--no-cloud-bilateral] [--no-cloud-flythrough] [--no-fog-volumes] [--no-local-shadows] [--local-shadows] [--pause-anim] [--spot-lights] [--no-fog-noise-tex] [--no-cirrus] [--no-cloud-shadow-far] [--no-adaptive-clouds] [--no-terrain-shadow] [--no-ao] [--no-bent-normals] [--no-contact-shadows] [--no-probe-relocation] [--no-ddgi-cascades] [--no-ssgi] [--no-ssgi-rays] [--play N] [--restir] [--no-restir] [--no-emissive-lights] [--restir-reference] [--no-hybrid-reflections] [--no-screen-reflections] [--no-area-lights] [--no-shadow-cache] [--cook-ltc file] [--cluster-test n [file]] [--no-cluster-hierarchy] [--cluster-pool MiB] [--no-cluster-streaming] [--no-direct-storage] [--no-pak-compression] [--cluster-streaming-toggle] [--no-large-terrain] [--no-terrain-vt] [--no-antitiling] [--terrain-vt-pages N] [--no-biomes] [--no-grass] [--no-ground-deform] [--no-tree-wind] [--camera-on-ground] [--no-impostors] [--no-impostor-fade] [--exact-coverage] [--no-cluster-lod] [--cluster-lod-px x] [--no-sw-raster] [--sw-raster-px x] [--sw-raster-min-tris N] [--ddgi-probes] [--no-async]
//                     [--no-extended-brdf] [--no-sss] [--specular-aa] [--no-taa] [--vsync] [--low-latency] [--fps-limit N] [--no-frame-pacing] [--no-lean-shading] [--no-fast-foliage-gi] [--no-adaptive-shading] [--shading-contrast x] [--no-skin] [--no-eyes] [--no-fur] [--no-fur-sim] [--no-fur-coat] [--fur-strands N] [--preset low|medium|high|ultra|cinematic] [--no-mt-frame] [--frame-threads N] [--no-cloth] [--no-character-lod] [--no-morphs] [--fur-pixels x] [--no-pom] [--no-layers] [--snow x] [--dust x] [--moss x] [--no-translucency] [--translucency] [--viewport-size W,H]
//                     [--deterministic] [--compare golden.bmp [--tolerance pct]]   (golden-image compare; exit code 3 on mismatch)
//                     [--pso-report] [--no-pso-warmup]   (PSO warm-up from ShaderCache/pso_cache.bin)
//                     [--shader-cache dir]   (redirect DXC cache + PSO library/pso_cache.bin into dir)
//                     [--bench name]   (perf baseline: fixed camera + --deterministic, 600 frames, writes Tools/logs/bench/<name>.json)
//                     [--cinematic file.json|default] [--no-cinematic]   (spline camera sequencer: keyframed time of day + weather)
//                     [--capture-dir dir] [--capture-fps N] [--capture-res WxH]   (offline capture: fixed 1/60 s step, PNG sequence)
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
        // on their own: MSVC limits the length of an else-if chain (C1061).
        if (a == "--cluster-pool") { opt.clusterPoolMB = static_cast<u32>(std::stoul(next())); continue; }
        if (a == "--vram-budget") { opt.vramBudgetMB = static_cast<u32>(std::stoul(next())); continue; }
        if (a == "--no-cutouts") { opt.noCutouts = true; continue; }
        if (a == "--weather")  // a state; or a kind of the project
        {
            const std::string name = next();
            if (auto ws = render::parseWeatherState(name)) opt.weatherOverride = static_cast<i32>(*ws);
            else opt.weatherKind = name;
            continue;
        }
        if (a == "--no-flakes") { opt.noFlakes = true; continue; }
        if (a == "--no-lightning") { opt.noLightning = true; continue; }
        if (a == "--no-aurora") { opt.noAurora = true; continue; }
        if (a == "--no-live-pictures") { opt.noLivePictures = true; continue; }
        if (a == "--no-light-patterns") { opt.noLightPatterns = true; continue; }
        if (a == "--no-faces") { opt.noFaces = true; continue; }
        if (a == "--no-body-placement") { opt.noBodyPlacement = true; continue; }
        if (a == "--no-vibration") { opt.noVibration = true; continue; }
        if (a == "--no-loudness-window") { opt.noLoudnessWindow = true; continue; }
        if (a == "--no-crowd-lod") { opt.noCrowdLod = true; continue; }
        if (a == "--crowd-poses") { opt.crowdPoses = static_cast<u32>((std::max)(std::atoi(next().c_str()), 1)); continue; }
        if (a == "--no-motion-matching") { opt.noMotionMatching = true; continue; }
        if (a == "--no-shared-air") { opt.noSharedAir = true; continue; }
        if (a == "--no-look-zones") { opt.noLookZones = true; continue; }
        if (a == "--strike") { opt.strike = std::stof(next()); continue; }
        if (a == "--no-vram-budget") { opt.noVramBudget = true; continue; }
        if (a == "--vram-budget-frames") { (void)sscanf_s(next().c_str(), "%u,%u", &opt.vramFrom, &opt.vramTo); continue; }
        if (a == "--no-direct-storage") { opt.noDirectStorage = true; continue; }
        if (a == "--no-pak-compression") { opt.noPakCompression = true; continue; }
        if (a == "--no-cluster-streaming") { opt.noClusterStreaming = true; continue; }
        if (a == "--no-rivers") { opt.noRivers = true; continue; }
        if (a == "--no-water-shading") { opt.noWaterShading = true; continue; }
        if (a == "--no-underwater") { opt.noUnderwater = true; continue; }
        if (a == "--no-ocean") { opt.noOcean = true; continue; }
        if (a == "--no-large-terrain") { opt.noLargeTerrain = true; continue; }
        if (a == "--no-terrain-holes") { opt.noTerrainHoles = true; continue; }
        if (a == "--cut-land") { opt.cutLand = next(); continue; }
        if (a == "--no-ground-textures") { opt.noGroundTextures = true; continue; }
        if (a == "--foliage-lod") { opt.foliageLod = std::stof(next()); continue; }
        if (a == "--no-terrain-vt") { opt.noTerrainVt = true; continue; }
        if (a == "--no-antitiling") { opt.noAntiTiling = true; continue; }
        if (a == "--no-biomes") { opt.noBiomes = true; continue; }
        if (a == "--no-grass") { opt.noGrass = true; continue; }
        if (a == "--no-tree-wind") { opt.noTreeWind = true; continue; }
        if (a == "--no-ground-deform") { opt.noGroundDeform = true; continue; }
        if (a == "--no-skin") { opt.noSkin = true; continue; }
        if (a == "--no-eyes") { opt.noEyes = true; continue; }
        if (a == "--no-fur") { opt.noFur = true; continue; }
        if (a == "--no-fur-sim") { opt.noFurSim = true; continue; }
        if (a == "--no-fur-coat") { opt.noFurCoat = true; continue; }
        if (a == "--preset") { opt.preset = next(); continue; }
        if (a == "--no-mt-frame") { opt.noMtFrame = true; continue; }
        if (a == "--no-update-rates") { opt.noUpdateRates = true; continue; }
        if (a == "--save-dir") { opt.saveDir = next(); continue; }
        if (a == "--load-save") { opt.loadSave = next(); continue; }
        if (a == "--entity-bench") { opt.entityBench = static_cast<u32>(std::stoul(next())); continue; }
        if (a == "--script-bench") { opt.entityBench = static_cast<u32>(std::stoul(next())); opt.scriptBench = true; continue; }
        if (a == "--edit-class") { opt.editClass = next(); continue; }
        if (a == "--open-graph") { opt.openGraph = next(); continue; }
        if (a == "--open-anim-graph") { opt.openAnimGraph = next(); continue; }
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
        if (a == "--no-cloth") { opt.noCloth = true; continue; }
        if (a == "--no-ai") { opt.noMinds = true; continue; }
        if (a == "--no-story") { opt.noStory = true; continue; }
        if (net::netArgument(a, next, opt.net)) continue;
        if (a == "--auto-play") { opt.autoPlay = true; continue; }
        if (a == "--sprite") { opt.sprite = next(); continue; }   // the Sprites tab with this file
        if (a == "--sound") { opt.sound = next(); continue; }     // the Sound tab with this file
        if (a == "--sound-card") { opt.soundCard = true; continue; }
        if (a == "--record-sound") { opt.recordSound = next(); continue; }
        if (a == "--effect") { opt.effect = next(); continue; }   // the Effect tab with this file
        if (a == "--story") { opt.story = next(); continue; }     // the Story tab with this file
        if (a == "--show-ai") { opt.showMinds = true; continue; }
        if (a == "--no-navigation") { opt.noNavigation = true; continue; }
        if (a == "--no-hud") { opt.noHud = true; continue; }
        if (a == "--project") { std::error_code ec; opt.project = std::filesystem::absolute(next(), ec).generic_string(); while (opt.project.size() > 3 && opt.project.back() == '/') opt.project.pop_back(); continue; }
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
        if (a == "--make-map") { opt.makeMap = true; continue; }
        if (a == "--patch-for") { opt.packageFor = next(); continue; }
        if (a == "--addon") { opt.packageAddOn = next(); continue; }
        if (a == "--language") { opt.language = next(); continue; }
        if (a == "--brightness") { opt.brightness = std::stof(next()); continue; }
        if (a == "--color-vision") { opt.colorVision = std::atoi(next().c_str()); continue; }
        if (a == "--crash-test") { opt.crashTest = std::atoi(next().c_str()); continue; }
        if (a == "--no-shadow-spread") { opt.noShadowSpread = true; continue; }
        if (a == "--no-cloth-pages") { opt.noClothPages = true; continue; }
        if (a == "--pass-log") { opt.passLog = next(); continue; }
        if (a == "--no-dynamic-bones") { opt.noDynamicBones = true; continue; }
        if (a == "--no-ragdoll") { opt.noRagdoll = true; continue; }
        if (a == "--no-inertial-blend") { opt.noInertialBlend = true; continue; }
        if (a == "--retarget") { opt.retargetGltf = next(); opt.retargetTarget = next(); continue; }
        if (a == "--no-character-lod") { opt.noCharacterLod = true; continue; }
        if (a == "--no-morphs") { opt.noMorphs = true; continue; }
        if (a == "--fur-pixels") { opt.furPixels = std::stof(next()); continue; }
        if (a == "--camera-on-ground") { opt.cameraOnGround = true; continue; }
        if (a == "--terrain-vt-pages") { opt.terrainVtPages = static_cast<u32>(std::stoul(next())); continue; }
        if (a == "--no-texture-tiles") { opt.noTextureTiles = true; continue; }
        if (a == "--texture-tiles-toggle") { opt.textureTilesToggle = true; continue; }
        if (a == "--no-texture-feedback") { opt.noTextureFeedback = true; continue; }
        if (a == "--no-impostors") { opt.noImpostors = true; continue; }
        if (a == "--no-impostor-cards") { opt.noImpostorCards = true; continue; }
        if (a == "--drs-room") { opt.drsRoom = std::stof(next()); continue; }
        if (a == "--no-impostor-fade") { opt.noImpostorFade = true; continue; }
        if (a == "--no-motion-blur") { opt.noMotionBlur = true; continue; }
        if (a == "--motion-blur") { opt.motionBlur = true; continue; }
        if (a == "--forward-prepass") { opt.forwardPrepass = true; continue; }
        if (a == "--no-forward-prepass") { opt.noForwardPrepass = true; continue; }
        if (a == "--no-specular-aa") { opt.noSpecularAa = true; continue; }
        if (a == "--specular-aa") { opt.specularAa = true; continue; }
        if (a == "--no-taa") { opt.noTaa = true; continue; }
        if (a == "--vsync") { opt.vsync = true; continue; }
        if (a == "--low-latency") { opt.latencyMode = 2; continue; }
        if (a == "--no-frame-pacing") { opt.latencyMode = 0; opt.fpsLimit = 0.0f; continue; }
        if (a == "--fps-limit") { opt.fpsLimit = std::stof(next()); continue; }
        if (a == "--no-lean-shading") { opt.noLeanShading = true; continue; }
        if (a == "--no-fast-foliage-gi") { opt.noFastFoliageGi = true; continue; }
        if (a == "--no-adaptive-shading") { opt.noAdaptiveShading = true; continue; }
        if (a == "--no-incremental-rt") { opt.noIncrementalRt = true; continue; }
        if (a == "--shading-contrast") { opt.shadingContrast = std::stof(next()); continue; }
        if (a == "--shutter-angle") { opt.shutterAngle = std::stof(next()); continue; }
        if (a == "--mb-camera-scale") { opt.mbCameraScale = std::stof(next()); continue; }
        if (a == "--mb-object-scale") { opt.mbObjectScale = std::stof(next()); continue; }
        if (a == "--no-dof") { opt.noDof = true; continue; }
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
        if (a == "--no-lit-particles") { opt.noLitParticles = true; continue; }
        if (a == "--no-particle-fog") { opt.noParticleFog = true; continue; }
        if (a == "--no-fog-amortize") { opt.noFogAmortize = true; continue; }
        if (a == "--no-local-exposure") { opt.noLocalExposure = true; continue; }
        if (a == "--no-night-light") { opt.noNightLight = true; continue; }
        if (a == "--no-god-rays") { opt.noGodRays = true; continue; }
        if (a == "--no-particle-features") { opt.noParticleFeatures = true; continue; }
        if (a == "--no-combat-vfx") { opt.noCombatVfx = true; continue; }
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
        if (a == "--cook-ltc") return acheron::content::cookLtcTables(next()) ? 0 : 1;  // area-light tables, no window
        if (a == "--cluster-test")  // cluster hierarchy build + validation, no window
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
        else if (a == "--pso-report") opt.psoReport = true;
        else if (a == "--no-pso-warmup") opt.noPsoWarmUp = true;   // A/B
        else if (a == "--shader-cache") opt.shaderCacheDir = next();  // cold-cache bench pass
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
        else if (a == "--no-time-of-day") opt.noTimeOfDay = true;
        else if (a == "--time") opt.timeOverride = std::stof(next());
        else if (a == "--day-speed") opt.daySpeed = std::stof(next());
        else if (a == "--no-weather") opt.noWeather = true;
        else if (a == "--weather-cycle") opt.weatherCycle = true;
        else if (a == "--rain-on-camera") opt.rainOnCamera = true;
        else if (a == "--no-ao") opt.noAo = true;
        else if (a == "--no-bent-normals") opt.noBentNormals = true;
        else if (a == "--no-contact-shadows") opt.noContactShadows = true;
        else if (a == "--no-probe-relocation") opt.noProbeRelocation = true;
        else if (a == "--no-ddgi-cascades") opt.noDdgiCascades = true;
        else if (a == "--no-ssgi") opt.noSsgi = true;
        else if (a == "--no-ssgi-rays") opt.noSsgiRays = true;
        else if (a == "--play") opt.playFrames = static_cast<u32>(std::stoul(next()));
        else if (a == "--no-restir") opt.noRestir = true;
        else if (a == "--restir") opt.restir = true;
        else if (a == "--no-emissive-lights") opt.noEmissiveLights = true;
        else if (a == "--restir-reference") opt.restirReference = true;
        else if (a == "--no-cluster-hierarchy") opt.cookClusterHierarchies = false;
        else if (a == "--no-cluster-lod") opt.noClusterLod = true;
        else if (a == "--no-sw-raster") opt.noSwRaster = true;
        else if (a == "--sw-raster-px") opt.swRasterPixels = std::stof(next());
        else if (a == "--sw-raster-min-tris") opt.swRasterMinTriangles = static_cast<u32>(std::stoul(next()));
        else if (a == "--exact-coverage") opt.exactCoverage = true;
        else if (a == "--cluster-lod-px") opt.clusterLodPixels = std::stof(next());
        else if (a == "--no-hybrid-reflections") opt.noHybridReflections = true;
        else if (a == "--no-screen-reflections") opt.noScreenReflections = true;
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
        else if (a == "--ddgi-probes") opt.showProbes = true;
        else if (a == "--no-async") opt.noAsync = true;
        else if (a == "--no-extended-brdf") opt.noExtendedBrdf = true;
        else if (a == "--no-sss") opt.noSss = true;
        else if (a == "--no-translucency") opt.translucency = 0;
        else if (a == "--no-decals") opt.decals = 0;
        else if (a == "--decals") opt.decals = 1;
        else if (a == "--no-pom") opt.noPom = true;
        else if (a == "--no-layers") opt.noLayers = true;
        else if (a == "--snow") opt.snow = std::stof(next());
        else if (a == "--dust") opt.dust = std::stof(next());
        else if (a == "--moss") opt.moss = std::stof(next());
        else if (a == "--translucency") opt.translucency = 1;
        else if (a == "--particle-oit") opt.particleOit = true;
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
        else if (a == "--view") opt.debugView = static_cast<u32>(std::stoul(next()));
        else if (a == "--camera-spin" && i + 1 < argc) opt.cameraSpin = std::stof(argv[++i]);
        else if (a == "--camera-strafe" && i + 1 < argc) opt.cameraStrafe = std::stof(argv[++i]);
        else if (a == "--texture-budget") opt.textureBudgetMB = static_cast<u32>(std::stoul(next()));
        else if (a == "--objects") opt.objects = static_cast<u32>(std::stoul(next()));
        else if (a == "--lights") opt.lights = static_cast<u32>(std::stoul(next()));
        else if (a == "--render-scale") opt.renderScale = std::stof(next());
        // Break the long else-if chain here so MSVC stays well below C1061 (128 nested blocks).
        if (a == "--legacy-taau") opt.legacyTaau = true;  // A/B
        else if (a == "--drs")
        {
            opt.drs = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') opt.drsTargetMs = std::stof(argv[++i]);
        }
        else if (a == "--viewports") opt.viewports = static_cast<u32>(std::stoul(next()));
        else if (a == "--no-pak-textures") opt.noPakTextures = true;
        else if (a == "--package") opt.packageDir = next();
        else if (a == "--matgraph-tab") opt.openMatGraphTab = true;
        else if (a == "--interface") opt.openInterface = next();
        else if (a == "--deterministic") opt.deterministic = true;
        else if (a == "--pause-anim") opt.pauseAnim = true;  // still scene for cached-shadow timing
        else if (a == "--spot-lights") opt.spotLights = true;  // --lights grid of tilted spots
        else if (a == "--compare") opt.compare = next();
        else if (a == "--tolerance") opt.compareTolerancePct = std::stof(next());
        else if (a == "--bench")
        {
            // Canonical benchmark run — deterministic, fixed camera, 600 frames by default.
            opt.bench = next();
            opt.deterministic = true;
            if (opt.frames == 0) opt.frames = 600;
            smokeTest = true;
        }
        // Cinematic sequencer + offline capture
        else if (a == "--cinematic") opt.cinematic = next();
        else if (a == "--no-cinematic") opt.noCinematic = true;
        else if (a == "--capture-dir") { opt.captureDir = next(); smokeTest = true; }
        else if (a == "--capture-film") { opt.captureFilm = next(); smokeTest = true; }  // an .mp4 with its sound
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

    watchForCrashes({ std::filesystem::absolute(opt.project.empty() ? std::filesystem::path("Saved") : std::filesystem::path(opt.project) / "Saved") / "Crashes", "Acheron Studio", "", 10, opt.frames == 0 });
    int rc = 0;
    try
    {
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
