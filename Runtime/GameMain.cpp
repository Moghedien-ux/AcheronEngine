// =====================================================================================
// AcheronPlayer — Standalone Packaged Game Executable (zero Editor UI, zero gizmos).
// Boots from game.json + Data/game.achpak (or --pak <path>) and runs the full Acheron
// runtime: DXR DDGI + RT Reflections, Meshlet Visibility + VSM + Material
// Graphs, Skeletal Animation + IK, Terrain, Foliage, GPU Particles, Physics + Character
// Controller, 3D Spatial Audio, AcheronScript, and World Partition streaming.
// =====================================================================================
#include <Acheron/Core/CrashReport.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Anim/BodyPlacement.h>
#include <Acheron/Anim/MotionMatch.h>
#include <Acheron/Anim/Face.h>
#include <Acheron/Anim/DynamicBones.h>
#include <Acheron/Audio/SpatialAudio.h>
#include <Acheron/Content/AssetCooker.h>
#include <Acheron/Content/ClusterStreamer.h>
#include <Acheron/Content/TextureStreamer.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Game/Texts.h>
#include <Acheron/Content/MaterialGraph.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Gfx/Gfx.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/Render/DynamicResolution.h>
#include <Acheron/Render/WeatherSystem.h>
#include <Acheron/Render/LivePictures.h>
#include <Acheron/Render/WorldRenderer.h>
#include <Acheron/Script/ScriptRuntime.h>
#include <Acheron/Story/Story.h>
#include <Acheron/VFX/Effect.h>
#include <Acheron/World/Building.h>
#include <Acheron/World/Breaking.h>
#include <Acheron/World/Foliage.h>
#include <Acheron/World/CameraShake.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/FollowCamera.h>
#include <Acheron/World/GameCamera.h>
#include <Acheron/World/Hero.h>
#include <Acheron/Anim/Ragdoll.h>
#include <Acheron/World/Navigation.h>
#include <Acheron/Mind/Mind.h>
#include <Acheron/World/TreeGenerator.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Game/GameScreens.h>
#include <Acheron/Game/GameSession.h>
#include <Acheron/Net/NetGame.h>
#include <Acheron/Game/Players.h>
#include <Acheron/World/Sprites.h>
#include <Acheron/UI/UiRenderer.h>
#include "StartPicture.h"
#include <Acheron/Entity/GameModule.h>
#include <Acheron/World/Prefab.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/Terrain.h>
#include <Acheron/World/LargeTerrain.h>
#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <sstream>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

#ifdef ACHERON_AGILITY_SDK_VERSION
extern "C" {
    __declspec(dllexport) extern const UINT D3D12SDKVersion = ACHERON_AGILITY_SDK_VERSION;
    __declspec(dllexport) extern const char* D3D12SDKPath   = ".\\D3D12\\";
}
#endif

namespace
{
    using namespace acheron;
    using namespace acheron::gfx;
    using namespace acheron::world;
    using Clock = std::chrono::steady_clock;

    bool writeBmp(const std::string& path, const u8* rgba, u32 width, u32 height, u64 rowPitch)
    {
        const u32 rowBytes = (width * 3 + 3) & ~3u;
        const u32 dataSize = rowBytes * height;
        BITMAPFILEHEADER fh{};
        BITMAPINFOHEADER ih{};
        fh.bfType        = 0x4D42;
        fh.bfOffBits     = sizeof(fh) + sizeof(ih);
        fh.bfSize        = fh.bfOffBits + dataSize;
        ih.biSize        = sizeof(ih);
        ih.biWidth       = static_cast<LONG>(width);
        ih.biHeight      = static_cast<LONG>(height);
        ih.biPlanes      = 1;
        ih.biBitCount    = 24;
        ih.biCompression = BI_RGB;
        ih.biSizeImage   = dataSize;
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(reinterpret_cast<const char*>(&fh), sizeof(fh));
        f.write(reinterpret_cast<const char*>(&ih), sizeof(ih));
        std::vector<u8> row(rowBytes, 0);
        for (u32 y = 0; y < height; ++y)
        {
            const u8* src = rgba + static_cast<u64>(height - 1 - y) * rowPitch;
            for (u32 x = 0; x < width; ++x)
            {
                row[x * 3 + 0] = src[x * 4 + 2];
                row[x * 3 + 1] = src[x * 4 + 1];
                row[x * 3 + 2] = src[x * 4 + 0];
            }
            f.write(reinterpret_cast<const char*>(row.data()), rowBytes);
        }
        return static_cast<bool>(f);
    }

    std::filesystem::path exeDir()
    {
        wchar_t buf[MAX_PATH]{};
        GetModuleFileNameW(nullptr, buf, MAX_PATH);
        return std::filesystem::path(buf).parent_path();
    }

    std::wstring widen(const std::string& s)
    {
        if (s.empty()) return L"Acheron Game";
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
        std::wstring out(static_cast<usize>(n > 0 ? n - 1 : 0), L'\0');
        if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), n);
        return out;
    }
}

int main(int argc, char** argv)
{
    using namespace acheron;
    using namespace acheron::gfx;
    using namespace acheron::world;

    u32 maxFrames = 0;
    bool soundCard = false;   // --sound-card, see the editor's
    bool noParts = false;     // the game without its patches and add-ons
    std::string recordSound;  // --record-sound file.wav
    bool debugLayer = false;
    bool gpuValidation = false;
    std::string pakOverride;
    std::string screenshotPath;
    bool noRivers = false, noOcean = false, noWaterShading = false, noUnderwater = false;
    bool noClouds = false;
    bool noNavigation = false;
    bool noMinds = false;
    bool noStory = false;
    std::string firstCutscene;
    bool noHud = false;
    bool noClusterLod = false;
    bool noSwRaster = false;
    bool noCutouts = false;
    bool noClusterStreaming = false;
    bool noDirectStorage = false;
    bool noImpostors = false;
    bool deterministic = false;
    std::string cameraOverride;
    u32 textureBudgetMB = 0;
    u32 vramBudgetMB = 0;
    bool noVramBudget = false;
    bool noTextureTiles = false;
    bool noLargeTerrain = false;
    bool noTerrainVt = false, noGroundTextures = false, noTerrainHoles = false;
    bool noFlakes = false, noLightning = false, noAurora = false;
    bool noBodyPlacement = false;
    bool noMotionMatching = false;
    bool noCrowdLod = false;
    bool noVibration = false, noLoudnessWindow = false;
    bool noLightPatterns = false;
    bool noLivePictures = false, withFilms = false;
    bool noFaces = false;
    bool noSharedAir = false;
    bool noLookZones = false;
    std::string weatherName;
    bool noImpostorCards = false;
    f32 foliageLod = 0.0f;
    bool noAntiTiling = false;
    bool noBiomes = false;
    bool noGrass = false;
    bool noTreeWind = false;
    bool noGroundDeform = false;
    u32 clusterPoolMB = 0;
    bool noContactShadows = false;
    bool noProbeRelocation = false;
    bool noDdgiCascades = false;
    bool noSsgi = false, noSsgiRays = false;
    bool noRestir = false, noEmissiveLights = false;
    bool noAreaLights = false;
    bool noShadowPlants = false, noShadowCache = false, noShadowSpread = false, noClothPages = false;
    bool noCascadeCache = false;
    bool noCameraRelative = false;
    bool noHybridReflections = false, noScreenReflections = false;
    bool psoReport = false, noPsoWarmUp = false;
    bool noCloudBilateral = false;
    bool noCloudFlyThrough = false;
    bool noFogVolumes = false, noFogNoiseTex = false, noFogAmortize = false, noGodRays = false, noNightLight = false, noLocalExposure = false;
    bool noLocalShadows = false;
    bool noCirrus = false;
    bool noCloudShadowFar = false;
    bool noAdaptiveClouds = false;
    bool noTerrainShadow = false;
    bool noExtendedBrdf = false;
    bool noTimeOfDay = false;
    f32 timeOverride = -1.0f, daySpeed = 1.0f;
    bool noWeather = false;
    bool rainOnCamera = false;
    bool noSss = false;
    bool noTranslucency = false;
    bool noDecals = false;
    bool noPom = false;
    bool noSkin = false;
    bool noEyes = false;
    bool noFur = false;
    bool noFurSim = false;
    bool noFurCoat = false;
    bool noMtFrame = false;
    bool noUpdateRates = false;
    std::string presetArg;
    bool menuAtStart = false;
    bool noCloth = false;
    bool noDynamicBones = false;
    bool noRagdoll = false;
    bool noInertialBlend = false;
    bool noMorphs = false;
    bool noCharacterLod = false;
    bool noLayers = false;
    bool particleOit = false;
    bool noBentNormals = false;
    bool noForwardBinning = false;
    bool forwardPrepass = false;
    bool noForwardPrepass = false;
    bool noSpecularAa = false;  // A/B
    bool specularAa = false;    // off by default
    bool forceVSync = false;    // vsync also in measured runs
    i32 latencyArg = -1;
    f32 fpsLimitArg = -1.0f;
    bool noAdaptiveShading = false;  // A/B
    bool noIncrementalRt = false;    // A/B
    bool noLeanShading = false;      // A/B
    bool noFastFoliageGi = false;    // A/B
    bool noMotionBlur = false;
    bool noDof = false;
    bool dofOverride = false;
    f32 dofFocusDist = 10.0f, dofFStop = 2.8f, dofFocalMm = 50.0f;
    bool dofCinematic = false;
    bool noColorGrading = false;
    std::string gradePreset;
    std::string tonemapArg;
    bool lensEffects = false;
    bool physicalExposure = false;
    f32 physFStop = -1.0f, physShutter = -1.0f, physIso = -1.0f;
    bool legacyTaau = false;
    bool drs = false;
    f32 drsTargetMs = 16.6f, drsRoom = 0.12f;
    f32 renderScaleOverride = -1.0f;
    bool noLitParticles = false;
    bool noParticleFog = false;
    bool noParticleFeatures = false;
    bool noCombatVfx = false;
    bool heroAuto = false;
    std::string saveDir, loadSave, saveAs;
    i32 menuPage = 0;
    std::string language;
    f32 brightness = 0.0f;
    i32 colorVision = -1, crashTest = 0;
    bool fullscreen = false;
    net::NetStart netStart;
    bool autoPlay = false;   // somebody presses this and that, to try a game without hands

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        auto next = [&]() -> std::string { return (i + 1 < argc) ? std::string(argv[++i]) : std::string{}; };
        if (arg == "--no-terrain-holes") { noTerrainHoles = true; continue; }
        if (arg == "--no-ground-textures") { noGroundTextures = true; continue; }
        if (arg == "--weather") { weatherName = next(); continue; }  // a state or a kind of the project
        if (arg == "--no-flakes") { noFlakes = true; continue; }
        if (arg == "--no-lightning") { noLightning = true; continue; }
        if (arg == "--no-aurora") { noAurora = true; continue; }
        if (arg == "--no-live-pictures") { noLivePictures = true; continue; }
        if (arg == "--films") { withFilms = true; continue; }  // those before the first level, also with --frames
        if (arg == "--no-light-patterns") { noLightPatterns = true; continue; }
        if (arg == "--no-faces") { noFaces = true; continue; }
        if (arg == "--no-body-placement") { noBodyPlacement = true; continue; }
        if (arg == "--no-vibration") { noVibration = true; continue; }
        if (arg == "--no-loudness-window") { noLoudnessWindow = true; continue; }
        if (arg == "--no-crowd-lod") { noCrowdLod = true; continue; }
        if (arg == "--no-motion-matching") { noMotionMatching = true; continue; }
        if (arg == "--no-shared-air") { noSharedAir = true; continue; }
        if (arg == "--no-look-zones") { noLookZones = true; continue; }
        if (arg == "--no-impostor-cards") { noImpostorCards = true; continue; }
        if (arg == "--no-shadow-plants") { noShadowPlants = true; continue; }
        if (arg == "--drs-room") { drsRoom = std::stof(next()); continue; }
        if (arg == "--foliage-lod") { foliageLod = std::stof(next()); continue; }
        if (arg == "--sound-card") { soundCard = true; continue; }
        if (arg == "--record-sound") { recordSound = next(); continue; }
        if (net::netArgument(arg, next, netStart)) continue;
        if (arg == "--auto-play") { autoPlay = true; continue; }
        if (arg == "--no-cutouts") { noCutouts = true; continue; }  // A/B
        if (arg == "--no-hud") { noHud = true; continue; }  // A/B
        if (arg == "--no-parts") { noParts = true; continue; }
        if (arg == "--language") { language = next(); continue; }
        if (arg == "--brightness") { brightness = std::stof(next()); continue; }
        if (arg == "--color-vision") { colorVision = std::atoi(next().c_str()); continue; }
        if (arg == "--no-shadow-spread") { noShadowSpread = true; continue; }  // A/B
        if (arg == "--no-cloth-pages") { noClothPages = true; continue; }
        if (arg == "--fullscreen") { fullscreen = true; continue; }
        if (arg == "--crash-test") { crashTest = std::atoi(next().c_str()); continue; }  // at frame 30
        if (arg == "--no-ai") { noMinds = true; continue; }  // A/B
        if (arg == "--no-local-exposure") { noLocalExposure = true; continue; }
        if (arg == "--no-night-light") { noNightLight = true; continue; }
        if (arg == "--no-direct-storage") { noDirectStorage = true; continue; }  // A/B
        if (arg == "--no-story") { noStory = true; continue; }  // A/B
        if (arg == "--cutscene") { firstCutscene = next(); continue; }  // plays this one at the start
        if (arg == "--frames")              maxFrames = static_cast<u32>(std::strtoul(next().c_str(), nullptr, 10));
        else if (arg == "--debug")          debugLayer = true;
        else if (arg == "--gpu-validation") { debugLayer = true; gpuValidation = true; }
        else if (arg == "--pak")            pakOverride = next();
        else if (arg == "--screenshot")     screenshotPath = next();
        else if (arg == "--no-rivers") noRivers = true;
        else if (arg == "--no-water-shading") noWaterShading = true;
        else if (arg == "--no-underwater") noUnderwater = true;
        else if (arg == "--no-ocean") noOcean = true;
        else if (arg == "--no-clouds")      noClouds = true;  // A/B
        else if (arg == "--no-navigation")  noNavigation = true;
        else if (arg == "--no-cluster-lod") noClusterLod = true;  // A/B
        else if (arg == "--no-sw-raster") noSwRaster = true;  // A/B
        else if (arg == "--no-cluster-streaming") noClusterStreaming = true;  // A/B
        else if (arg == "--no-impostors") noImpostors = true;  // A/B
        else if (arg == "--deterministic") deterministic = true;
        else if (arg == "--camera") cameraOverride = next();
        else if (arg == "--texture-budget") textureBudgetMB = static_cast<u32>(std::stoul(next()));
        else if (arg == "--vram-budget") vramBudgetMB = static_cast<u32>(std::stoul(next()));
        else if (arg == "--no-vram-budget") noVramBudget = true;
        else if (arg == "--no-texture-tiles") noTextureTiles = true;  // A/B
        else if (arg == "--no-large-terrain") noLargeTerrain = true;  // A/B
        else if (arg == "--no-terrain-vt") noTerrainVt = true;  // A/B
        else if (arg == "--no-antitiling") noAntiTiling = true;  // A/B
        else if (arg == "--no-biomes") noBiomes = true;  // A/B
        else if (arg == "--no-grass") noGrass = true;  // A/B
        else if (arg == "--no-tree-wind") noTreeWind = true;  // A/B
        else if (arg == "--no-ground-deform") noGroundDeform = true;  // A/B
        else if (arg == "--cluster-pool" && i + 1 < argc) clusterPoolMB = static_cast<u32>(std::stoul(argv[++i]));
        else if (arg == "--no-contact-shadows") noContactShadows = true;  // A/B
        else if (arg == "--no-probe-relocation") noProbeRelocation = true;  // A/B
        else if (arg == "--no-ddgi-cascades") noDdgiCascades = true;  // A/B
        else if (arg == "--no-ssgi") noSsgi = true;  // A/B
        else if (arg == "--no-ssgi-rays") noSsgiRays = true;
        else if (arg == "--no-restir") noRestir = true;  // A/B
        else if (arg == "--no-emissive-lights") noEmissiveLights = true;
        else if (arg == "--no-area-lights") noAreaLights = true;  // A/B
        else if (arg == "--no-shadow-cache") noShadowCache = true;  // A/B
        else if (arg == "--no-cascade-cache") noCascadeCache = true;  // A/B
        else if (arg == "--no-camera-relative") noCameraRelative = true;  // A/B
        else if (arg == "--no-hybrid-reflections") noHybridReflections = true;  // A/B
        else if (arg == "--no-screen-reflections") noScreenReflections = true;
        else if (arg == "--no-forward-binning") noForwardBinning = true;  // A/B
        else if (arg == "--forward-prepass") forwardPrepass = true;        // A/B
        else if (arg == "--no-forward-prepass") noForwardPrepass = true;
        else if (arg == "--no-specular-aa") noSpecularAa = true;           // A/B
        else if (arg == "--specular-aa") specularAa = true;
        else if (arg == "--vsync") forceVSync = true;
        else if (arg == "--no-adaptive-shading") noAdaptiveShading = true;
        else if (arg == "--no-incremental-rt") noIncrementalRt = true;  // A/B
        else if (arg == "--no-lean-shading") noLeanShading = true;
        else if (arg == "--no-fast-foliage-gi") noFastFoliageGi = true;
        else if (arg == "--low-latency") latencyArg = 2;
        else if (arg == "--no-frame-pacing") { latencyArg = 0; fpsLimitArg = 0.0f; }  // A/B
        else if (arg == "--fps-limit") fpsLimitArg = std::strtof(next().c_str(), nullptr);
        else if (arg == "--pso-report")     psoReport = true;
        else if (arg == "--no-pso-warmup")  noPsoWarmUp = true;  // A/B
        else if (arg == "--no-cloud-bilateral") noCloudBilateral = true;  // A/B
        else if (arg == "--no-cloud-flythrough") noCloudFlyThrough = true;  // A/B
        else if (arg == "--no-fog-volumes") noFogVolumes = true;      // A/B
        else if (arg == "--no-local-shadows") noLocalShadows = true;  // A/B
        else if (arg == "--no-fog-noise-tex") noFogNoiseTex = true;   // A/B
        else if (arg == "--no-fog-amortize") noFogAmortize = true;    // A/B
        else if (arg == "--no-god-rays") noGodRays = true;            // A/B
        else if (arg == "--no-cirrus")      noCirrus = true;  // A/B
        else if (arg == "--no-cloud-shadow-far") noCloudShadowFar = true;  // A/B
        else if (arg == "--no-adaptive-clouds") noAdaptiveClouds = true;  // A/B
        else if (arg == "--no-terrain-shadow") noTerrainShadow = true;  // A/B
        else if (arg == "--no-extended-brdf") noExtendedBrdf = true;  // A/B
        else if (arg == "--no-time-of-day") noTimeOfDay = true;
        else if (arg == "--time")           timeOverride = std::strtof(next().c_str(), nullptr);
        else if (arg == "--day-speed")      daySpeed = std::strtof(next().c_str(), nullptr);
        else if (arg == "--no-weather")     noWeather = true;
        else if (arg == "--rain-on-camera") rainOnCamera = true;
        else if (arg == "--no-sss")         noSss = true;  // A/B
        else if (arg == "--no-translucency") noTranslucency = true;  // A/B
        else if (arg == "--no-decals")      noDecals = true;        // A/B
        else if (arg == "--no-pom")         noPom = true;           // A/B
        else if (arg == "--no-skin")        noSkin = true;          // A/B
        else if (arg == "--no-eyes")        noEyes = true;          // A/B
        else if (arg == "--no-fur")         noFur = true;           // A/B
        else if (arg == "--no-fur-sim")     noFurSim = true;        // A/B
        else if (arg == "--preset")         presetArg = next();      // low|medium|high|ultra|cinematic
        else if (arg == "--menu")           menuAtStart = true;     // starts with the settings menu open
        else if (arg == "--menu-page")      { menuAtStart = true; menuPage = std::atoi(next().c_str()); }  // 0 settings, 1 controls, 2 load, 3 save
        else if (arg == "--no-mt-frame")    noMtFrame = true;       // A/B
        else if (arg == "--no-update-rates") noUpdateRates = true;  // A/B
        else if (arg == "--no-fur-coat")    noFurCoat = true;       // A/B
        else if (arg == "--no-cloth")       noCloth = true;         // A/B
        else if (arg == "--no-dynamic-bones") noDynamicBones = true; // A/B
        else if (arg == "--no-ragdoll") noRagdoll = true;
        else if (arg == "--no-inertial-blend") noInertialBlend = true; // A/B
        else if (arg == "--no-morphs")      noMorphs = true;        // A/B
        else if (arg == "--no-character-lod") noCharacterLod = true;  // A/B
        else if (arg == "--no-layers")      noLayers = true;        // A/B
        else if (arg == "--particle-oit")   particleOit = true;     // option
        else if (arg == "--no-bent-normals") noBentNormals = true;  // A/B
        else if (arg == "--no-motion-blur") noMotionBlur = true;  // A/B
        else if (arg == "--no-dof") noDof = true;  // A/B
        else if (arg == "--dof-cinematic") dofCinematic = true;
        else if (arg == "--dof")
        {
            std::string spec = next();
            for (char& ch : spec) if (ch == ',') ch = ' ';
            std::istringstream ss(spec);
            if (ss >> dofFocusDist >> dofFStop)
            {
                if (!(ss >> dofFocalMm)) dofFocalMm = 50.0f;
                dofOverride = true;
            }
        }
        else if (arg == "--no-color-grading") noColorGrading = true;  // A/B
        else if (arg == "--grade") gradePreset = next();
        else if (arg == "--tonemap") tonemapArg = next();
        else if (arg == "--lens") lensEffects = true;
        else if (arg == "--legacy-taau") legacyTaau = true;  // A/B
        else if (arg == "--no-lit-particles") noLitParticles = true;  // A/B
        else if (arg == "--no-particle-fog") noParticleFog = true;    // A/B
        else if (arg == "--no-particle-features") noParticleFeatures = true;  // A/B
        else if (arg == "--no-combat-vfx") noCombatVfx = true;               // A/B
        else if (arg == "--save-dir") saveDir = next();    // the folder of the saved games
        else if (arg == "--load-save") loadSave = next();  // begins with this one
        else if (arg == "--save-game") saveAs = next();    // with --frames: saves ten frames before the end
        else if (arg == "--hero-auto") heroAuto = true;
        else if (arg == "--render-scale") renderScaleOverride = std::strtof(next().c_str(), nullptr);
        else if (arg == "--drs")
        {
            drs = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') drsTargetMs = std::strtof(argv[++i], nullptr);
        }
        else if (arg == "--physical-exposure")
        {
            physicalExposure = true;
            if (i + 1 < argc && argv[i + 1][0] != '-')
            {
                std::string spec = next();
                for (char& ch : spec) if (ch == ',') ch = ' ';
                std::istringstream ss(spec);
                f32 fs = 2.8f, sh = 120.0f, iso = 100.0f;
                if (ss >> fs) { physFStop = fs; if (ss >> sh) physShutter = sh; if (ss >> iso) physIso = iso; }
            }
        }
    }

    Logger::instance().setMinLevel(LogLevel::Info);

    try
    {
        const std::filesystem::path root = exeDir();
        std::string title = "Acheron Game";
        std::string pakRel = "Data/game.achpak";
        u32 winW = 1600, winH = 900;

        if (std::ifstream mf(root / "game.json", std::ios::binary); mf)
        {
            std::stringstream ss;
            ss << mf.rdbuf();
            if (auto j = JsonValue::parse(ss.str()))
            {
                if (!(*j)["title"].asString().empty()) title = (*j)["title"].asString();
                if (!(*j)["pak"].asString().empty())   pakRel = (*j)["pak"].asString();
                winW = (*j)["width"].asUint(winW);
                winH = (*j)["height"].asUint(winH);
            }
        }
        const std::string pakPath = !pakOverride.empty() ? pakOverride : (root / pakRel).string();

        platform::AppWindowDesc wd{};
        wd.title     = widen(title);
        watchForCrashes({ (maxFrames > 0 ? root / "Saved" : game::defaultSaveFolder(title)) / "Crashes", title, "", 10, maxFrames == 0 });
        wd.width     = (std::max)(winW, 640u);
        wd.height    = (std::max)(winH, 360u);
        wd.maximized = false;
        platform::AppWindow window(wd);

        JobSystem jobs;
        GfxDeviceDesc dd{};
        dd.enableDebugLayer    = debugLayer;
        dd.enableGpuValidation = gpuValidation;
        dd.shaderCacheDirectory = (root / "ShaderCache").string();  // the shipped compiled shaders
        dd.pipelineCachePath   = (root / "ShaderCache" / "AcheronPipelines.bin").string();  // shipped pso_cache.bin sits next to it
        dd.psoWarmUp           = !noPsoWarmUp;
        dd.vramBudgetMB        = vramBudgetMB;
        GfxDevice device(dd);
        device.setJobSystem(&jobs);
        device.pipelines().setReport(psoReport);

        SwapChainDesc sd{};
        sd.window           = window.handle();
        sd.width            = (std::max)(1u, window.width());
        sd.height           = (std::max)(1u, window.height());
        sd.srgbRenderTarget = false;
        sd.vsync            = maxFrames == 0 || forceVSync;
        SwapChain swapChain(device, sd);

        RenderGraph graph(device);
        // The window shows something from the start. Not in deterministic runs: their pictures depend on the number of the frame.
        ui::UiRenderer uiRenderer(device, swapChain.renderTargetFormat());
        std::optional<StartPicture> startPicture;
        if (!deterministic) startPicture.emplace(window, device, swapChain, graph, uiRenderer, title);
        const auto startWaits = [&](std::string_view text, f32 share) { return startPicture ? startPicture->show(text, share) : window.update(); };
        const auto closed = [&device] { device.endsProcess(0); return 0; };
        if (!startWaits("", -1.0f)) return closed();
        content::AssetDatabase assets(device);
        assets.setContentRoot(root.generic_string() + "/");  // loose files lie beside the program, wherever it is started from
        if (textureBudgetMB) assets.streamer().settings().budgetMB = textureBudgetMB;
        (void)anim::registerBuiltinCharacter(assets);
        (void)world::registerBuiltinFoliage(assets);
        (void)audio::registerBuiltinAudio(assets);
        (void)script::registerBuiltinScripts(assets);
        (void)world::registerBuiltinPrefabs(assets);
        (void)content::registerBuiltinMaterialGraphs(assets);
        entity::GameModule gameModule;  // the game's own C++ classes, next to the program
        gameModule.watch(root / "GameModule.dll", {});
        std::vector<std::string> gameLogic;
        (void)gameModule.poll(gameLogic);

        Scene scene;
        std::string err;
        content::PakReader pak;
        f32 longestFrame = 0.0f;
        u32 longestAt = 0, framesOver20 = 0;
        JsonValue startDocument;
        if (pak.open(pakPath, err))
        {
            if (!noParts) pak.addParts(std::filesystem::path(pakPath).parent_path().parent_path().string());
            if (!pak.mountAndLoadScene(scene, assets, err, &startDocument))
            {
                ACH_LOG_ERROR("Player", "Failed to load scene from '{}': {}", pakPath, err);
                return 1;
            }
            ACH_LOG_INFO("Player", "Mounted '{}' ({} entries, {} entities).", pakPath, pak.entries().size(), scene.entityCount());
        }
        else
        {
            ACH_LOG_ERROR("Player", "Cannot open pak '{}': {}", pakPath, err);
            return 1;
        }

        render::WorldRenderer renderer(device, assets);
        render::RenderSettings settings{};
        // The player's choices, then --preset, then every single switch. Measured runs (--frames) ignore the choices.
        std::optional<render::QualityPreset> chosenPreset;
        bool vsync = swapChain.vsync();
        game::PlayerOptions playerOptions;
        if (maxFrames > 0) playerOptions.language = "-";  // measured runs: the language the game is written in, whatever Windows speaks
        if (maxFrames == 0) (void)game::GameScreens::loadSettings(root / "settings.json", settings, vsync, chosenPreset, &playerOptions);
        swapChain.setVSync(vsync);
        if (!presetArg.empty())
        {
            if (const auto preset = render::parseQualityPreset(presetArg)) render::applyQualityPreset(settings, *preset);
            else ACH_LOG_WARN("Player", "--preset '{}' is unknown (low, medium, high, ultra, cinematic)", presetArg);
        }
        settings.deterministic    = deterministic;
        settings.grid             = false;
        settings.selectionOutline = false;
        if (noOcean) settings.ocean = false;
        if (noRivers) settings.rivers = false;
        if (noWaterShading) settings.waterShading = false;
        if (noUnderwater) settings.underwater = false;
        if (noClouds) settings.volumetricClouds = false;
        if (noNavigation) settings.navigation = false;
        if (noMinds) settings.minds = false;
        if (noStory) settings.stories = false;
        if (noClusterLod) settings.clusterLod = false;
        if (noSwRaster) settings.swRaster = false;
        if (noCutouts) settings.cutouts = false;
        if (noDirectStorage) settings.directStorage = false;
        if (noClusterStreaming) settings.clusterStreaming = false;
        settings.impostorBake = false;  // the pak brings them
        if (noImpostors) settings.impostors = false;
        if (noTextureTiles) settings.textureTiles = false;
        if (noLargeTerrain) settings.largeTerrain = false;
        if (noTerrainVt) settings.terrainVt = false;
        if (noGroundTextures) settings.groundTextures = false;
        if (noTerrainHoles) settings.terrainHoles = false;
        if (noImpostorCards) settings.impostorCards = false;
        if (foliageLod > 0.0f) settings.foliageLodScale = foliageLod;
        if (noAntiTiling) settings.terrainAntiTiling = false;
        if (noBiomes) settings.biomes = false;
        if (noGrass) settings.grass = false;
        if (noTreeWind) settings.treeWind = false;
        if (noGroundDeform) settings.groundDeform = false;
        if (clusterPoolMB > 0) settings.clusterPoolMB = clusterPoolMB;
        if (noContactShadows) settings.contactShadows = false;
        if (noProbeRelocation) settings.ddgiProbeRelocation = false;
        if (noDdgiCascades) settings.ddgiCascades = false;
        if (noSsgi) settings.shortRangeGi = false;
        if (noSsgiRays) settings.shortRangeGiRays = false;
        if (noRestir) settings.manyLights = false;
        if (noEmissiveLights) settings.emissiveLights = false;
        if (noAreaLights) settings.areaLights = false;
        if (noShadowCache) settings.shadowStaticCache = false;
        if (noShadowPlants) settings.shadowPlantLayer = false;
        if (noShadowSpread) settings.shadowTurnSpread = false;
        if (noClothPages) settings.shadowClothPieces = false;
        if (noCascadeCache) settings.cascadeCache = false;
        if (noCameraRelative) settings.cameraRelative = false;
        if (noHybridReflections) settings.hybridReflections = false;
        if (noScreenReflections) settings.screenReflections = false;
        if (noForwardBinning) settings.forwardBinning = false;
        if (forwardPrepass) settings.forwardDepthPrepass = true;
        if (noForwardPrepass) settings.forwardDepthPrepass = false;
        if (noSpecularAa) settings.specularAA = false;
        if (specularAa) settings.specularAA = true;
        if (latencyArg >= 0) settings.latencyMode = static_cast<u32>(latencyArg);
        if (fpsLimitArg >= 0.0f) settings.fpsLimit = fpsLimitArg;
        if (noAdaptiveShading) settings.adaptiveShading = false;
        if (noIncrementalRt) settings.incrementalRt = false;
        if (noLeanShading) settings.leanShading = false;
        if (noFastFoliageGi) settings.fastFoliageGi = false;
        if (noCloudBilateral) settings.cloudBilateral = false;
        if (noCloudFlyThrough) settings.cloudFlyThrough = false;
        if (noFogVolumes) settings.fogVolumes = false;
        if (noLocalShadows) settings.localLightShadows = false;
        if (noFogNoiseTex) settings.fogNoiseTexture = false;
        if (noFogAmortize) settings.fogTemporalAmortize = false;
        if (noGodRays) settings.godRays = false;
        if (noLocalExposure) settings.localExposure = false;
        if (noNightLight) settings.nightLight = false;
        if (noCirrus) settings.cirrus = false;
        if (noCloudShadowFar) settings.cloudShadowFar = false;
        if (noAdaptiveClouds) settings.adaptiveCloudQueue = false;
        if (noTerrainShadow) settings.terrainHorizonShadow = false;
        if (noExtendedBrdf) settings.extendedBrdf = false;
        settings.timeOfDay    = !noTimeOfDay;
        settings.timeOverride = timeOverride;
        settings.daySpeed     = daySpeed;
        if (noWeather) settings.weather = false;
        if (!weatherName.empty())
        {
            if (const auto state = render::parseWeatherState(weatherName)) settings.weatherOverride = static_cast<i32>(*state);
            else if (settings.weatherKind = world::findWeather(assets, weatherName); settings.weatherKind == 0) ACH_LOG_WARN("Player", "The package has no weather '{}'", weatherName);
        }
        if (noFlakes) settings.weatherFlakes = false;
        if (noLightning) settings.lightning = false;
        if (noAurora) settings.aurora = false;
        if (noSharedAir) settings.sharedAir = false;
        if (noLookZones) settings.lookZones = false;
        if (rainOnCamera) settings.rainOnCamera = true;
        if (noSss) settings.subsurfaceScattering = false;
        if (noTranslucency) settings.translucency = false;
        if (noDecals) settings.decals = false;
        if (noPom) settings.parallaxOcclusion = false;
        if (noSkin) settings.skinShading = false;
        if (noEyes) settings.eyeShading = false;
        if (noFur) settings.fur = false;
        if (noFurSim) settings.furSimulation = false;
        if (noFurCoat) settings.furCoat = false;
        if (noMtFrame) settings.multithreadedFrame = false;
        if (noCloth) settings.cloth = false;
        if (noDynamicBones) anim::setDynamicBonesEnabled(false);
        if (noRagdoll) anim::setRagdollsEnabled(false);
        if (noBodyPlacement) anim::setBodyPlacementEnabled(false);
        if (noCrowdLod) anim::crowdSettings().enabled = false;
        if (noMotionMatching) anim::setMotionMatchingEnabled(false);
        if (noLightPatterns) settings.lightPatterns = false;
        if (noLivePictures) settings.livePictures = false;
        if (noFaces) anim::setFacesEnabled(false);
        if (noInertialBlend) anim::setInertialBlendingEnabled(false);
        if (noMorphs) settings.morphs = false;
        if (noCharacterLod) settings.characterLod = false;
        if (noLayers) settings.surfaceLayers = false;
        if (particleOit) settings.particleOit = true;
        if (noBentNormals) settings.bentNormals = false;
        if (noMotionBlur) settings.motionBlur = false;
        if (noDof) settings.depthOfField = false;
        if (noColorGrading) settings.colorGrading = false;
        if (legacyTaau) settings.legacyTaau = true;
        if (noLitParticles) settings.litParticles = false;
        if (noParticleFog) settings.particleFog = false;
        settings.vramBudgetMB = vramBudgetMB;
        if (noVramBudget) settings.vramBudget = false;
        if (noParticleFeatures) settings.particleFeatures = false;
        if (noCombatVfx) settings.combatVfx = false;
        if (renderScaleOverride > 0.0f) settings.renderScale = std::clamp(renderScaleOverride, 0.5f, 1.0f);
        if (drs)
        {
            settings.dynamicResolution = true;
            settings.drsTargetMs       = std::clamp(drsTargetMs, 2.0f, 100.0f);
            settings.drsRoom           = std::clamp(drsRoom, 0.0f, 0.5f);
        }

        if (!gradePreset.empty() || !tonemapArg.empty() || lensEffects || physicalExposure)
        {
            scene.registry().each<EnvironmentComponent>([&](ecs::EntityId, EnvironmentComponent& ec) {
                if (gradePreset == "neutral")     world::applyColorGradePreset(ec, world::ColorGradePreset::Neutral);
                else if (gradePreset == "sunset") world::applyColorGradePreset(ec, world::ColorGradePreset::WarmSunset);
                else if (gradePreset == "storm")  world::applyColorGradePreset(ec, world::ColorGradePreset::ColdStorm);
                if (tonemapArg == "aces")         ec.tonemapCurve = world::TonemapCurve::Aces;
                else if (tonemapArg == "filmic")  ec.tonemapCurve = world::TonemapCurve::Filmic;
                if (lensEffects)
                {
                    ec.lensFlareIntensity  = 0.35f;
                    ec.chromaticAberration = 0.35f;
                    ec.vignetteIntensity   = 0.42f;
                    ec.filmGrainIntensity  = 0.18f;
                }
                if (physicalExposure)
                {
                    ec.physicalExposure = true;
                    if (physFStop > 0.0f)   ec.cameraApertureFStop = physFStop;
                    if (physShutter > 0.0f) ec.cameraShutterSpeed  = physShutter;
                    if (physIso > 0.0f)     ec.cameraIso           = physIso;
                }
            });
        }

        physics::SimPhysics physics;
        physics.setJobs(&jobs);
        scene.setMeshes([&assets](u64 id) { return assets.mesh(id); });
        Navigation navigation;
        audio::SpatialAudio audio;
        if (maxFrames > 0) audio.setMuted(true);
        audio.window = !noLoudnessWindow;
        if (soundCard) { audio.setMuted(false); audio.setSilent(true); }
        if (!recordSound.empty()) { audio.setMuted(false); audio.record(recordSound); }
        script::ScriptRuntime scripts;

        mind::MindSystem minds;
        minds.settings.enabled = settings.minds;
        f64 mindMs = 0.0;
        u32 mindFrames = 0, physicsFrames = 0;
        f64 physicsMs = 0.0;
        entity::EntityRuntime entities;
        entities.minds = &minds;
        entities.useRates = !noUpdateRates;
        // One run of the game. Measured runs keep their saves next to the program.
        game::GameSession session({ scene, assets, entities, physics, scripts, audio, jobs });
        session.project.name = title;
        if (const auto project = pak.project()) session.project.fromJson(*project);
        physics::setRules(session.project.physics);
        game::loadLanguages(assets, session.project.language);
        if (!language.empty()) playerOptions.language = language;
        if (fullscreen) playerOptions.fullscreen = true;
        if (brightness > 0.0f) settings.brightness = std::clamp(brightness, 0.5f, 1.8f);
        if (colorVision >= 0) settings.colorVision = static_cast<u32>((std::min)(colorVision, 3));
        crashDetail("Graphics card", device.caps().adapterName);
        crashDetail("Version of the game", std::to_string(session.project.version));
        // HUD and menu, interfaces of Content/Interface
        ui::Font uiFont;
        if (!uiFont.build(L"Segoe UI", 18.0f)) throw std::runtime_error("Failed to build the font");
        ui::Context uiContext;
        uiContext.setFont(&uiFont);
        session.story().enabled = settings.stories;
        game::GameScreens& screens = session.ui();
        screens.setUpload([&](ui::Font& f) { uiRenderer.uploadFont(f); });
        screens.showHud      = !noHud;
        render::LivePictures live(device, assets);
        live.audio   = &audio;
        screens.live = &live;
        screens.graphics     = &settings;
        screens.vsync        = &vsync;
        screens.settingsFile = root / "settings.json";
        screens.preset       = chosenPreset;
        screens.options      = playerOptions;
        screens.hasWindow    = true;
        if (maxFrames == 0) screens.loadControls();
        else session.controls = session.project.input;
        session.folder    = !saveDir.empty() ? std::filesystem::path(saveDir) : (maxFrames > 0 ? root / "Saved" : game::defaultSaveFolder(title));
        session.readLevel = [&](const std::string& level) { return pak.levelDocument(level); };
        for (const content::PackageInfo& p : pak.parts()) if (p.kind == content::PackageKind::AddOn) session.installed.push_back({ p.name, p.levels });
        window.setInputMap(&session.controls);
        session.stream().readPiece     = session.readLevel;
        session.stream().readOnWorkers = true;
        session.begin(pak.startLevel(), &startDocument);
        startDocument = {};
        net::NetGame net({ scene, assets, entities, physics, scripts, audio, jobs }, session);
        net.defaults = netStart.options;
        net.logFile  = netStart.log;
        if (netStart.host) net.askHost();
        else if (!netStart.join.empty()) net.askJoin(netStart.join);
        platform::InputState handsFree;
        platform::AutoPlayer autoPlayer;
        if (!loadSave.empty()) session.requestLoad(loadSave);
        if (menuAtStart) screens.openMenu(menuPage);
        if (maxFrames == 0 || withFilms) for (const std::string& film : session.project.films) (void)screens.playFilm(film);
        world::BuildMeshes build;
        world::Breakables breaks;
        f64 breakMs = 0.0;
        u32 breakFrames = 0;
        world::SpriteSystem sprites;
        world::updateSceneTerrains(scene, assets, device);
        build.update(scene, assets, false);
        world::updateLargeTerrains(scene, assets, device, -1.0);  // opens the shipped tiles
        world::loadReferencedTrees(scene, assets);
        world::loadReferencedCreature(scene, assets);
        world::updateSceneFoliage(scene);
        scene.updateTransforms();

        // Whatever the package did not bring compiles on worker threads while the window stays alive.
        const auto preparing = Clock::now();
        renderer.prepareGraphMaterials(settings);
        for (u32 done = 0, all = 0; device.pipelines().startupProgress(done, all);)
        {
            const bool slow = std::chrono::duration<f32>(Clock::now() - preparing).count() > 2.0f;
            if (!startWaits(game::tr(slow ? "Getting ready for this graphics card. The next start is quick." : "Loading"), static_cast<f32>(done) / static_cast<f32>((std::max)(all, 1u)))) return closed();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        startPicture.reset();

        // Camera state (falls back to Main Camera or third-person follow behind player character)
        DVec3 camPos{ -8.0, 5.0, -12.0 };  // double (large worlds)
        f32 camYaw = 0.55f, camPitch = -0.22f;
        bool hasPrimaryCam = false;
        const auto findCamera = [&] {
            hasPrimaryCam = false;
            scene.registry().each<CameraComponent, TransformComponent>([&](ecs::EntityId, const CameraComponent& cc, const TransformComponent& tr) {
                if (cc.primary || !hasPrimaryCam)
                {
                    camPos = tr.worldPosition;
                    const Vec3 fwd = tr.world.transformVector({ 0, 0, 1 }).normalized();
                    camYaw   = std::atan2(fwd.x, fwd.z);
                    camPitch = std::asin(std::clamp(fwd.y, -0.99f, 0.99f));
                    hasPrimaryCam = true;
                }
            });
        };
        findCamera();

        if (!cameraOverride.empty())
        {
            std::replace(cameraOverride.begin(), cameraOverride.end(), ',', ' ');
            std::istringstream input(cameraOverride);
            if (!(input >> camPos.x >> camPos.y >> camPos.z >> camYaw >> camPitch)) return 1;
            hasPrimaryCam = true;
        }

        BufferHandle captureBuffer{};
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT captureFootprint{};
        bool cameraCut = true;
        bool quit = false;
        render::DynamicResolutionController drsController{};
        drsController.reset(settings.renderScale);
        u32 frameIdx = 0;
        f64 gpuBusySum = 0.0, gpuSpanSum = 0.0;
        u32 gpuSamples = 0;
        auto last = Clock::now();
        const auto start = last;

        // The waits come first, so the input the frame is made from is as new as possible.
        FramePacer pacer(device, swapChain);
        std::vector<entity::Viewer> viewers;
        std::vector<anim::CrowdView> crowdViews;  // of the frame before
        world::HeroCamera heroCamera;
        ecs::EntityId heroSeen = ecs::kNullEntity;
        world::GameCamera gameCamera;
        game::Players players;
        std::array<gfx::TextureHandle, 4> parts{};  // the pictures of several players
        std::array<std::pair<u32, u32>, 4> partSizes{};
        u32 mostPlayers = 0;
        f64 spriteMs = 0.0;
        u32 spriteFrames = 0;
        bool mouseHeld = false;
        // What the longest frame was spent on
        struct Steps
        {
            std::array<std::pair<const char*, f32>, 16> all{};
            u32 count{ 0 };
            Clock::time_point at{ Clock::now() };
            void done(const char* what) { const auto t = Clock::now(); if (count < all.size()) all[count++] = { what, std::chrono::duration<f32, std::milli>(t - at).count() }; at = t; }
        } steps{}, stepsBefore{}, stepsOfLongest{};
        std::vector<std::pair<std::string_view, f64>> stepSums;  // ms since frame 120
        f64 stepsWork = 0.0;
        u32 stepFrames = 0;
        for (;;)
        {
            pacer.configure(static_cast<LatencyMode>((std::min)(settings.latencyMode, 2u)), settings.fpsLimit);
            const bool waitFirst = pacer.mode() != LatencyMode::Off;
            if (waitFirst && !window.minimized()) pacer.waitForFrame();
            if (!window.update()) break;
            pacer.inputSampled();
            static const platform::InputState kNoInput{};
            const bool paused = (screens.pausesGame() && !net.active()) || net.waiting();  // the game stands still behind its menu, unless others play it, too
            const bool playing = !screens.takesInput();
            if (autoPlay) autoPlayer.play(session.controls, handsFree, (std::min)(std::chrono::duration<f32>(Clock::now() - last).count(), 0.1f));
            const platform::InputState& in = autoPlay ? handsFree : playing ? window.input() : kNoInput;
            if (window.minimized()) { std::this_thread::sleep_for(std::chrono::milliseconds(16)); continue; }
            if (crashTest > 0 && frameIdx == 30) crashOnPurpose(crashTest);
            if (window.input().alt && window.input().pressed(VK_RETURN) && playing) screens.options.fullscreen = !screens.options.fullscreen;
            window.setFullscreen(screens.options.fullscreen);
            uiRenderer.playerDisplay = settings.playerDisplay();
            if (window.consumeResize())
            {
                device.waitIdle();
                swapChain.resize((std::max)(1u, window.width()), (std::max)(1u, window.height()));
                cameraCut = true;
            }

            const auto now = Clock::now();
            const f32 frameDt = deterministic ? 1.0f / 60.0f : (std::min)(std::chrono::duration<f32>(now - last).count(), 0.1f);
            const f32 dt = paused ? 0.0f : frameDt;
            last = now;
            steps.done("wait");
            stepsBefore = steps;  // `frameDt` is the time of the frame before
            if (frameIdx > 120)
            {
                for (u32 i = 0; i < steps.count; ++i)
                {
                    const std::string_view name = steps.all[i].first;
                    if (name != "wait" && name != "begin" && name != "present") stepsWork += steps.all[i].second;
                    usize k = 0;
                    while (k < stepSums.size() && stepSums[k].first != name) ++k;
                    if (k == stepSums.size()) stepSums.emplace_back(name, 0.0);
                    stepSums[k].second += steps.all[i].second;
                }
                ++stepFrames;
            }
            steps.count = 0;

            if (!waitFirst) pacer.waitForFrame();
            device.beginFrame();
            steps.done("begin");

            if (!firstCutscene.empty() && frameIdx == 5) (void)session.story().playCutscene(firstCutscene);
            // Between two frames of the game: saves, loads, other levels
            if (!saveAs.empty() && maxFrames > 0 && frameIdx + 10 == maxFrames) session.requestSave(saveAs, "Test", ecs::kNullEntity);
            const game::GameSession::Result asked = session.update(dt, playing ? &window.input() : nullptr);
            if (asked.quit) quit = true;
            if (asked.levelOpened)
            {
                findCamera();
                heroSeen = ecs::kNullEntity;
                gameCamera.reset();
                players.reset();
                cameraCut = true;
            }
            const platform::InputState* given = players.begin(scene, &in, dt, mouseHeld);
            mostPlayers = (std::max)(mostPlayers, players.count());

            // With a hero in the scene the mouse belongs to its camera; the menu gives it back.
            const ecs::EntityId hero = players.active() ? ecs::kNullEntity : world::findPlayerHero(scene);
            const bool holdMouse = (players.active() ? !players.showsMouse() : hero != ecs::kNullEntity) && !paused && playing && !screens.showsMouse() && window.focused() && maxFrames == 0;
            if (holdMouse != mouseHeld) window.setMouseLocked(mouseHeld = holdMouse);
            if (hero != ecs::kNullEntity)
            {
                if (hero != heroSeen) { heroCamera.reset(scene, hero); cameraCut = true; }
                const f32 turned = session.controls.invertY ? -1.0f : 1.0f;
                if (mouseHeld) heroCamera.look(in.rawDeltaX * session.controls.mouseSpeed, in.rawDeltaY * session.controls.mouseSpeed * turned);
                if (in.wheel != 0) heroCamera.zoom(in.wheel);
                if (const Vec2 stick = in.actions().value(in, "Look"); stick.x != 0 || stick.y != 0) heroCamera.look(stick.x * 3.2f * dt * session.controls.padSpeed, stick.y * -2.2f * dt * session.controls.padSpeed * turned, 1.0f);
                camYaw = heroCamera.yaw; camPitch = heroCamera.pitch;
                if (heroAuto || (maxFrames > 0 && !autoPlay && !net.active())) world::driveHero(scene, hero, scene.playTime());
            }
            heroSeen = hero;

            // Mouse look with RMB
            if (in.mouseDown[1] && hero == ecs::kNullEntity && !players.active())
            {
                camYaw   += in.rawDeltaX * 0.0025f;
                camPitch  = std::clamp(camPitch - in.rawDeltaY * 0.0025f, -1.45f, 1.45f);
            }
            Vec3 camFwd{ std::cos(camPitch) * std::sin(camYaw), std::sin(camPitch), std::cos(camPitch) * std::cos(camYaw) };
            Vec3 camRight = Vec3::cross({ 0, 1, 0 }, camFwd).normalized();
            Vec3 camUp    = Vec3::cross(camFwd, camRight);

            const Vec3 ahead = players.active() ? players.forward() : camFwd;

            // Simulate world (respecting scene.timeScale() for slow-motion)
            const f32 simDt = dt * scene.timeScale();
            given = net.begin(simDt, frameDt, given, ahead);
            scene.tick(simDt);
            world::updateSplineFollowers(scene, simDt);
            physics.step(scene, simDt, given, ahead);
            if (physics.stats().rigidBodies > 0) { physicsMs += physics.stats().milliseconds; ++physicsFrames; }
            steps.done("physics");
            audio.collided(scene, assets, physics.collisions());
            scripts.tick({ &scene, &assets, &audio, given, scene.playTime(), ahead }, simDt, physics.collisions());
            viewers.clear();
            for (const game::PlayerView& v : players.views()) viewers.push_back(game::viewerOf(v));
            if (viewers.empty()) viewers.push_back({ camPos, camFwd, std::cos(40.0f * kDegToRad * 1.2f) });
            net.addViewers(viewers);
            for (const physics::CollisionEvent& ev : physics.collisions()) entities.collided(ev.entityA, ev.entityB, ev.impactSpeed);
            for (const physics::OverlapEvent& ev : physics.overlaps()) entities.overlapped(ev.trigger, ev.other, ev.entered);
            for (const EntityId e : physics.brokenJoints()) entities.jointBroke(e);
            entities.cameraForward = ahead;
            entities.tick(simDt, viewers, given);
            if (minds.stats().senses + minds.stats().minds > 0) { mindMs += minds.stats().milliseconds; ++mindFrames; }
            world::updateSceneCameraShakes(scene, dt);
            world::updateFollowCameras(scene, simDt, given);
            world::updateSceneTerrains(scene, assets, device);
            build.update(scene, assets, false);
            steps.done("logic");
            breaks.update(scene, assets, jobs, physics.collisions(), simDt, true, false);
            entities.broke(breaks.events());
            if (breaks.stats().things + breaks.stats().loose > 0) { breakMs += breaks.stats().milliseconds; ++breakFrames; }
            steps.done("breaking");
            sprites.update(scene, assets, players.views().empty() ? world::SpriteEye{ camPos, camFwd, camRight } : game::eyeOf(players.views()[0].camera), simDt, true);
            if (sprites.sprites() + sprites.maps() > 0) { spriteMs += sprites.milliseconds(); ++spriteFrames; }
            world::updateLargeTerrains(scene, assets, device, -1.0);  // opens the shipped tiles
            world::loadReferencedTrees(scene, assets);
            world::loadReferencedCreature(scene, assets);
            world::updateEquipment(scene, assets, false);
            world::updateSceneFoliage(scene);
            JobSystem* const frameJobs = settings.multithreadedFrame ? &jobs : nullptr;
            world::updateHeroes(scene, assets, simDt, players.active() ? players.forward() : heroCamera.forward);
            anim::updateSceneAnimations(scene, assets, simDt, true, frameJobs, true, crowdViews.empty() ? &camPos : &crowdViews[0].position, &entities.facts, crowdViews);
            scene.updateTransforms(frameJobs);
            steps.done("animation");
            // Navigation streams tiles, runs paths and moves agents.
            navigation.enabled = settings.navigation;
            if (settings.navigation)
            {
                navigation.setJobs(&jobs);
                navigation.update(scene, simDt);
                for (const Navigation::Event& ev : navigation.events())
                    if (ev.kind == Navigation::Event::Kind::Link)
                    {
                        const auto type = entities.declareMessage("onNavLink");
                        entities.send(ev.link, ev.agent, type);
                        entities.send(ev.agent, ev.link, type);
                    }
                    else entities.send(ev.agent, ev.agent, entities.declareMessage(ev.kind == Navigation::Event::Kind::Arrived ? "onArrived" : "onPathFailed"));
                navigation.clearEvents();
            }
            entities.afterAnimation();
            net.end();

            // Follow active player character if present and no explicit primary camera override, else free-fly
            bool hasPlayer = false;
            DVec3 playerPos{};
            scene.registry().each<CharacterControllerComponent, TransformComponent>([&](ecs::EntityId, const CharacterControllerComponent& cc, const TransformComponent& tr) {
                if (cc.enablePlayerInput && (scene.localPlayer() < 0 || cc.player == scene.localPlayer())) { hasPlayer = true; playerPos = tr.worldPosition; }
            });
            players.update(scene, dt, static_cast<f32>(swapChain.extent().width) / (std::max)(1.0f, static_cast<f32>(swapChain.extent().height)), session.story().shot());
            const std::span<const game::PlayerView> seen = players.views();
            if (!seen.empty())
            {
                camPos = seen[0].camera.position;
                camYaw = seen[0].camera.yaw; camPitch = seen[0].camera.pitch;
                camFwd = seen[0].camera.forward();
                camRight = Vec3{ std::cos(camYaw), 0.0f, -std::sin(camYaw) };
                camUp    = Vec3::cross(camFwd, camRight);
            }
            else if (hero != ecs::kNullEntity)
            {
                heroCamera.update(scene, hero, dt);
                camPos = heroCamera.position;
                camYaw = heroCamera.yaw; camPitch = heroCamera.pitch;
                camFwd = heroCamera.forward;
                camRight = Vec3::cross({ 0, 1, 0 }, camFwd).normalized();
                camUp    = Vec3::cross(camFwd, camRight);
            }
            else if (hasPlayer && !hasPrimaryCam)
            {
                const DVec3 target = playerPos + DVec3(Vec3{ 0, 1.6f, 0 } - camFwd * 6.5f);
                camPos = camPos + (target - camPos) * std::clamp(dt * 8.0f, 0.0f, 1.0f);
            }
            else if (!hasPlayer && in.mouseDown[1])
            {
                Vec3 mv{};
                if (in.down('W')) mv += camFwd;
                if (in.down('S')) mv -= camFwd;
                if (in.down('D')) mv += camRight;
                if (in.down('A')) mv -= camRight;
                if (in.down('E')) mv += Vec3{ 0, 1, 0 };
                if (in.down('Q')) mv -= Vec3{ 0, 1, 0 };
                if (mv.lengthSq() > 0) camPos += mv.normalized() * (10.0f * (in.shift ? 3.0f : 1.0f) * dt);
            }

            const world::CameraView shown = !seen.empty() ? seen[0].camera : gameCamera.update(scene, { camPos, camYaw, camPitch, hero != ecs::kNullEntity ? heroCamera.fovDegrees : 60.0f }, dt, session.story().shot());
            session.story().applyTime(settings);
            if (seen.empty() ? gameCamera.cut() : seen[0].cut) cameraCut = true;
            if (seen.empty() && gameCamera.overridden())
            {
                camFwd   = shown.forward();
                camRight = Vec3::cross({ 0, 1, 0 }, camFwd).normalized();
                camUp    = Vec3::cross(camFwd, camRight);
            }
            const DVec3 eye = seen.empty() && gameCamera.overridden() ? shown.position : camPos;
            session.viewer = seen.empty() ? eye : seen[0].focus;
            crowdViews.clear();
            {
                const f32 w = static_cast<f32>(window.width()) * settings.renderScale, h = static_cast<f32>(window.height()) * settings.renderScale;
                if (seen.empty()) crowdViews.push_back(anim::crowdView(eye, camFwd, shown.fovDegrees, w, h));
                for (const game::PlayerView& v : seen) crowdViews.push_back(anim::crowdView(v.camera.position, v.camera.forward(), v.camera.fovDegrees, w * v.w, h * v.h));
            }
            steps.done("world");
            vfx::updateEffects(scene, assets, simDt, true, seen.empty() ? std::span(&eye, 1) : players.focuses());
            steps.done("effects");
            game::hearPlayers(audio, seen);
            {
                const std::array<world::Felt, 4> felt = paused ? std::array<world::Felt, 4>{} : players.feel(scene, window.input(), eye, dt);
                const f32 k = noVibration ? 0.0f : session.ui().options.vibration;
                for (u32 n = 0; n < 4; ++n) window.vibrate(n, felt[n].low * k, felt[n].high * k);
            }
            audio.update(scene, assets, dt, (seen.empty() ? eye : seen[0].ear).toFloat(), camFwd, camUp, true, paused);

            // Render directly to the swapchain back buffer
            steps.done("sound");
            graph.reset();
            const RGTexture backBuffer = graph.importTexture(swapChain.currentBackBuffer(), D3D12_RESOURCE_STATE_PRESENT);
            Vec3 viewUp{ 0, 1, 0 };
            const auto viewOf = [&](u32 width, u32 height, const DVec3& from, const Vec3& forward, f32 fovDegrees, f32 clear, bool cut) {
            render::RenderView view{};
            view.width      = width;
            view.height     = height;
            view.aspect     = static_cast<f32>(view.width) / (std::max)(1.0f, static_cast<f32>(view.height));
            view.position   = from;
            view.forward    = forward;
            view.fovY       = fovDegrees * kDegToRad;
            view.clear      = clear;
            view.foliageNearFade = hero != ecs::kNullEntity ? heroCamera.foliageFade() : 0.0f;
            view.nearPlane  = 0.05f;
            view.deltaTime  = simDt;
            view.cameraCut  = cut;
            viewUp = { 0, 1, 0 };
            if (settings.combatVfx)
            {
                scene.registry().each<CameraShakeComponent>([&](ecs::EntityId, const CameraShakeComponent& sh) {
                    world::applyCameraShake(sh, view.position, view.forward, viewUp);
                });
            }
            view.view       = render::RenderView::makeView(view.position, view.forward, viewUp);
            view.projection = render::RenderView::makeProjection(view.fovY, view.aspect, view.nearPlane);
            bool foundPrimaryCamDof = false;
            scene.registry().each<CameraComponent>([&](ecs::EntityId, const CameraComponent& cc) {
                if (foundPrimaryCamDof && !cc.primary) return;
                foundPrimaryCamDof = cc.primary || foundPrimaryCamDof;
                if (cc.dofEnabled)
                {
                    view.dof.enabled          = true;
                    view.dof.focusDistance    = cc.dofFocusDistance;
                    view.dof.fStop            = cc.dofFStop;
                    view.dof.focalLengthMm    = cc.dofFocalLengthMm;
                    view.dof.sensorHeightMm   = cc.dofSensorHeightMm;
                    view.dof.bladeCount       = static_cast<u32>((std::max)(0, cc.dofBladeCount));
                    view.dof.bladeRotationDeg = cc.dofBladeRotation;
                    view.dof.cinematic        = cc.dofCinematic;
                    view.dof.anamorphic       = cc.dofAnamorphic;
                    view.dof.catsEye          = cc.dofCatsEye;
                    if (!cc.dofFocusEntity.empty())
                    {
                        const ecs::EntityId target = scene.findByName(cc.dofFocusEntity);
                        if (scene.isValid(target) && scene.registry().has<TransformComponent>(target))
                        {
                            const DVec3 delta = scene.registry().get<TransformComponent>(target).worldPosition - view.position;
                            const f32 dist = Vec3::dot(delta.toFloat(), view.forward);
                            if (dist > 0.1f) view.dof.focusDistance = dist;
                        }
                    }
                }
                else
                {
                    view.dof.enabled = false;
                }
            });
            (void)session.story().depthOfField(view.dof);
            if (dofOverride)
            {
                view.dof.enabled       = true;
                view.dof.focusDistance = dofFocusDist;
                view.dof.fStop         = dofFStop;
                view.dof.focalLengthMm = dofFocalMm;
            }
            if (dofCinematic) view.dof.cinematic = true;
            return view;
            };
            const Extent2u screenSize = swapChain.extent();
            const render::RenderView view = viewOf(screenSize.width, screenSize.height, eye, camFwd, shown.fovDegrees, shown.clear, cameraCut);
            const f32 lastGpuSpanMs = static_cast<f32>(device.profiler().queueSpanMs(QueueType::Graphics));
            const bool drsEnabled   = settings.dynamicResolution && settings.taa;
            const f32 drsScale      = drsController.update(drsEnabled, settings.drsAimMs(), lastGpuSpanMs, settings.renderScale, cameraCut);
            if (drsEnabled) settings.renderScale = drsScale;
            const bool everyCut = cameraCut;
            cameraCut = false;

            // One picture goes to the screen as it is; several are drawn on their own and put together with the interface.
            std::vector<RGTexture> partTextures;
            const auto pixelsOf = [&](const game::PlayerView& v) {
                const f32 w = static_cast<f32>(screenSize.width), h = static_cast<f32>(screenSize.height), gap = std::round((std::max)(h / 540.0f, 1.0f));
                const f32 x0 = std::round(v.x * w) + (v.x > 0 ? gap : 0), y0 = std::round(v.y * h) + (v.y > 0 ? gap : 0);
                return ui::Rect{ x0, y0, std::round((v.x + v.w) * w) - (v.x + v.w < 1 ? gap : 0) - x0, std::round((v.y + v.h) * h) - (v.y + v.h < 1 ? gap : 0) - y0 };
            };
            {
                std::vector<render::LivePictures::Eye> eyes;
                if (seen.size() <= 1) eyes.push_back({ view.position, view.forward, view.fovY, view.aspect });
                else for (const game::PlayerView& v : seen) eyes.push_back({ v.camera.position, v.camera.forward(), v.camera.fovDegrees * kDegToRad, view.aspect * v.w / (std::max)(v.h, 0.01f) });
                std::vector<render::ThingWish> things;
                std::vector<u64> shownLive;
                screens.screens.live(things, shownLive);
                render::LivePictures::Moment moment;
                moment.eyes = eyes; moment.things = things; moment.seen = shownLive;
                moment.dt = frameDt; moment.playing = !paused; moment.deterministic = deterministic;
                live.update(scene, settings, moment);
            }
            if (seen.size() <= 1) renderer.addPasses(graph, scene, view, settings, nullptr, backBuffer, 0);
            else
                for (usize i = 0; i < seen.size(); ++i)
                {
                    const ui::Rect r = pixelsOf(seen[i]);
                    const std::pair<u32, u32> size{ (std::max)(1u, static_cast<u32>(r.w)), (std::max)(1u, static_cast<u32>(r.h)) };
                    if (!parts[i].isValid() || partSizes[i] != size)
                    {
                        if (parts[i].isValid()) device.destroy(parts[i]);
                        TextureDesc td{};
                        td.width = size.first; td.height = size.second;
                        td.format = DXGI_FORMAT_R8G8B8A8_UNORM;
                        td.usage  = TextureUsage::RenderTarget | TextureUsage::ShaderResource;
                        td.clearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
                        td.name   = std::format("Player{}", i + 1);
                        parts[i] = device.createTexture(td);
                        partSizes[i] = size;
                    }
                    partTextures.push_back(graph.importTexture(parts[i]));
                    renderer.addPasses(graph, scene, viewOf(size.first, size.second, seen[i].camera.position, seen[i].camera.forward(), seen[i].camera.fovDegrees, seen[i].camera.clear, everyCut || seen[i].cut), settings, nullptr, partTextures.back(), static_cast<u32>(i));
                }

            live.addPasses(graph, renderer, scene, view, settings);
            steps.done("renderer");
            // HUD, menu and what the logic opened
            game::GameScreens::Frame screen;
            screen.input = &window.input();
            screen.width = static_cast<f32>(view.width); screen.height = static_cast<f32>(view.height);
            screen.dpiScale = window.dpiScale();
            screen.dt = frameDt;
            screen.gpuMs = lastGpuSpanMs;
            screen.camera = { view.position, view.forward, viewUp, view.fovY };
            if (seen.size() > 1)
                for (usize i = 0; i < seen.size(); ++i)
                {
                    achui::Camera c{ seen[i].camera.position, seen[i].camera.forward(), Vec3{ 0, 1, 0 }, seen[i].camera.fovDegrees * kDegToRad, { seen[i].x, seen[i].y, seen[i].w, seen[i].h } };
                    if (i == 0) screen.camera = c; else screen.more.push_back(c);
                }
            screens.update(screen);
            if (screens.takeGraphicsChange())
            {
                swapChain.setVSync(vsync);
                drsController.reset(settings.renderScale);
            }
            if (screens.screens.size() > 0 || !partTextures.empty() || screens.showsFilm())
            {
                uiContext.beginFrame(window.input(), screen.width, screen.height, frameDt);
                if (!partTextures.empty()) for (usize i = 0; i < seen.size(); ++i) uiContext.draw().image(pixelsOf(seen[i]), device.get(parts[i]).srv);
                screens.draw(uiContext);
                uiContext.endFrame();
                if (!uiContext.mainList().indices.empty()) { static constexpr f32 kBlack[4]{ 0, 0, 0, 1 }; uiRenderer.addPass(graph, backBuffer, uiContext, partTextures, partTextures.empty() ? nullptr : kBlack); }
            }

            if (!screenshotPath.empty() && maxFrames > 0 && frameIdx + 1 == maxFrames && !captureBuffer.isValid())
            {
                Texture& bbTex = device.get(swapChain.currentBackBuffer());
                const D3D12_RESOURCE_DESC rd = bbTex.resource->GetDesc();
                UINT64 total = 0;
                device.native()->GetCopyableFootprints(&rd, 0, 1, 0, &captureFootprint, nullptr, nullptr, &total);
                BufferDesc bd{};
                bd.size   = total;
                bd.memory = MemoryType::Readback;
                bd.name   = "PlayerScreenshotReadback";
                captureBuffer = device.createBuffer(bd);
                const RGBuffer cap = graph.importBuffer(captureBuffer);
                struct CapData { RGTexture src; RGBuffer dst; };
                graph.addPass<CapData>("Screenshot", RGQueue::Graphics,
                    [&](RGBuilder& b, CapData& d) {
                        d.src = b.read(backBuffer, RGAccess::CopySource);
                        d.dst = b.write(cap, RGAccess::CopyDest);
                        b.sideEffect();
                    },
                    [fp = captureFootprint](const CapData& d, RGContext& ctx) {
                        D3D12_TEXTURE_COPY_LOCATION dst{};
                        dst.pResource       = ctx.buffer(d.dst).resource.Get();
                        dst.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                        dst.PlacedFootprint = fp;
                        D3D12_TEXTURE_COPY_LOCATION src{};
                        src.pResource        = ctx.texture(d.src).resource.Get();
                        src.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                        src.SubresourceIndex = 0;
                        ctx.cmd.flushBarriers();
                        ctx.cmd.native()->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
                    });
            }

            steps.done("interface");
            graph.execute();
            steps.done("commands");
            pacer.present();
            device.endFrame();
            steps.done("present");
            if (frameIdx >= 30)  // skip warm-up (PSO compiles, first sky capture, cloud noise)
            {
                gpuBusySum += device.profiler().queueTimeMs(QueueType::Graphics);
                gpuSpanSum += device.profiler().queueSpanMs(QueueType::Graphics);
                ++gpuSamples;
            }

            if (psoReport && frameIdx > 10 && frameDt > 0.02f)
            {
                std::string parts_;
                for (u32 i = 0; i < stepsBefore.count; ++i) if (stepsBefore.all[i].second >= 0.5f) parts_ += std::format(" {} {:.1f}", stepsBefore.all[i].first, stepsBefore.all[i].second);
                ACH_LOG_INFO("Player", "Long frame {}: {:.1f} ms:{}", frameIdx, frameDt * 1000.0f, parts_);
            }
            if (++frameIdx > 120 && frameDt * 1000.0f > longestFrame) { longestFrame = frameDt * 1000.0f; longestAt = frameIdx; stepsOfLongest = stepsBefore; }
            framesOver20 += frameIdx > 120 && frameDt > 0.02f;
            if (quit || (maxFrames && frameIdx >= maxFrames)) break;
        }

        device.waitIdle();
        for (const gfx::TextureHandle t : parts) if (t.isValid()) device.destroy(t);
        if (captureBuffer.isValid())
        {
            const Buffer& cb = device.get(captureBuffer);
            const auto& fp = captureFootprint.Footprint;
            const bool ok = writeBmp(screenshotPath, cb.mapped + captureFootprint.Offset, fp.Width, fp.Height, fp.RowPitch);
            ACH_LOG_INFO("Player", "Screenshot {} -> {}", ok ? "written" : "FAILED", screenshotPath);
            device.destroy(captureBuffer);
        }

        session.finishSaving();
        if (session.saved() + session.loaded() > 0)
            ACH_LOG_INFO("Player", "Game: level '{}', {} facts, {} saved ({:.1f} KiB, {:.2f} ms of the frame, {:.2f} ms in the background), {} loaded ({:.1f} ms), {:.1f} s played", session.level(), entities.facts.all().size(), session.saved(),
                session.times().bytes / 1024.0, session.times().collectMs, session.times().writeMs, session.loaded(), session.times().loadMs, session.playTime());
        ACH_LOG_INFO("Player", "{}", screens.report());
        if (const std::string told = live.report(); !told.empty()) ACH_LOG_INFO("Player", "{}", told);
        const f64 secs = std::chrono::duration<f64>(Clock::now() - start).count();
        const f64 n = gpuSamples > 0 ? static_cast<f64>(gpuSamples) : 1.0;
        if (const anim::RagdollStats& doll = anim::lastRagdollStats(); doll.blows + doll.falls > 0)
            ACH_LOG_INFO("Player", "Ragdolls: {} blows, {} falls, {} stood up | CPU {:.3f} ms on average over {} frames with a moving one", doll.blows, doll.falls, doll.stood, doll.cpuMs / static_cast<f64>((std::max<u64>)(doll.frames, 1)), doll.frames);
        if (const std::string told = session.story().report(); !told.empty()) ACH_LOG_INFO("Player", "{}", told);
        if (const std::string told = audio.report(); !told.empty()) ACH_LOG_INFO("Game", "{}", told);
        if (const world::Felt most = players.mostFelt(); most.low + most.high > 0.0f) ACH_LOG_INFO("Game", "Vibration: up to {:.2f} heavy, {:.2f} light", most.low, most.high);
        if (physicsFrames > 0) ACH_LOG_INFO("Player", "Physics: {} bodies, {} colliders, {} joints | CPU {:.3f} ms on average over {} frames", physics.stats().rigidBodies, physics.stats().colliders, physics.stats().joints, physicsMs / physicsFrames, physicsFrames);
        if (mostPlayers > 0) ACH_LOG_INFO("Player", "Players: {}, {} pictures", mostPlayers, players.views().size());
        net.report();
        if (breakFrames > 0) ACH_LOG_INFO("Player", "Breaking: {} things, {} broken, {} loose bodies | CPU {:.3f} ms on average, {:.3f} ms at most over {} frames, cut in {:.1f} ms", breaks.stats().things, breaks.stats().broken, breaks.stats().loose, breakMs / breakFrames, breaks.stats().most, breakFrames, breaks.stats().cutMs);
        if (spriteFrames > 0) ACH_LOG_INFO("Player", "2D: {} sprites, {} tile maps | CPU {:.3f} ms on average over {} frames", sprites.sprites(), sprites.maps(), spriteMs / spriteFrames, spriteFrames);
        if (mindFrames > 0) ACH_LOG_INFO("Player", "AI: {} senses, {} minds | CPU {:.3f} ms on average over {} frames", minds.stats().senses, minds.stats().minds, mindMs / mindFrames, mindFrames);
        ACH_LOG_INFO("Player", "{}", describeTiming(pacer));
        const auto& ts = assets.streamer().stats();
        ACH_LOG_INFO("Player", "Textures: {}, peak {:.2f} / {:.2f} MiB, full {:.2f} MiB, {} mips and {} tiles loaded",
            ts.textures, ts.peakResidentBytes / 1048576.0, ts.budgetBytes / 1048576.0, ts.fullBytes / 1048576.0, ts.mipsLoaded, ts.tilesLoaded);
        if (const std::string io = assets.describeStreaming(); !io.empty()) ACH_LOG_INFO("Player", "{}", io);
        ACH_LOG_INFO("Player", "Video memory: {:.0f} MiB of {:.0f} MiB, quality step {} of {}", device.vram().state().usage / 1048576.0, device.vram().state().budget / 1048576.0,
            device.vram().pressure(), gfx::VramBudget::kMaxPressure);
        if (const content::ClusterStreamingStats& cs = assets.clusterStreamer().stats(); cs.pages > 0)
            ACH_LOG_INFO("Player", "Cluster streaming {}: {} meshes, {} of {} pages resident, pool {:.0f} MiB of {:.0f} MiB, {} loaded / {} evicted, missing {}, {} dependency violations",
                settings.clusterStreaming ? "on" : "off", cs.meshes, cs.residentPages, cs.pages, cs.poolBytes / 1048576.0, cs.totalBytes / 1048576.0, cs.pagesLoaded, cs.pagesEvicted,
                cs.missingPages, cs.violations);
        if (const auto& rs = renderer.stats(); rs.impostors || rs.impostorsWaiting > 0)
            ACH_LOG_INFO("Player", "Impostors: {} objects, {} drawn, {} (object, shadow page) pairs, {} not baked", rs.impostorObjects, rs.impostorsDrawn, rs.impostorShadowPairs, rs.impostorsWaiting);
        {
            const auto& rs = renderer.stats();
            const auto& ds = drsController.stats();
            ACH_LOG_INFO("Player", "Upscaler: {} (scale {:.0f}% [{}x{}], reactive {}) | Dynamic resolution: {}{}",
                !settings.taa ? "off" : (rs.enhancedUpscaler ? "" : "legacy"),
                rs.activeRenderScale * 100.0f, rs.renderWidth, rs.renderHeight,
                rs.reactiveMaskActive ? "on" : "off",
                ds.active ? "on" : "off",
                ds.active ? std::format(" (target {:.1f} ms, filtered span {:.2f} ms, range {:.0f}..{:.0f}%, adj {})",
                    ds.targetMs, ds.filteredSpanMs, ds.minScaleSeen * 100.0f, ds.maxScaleSeen * 100.0f, ds.adjustments) : std::string());
        }
        if (const game::StreamStats& ls = session.stream().stats(); ls.parts > 0)
            ACH_LOG_INFO("Player", "Levels in pieces: {} of {} here, {} topmost entities, {} pictures | {} came, {} went, {} at once | {:.2f} ms last, {:.2f} ms most", ls.here, ls.parts, ls.entities, ls.pictures, ls.arrived, ls.left, ls.atOnce, ls.ms, ls.mostMs);
        if (frameIdx > 120)
        {
            std::string parts_;
            for (u32 i = 0; i < stepsOfLongest.count; ++i) if (stepsOfLongest.all[i].second >= 0.1f) parts_ += std::format("{} {} {:.1f}", parts_.empty() ? ":" : ",", stepsOfLongest.all[i].first, stepsOfLongest.all[i].second);
            ACH_LOG_INFO("Player", "After the first 120 frames: longest {:.2f} ms (frame {}), {} over 20 ms{}", longestFrame, longestAt, framesOver20, parts_);
        }
        if (stepFrames > 0)
        {
            std::string parts_;
            for (const auto& [name, ms] : stepSums) if (ms / stepFrames >= 0.02) parts_ += std::format("{} {} {:.2f}", parts_.empty() ? ":" : ",", name, ms / stepFrames);
            ACH_LOG_INFO("Player", "CPU on average: work {:.3f} ms{}", stepsWork / stepFrames, parts_);
        }
        ACH_LOG_INFO("Player", "Summary: {} frames in {:.2f} s = {:.1f} FPS avg | {} entities | GPU {:.3f} ms (average graphics busy {:.3f} ms, frame span {:.3f} ms) | D3D12 validation errors: {}",
            frameIdx, secs, frameIdx / (std::max)(secs, 1e-3), scene.entityCount(),
            device.profiler().queueTimeMs(QueueType::Graphics), gpuBusySum / n, gpuSpanSum / n,
            device.pollDebugMessages() + Logger::instance().getErrorCount());
        return closed();
    }
    catch (const std::exception& e)
    {
        ACH_LOG_CRIT("Player", "Unhandled exception: {}", e.what());
        if (const auto report = reportCrash(std::string("an exception: ") + e.what()); !report.empty())
        {
            ACH_LOG_WARN("Player", "A report is in {}", report.string());
            if (maxFrames == 0) MessageBoxW(nullptr, std::format(L"The game had to end because of a fault.\n\nA report is in\n{}\n\nIt is only on this computer. Nothing was sent.", report.wstring()).c_str(), L"Acheron Game", MB_OK | MB_ICONERROR);
        }
        return 1;
    }
}
