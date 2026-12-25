#include <Acheron/World/Scene.h>
#include <Acheron/World/Levels.h>
#include <Acheron/World/Navigation.h>
#include <Acheron/Mind/Mind.h>
#include <Acheron/Entity/EntityClass.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <cstdio>
#include <random>

namespace acheron::world
{
    using namespace reflect;

    namespace
    {
        std::string uuidToString(u64 v) { return reflect::uuidText(v); }
        u64 uuidFromString(const std::string& s) { return reflect::uuidOf(s); }
    }

    // =================================================================================
    // Built-in component registration
    // =================================================================================
    void registerBuiltinComponents()
    {
        static bool done = false;
        if (done) return;
        done = true;

        TypeBuilder<TransformComponent>("Transform", "Transform")
            .field("position", &TransformComponent::position, "Position").speed(0.05f)
            .field("rotation", &TransformComponent::rotation, "Rotation")
            .field("scale", &TransformComponent::scale, "Scale").speed(0.01f)
            .component(false);

        TypeBuilder<MeshRendererComponent>("MeshRenderer", "Mesh Renderer")
            .field("mesh", &MeshRendererComponent::mesh, "Mesh").asset(AssetKind::Mesh)
            .field("material", &MeshRendererComponent::material, "Material").asset(AssetKind::Material)
            .field("castShadows", &MeshRendererComponent::castShadows, "Cast Shadows")
            .field("visible", &MeshRendererComponent::visible, "Visible")
            .field("impostor", &MeshRendererComponent::impostor, "Impostor").tooltip("T10.6: past the swap distance an octahedral impostor (baked by the editor) stands in for the mesh. Needs a uniform scale; moving objects keep their mesh.")
            .field("impostorDetail", &MeshRendererComponent::impostorDetail, "Impostor Detail").range(0.25f, 4.0f).speed(0.01f).tooltip("Scales the distance where the mesh hands over to its impostor. 1 = where an atlas texel covers a render pixel.")
            .component();

        TypeBuilder<LightComponent>("Light", "Light")
            .field("type", &LightComponent::type, "Type").enumNames({ "Directional", "Point", "Spot", "Rectangle", "Disk" })
            .field("color", &LightComponent::color, "Color").color()
            .field("intensity", &LightComponent::intensity, "Intensity").range(0.0f, 200000.0f).speed(0.1f)
            .field("range", &LightComponent::range, "Range").range(0.1f, 1000.0f)
            .field("innerCone", &LightComponent::innerConeDegrees, "Inner Cone").range(0.0f, 89.0f)
            .field("outerCone", &LightComponent::outerConeDegrees, "Outer Cone").range(0.0f, 89.0f)
            .field("width", &LightComponent::width, "Width").range(0.01f, 100.0f).speed(0.02f).tooltip("Rectangle / disk lights: size along the local x axis, in metres (times the scale)")
            .field("height", &LightComponent::height, "Height").range(0.01f, 100.0f).speed(0.02f).tooltip("Rectangle / disk lights: size along the local y axis, in metres (times the scale)")
            .field("twoSided", &LightComponent::twoSided, "Two Sided").tooltip("Rectangle / disk lights: shine from both faces")
            .field("castShadows", &LightComponent::castShadows, "Cast Shadows").tooltip("Directional lights render cascaded shadow maps")
            .field("pattern", &LightComponent::pattern, "Pattern").asset(AssetKind::Texture).tooltip("Point and spot lights throw this picture: a window, leaves, a film. Spot: across its cone, upright as the entity. Point: all around, as a map of the world is. In fog too")
            .field("wholePicture", &LightComponent::wholePicture, "Whole Picture").tooltip("Spot: a square beam up to the picture's edges instead of a round cone, as a projector or a window has")
            .field("patternScale", &LightComponent::patternScale, "Pattern Repeats").range(0.05f, 32.0f).speed(0.01f)
            .field("patternRight", &LightComponent::patternRight, "Pattern Moves Right (1/s)").range(-10.0f, 10.0f).speed(0.002f).tooltip("Pictures a second, for water and leaves")
            .field("patternUp", &LightComponent::patternUp, "Pattern Moves Up (1/s)").range(-10.0f, 10.0f).speed(0.002f)
            .field("patternBlur", &LightComponent::patternBlur, "Pattern Blur").range(0.0f, 1.0f).speed(0.005f)
            .field("profile", &LightComponent::profile, "Measured Profile").asset(AssetKind::Texture).tooltip("An .ies file: how bright a real lamp is in each direction. Straight down in the file is where the light points. Intensity is its brightest direction; the name shows what was measured, in candela")
            .field("life", &LightComponent::life, "Changes").enumNames({ "Steady", "Flame", "Pulse", "Faulty Tube", "Own Curve" }).tooltip("Brightness over time, without a script")
            .field("lifeAmount", &LightComponent::lifeAmount, "Changes By").range(0.0f, 1.0f).speed(0.005f)
            .field("lifeSpeed", &LightComponent::lifeSpeed, "Changes How Fast").range(0.0f, 50.0f).speed(0.01f)
            .field("lifeCurve", &LightComponent::lifeCurve, "Own Curve").tooltip("Seconds and brightness, in turn: 0 1, 0.5 0.2, 1 1. At its end it begins again")
            .field("together", &LightComponent::together, "Changes Together").tooltip("All lights with this change at the same moment; off: each on its own")
            .field("sway", &LightComponent::sway, "Flame Moves (m)").range(0.0f, 1.0f).speed(0.002f).tooltip("The light moves about its place and its shadows with it. They have to be drawn anew in every frame")
            .component();

        TypeBuilder<ScreenComponent>("Screen", "Screen")
            .field("shows", &ScreenComponent::shows, "Shows").enumNames({ "Camera", "Film", "Other Screen" })
            .field("on", &ScreenComponent::on, "On").tooltip("Off: the mesh has its own material again")
            .field("name", &ScreenComponent::name, "Name").tooltip("With a name its picture can be used everywhere as the texture live://Name: in menus, in materials, as the pattern of a lamp (a projector). Without a mesh the entity is only such a source.")
            .field("camera", &ScreenComponent::camera, "Camera").tooltip("Shows: Camera. Whatever has a Camera; its Primary may be off. None: the one of this entity")
            .field("width", &ScreenComponent::width, "Width (px)").range(8.0f, 4096.0f).speed(2.0f)
            .field("height", &ScreenComponent::height, "Height (px)").range(8.0f, 4096.0f).speed(2.0f)
            .field("perSecond", &ScreenComponent::perSecond, "Pictures a Second").range(0.0f, 240.0f).speed(0.2f).tooltip("0 = one each frame. Each one costs a view of its own; with several screens they take turns")
            .field("plain", &ScreenComponent::plain, "Plain").tooltip("Cheaper: without clouds, fog, soft shade in corners and distant shadows. Enough for a room.")
            .field("film", &ScreenComponent::film, "Film").tooltip("Shows: Film. A file of the project such as Content/Films/News.mp4 (H.264 always works). Its sound comes from the screen.")
            .field("playing", &ScreenComponent::playing, "Playing").tooltip("Off and on again: the film begins again")
            .field("loop", &ScreenComponent::loop, "Again and Again")
            .field("volume", &ScreenComponent::volume, "Volume").range(0.0f, 2.0f).speed(0.01f)
            .field("other", &ScreenComponent::other, "Other Screen").tooltip("Shows: Other Screen. Its name: many screens with one picture cost no more than one")
            .field("brightness", &ScreenComponent::brightness, "Brightness").range(0.0f, 1000.0f).speed(0.02f).tooltip("What white sends out. In daylight a screen needs more")
            .field("roughness", &ScreenComponent::roughness, "Glass Roughness").range(0.02f, 1.0f).speed(0.005f)
            .field("reach", &ScreenComponent::reach, "Seen Within (m)").range(0.5f, 10000.0f).speed(0.2f).tooltip("From further away it keeps the last picture of its camera")
            .component();

        TypeBuilder<CameraComponent>("Camera", "Camera")
            .field("fov", &CameraComponent::fovDegrees, "Field of View").range(10.0f, 150.0f)
            .field("near", &CameraComponent::nearPlane, "Near Plane").range(0.001f, 10.0f).speed(0.005f)
            .field("primary", &CameraComponent::primary, "Primary").tooltip("Used as the game view in Play mode")
            .field("priority", &CameraComponent::priority, "Priority").range(0.0f, 100.0f).tooltip("Above 0 the game is seen through this camera; the highest wins. Classes switch it, like CameraZone.")
            .field("player", &CameraComponent::player, "For Player").range(0.0f, 4.0f).tooltip("With several players: only this one looks through it. 0 = all.")
            .field("flat", &CameraComponent::flat, "Flat").tooltip("No perspective, as in drawn 2D: things keep their size however far they are.")
            .field("flatHeight", &CameraComponent::flatHeight, "Flat: Height Seen (m)").range(0.1f, 1000.0f).speed(0.05f)
            .field("blendSeconds", &CameraComponent::blendSeconds, "Blend (s)").range(0.0f, 10.0f).speed(0.02f).tooltip("How long the view takes to get to this camera and back; 0 = a cut")
            .field("dofEnabled", &CameraComponent::dofEnabled, "Depth of Field").tooltip("T14.4: physical thin-lens bokeh depth of field (off by default)")
            .field("dofFocusDistance", &CameraComponent::dofFocusDistance, "Focus Distance (m)").range(0.1f, 500.0f).speed(0.1f).tooltip("Distance to the plane in sharpest focus (metres)")
            .field("dofFStop", &CameraComponent::dofFStop, "Aperture (f-stop)").range(1.0f, 22.0f).speed(0.05f).tooltip("Lower f-stop gives shallower depth of field and larger bokeh discs")
            .field("dofFocalLengthMm", &CameraComponent::dofFocalLengthMm, "Focal Length (mm)").range(12.0f, 300.0f).speed(0.5f).tooltip("Physical lens focal length in millimetres")
            .field("dofSensorHeightMm", &CameraComponent::dofSensorHeightMm, "Sensor Height (mm)").range(8.0f, 70.0f).speed(0.1f).tooltip("Vertical sensor size in millimetres (24 mm = 35mm full-frame)")
            .field("dofBladeCount", &CameraComponent::dofBladeCount, "Aperture Blades").range(0.0f, 12.0f).speed(0.1f).tooltip("Diaphragm blade count: 0 = circular, 6 = hexagonal bokeh")
            .field("dofBladeRotation", &CameraComponent::dofBladeRotation, "Blade Rotation (deg)").range(0.0f, 360.0f).speed(1.0f)
            .field("dofCinematic", &CameraComponent::dofCinematic, "Cinematic DoF").tooltip("Higher-quality 61-tap cutscene gather with wider maximum bokeh radius")
            .field("dofAnamorphic", &CameraComponent::dofAnamorphic, "Anamorphic Squeeze").range(1.0f, 2.0f).speed(0.01f).tooltip("Horizontal optical squeeze (1 = spherical, 1.33..2.0 = vertical oval bokeh)")
            .field("dofCatsEye", &CameraComponent::dofCatsEye, "Cat's-Eye Vignetting").range(0.0f, 1.0f).speed(0.01f).tooltip("Optical entrance-pupil clipping of bokeh discs near screen corners")
            .field("dofFocusEntity", &CameraComponent::dofFocusEntity, "Focus Entity").tooltip("Optional entity name to track automatically as the focus distance")
            .component();

        TypeBuilder<CameraShakeComponent>("CameraShake", "Camera Shake")
            .field("trauma", &CameraShakeComponent::trauma, "Trauma").range(0.0f, 1.0f).speed(0.02f)
                .tooltip("T16.3: current shake energy [0..1]; decays linearly and drives rotation/offset quadratically (trauma^2)")
            .field("decayRate", &CameraShakeComponent::decayRate, "Decay Rate (1/s)").range(0.05f, 10.0f).speed(0.05f)
            .field("maxPitchDeg", &CameraShakeComponent::maxPitchDeg, "Max Pitch (deg)").range(0.0f, 15.0f).speed(0.05f)
            .field("maxYawDeg", &CameraShakeComponent::maxYawDeg, "Max Yaw (deg)").range(0.0f, 15.0f).speed(0.05f)
            .field("maxRollDeg", &CameraShakeComponent::maxRollDeg, "Max Roll (deg)").range(0.0f, 20.0f).speed(0.05f)
            .field("maxOffset", &CameraShakeComponent::maxOffset, "Max Offset (m)").range(0.0f, 2.0f).speed(0.01f)
            .field("frequency", &CameraShakeComponent::frequency, "Frequency (Hz)").range(0.5f, 60.0f).speed(0.5f)
            .field("seed", &CameraShakeComponent::seed, "Seed").speed(1.0f)
            .field("vibration", &CameraShakeComponent::vibration, "Vibration").range(0.0f, 1.0f).speed(0.02f).tooltip("How much of the shaking gamepads feel. 0: nothing.")
            .field("enabled", &CameraShakeComponent::enabled, "Enabled")
            .component();

        TypeBuilder<OceanComponent>("Ocean", "Ocean")
            .field("seaLevel", &OceanComponent::seaLevel, "Sea Level (m)").speed(0.1f)
            .field("wind", &OceanComponent::wind, "Wind (m/s)").range(0.f, 30.f)
            .field("heading", &OceanComponent::heading, "Wind from +X toward +Z (deg)").range(-180.f, 180.f)
            .field("choppiness", &OceanComponent::choppiness, "Choppiness").range(0.f, 2.f).speed(0.01f)
            .field("swell", &OceanComponent::swell, "Swell tile (m)").range(100.f, 512.f)
            .field("waves", &OceanComponent::waves, "Wave tile (m)").range(20.f, 100.f)
            .field("absorption", &OceanComponent::absorption, "Absorption RGB (1/m)").range(0.f, 4.f).speed(0.001f)
            .field("crestGlow", &OceanComponent::crestGlow, "Crest Glow").range(0.f, 5.f)
            .field("ripples", &OceanComponent::ripples, "Ripple tile (m)").range(2.f, 20.f)
            .component();

        TypeBuilder<EnvironmentComponent>("Environment", "Environment")
            .field("skyZenith", &EnvironmentComponent::skyZenith, "Sky Zenith").color()
            .field("skyHorizon", &EnvironmentComponent::skyHorizon, "Sky Horizon").color()
            .field("ground", &EnvironmentComponent::ground, "Ground").color()
            .field("ambient", &EnvironmentComponent::ambientIntensity, "Ambient Intensity").range(0.0f, 10.0f).speed(0.01f)
            .field("exposure", &EnvironmentComponent::exposureEV, "Exposure (EV)").range(-10.0f, 10.0f).speed(0.02f)
            .field("localShadows", &EnvironmentComponent::localShadows, "Lift Dark Regions").range(0.0f, 1.0f).speed(0.005f)
            .field("localHighlights", &EnvironmentComponent::localHighlights, "Lower Bright Regions").range(0.0f, 1.0f).speed(0.005f)
            .field("fogColor", &EnvironmentComponent::fogColor, "Fog Color").color()
            .field("fogDensity", &EnvironmentComponent::fogDensity, "Fog Density").range(0.0f, 0.2f).speed(0.0002f)
            .field("shadowDistance", &EnvironmentComponent::shadowDistance, "Shadow Distance").range(5.0f, 2000.0f)
            .field("physicalSky", &EnvironmentComponent::physicalSky, "Physical Sky")
            .field("skyLight", &EnvironmentComponent::skyLightIntensity, "Sky Light Intensity").range(0.0f, 8.0f).speed(0.01f)
            .field("rayleigh", &EnvironmentComponent::rayleighScale, "Air Density (Rayleigh)").range(0.0f, 8.0f).speed(0.01f)
            .field("mie", &EnvironmentComponent::mieScale, "Haze (Mie)").range(0.0f, 20.0f).speed(0.02f)
            .field("mieG", &EnvironmentComponent::mieAnisotropy, "Haze Anisotropy").range(0.0f, 0.95f).speed(0.005f)
            .field("sunDisk", &EnvironmentComponent::sunDiskDegrees, "Sun Disk Size (deg)").range(0.0f, 5.0f).speed(0.01f)
            .field("volumetricFog", &EnvironmentComponent::volumetricFog, "Volumetric Fog")
            .field("fogDensityV", &EnvironmentComponent::heightFogDensity, "Height Fog Density").range(0.0f, 0.5f).speed(0.0005f)
            .field("fogFalloff", &EnvironmentComponent::heightFogFalloff, "Height Fog Falloff").range(0.001f, 2.0f).speed(0.001f)
            .field("fogBase", &EnvironmentComponent::heightFogBase, "Height Fog Base").range(-1000.0f, 5000.0f).speed(0.1f)
            .field("fogAlbedo", &EnvironmentComponent::fogAlbedo, "Fog Albedo").color()
            .field("fogG", &EnvironmentComponent::fogAnisotropy, "Fog Anisotropy").range(-0.9f, 0.95f).speed(0.005f)
            .field("fogNoise", &EnvironmentComponent::fogNoise, "Fog Noise").range(0.0f, 1.0f).speed(0.005f)
            .field("fogRange", &EnvironmentComponent::volumetricRange, "Volumetric Range").range(16.0f, 512.0f).speed(0.5f)
            .field("godRayDensity", &EnvironmentComponent::godRayDensity, "God Ray Density").range(0.0f, 0.1f).speed(0.0002f)
                .tooltip("Mist (1/m) that shows shafts of sunlight between shadows, at any height. Air that is lit all along stays clear. 0 = none")
            .field("godRayRange", &EnvironmentComponent::godRayRange, "God Ray Range").range(5.0f, 200.0f).speed(0.5f)
            .field("clouds", &EnvironmentComponent::volumetricClouds, "Volumetric Clouds").tooltip("Raymarched cloud layer (needs Physical Sky)")
            .field("cloudCoverage", &EnvironmentComponent::cloudCoverage, "Cloud Coverage").range(0.0f, 1.0f).speed(0.005f)
            .field("cloudType", &EnvironmentComponent::cloudType, "Cloud Type").range(0.0f, 1.0f).speed(0.005f)
                .tooltip("0 stratus, 0.5 cumulus, 1 towering cumulus")
            .field("cloudDensity", &EnvironmentComponent::cloudDensity, "Cloud Density").range(0.001f, 0.2f).speed(0.0005f)
            .field("cloudBase", &EnvironmentComponent::cloudBase, "Cloud Base (m)").range(200.0f, 8000.0f).speed(10.0f)
            .field("cloudThickness", &EnvironmentComponent::cloudThickness, "Cloud Thickness (m)").range(200.0f, 8000.0f).speed(10.0f)
            .field("cloudDetail", &EnvironmentComponent::cloudDetail, "Cloud Detail Erosion").range(0.0f, 1.0f).speed(0.005f)
            .field("cloudWind", &EnvironmentComponent::cloudWindSpeed, "Cloud Wind (m/s)").range(0.0f, 100.0f).speed(0.1f)
            .field("cloudHeading", &EnvironmentComponent::cloudWindHeading, "Cloud Wind Heading (deg)").range(-360.0f, 360.0f).speed(0.5f)
            .field("cloudShadow", &EnvironmentComponent::cloudShadowStrength, "Cloud Shadow Strength").range(0.0f, 1.0f).speed(0.005f)
            .field("cloudAmbient", &EnvironmentComponent::cloudAmbient, "Cloud Ambient").range(0.0f, 4.0f).speed(0.01f)
            .field("cirrusCoverage", &EnvironmentComponent::cirrusCoverage, "Cirrus Coverage").range(0.0f, 1.0f).speed(0.005f).tooltip("High ice clouds (~9 km) behind the low ones: 0 = none, 0.4 = some feathers, 1 = a milky sheet")
            .field("cirrusWind", &EnvironmentComponent::cirrusWind, "Cirrus Wind (m/s)").range(0.0f, 100.0f).speed(0.1f)
            .field("timeOfDayEnabled", &EnvironmentComponent::timeOfDayEnabled, "Time of Day").tooltip("Astronomical sun from time, latitude and day of year (overrides the directional light's rotation)")
            .field("timeOfDay", &EnvironmentComponent::timeOfDay, "Time (h)").range(0.0f, 24.0f).speed(0.01f)
            .field("dayLengthMinutes", &EnvironmentComponent::dayLengthMinutes, "Day Length (min)").range(0.1f, 1440.0f).speed(0.1f)
            .field("latitude", &EnvironmentComponent::latitude, "Latitude (deg)").range(-90.0f, 90.0f).speed(0.1f)
            .field("dayOfYear", &EnvironmentComponent::dayOfYear, "Day of Year").range(1.0f, 365.0f).speed(1.0f)
            .field("moonBrightness", &EnvironmentComponent::moonBrightness, "Moon Brightness").range(0.0f, 20.0f).speed(0.01f)
            .field("nightSkyGlow", &EnvironmentComponent::nightSkyGlow, "Night Sky Glow").range(0.0f, 20.0f).speed(0.01f)
            .field("colorGradePreset", &EnvironmentComponent::colorGradePreset, "Grade Preset")
                .enumNames({ "Neutral", "Warm Sunset", "Cold Storm", "Custom" })
                .tooltip("T14.5: live color-grading look preset (Neutral bypasses the 32^3 3D LUT completely)")
            .field("tonemapCurve", &EnvironmentComponent::tonemapCurve, "Tone Curve")
                .enumNames({ "ACES", "Filmic" })
                .tooltip("T14.5: ACES Fitted (default) or tunable hue-preserving inset Filmic curve")
            .field("filmicContrast", &EnvironmentComponent::filmicContrast, "Filmic Contrast").range(0.7f, 2.2f).speed(0.01f)
            .field("filmicShoulder", &EnvironmentComponent::filmicShoulder, "Filmic Shoulder").range(0.5f, 2.0f).speed(0.01f)
            .field("filmicHighlightDesat", &EnvironmentComponent::filmicHighlightDesat, "Filmic Highlight Desat").range(0.0f, 1.0f).speed(0.01f)
            .field("gradeTemperature", &EnvironmentComponent::gradeTemperature, "Temperature").range(-1.0f, 1.0f).speed(0.01f)
            .field("gradeTint", &EnvironmentComponent::gradeTint, "Tint").range(-1.0f, 1.0f).speed(0.01f)
            .field("gradeSaturation", &EnvironmentComponent::gradeSaturation, "Saturation").range(0.0f, 2.0f).speed(0.01f)
            .field("gradeContrast", &EnvironmentComponent::gradeContrast, "Contrast").range(0.25f, 2.5f).speed(0.01f)
            .field("gradeLift", &EnvironmentComponent::gradeLift, "Lift (Shadows)").range(-0.5f, 0.5f).speed(0.005f)
            .field("gradeGamma", &EnvironmentComponent::gradeGamma, "Gamma (Midtones)").range(0.2f, 3.0f).speed(0.01f)
            .field("gradeGain", &EnvironmentComponent::gradeGain, "Gain (Highlights)").range(0.0f, 4.0f).speed(0.01f)
            .field("gradeCurveBlack", &EnvironmentComponent::gradeCurveBlack, "Curve Black (0.00)").range(0.0f, 1.0f).speed(0.005f)
            .field("gradeCurveShadow", &EnvironmentComponent::gradeCurveShadow, "Curve Shadow (0.25)").range(0.0f, 1.0f).speed(0.005f)
            .field("gradeCurveMid", &EnvironmentComponent::gradeCurveMid, "Curve Mid (0.50)").range(0.0f, 1.0f).speed(0.005f)
            .field("gradeCurveHighlight", &EnvironmentComponent::gradeCurveHighlight, "Curve Highlight (0.75)").range(0.0f, 1.0f).speed(0.005f)
            .field("gradeCurveWhite", &EnvironmentComponent::gradeCurveWhite, "Curve White (1.00)").range(0.0f, 1.0f).speed(0.005f)
            .field("physicalExposure", &EnvironmentComponent::physicalExposure, "Physical Exposure")
                .tooltip("T14.5: EV100 = log2(N^2 / t * 100 / ISO) replaces auto exposure; shares f-stop with Camera DoF and shutter with Motion Blur")
            .field("cameraApertureFStop", &EnvironmentComponent::cameraApertureFStop, "Aperture (f-stop)").range(1.0f, 22.0f).speed(0.05f)
                .tooltip("Fallback f-stop when no primary Camera component is present")
            .field("cameraShutterSpeed", &EnvironmentComponent::cameraShutterSpeed, "Shutter (1/s)").range(1.0f, 4000.0f).speed(2.0f)
                .tooltip("Reciprocal shutter duration (120 = 1/120 s = 180 deg at 60 fps)")
            .field("cameraIso", &EnvironmentComponent::cameraIso, "ISO").range(50.0f, 25600.0f).speed(10.0f)
            .field("physicalExposureCalibrationEV", &EnvironmentComponent::physicalExposureCalibrationEV, "Calibration Offset (EV)").range(-16.0f, 24.0f).speed(0.05f)
                .tooltip("Calibration offset mapping non-physical scene light units to physical EV100 (default +10 EV)")
            .field("lensFlareIntensity", &EnvironmentComponent::lensFlareIntensity, "Lens Flare").range(0.0f, 2.0f).speed(0.01f)
                .tooltip("Screen-space bloom ghosts + chromatic halo (0 = off, zero passes)")
            .field("lensFlareThreshold", &EnvironmentComponent::lensFlareThreshold, "Flare Threshold").range(0.1f, 10.0f).speed(0.05f)
            .field("lensFlareDispersal", &EnvironmentComponent::lensFlareDispersal, "Flare Dispersal").range(0.05f, 1.0f).speed(0.01f)
            .field("lensFlareHaloRadius", &EnvironmentComponent::lensFlareHaloRadius, "Flare Halo Radius").range(0.15f, 0.75f).speed(0.01f)
            .field("chromaticAberration", &EnvironmentComponent::chromaticAberration, "Chromatic Aberration").range(0.0f, 1.0f).speed(0.01f)
            .field("vignetteIntensity", &EnvironmentComponent::vignetteIntensity, "Vignette").range(0.0f, 1.0f).speed(0.01f)
            .field("vignetteSmoothness", &EnvironmentComponent::vignetteSmoothness, "Vignette Smoothness").range(0.1f, 1.0f).speed(0.01f)
            .field("filmGrainIntensity", &EnvironmentComponent::filmGrainIntensity, "Film Grain").range(0.0f, 1.0f).speed(0.01f)
            .field("weatherEnabled", &EnvironmentComponent::weatherEnabled, "Weather Enabled")
                .tooltip("T7.7: drive clouds, fog, sun intensity, wind, wetness and rain from Weather State (off = use authored fields)")
            .field("weatherState", &EnvironmentComponent::weatherState, "Weather State")
                .enumNames({ "Clear", "Cloudy", "Overcast", "Rain", "Storm" })
                .tooltip("T7.7: target weather state blended smoothly over Transition Seconds")
            .field("weatherTransitionSeconds", &EnvironmentComponent::weatherTransitionSeconds, "Weather Transition (s)").range(0.5f, 120.0f).speed(0.25f)
                .tooltip("Seconds to transition across the full Clear -> Storm range, or to the Weather Kind")
            .field("weatherKind", &EnvironmentComponent::weatherKind, "Weather Kind").asset(AssetKind::Weather)
                .tooltip("A kind of weather made in this project, instead of Weather State: snow, ash, sandstorm, fog ... Content/Weather has some to start from.")
            .field("weatherVolume", &EnvironmentComponent::weatherVolume, "Weather Volume").range(0.0f, 2.0f).speed(0.01f)
                .tooltip("Of rain, wind and thunder while the game runs. 0 = the weather makes no sound.")
            .component();

        TypeBuilder<WeatherCycleComponent>("WeatherCycle", "Weather Cycle")
            .field("kinds", &WeatherCycleComponent::kinds, "Kinds").asset(AssetKind::Weather).tooltip("One after the other while the game runs, in an order that changes. Each comes once in every round; one that is in the list twice comes twice.")
            .field("minutes", &WeatherCycleComponent::minutes, "Minutes of Each").range(0.05f, 600.0f).speed(0.05f)
            .field("enabled", &WeatherCycleComponent::enabled, "Enabled")
            .component();

        TypeBuilder<FogVolumeComponent>("FogVolume", "Fog Volume")
            .field("shape", &FogVolumeComponent::shape, "Shape").enumNames({ "Box", "Sphere" })
            .field("extents", &FogVolumeComponent::extents, "Half Extents (m)").speed(0.05f).tooltip("Half size, times the entity scale")
            .field("density", &FogVolumeComponent::density, "Density (1/m)").range(0.0f, 2.0f).speed(0.002f)
            .field("albedo", &FogVolumeComponent::albedo, "Albedo").color()
            .field("falloff", &FogVolumeComponent::falloff, "Edge Falloff").range(0.0f, 1.0f).speed(0.005f).tooltip("Share of the half size over which density fades out")
            .field("noiseScale", &FogVolumeComponent::noiseScale, "Noise Scale (m)").range(0.0f, 100.0f).speed(0.05f).tooltip("Metres per noise feature (0 = uniform)")
            .field("noiseAmount", &FogVolumeComponent::noiseAmount, "Noise Amount").range(0.0f, 1.0f).speed(0.005f)
            .field("enabled", &FogVolumeComponent::enabled, "Enabled")
            .component();

        TypeBuilder<RotatorComponent>("Rotator", "Rotator (Behaviour)")
            .field("axis", &RotatorComponent::axis, "Axis").speed(0.01f)
            .field("speed", &RotatorComponent::degreesPerSecond, "Degrees / Second").range(-1440.0f, 1440.0f)
            .component();

        TypeBuilder<OscillatorComponent>("Oscillator", "Oscillator (Behaviour)")
            .field("amplitude", &OscillatorComponent::amplitude, "Amplitude").speed(0.01f)
            .field("frequency", &OscillatorComponent::frequencyHz, "Frequency (Hz)").range(0.0f, 20.0f).speed(0.01f)
            .field("phase", &OscillatorComponent::phase, "Phase").speed(0.01f)
            .component();

        TypeBuilder<SkinnedMeshComponent>("SkinnedMesh", "Skinned Mesh (Anim Graph + IK)")
            .field("skeleton", &SkinnedMeshComponent::skeleton, "Skeleton").asset(AssetKind::Skeleton)
            .field("clip", &SkinnedMeshComponent::clip, "Clip Override").asset(AssetKind::AnimClip)
            .field("animGraph", &SkinnedMeshComponent::animGraph, "Anim Graph").asset(AssetKind::AnimGraph)
                .tooltip("T22.4: .achanimgraph asset driving states, blend spaces, layers, and transitions when Use Anim Graph is enabled.")
            .field("useAnimGraph", &SkinnedMeshComponent::useAnimGraph, "Use Anim Graph")
            .field("speed", &SkinnedMeshComponent::speedParam, "Blend Speed").range(0.0f, 1.5f).speed(0.01f)
            .field("direction", &SkinnedMeshComponent::directionParam, "Blend Direction").range(-1.0f, 1.0f).speed(0.01f)
            .field("wave", &SkinnedMeshComponent::waveParam, "Wave Trigger").range(0.0f, 1.0f).speed(0.02f)
            .field("playRate", &SkinnedMeshComponent::playRate, "Play Rate").range(0.0f, 4.0f).speed(0.02f)
            .field("playing", &SkinnedMeshComponent::playing, "Playing")
            .field("ikEnabled", &SkinnedMeshComponent::ikEnabled, "IK Enabled")
            .field("ikSolver", &SkinnedMeshComponent::ikSolver, "IK Solver").enumNames({ "Two-Bone", "FABRIK" })
            .field("ikTarget", &SkinnedMeshComponent::ikTarget, "IK Target").speed(0.02f)
            .field("ikPole", &SkinnedMeshComponent::ikPole, "IK Pole").speed(0.02f)
            .field("ikWeight", &SkinnedMeshComponent::ikWeight, "IK Weight").range(0.0f, 1.0f).speed(0.01f)
            .field("ikTipBone", &SkinnedMeshComponent::ikTipBone, "IK Tip Bone")
            .field("ikChainLength", &SkinnedMeshComponent::ikChainLength, "FABRIK Chain").range(2.0f, 12.0f)
            .field("lookAtEnabled", &SkinnedMeshComponent::lookAtEnabled, "Look At")
                .tooltip("T13.6: chest, neck, head and eyes turn towards a place. Needs bones called Head, and if possible Chest, Neck, EyeL and EyeR.")
            .field("lookAtTarget", &SkinnedMeshComponent::lookAtTarget, "Look At Target").speed(0.02f)
                .tooltip("In the space of the entity.")
            .field("lookAtWeight", &SkinnedMeshComponent::lookAtWeight, "Look At Weight").range(0.0f, 1.0f).speed(0.01f)
            .field("inertialBlend", &SkinnedMeshComponent::inertialBlend, "Inertial Blend")
                .tooltip("T22.1: use Bollo GDC 2018 inertialization on animation state transitions instead of cross-fading (also gated by Settings > Inertial Blending).")
            .field("showSkeleton", &SkinnedMeshComponent::showSkeleton, "Show Skeleton")
            .component();

        TypeBuilder<LargeTerrainComponent>("LargeTerrain", "Large Terrain (Streamed)")
            .field("size", &LargeTerrainComponent::size, "Size").enumNames({ "2 km", "4 km", "8 km", "16 km" })
                .tooltip("T11.1: side length. Heights are 0.5 m apart at every size. Changes to the fields down to Snow Line take effect with the Generate button.")
            .field("seed", &LargeTerrainComponent::seed, "Seed").speed(1.0f)
            .field("maxHeight", &LargeTerrainComponent::maxHeight, "Max Height (m)").range(10.0f, 4000.0f).speed(5.0f)
            .field("featureSize", &LargeTerrainComponent::featureSize, "Mountain Spacing (m)").range(200.0f, 20000.0f).speed(20.0f)
            .field("erosion", &LargeTerrainComponent::erosion, "Erosion").range(0.0f, 3.0f).speed(0.01f)
                .tooltip("Strength of the hydraulic erosion that cuts valleys and river beds. 0 leaves the raw noise.")
            .field("detail", &LargeTerrainComponent::detail, "Fine Relief").range(0.0f, 3.0f).speed(0.01f)
            .field("snowLine", &LargeTerrainComponent::snowLine, "Snow Line (m)").range(1.0f, 10000.0f).speed(5.0f)
            .field("heightmap", &LargeTerrainComponent::heightmap, "Height Map")
                .tooltip("Optional: a square grey picture (16 bit PNG) or .r16 file, for example Content/Terrain/Valley.png. White is Max Height, the picture covers the whole terrain. Erosion and Fine Relief still work on it; 0 keeps it as it is.")
            .field("layerMap", &LargeTerrainComponent::layerMap, "Layer Map")
                .tooltip("Optional, with a height map: red = rock, green = dirt, blue = snow, the rest grass. Alpha: how much the picture decides, against slope and height.")
            .field("roughness", &LargeTerrainComponent::roughness, "Roughness").range(0.05f, 1.0f).speed(0.01f)
            .field("snowDepth", &LargeTerrainComponent::snowDepth, "Snow Depth (m)").range(0.0f, 0.5f).speed(0.005f)
                .tooltip("T11.6: near the camera, snow lies on the ground this deep. Feet, moving bodies and Grass Pushers press it down. 0 = flat.")
            .field("mudDepth", &LargeTerrainComponent::mudDepth, "Mud Depth (m)").range(0.0f, 0.5f).speed(0.005f)
                .tooltip("T11.6: the same for the dirt layer.")
            .field("trailLifetime", &LargeTerrainComponent::trailLifetime, "Trail Lifetime (s)").range(0.0f, 36000.0f).speed(5.0f)
                .tooltip("T11.6: time until a print has filled up again; with Snow Amount at 1 it goes ten times as fast. 0 = prints stay.")
            .field("castShadows", &LargeTerrainComponent::castShadows, "Cast Shadows")
            .field("sculptMode", &LargeTerrainComponent::sculptMode, "Sculpt / Paint Mode").tooltip("Hold LMB in viewport to sculpt or paint terrain")
            .field("brushMode", &LargeTerrainComponent::brushMode, "Brush Mode")
                .enumNames({ "Raise", "Lower", "Smooth", "Flatten", "Noise", "Paint Grass", "Paint Rock", "Paint Dirt", "Paint Snow", "Hole", "Fill Hole" })
                .tooltip("Hole: an entrance to a cave or a cellar. No ground there for eyes, shadows, feet, wheels, rays and ways; plants and grass stay away.")
            .field("brushRadius", &LargeTerrainComponent::brushRadius, "Brush Radius").range(1.0f, 150.0f).speed(0.2f)
            .field("brushStrength", &LargeTerrainComponent::brushStrength, "Brush Strength").range(0.1f, 60.0f).speed(0.1f)
            .component();

        TypeBuilder<RiverComponent>("River", "River")
            .field("width", &RiverComponent::width, "Width (m)").range(1,100)
            .field("depth", &RiverComponent::depth, "Depth (m)").range(0.1f,20)
            .field("speed", &RiverComponent::speed, "Speed (m/s)").range(0,10)
            .field("absorption", &RiverComponent::absorption, "Absorption RGB (1/m)").range(0.f, 4.f).speed(0.001f)
                .tooltip("T16.8: what a metre of water swallows of red, green and blue: more of it, and more even, for brown or murky water. "
                         "The first river colours all water of the scene; with an ocean, the ocean does.")
            .field("crestGlow", &RiverComponent::crestGlow, "Glow of Crests").range(0.f, 4.f).speed(0.01f).tooltip("Sunlight through waves, turquoise.").component();
        TypeBuilder<LakeComponent>("Lake", "Lake")
            .field("radius", &LakeComponent::radius, "Radius (m)").range(2,500)
            .field("level", &LakeComponent::level, "Level offset (m)")
            .field("depth", &LakeComponent::depth, "Depth (m)").range(0.1f,100).component();
        TypeBuilder<WaterObstacleComponent>("WaterObstacle", "Water Obstacle")
            .field("radius", &WaterObstacleComponent::radius, "World radius (m)").range(0.1f,30).component();

        TypeBuilder<RoadComponent>("Road", "Road (Large Terrain)")
            .field("surface", &RoadComponent::surface, "Surface").enumNames({ "Track", "Gravel", "Cobbles", "Asphalt" })
                .tooltip("T11.2: the road runs through this entity's children in order; a child's X scale widens it there. It is painted into the large terrain's virtual texture and does not change the ground's shape.")
            .field("width", &RoadComponent::width, "Width (m)").range(0.3f, 40.0f).speed(0.05f)
            .field("edge", &RoadComponent::edge, "Ragged Border (m)").range(0.02f, 4.0f).speed(0.01f)
            .field("opacity", &RoadComponent::opacity, "Opacity").range(0.0f, 1.0f).speed(0.01f)
            .field("closed", &RoadComponent::closed, "Closed Loop")
            .field("enabled", &RoadComponent::enabled, "Enabled")
            .component();

        TypeBuilder<BiomeSpeciesComponent>("BiomeSpecies", "Biome Species (Large Terrain)")
            .field("mesh", &BiomeSpeciesComponent::mesh, "Mesh").asset(AssetKind::Mesh)
            .field("material", &BiomeSpeciesComponent::material, "Material").asset(AssetKind::Material)
            .field("layer", &BiomeSpeciesComponent::layer, "Layer").enumNames({ "Large (Trees)", "Medium (Bushes, Rocks)", "Small (Ground Plants)" })
                .tooltip("T11.3: species of one layer share its places, so they never stand inside each other. A layer uses the smallest spacing of its species.")
            .field("spacing", &BiomeSpeciesComponent::spacing, "Spacing (m)").range(0.8f, 60.0f).speed(0.05f)
            .field("density", &BiomeSpeciesComponent::density, "Density").range(0.0f, 1.0f).speed(0.01f)
            .field("minScale", &BiomeSpeciesComponent::minScale, "Min Scale").range(0.05f, 10.0f).speed(0.01f)
            .field("maxScale", &BiomeSpeciesComponent::maxScale, "Max Scale").range(0.05f, 10.0f).speed(0.01f)
            .field("maxSlopeDegrees", &BiomeSpeciesComponent::maxSlopeDegrees, "Max Slope (deg)").range(0.0f, 90.0f).speed(0.2f)
            .field("minHeight", &BiomeSpeciesComponent::minHeight, "Min Height (m)").speed(1.0f)
            .field("maxHeight", &BiomeSpeciesComponent::maxHeight, "Max Height (m)").speed(1.0f)
            .field("minMoisture", &BiomeSpeciesComponent::minMoisture, "Min Moisture").range(0.0f, 1.0f).speed(0.01f)
            .field("maxMoisture", &BiomeSpeciesComponent::maxMoisture, "Max Moisture").range(0.0f, 1.0f).speed(0.01f)
            .field("grass", &BiomeSpeciesComponent::grass, "On Grass").range(0.0f, 1.0f).speed(0.01f)
            .field("rock", &BiomeSpeciesComponent::rock, "On Rock").range(0.0f, 1.0f).speed(0.01f)
            .field("dirt", &BiomeSpeciesComponent::dirt, "On Dirt").range(0.0f, 1.0f).speed(0.01f)
            .field("snow", &BiomeSpeciesComponent::snow, "On Snow").range(0.0f, 1.0f).speed(0.01f)
            .field("clusterSize", &BiomeSpeciesComponent::clusterSize, "Group Size (m)").range(4.0f, 1000.0f).speed(0.5f)
            .field("clustering", &BiomeSpeciesComponent::clustering, "Grouping").range(0.0f, 1.0f).speed(0.01f)
            .field("alignToNormal", &BiomeSpeciesComponent::alignToNormal, "Follow Slope").range(0.0f, 1.0f).speed(0.01f)
            .field("sink", &BiomeSpeciesComponent::sink, "Sink (m)").range(0.0f, 5.0f).speed(0.01f)
            .field("windStrength", &BiomeSpeciesComponent::windStrength, "Wind Strength").range(0.0f, 4.0f).speed(0.01f)
            .field("cullDistance", &BiomeSpeciesComponent::cullDistance, "Cull Distance (m)").range(10.0f, 20000.0f).speed(5.0f)
            .field("impostor", &BiomeSpeciesComponent::impostor, "Impostors").tooltip("Far ones are impostors. Off: meshes up to the cull distance, for ground plants that end nearby.")
            .field("impostorDetail", &BiomeSpeciesComponent::impostorDetail, "Impostor Detail").range(0.25f, 8.0f).speed(0.01f)
            .field("castShadows", &BiomeSpeciesComponent::castShadows, "Cast Shadows")
            .field("enabled", &BiomeSpeciesComponent::enabled, "Enabled")
            .field("inWater", &BiomeSpeciesComponent::inWater, "In Water").tooltip("T16.8: may stand in rivers and lakes, as boulders do. Off: they keep it away, as roads do.")
            .field("mesh2", &BiomeSpeciesComponent::mesh2, "Second Part").asset(AssetKind::Mesh).tooltip("Plants from other programs often have a mesh for the bark and one for the leaves. The first mesh is the one with the trunk.")
            .field("material2", &BiomeSpeciesComponent::material2, "Its Material").asset(AssetKind::Material)
            .field("mesh3", &BiomeSpeciesComponent::mesh3, "Third Part").asset(AssetKind::Mesh)
            .field("material3", &BiomeSpeciesComponent::material3, "Its Material").asset(AssetKind::Material)
            .field("mesh4", &BiomeSpeciesComponent::mesh4, "Fourth Part").asset(AssetKind::Mesh)
            .field("material4", &BiomeSpeciesComponent::material4, "Its Material").asset(AssetKind::Material)
            .field("tree", &BiomeSpeciesComponent::tree, "Bends Like a Tree").tooltip("The trunk bends in the gusts and the leaves flutter. Off: it sways like grass. Trees made by the engine always bend like trees.")
            .component();

        TypeBuilder<BiomeClearingComponent>("BiomeClearing", "Biome Clearing")
            .field("radius", &BiomeClearingComponent::radius, "Radius (m)").range(0.5f, 500.0f).speed(0.1f)
                .tooltip("T11.3: no biome species grow this close to the entity.")
            .component();

        TypeBuilder<GroundTexturesComponent>("GroundTextures", "Ground Textures (Large Terrain)")
            .field("lushGrass", &GroundTexturesComponent::lushGrass, "Lush Grass").asset(AssetKind::Material)
            .field("dryGrass", &GroundTexturesComponent::dryGrass, "Dry Grass").asset(AssetKind::Material)
            .field("moss", &GroundTexturesComponent::moss, "Moss").asset(AssetKind::Material)
            .field("litter", &GroundTexturesComponent::litter, "Leaf Litter").asset(AssetKind::Material)
            .field("crackedRock", &GroundTexturesComponent::crackedRock, "Cracked Rock").asset(AssetKind::Material)
            .field("layeredRock", &GroundTexturesComponent::layeredRock, "Layered Rock").asset(AssetKind::Material)
            .field("scree", &GroundTexturesComponent::scree, "Scree").asset(AssetKind::Material)
            .field("lichenRock", &GroundTexturesComponent::lichenRock, "Rock with Lichen").asset(AssetKind::Material)
            .field("soil", &GroundTexturesComponent::soil, "Soil").asset(AssetKind::Material)
            .field("pebbles", &GroundTexturesComponent::pebbles, "Pebbles").asset(AssetKind::Material)
            .field("mud", &GroundTexturesComponent::mud, "Mud").asset(AssetKind::Material)
            .field("sand", &GroundTexturesComponent::sand, "Sand").asset(AssetKind::Material)
            .field("freshSnow", &GroundTexturesComponent::freshSnow, "Fresh Snow").asset(AssetKind::Material)
            .field("packedSnow", &GroundTexturesComponent::packedSnow, "Packed Snow").asset(AssetKind::Material)
            .field("ice", &GroundTexturesComponent::ice, "Ice").asset(AssetKind::Material)
            .field("dirtySnow", &GroundTexturesComponent::dirtySnow, "Snow with Grit").asset(AssetKind::Material)
            .field("track", &GroundTexturesComponent::track, "Road: Track").asset(AssetKind::Material)
            .field("gravel", &GroundTexturesComponent::gravel, "Road: Gravel").asset(AssetKind::Material)
            .field("cobbles", &GroundTexturesComponent::cobbles, "Road: Cobbles").asset(AssetKind::Material)
            .field("asphalt", &GroundTexturesComponent::asphalt, "Road: Asphalt").asset(AssetKind::Material)
            .field("enabled", &GroundTexturesComponent::enabled, "Enabled").tooltip("Materials whose textures cover the ground, repeated every 2 m. An empty layer is computed by the engine.")
            .component();

        TypeBuilder<GrassComponent>("Grass", "Grass (Large Terrain)")
            .field("material", &GrassComponent::material, "Material").asset(AssetKind::Material)
                .tooltip("T11.4: its shading model and translucency are used, not its textures.")
            .field("density", &GrassComponent::density, "Density").range(0.0f, 1.0f).speed(0.01f)
                .tooltip("Share of 800 blades per square metre.")
            .field("height", &GrassComponent::height, "Height (m)").range(0.05f, 3.0f).speed(0.01f)
            .field("width", &GrassComponent::width, "Blade Width (m)").range(0.001f, 0.2f).speed(0.001f)
            .field("bend", &GrassComponent::bend, "Droop").range(0.0f, 2.0f).speed(0.01f)
            .field("windStrength", &GrassComponent::windStrength, "Wind Strength").range(0.0f, 4.0f).speed(0.01f)
                .tooltip("Times the environment's cloud wind, which also gives the direction.")
            .field("fullDensityDistance", &GrassComponent::fullDensityDistance, "Full Density (m)").range(2.0f, 40.0f).speed(0.1f)
                .tooltip("Every blade is drawn up to here. Beyond it they thin out with the distance and widen.")
            .field("reach", &GrassComponent::reach, "Reach (m)").range(10.0f, 120.0f).speed(0.5f)
            .field("recoverSeconds", &GrassComponent::recoverSeconds, "Recovery (s)").range(0.05f, 60.0f).speed(0.05f)
            .field("roughness", &GrassComponent::roughness, "Roughness").range(0.05f, 1.0f).speed(0.01f)
            .field("tipColor", &GrassComponent::tipColor, "Tip Colour").color()
            .field("baseColor", &GrassComponent::baseColor, "Root Colour").color()
            .field("enabled", &GrassComponent::enabled, "Enabled")
            .component();

        TypeBuilder<GrassPusherComponent>("GrassPusher", "Grass Pusher")
            .field("radius", &GrassPusherComponent::radius, "Radius (m)").range(0.05f, 10.0f).speed(0.01f)
                .tooltip("T11.4: pushes grass aside. Characters and moving rigid bodies do so without it.")
            .component();

        TypeBuilder<FurComponent>("Fur", "Fur")
            .field("strands", &FurComponent::strands, "Strands (thousands)").range(1.0f, 4000.0f).speed(10.0f)
                .tooltip("T13.3: hair strands grown on the mesh of this entity. Changing the number grows them anew in the background.")
            .field("density", &FurComponent::density, "Density").range(0.01f, 1.0f).speed(0.01f)
                .tooltip("Share of the strands that are there.")
            .field("length", &FurComponent::length, "Length").range(0.05f, 4.0f).speed(0.01f)
            .field("width", &FurComponent::width, "Width (mm)").range(0.005f, 5.0f).speed(0.005f)
            .field("clump", &FurComponent::clump, "Tufts").range(0.0f, 1.5f).speed(0.01f)
                .tooltip("How far neighbouring strands lean together.")
            .field("gravity", &FurComponent::gravity, "Droop").range(0.0f, 3.0f).speed(0.01f)
            .field("curl", &FurComponent::curl, "Unruly Tips").range(0.0f, 1.5f).speed(0.01f)
            .field("windStrength", &FurComponent::windStrength, "Wind Strength").range(0.0f, 4.0f).speed(0.01f)
            .field("simulate", &FurComponent::simulate, "Simulate")
                .tooltip("T13.4: strands lag behind the body, swing back and blow in the wind. Off: they stand still on the skin.")
            .field("stiffness", &FurComponent::stiffness, "Stiffness").range(2.0f, 200.0f).speed(0.5f)
                .tooltip("How fast a strand of 3 cm swings back (per second). Longer strands are softer.")
            .field("damping", &FurComponent::damping, "Damping").range(0.02f, 2.0f).speed(0.01f)
                .tooltip("1: comes to rest without swinging over. Low: bounces.")
            .field("roughness", &FurComponent::roughness, "Roughness").range(0.12f, 1.0f).speed(0.01f)
                .tooltip("Low: tight, glossy highlights (wet or silky). High: dull.")
            .field("selfShadow", &FurComponent::selfShadow, "Self-Shadow").range(0.0f, 4.0f).speed(0.02f)
                .tooltip("How strongly fur dims the light that has to pass through it.")
            .field("tint", &FurComponent::tint, "Tint").color()
            .field("enabled", &FurComponent::enabled, "Enabled")
            .component();

        TypeBuilder<MorphComponent>("Morph", "Morph Targets")
            .field("weights", &MorphComponent::weights, "Weights").hidden()
            .field("enabled", &MorphComponent::enabled, "Enabled")
                .tooltip("T13.6: weights below and those of scripts (setMorph) are added to what the animation asks for. Off: only the animation.")
            .component();

        TypeBuilder<ClothComponent>("Cloth", "Cloth")
            .field("pinned", &ClothComponent::pinned, "Pinned Top").range(0.0f, 1.0f).speed(0.005f)
                .tooltip("T13.5: without paint this share of the mesh's height, from the top, keeps its place. The rest hangs from it.")
            .field("paint", &ClothComponent::paint, "Paint").hidden()
            .field("maxDistance", &ClothComponent::maxDistance, "Leash (m)").range(0.0f, 5.0f).speed(0.01f)
                .tooltip("How far half painted places may leave their pose, times their paint. Fully painted places are free.")
            .field("stretchStiffness", &ClothComponent::stretchStiffness, "Stretch Stiffness").range(0.0f, 1.0f).speed(0.01f)
            .field("bendStiffness", &ClothComponent::bendStiffness, "Bend Stiffness").range(0.0f, 1.0f).speed(0.01f)
                .tooltip("Low: silk with small folds. High: thick wool or leather.")
            .field("damping", &ClothComponent::damping, "Damping").range(0.0f, 20.0f).speed(0.05f)
            .field("airDrag", &ClothComponent::airDrag, "Air Drag").range(0.0f, 20.0f).speed(0.05f)
                .tooltip("How strongly air takes the cloth along: about 1 for heavy wool, 10 for silk. It also brakes the cloth.")
            .field("windStrength", &ClothComponent::windStrength, "Wind Strength").range(0.0f, 4.0f).speed(0.01f)
            .field("gravity", &ClothComponent::gravity, "Gravity").range(-1.0f, 4.0f).speed(0.01f)
            .field("thickness", &ClothComponent::thickness, "Thickness (mm)").range(0.0f, 50.0f).speed(0.1f)
                .tooltip("Moves front and back apart, for meshes that have both sides.")
            .field("margin", &ClothComponent::margin, "Body Margin (m)").range(0.0f, 0.5f).speed(0.002f)
                .tooltip("Space between the cloth and the bodies near it. Give fur its room here.")
            .field("friction", &ClothComponent::friction, "Friction").range(0.0f, 1.0f).speed(0.01f)
            .field("backstop", &ClothComponent::backstop, "Backstop (m)").range(-1.0f, 1.0f).speed(0.005f)
                .tooltip("How far the cloth may sink behind its pose. For tight clothes; below 0 there is no limit.")
            .field("steps", &ClothComponent::steps, "Steps per 1/60 s").range(2.0f, 32.0f).speed(1.0f)
                .tooltip("More steps: stiffer and calmer, and dearer.")
            .field("enabled", &ClothComponent::enabled, "Enabled")
            .field("garment", &ClothComponent::garment, "Garment Recipe").hidden()
            .field("stiffnessPaint", &ClothComponent::stiffnessPaint, "Stiffness Paint").hidden()
            .field("distancePaint", &ClothComponent::distancePaint, "Distance Paint").hidden()
            .field("layer", &ClothComponent::layer, "Layer").range(0.0f, 4.0f).speed(0.1f)
                .tooltip("T23.2: 0 = inner (shirt), 1 = mid (coat), 2 = outer (cape). Outer layers never pass through inner ones.")
            .field("layerGap", &ClothComponent::layerGap, "Layer Gap (m)").range(0.002f, 0.08f).speed(0.001f)
                .tooltip("Minimum clearance kept above inner cloth layers.")
            .field("lodDistance", &ClothComponent::lodDistance, "Far LOD Distance (m)").range(0.0f, 200.0f).speed(0.5f)
                .tooltip("Beyond this distance, cloth smoothly hands off to Dynamic Bones or plain animation. 0 = always cloth.")
            .field("lodTransition", &ClothComponent::lodTransition, "LOD Blend (s)").range(0.05f, 2.0f).speed(0.02f)
            .field("fallbackMode", &ClothComponent::fallbackMode, "Far Fallback").enumNames({ "Dynamic Bones", "Plain Animation" })
            .field("useProxy", &ClothComponent::useProxy, "Coarse Proxy")
                .tooltip("Automatically simulates a coarser proxy mesh when the garment has many vertices.")
            .field("proxyMaxParticles", &ClothComponent::proxyMaxParticles, "Proxy Particles").range(128.0f, 2048.0f).speed(16.0f)
            .component();

        TypeBuilder<FeetComponent>("Feet", "Feet On The Ground")  // T26.4
            .field("enabled", &FeetComponent::enabled, "Enabled").tooltip("The feet of the animation find the ground: stairs, slopes, rocks. For any skeleton with any number of legs.")
            .field("feet", &FeetComponent::feet, "Foot Bones").tooltip("None: they are found by the shape of the skeleton.")
            .field("up", &FeetComponent::up, "Reach Up (m)").range(0.0f, 20.0f).speed(0.01f)
            .field("down", &FeetComponent::down, "Reach Down (m)").range(0.0f, 20.0f).speed(0.01f)
            .field("lean", &FeetComponent::lean, "Body Leans Along").range(0.0f, 1.0f).speed(0.01f).tooltip("On three legs or more: how much the body follows the slope.")
            .field("tilt", &FeetComponent::tilt, "Feet Lie Flat").range(0.0f, 1.0f).speed(0.01f)
            .field("weight", &FeetComponent::weight, "Weight").range(0.0f, 1.0f).speed(0.01f)
            .field("distance", &FeetComponent::distance, "Up To (m)").range(1.0f, 1000.0f).speed(0.5f).tooltip("From the camera. Farther away the animation stays as it is.")
            .component();
        TypeBuilder<FaceComponent>("Face", "Face")  // T26.7
            .field("enabled", &FaceComponent::enabled, "Moves").tooltip("The mouth follows recorded voices and the lines of conversations; eyes blink, glance and look at who speaks. For meshes with named shapes (jawOpen, blink, viseme_aa ...) and for heads with bones in their faces.")
            .field("mood", &FaceComponent::mood, "Mood").enumNames({ "Neutral", "Happy", "Sad", "Angry", "Afraid", "Surprised", "Disgusted" })
            .field("moodStrength", &FaceComponent::moodStrength, "How Much").range(0.0f, 1.3f).speed(0.01f)
            .field("speech", &FaceComponent::speech, "Speaks How Clearly").range(0.0f, 1.5f).speed(0.01f).tooltip("How far the mouth goes while it speaks.")
            .field("withoutVoice", &FaceComponent::withoutVoice, "Speaks Without A Recording").tooltip("Lines of conversations that have no voice move the mouth by their letters.")
            .field("blinks", &FaceComponent::blinks, "Blinks A Minute").range(0.0f, 60.0f).speed(0.1f)
            .field("lively", &FaceComponent::lively, "Lively").range(0.0f, 2.0f).speed(0.01f).tooltip("Glances, and a head that is never quite still.")
            .field("looks", &FaceComponent::looks, "Looks At Who Speaks").tooltip("And at whom it speaks to. The eyes go first, the head follows.")
            .field("reach", &FaceComponent::reach, "Notices Up To (m)").range(0.0f, 100.0f).speed(0.1f)
            .field("at", &FaceComponent::at, "Looks At").tooltip("Always, whoever speaks. None: as it likes.")
            .field("distance", &FaceComponent::distance, "Up To (m From Camera)").range(1.0f, 500.0f).speed(0.5f).tooltip("Farther away the face rests.")
            .field("names", &FaceComponent::names, "Other Names").tooltip("For shapes and bones with names of their own: \"jawOpen = Mouth_A; blinkL = Lid_7\". Moves: jawOpen, mouthWide, mouthRound, lipsPress, lipIn, upperLipUp, lowerLipDown, smileL, smileR, frownL, frownR, sneerL, sneerR, cheekUpL, cheekUpR, tongueUp, blinkL, blinkR, eyeWideL, eyeWideR, squintL, squintR, browInnerUp, browOuterUpL, browOuterUpR, browDownL, browDownR, lookLeft, lookRight, lookUp, lookDown.")
            .component();
        TypeBuilder<AimComponent>("Aim", "Aim")
            .field("enabled", &AimComponent::enabled, "Aims").tooltip("The spine turns so that a bone, like the hand with a weapon, points at a place.")
            .field("at", &AimComponent::at, "At").tooltip("None: the point is a place in the world.")
            .field("point", &AimComponent::point, "Point (m)").speed(0.02f)
            .field("pointer", &AimComponent::pointer, "Pointing Bone").tooltip("Empty: the upper end of the spine.")
            .field("axis", &AimComponent::axis, "Points Along").speed(0.01f).tooltip("In the rest pose. (0, 0, 1) is ahead.")
            .field("bones", &AimComponent::bones, "Turning Bones").tooltip("None: the spine.")
            .field("sideways", &AimComponent::sideways, "Sideways (deg)").range(0.0f, 180.0f).speed(0.5f).tooltip("What is farther off is let go.")
            .field("up", &AimComponent::up, "Up And Down (deg)").range(0.0f, 90.0f).speed(0.5f)
            .field("speed", &AimComponent::speed, "Speed (deg/s)").range(1.0f, 7200.0f).speed(1.0f)
            .field("weight", &AimComponent::weight, "Weight").range(0.0f, 1.0f).speed(0.01f)
            .component();

        TypeBuilder<RagdollComponent>("Ragdoll", "Ragdoll")
            .field("enabled", &RagdollComponent::enabled, "Enabled")
                .tooltip("T23.4: the body gives way to blows, falls as things fall and stands up again. Scripts: pushBody, fallDown, standUp, isDown; messages cameToRest and stoodUp. Bodies and joints are in the Rig tab.")
            .field("mass", &RagdollComponent::mass, "Mass (kg)").range(0.0f, 100000.0f).speed(0.5f)
                .tooltip("0: as heavy as water of the size of its bodies.")
            .field("strength", &RagdollComponent::strength, "Strength (Hz)").range(0.5f, 12.0f).speed(0.05f)
                .tooltip("How fast it takes back what a blow did to its pose. Less: it sways longer and farther.")
            .field("muscles", &RagdollComponent::muscles, "Muscles").range(0.0f, 6.0f).speed(0.02f)
                .tooltip("What is left of the strength while it falls and lies. 0: limp.")
            .field("standFromBack", &RagdollComponent::standFromBack, "From Back").asset(AssetKind::AnimClip)
                .tooltip("A clip that begins on the back, head away from where it will look. None: it finds its own way.")
            .field("standFromFront", &RagdollComponent::standFromFront, "From Front").asset(AssetKind::AnimClip)
                .tooltip("A clip that begins on the belly, head to where it will look. None: it finds its own way.")
            .field("standSeconds", &RagdollComponent::standSeconds, "Rise Time (s)").range(0.3f, 10.0f).speed(0.02f)
                .tooltip("When it finds its own way.")
            .field("lying", &RagdollComponent::lying, "Lying").hidden()
            .component();
        TypeBuilder<DynamicBonesComponent>("DynamicBones", "Dynamic Bones")
            .field("groups", &DynamicBonesComponent::groups, "Groups").hidden()
            .field("enabled", &DynamicBonesComponent::enabled, "Enabled")
                .tooltip("T23.1: simulates bone chains (garments, tails, hair, straps) after the animated pose. Off: exact animated pose.")
            .field("previewInEdit", &DynamicBonesComponent::previewInEdit, "Preview in Edit Mode")
                .tooltip("Run dynamic bones live in edit mode without pressing Play.")
            .field("debugDraw", &DynamicBonesComponent::debugDraw, "Draw Chains & Colliders")
                .tooltip("Draw simulated bone chains, sideways ties, cone limits and body capsules in the viewport.")
            .field("lodNearDistance", &DynamicBonesComponent::lodNearDistance, "LOD Near (m)").range(1.0f, 200.0f).speed(0.5f)
                .tooltip("Full substeps within this distance from the camera.")
            .field("lodFarDistance", &DynamicBonesComponent::lodFarDistance, "LOD Far (m)").range(2.0f, 500.0f).speed(1.0f)
                .tooltip("Fades smoothly to the animated pose and sleeps beyond this distance.")
            .field("sleepSpeed", &DynamicBonesComponent::sleepSpeed, "Sleep Speed (m/s)").range(0.0f, 0.2f).speed(0.001f)
                .tooltip("Chains sleep when stationary below this speed to save CPU.")
            .field("teleportDistance", &DynamicBonesComponent::teleportDistance, "Teleport Reset (m)").range(0.25f, 20.0f).speed(0.05f)
                .tooltip("Root jumps larger than this reset chains to the animated pose instead of whipping.")
            .component();

        TypeBuilder<TerrainComponent>("Terrain", "Terrain (Heightfield)")
            .field("resolution", &TerrainComponent::resolution, "Resolution").range(17.0f, 257.0f).speed(1.0f)
            .field("worldSize", &TerrainComponent::worldSize, "World Size (m)").range(8.0f, 1000.0f).speed(0.5f)
            .field("maxHeight", &TerrainComponent::maxHeight, "Max Height (m)").range(0.5f, 200.0f).speed(0.1f)
            .field("chunksPerSide", &TerrainComponent::chunksPerSide, "Chunks / Side").range(1.0f, 8.0f).speed(0.2f)
            .field("seed", &TerrainComponent::seed, "Seed").speed(1.0f)
            .field("noiseFrequency", &TerrainComponent::noiseFrequency, "Noise Frequency").range(0.002f, 0.2f).speed(0.001f)
            .field("roughness", &TerrainComponent::roughness, "Roughness").range(0.05f, 1.0f).speed(0.01f)
            .field("sculptMode", &TerrainComponent::sculptMode, "Sculpt / Paint Mode").tooltip("Hold LMB in viewport to sculpt or paint terrain")
            .field("brushMode", &TerrainComponent::brushMode, "Brush Mode")
                .enumNames({ "Raise", "Lower", "Smooth", "Flatten", "Noise", "Paint Grass", "Paint Rock", "Paint Dirt", "Paint Snow" })
            .field("brushRadius", &TerrainComponent::brushRadius, "Brush Radius").range(0.5f, 40.0f).speed(0.1f)
            .field("brushStrength", &TerrainComponent::brushStrength, "Brush Strength").range(0.1f, 30.0f).speed(0.1f)
            .field("castShadows", &TerrainComponent::castShadows, "Cast Shadows")
            .field("megatexture", &TerrainComponent::megatexture, "Megatexture").enumNames({ "Off", "8192", "16384" })
                .tooltip("T10.7: one baked colour and normal map over the whole terrain instead of the live layer blend. Only the 64 KiB tiles in view are loaded. Bake it with the button below; painting shows the live layers again until the next bake.")
            .component();

        TypeBuilder<FoliageComponent>("Foliage", "Foliage (GPU Instanced)")
            .field("mesh", &FoliageComponent::mesh, "Mesh").asset(AssetKind::Mesh)
            .field("material", &FoliageComponent::material, "Material").asset(AssetKind::Material)
            .field("instanceCount", &FoliageComponent::instanceCount, "Count").range(1.0f, 65536.0f).speed(5.0f)
            .field("scatterRadius", &FoliageComponent::scatterRadius, "Scatter Radius").range(1.0f, 4000.0f).speed(0.5f)
            .field("minScale", &FoliageComponent::minScale, "Min Scale").range(0.05f, 10.0f).speed(0.02f)
            .field("maxScale", &FoliageComponent::maxScale, "Max Scale").range(0.05f, 10.0f).speed(0.02f)
            .field("maxSlope", &FoliageComponent::maxSlopeDegrees, "Max Slope (deg)").range(0.0f, 89.0f).speed(0.5f)
            .field("minHeight", &FoliageComponent::minHeight, "Min Height").speed(0.1f)
            .field("maxHeight", &FoliageComponent::maxHeight, "Max Height").speed(0.1f)
            .field("alignToNormal", &FoliageComponent::alignToNormal, "Align to Normal")
            .field("windStrength", &FoliageComponent::windStrength, "Wind Strength").range(0.0f, 3.0f).speed(0.02f)
            .field("cullDistance", &FoliageComponent::cullDistance, "Cull Distance").range(5.0f, 20000.0f).speed(1.0f)
            .field("seed", &FoliageComponent::seed, "Seed").speed(1.0f)
            .field("castShadows", &FoliageComponent::castShadows, "Cast Shadows")
            .field("impostor", &FoliageComponent::impostor, "Impostors").tooltip("T10.6: past the swap distance an octahedral impostor (baked by the editor) stands in for the mesh. For trees and rocks seen from afar; allows tens of thousands of instances.")
            .field("impostorDetail", &FoliageComponent::impostorDetail, "Impostor Detail").range(0.25f, 4.0f).speed(0.01f).tooltip("Scales the distance where the mesh hands over to its impostor. 1 = where an atlas texel covers a render pixel.")
            .field("painted", &FoliageComponent::painted, "Painted").tooltip("T25.3: the plants stand where the brush of the Build tab put them. Off: scattered by count and radius.")
            .field("places", &FoliageComponent::places, "Places").hidden()
            .field("trunkRadius", &FoliageComponent::trunkRadius, "Trunk Radius (m)").range(0.0f, 10.0f).speed(0.01f).tooltip("At size 1. More than 0: characters do not walk through them.")
            .field("trunkHeight", &FoliageComponent::trunkHeight, "Trunk Height (m)").range(0.1f, 50.0f).speed(0.05f)
            .field("spacing", &FoliageComponent::spacing, "Spacing (m)").range(0.05f, 200.0f).speed(0.01f).tooltip("Of the brush: the closest that two of them stand.")
            .component();

        TypeBuilder<DecalComponent>("Decal", "Deferred Decal")
            .field("baseColor", &DecalComponent::baseColor, "Base Color").color()
            .field("opacity", &DecalComponent::opacity, "Opacity").range(0.0f, 1.0f).speed(0.01f)
            .field("roughness", &DecalComponent::roughness, "Roughness").range(0.0f, 1.0f).speed(0.01f)
            .field("normalStrength", &DecalComponent::normalStrength, "Normal Strength").range(0.0f, 4.0f).speed(0.01f)
            .field("emissiveColor", &DecalComponent::emissiveColor, "Emissive Color").color()
            .field("emissiveIntensity", &DecalComponent::emissiveIntensity, "Emissive Intensity").range(0.0f, 100.0f).speed(0.1f)
            .field("blendMode", &DecalComponent::blendMode, "Blend Mode").enumNames({ "Alpha Blend", "Multiply" })
            .field("sortOrder", &DecalComponent::sortOrder, "Sort Order").range(-1000.0f, 1000.0f).speed(1.0f)
            .field("maxAngle", &DecalComponent::maxAngleDegrees, "Max Angle (deg)").range(0.0f, 89.0f).speed(0.5f)
            .field("edgeFade", &DecalComponent::edgeFade, "Edge Fade").range(0.0f, 1.0f).speed(0.01f)
            .field("affectDynamic", &DecalComponent::affectDynamic, "Affect Dynamic Objects")
            .field("bakeIntoTerrain", &DecalComponent::bakeIntoTerrain, "Bake Into Large Terrain")
                .tooltip("T11.2: while the decal stays still and does not glow it is part of the large terrain's virtual texture and costs nothing there. Other surfaces still get it live.")
            .field("enabled", &DecalComponent::enabled, "Enabled")
            .field("pattern", &DecalComponent::pattern, "Pattern").enumNames({ "Round", "Radial Cracks" })
                .tooltip("T16.3: Round splat (default) or Radial Cracks charred scorch crater with cooling glowing fissures")
            .component();
        TypeBuilder<EffectComponent>("Effect", "Effect")
            .field("effect", &EffectComponent::effect, "Effect").asset(AssetKind::Effect).tooltip("T25.5: a particle effect, made in the Effect tab.")
            .field("playing", &EffectComponent::playing, "Playing").tooltip("Off: nothing new appears, what is there ends its life.")
            .field("scale", &EffectComponent::scale, "Scale").range(0.01f, 100.0f).speed(0.01f)
            .field("rate", &EffectComponent::rate, "Amount").range(0.0f, 20.0f).speed(0.01f).tooltip("Times the particles that the effect makes.")
            .field("removeWhenDone", &EffectComponent::removeWhenDone, "Remove When Done").tooltip("While the game runs: the entity goes when an effect that plays once is over.")
            .field("values", &EffectComponent::values, "Values").hidden()
            .component();
        TypeBuilder<ParticleEmitterComponent>("ParticleEmitter", "GPU Particle Emitter")
            .field("maxParticles", &ParticleEmitterComponent::maxParticles, "Max Particles").range(64.0f, 65536.0f).speed(64.0f)
            .field("emissionRate", &ParticleEmitterComponent::emissionRate, "Rate / sec").range(0.0f, 10000.0f).speed(2.0f)
            .field("burstCount", &ParticleEmitterComponent::burstCount, "Trigger Burst").range(0.0f, 5000.0f).speed(5.0f)
            .field("lifetimeMin", &ParticleEmitterComponent::lifetimeMin, "Lifetime Min").range(0.05f, 30.0f).speed(0.05f)
            .field("lifetimeMax", &ParticleEmitterComponent::lifetimeMax, "Lifetime Max").range(0.05f, 30.0f).speed(0.05f)
            .field("speedMin", &ParticleEmitterComponent::speedMin, "Speed Min").range(0.0f, 100.0f).speed(0.05f)
            .field("speedMax", &ParticleEmitterComponent::speedMax, "Speed Max").range(0.0f, 100.0f).speed(0.05f)
            .field("spread", &ParticleEmitterComponent::spreadDegrees, "Spread (deg)").range(0.0f, 180.0f).speed(0.5f)
            .field("gravity", &ParticleEmitterComponent::gravity, "Gravity").speed(0.05f)
            .field("drag", &ParticleEmitterComponent::drag, "Drag").range(0.0f, 10.0f).speed(0.01f)
            .field("curlNoise", &ParticleEmitterComponent::curlNoiseStrength, "Curl Turbulence").range(0.0f, 20.0f).speed(0.05f)
            .field("sizeStart", &ParticleEmitterComponent::sizeStart, "Size Start").range(0.005f, 10.0f).speed(0.01f)
            .field("sizeEnd", &ParticleEmitterComponent::sizeEnd, "Size End").range(0.002f, 10.0f).speed(0.01f)
            .field("colorStart", &ParticleEmitterComponent::colorStart, "Color Start").color()
            .field("colorEnd", &ParticleEmitterComponent::colorEnd, "Color End").color()
            .field("emissive", &ParticleEmitterComponent::emissiveIntensity, "Emissive HDR").range(0.0f, 100.0f).speed(0.1f)
            .field("additive", &ParticleEmitterComponent::additive, "Additive Blend")
            .field("playing", &ParticleEmitterComponent::playing, "Playing")
            .field("shape", &ParticleEmitterComponent::shape, "Shape").enumNames({ "Point", "Sphere", "Box", "Cone" })
            .field("shapeRadius", &ParticleEmitterComponent::shapeRadius, "Shape Radius").range(0.01f, 50.0f).speed(0.05f)
            .field("lit", &ParticleEmitterComponent::lit, "Lit Particles")
                .tooltip("T14.1: non-additive particles receive sun (VSM/CSM), clustered lights with local shadows, DDGI ambient, forward scattering and self-shadow.")
            .field("phaseG", &ParticleEmitterComponent::phaseG, "Phase Anisotropy (g)").range(-0.8f, 0.9f).speed(0.02f)
                .tooltip("Henyey-Greenstein scattering anisotropy: positive = forward backlit glow (smoke/mist).")
            .field("selfShadow", &ParticleEmitterComponent::selfShadow, "Self-Shadow").range(0.0f, 4.0f).speed(0.05f)
                .tooltip("Optical-depth self-shadowing across the emitter bounds toward the sun (bright sunlit side, dark shadowed side).")
            .field("opacity", &ParticleEmitterComponent::opacity, "Opacity").range(0.0f, 1.0f).speed(0.02f)
            .field("injectFog", &ParticleEmitterComponent::injectFog, "Inject Into Fog")
                .tooltip("T14.1: splat smoke density or fire emission into the volumetric fog froxels without double counting.")
            .field("fogDensity", &ParticleEmitterComponent::fogDensity, "Fog Density / Emission").range(0.0f, 4.0f).speed(0.05f)
            .field("prewarmSeconds", &ParticleEmitterComponent::prewarmSeconds, "Prewarm (s)").range(0.0f, 20.0f).speed(0.1f)
            .field("ribbonMode", &ParticleEmitterComponent::ribbonMode, "Ribbon Mode").enumNames({ "None", "Emitter Strip", "Particle Trail" })
                .tooltip("T14.2: Emitter Strip draws a smooth arc-length ribbon behind a moving emitter (or sword edge); Particle Trail gives each particle its own trail.")
            .field("ribbonBladeLength", &ParticleEmitterComponent::ribbonBladeLength, "Ribbon Blade Length").range(0.0f, 10.0f).speed(0.05f)
                .tooltip("In Emitter Strip mode, length > 0 traces a two-point blade ribbon along local +Y; 0 draws a camera-facing strip.")
            .field("ribbonUvScale", &ParticleEmitterComponent::ribbonUvScale, "Ribbon UV Scale").range(0.05f, 10.0f).speed(0.05f)
                .tooltip("Texture repeats per metre of arc length along the ribbon without stretching when speed changes.")
            .field("ribbonSegmentLength", &ParticleEmitterComponent::ribbonSegmentLength, "Ribbon Substep (m)").range(0.01f, 1.0f).speed(0.01f)
                .tooltip("Target spacing for sub-frame arc interpolation so fast swings stay smooth at low FPS.")
            .field("collisionEnabled", &ParticleEmitterComponent::collisionEnabled, "Depth Collisions")
                .tooltip("T14.2: bounce particles off the previous frame's reversed-Z depth buffer with a thickness test (off-screen particles fall through).")
            .field("collisionBounce", &ParticleEmitterComponent::collisionBounce, "Bounce").range(0.0f, 1.0f).speed(0.02f)
            .field("collisionFriction", &ParticleEmitterComponent::collisionFriction, "Friction").range(0.0f, 1.0f).speed(0.02f)
            .field("collisionKillChance", &ParticleEmitterComponent::collisionKillChance, "Kill Chance").range(0.0f, 1.0f).speed(0.02f)
            .field("collisionThickness", &ParticleEmitterComponent::collisionThickness, "Thickness (m)").range(0.05f, 5.0f).speed(0.05f)
            .field("curlFrequency", &ParticleEmitterComponent::curlFrequency, "3D Curl Frequency").range(0.0f, 5.0f).speed(0.05f)
                .tooltip("T14.2: > 0 samples the 32^3 tiled divergence-free curl-noise volume at this spatial frequency; 0 keeps the legacy analytic curl.")
            .field("vortexStrength", &ParticleEmitterComponent::vortexStrength, "Vortex Strength").range(-50.0f, 50.0f).speed(0.1f)
                .tooltip("T14.2: tangential swirl acceleration around Vortex Axis.")
            .field("vortexPull", &ParticleEmitterComponent::vortexPull, "Vortex Pull").range(-50.0f, 50.0f).speed(0.1f)
                .tooltip("Inward radial pull toward the vortex axis.")
            .field("vortexAxis", &ParticleEmitterComponent::vortexAxis, "Vortex Axis").speed(0.05f)
            .field("vortexRadius", &ParticleEmitterComponent::vortexRadius, "Vortex Radius").range(0.1f, 100.0f).speed(0.1f)
            .field("vortexFalloff", &ParticleEmitterComponent::vortexFalloff, "Vortex Falloff").range(0.1f, 6.0f).speed(0.05f)
            .field("emitLights", &ParticleEmitterComponent::emitLights, "Emit Particle Lights")
                .tooltip("T14.2: GPU picks the brightest/nearest alive particles (up to 64 total, faded by rank) and appends them to clustered lights.")
            .field("lightRange", &ParticleEmitterComponent::lightRange, "Light Range").range(0.2f, 50.0f).speed(0.1f)
            .field("lightIntensity", &ParticleEmitterComponent::lightIntensity, "Light Intensity").range(0.0f, 50.0f).speed(0.1f)
            .field("eventTrigger", &ParticleEmitterComponent::eventTrigger, "Event Trigger").enumNames({ "None", "On Death", "On Collision", "Over Lifetime" })
                .tooltip("T14.2: append GPU spawn events to Event Target Entity via a fixed-capacity buffer.")
            .field("eventTargetEntity", &ParticleEmitterComponent::eventTargetEntity, "Event Target Entity")
            .field("eventSpawnCount", &ParticleEmitterComponent::eventSpawnCount, "Event Spawn Count").range(1.0f, 16.0f).speed(1.0f)
            .field("eventInterval", &ParticleEmitterComponent::eventInterval, "Event Interval (s)").range(0.02f, 5.0f).speed(0.02f)
            .field("eventInheritVelocity", &ParticleEmitterComponent::eventInheritVelocity, "Event Inherit Vel").range(0.0f, 2.0f).speed(0.05f)
            .field("flipbookCols", &ParticleEmitterComponent::flipbookCols, "Flipbook Cols").range(1.0f, 16.0f).speed(1.0f)
                .tooltip("T14.2: columns x rows > 1 enables flipbook animation (defaults to procedural 8x8 billowing smoke + motion vectors).")
            .field("flipbookRows", &ParticleEmitterComponent::flipbookRows, "Flipbook Rows").range(1.0f, 16.0f).speed(1.0f)
            .field("flipbookFps", &ParticleEmitterComponent::flipbookFps, "Flipbook FPS").range(0.0f, 120.0f).speed(1.0f)
                .tooltip("0 = play once over particle lifetime; > 0 = loop at this framerate.")
            .field("flipbookMotionScale", &ParticleEmitterComponent::flipbookMotionScale, "Motion Vector Blend").range(0.0f, 2.0f).speed(0.02f)
                .tooltip("Strength of motion-vector frame warping between adjacent flipbook frames (0 = linear crossfade).")
            .field("flipbookTexture", &ParticleEmitterComponent::flipbookTexture, "Flipbook Atlas").asset(AssetKind::Texture)
            .field("flipbookMotionTexture", &ParticleEmitterComponent::flipbookMotionTexture, "Flipbook Motion Vectors").asset(AssetKind::Texture)
            .field("mesh", &ParticleEmitterComponent::mesh, "Particle Mesh").asset(AssetKind::Mesh)
                .tooltip("T14.2: optional MeshAsset drawn via GPU ExecuteIndirect with per-particle transform, spin and unified lighting.")
            .field("material", &ParticleEmitterComponent::material, "Particle Material").asset(AssetKind::Material)
            .field("spinSpeed", &ParticleEmitterComponent::spinSpeed, "Mesh Spin (rad/s)").range(0.0f, 20.0f).speed(0.1f)
            .component();

        TypeBuilder<RigidBodyComponent>("RigidBody", "Rigid Body (Physics)")
            .field("bodyType", &RigidBodyComponent::bodyType, "Body Type").enumNames({ "Static", "Dynamic", "Kinematic" })
            .field("mass", &RigidBodyComponent::mass, "Mass (kg)").range(0.0f, 100000.0f).speed(0.1f)
                .tooltip("0 = from the size of its colliders and what they are made of (650 kg per cubic metre without a material).")
            .field("linearDamping", &RigidBodyComponent::linearDamping, "Linear Damping").range(0.0f, 10.0f).speed(0.01f)
            .field("angularDamping", &RigidBodyComponent::angularDamping, "Angular Damping").range(0.0f, 10.0f).speed(0.01f)
            .field("restitution", &RigidBodyComponent::restitution, "Restitution").range(0.0f, 1.0f).speed(0.01f)
            .field("friction", &RigidBodyComponent::friction, "Friction").range(0.0f, 2.0f).speed(0.01f)
            .field("useGravity", &RigidBodyComponent::useGravity, "Use Gravity")
            .field("freezeRotation", &RigidBodyComponent::freezeRotation, "Freeze Rotation")
            .field("plane", &RigidBodyComponent::plane, "Moves").enumNames({ "Freely", "Along X And Up", "Along Z And Up" }).tooltip("For games seen from the side: it stays in its plane and turns only in it.")
            .field("floats", &RigidBodyComponent::floats, "Floats").tooltip("Water carries it, as much as it is lighter than water. Something of 1 m3 swims below 1000 kg.")
            .field("waterDrag", &RigidBodyComponent::waterDrag, "Water Drag").range(0.0f, 20.0f).speed(0.02f).tooltip("How hard water slows it down, times what a thing of its shape has. A slim boat has less.")
            .field("massOffset", &RigidBodyComponent::massOffset, "Mass Offset").speed(0.01f).tooltip("Moves its middle of mass. Lower: it does not tip over.")
            .component();

        TypeBuilder<ColliderComponent>("Collider", "Collider (Physics)")
            .field("shape", &ColliderComponent::shape, "Shape").enumNames({ "Box", "Sphere", "Capsule", "Convex Hull", "Mesh" })
                .tooltip("Convex hull: the wrap around a mesh, for things that move. Mesh: every triangle, for things that stand still; a moving body uses the hull instead.")
            .field("halfExtents", &ColliderComponent::halfExtents, "Box Half Extents").speed(0.02f)
            .field("radius", &ColliderComponent::radius, "Radius").range(0.02f, 100.0f).speed(0.02f)
            .field("height", &ColliderComponent::height, "Capsule Height").range(0.05f, 100.0f).speed(0.02f)
            .field("offset", &ColliderComponent::offset, "Local Offset").speed(0.02f)
            .field("isTrigger", &ColliderComponent::isTrigger, "Is Trigger")
            .field("mesh", &ColliderComponent::mesh, "Hull / Mesh Of").asset(AssetKind::Mesh)
                .tooltip("The mesh of a convex hull or mesh collider. Empty: the mesh this entity is drawn with.")
            .field("layer", &ColliderComponent::layer, "Layer").choices("physics.layers").tooltip("Which layers meet is set in the Game panel, Physics.")
            .field("material", &ColliderComponent::material, "Material").choices("physics.materials").tooltip("What it is made of: friction, bounce, density. Empty: friction and restitution of the rigid body.")
            .field("fromAbove", &ColliderComponent::fromAbove, "Holds Only From Above").tooltip("A platform to jump through. Down and Jump together drop through it.")
            .component();

        TypeBuilder<JointComponent>("Joint", "Joint (Physics)")
            .field("kind", &JointComponent::kind, "Kind").enumNames({ "Fixed", "Hinge", "Slider", "Ball", "Distance (Spring / Rope)" })
                .tooltip("Holds the body of this entity to another one. The entity can be the body itself or a child of it that marks the place.")
            .field("other", &JointComponent::other, "Other Body").tooltip("Empty: the world. An entity without a rigid body holds like the world too, and can be moved. Distance goes to the middle of it.")
            .field("anchor", &JointComponent::anchor, "Place").speed(0.02f).tooltip("In the space of this entity.")
            .field("axis", &JointComponent::axis, "Axis").speed(0.02f).tooltip("Hinge: turns around it. Slider: moves along it. Ball: the bone, straight at the start.")
            .field("limited", &JointComponent::limited, "Limited")
            .field("low", &JointComponent::low, "Lowest").speed(0.5f).tooltip("Degrees of a hinge, metres of a slider, from where it is at the start.")
            .field("high", &JointComponent::high, "Highest").speed(0.5f).tooltip("Ball: how many degrees it swings away from its bone.")
            .field("spring", &JointComponent::spring, "Spring (Hz)").range(0.0f, 60.0f).speed(0.05f).tooltip("How often it would swing in a second, whatever the mass. 0 = no spring; for Distance: a rope.")
            .field("springDamping", &JointComponent::springDamping, "Spring Damping").range(0.0f, 10.0f).speed(0.02f).tooltip("0 swings on and on, 1 comes to rest without swinging over.")
            .field("target", &JointComponent::target, "Spring Rests At").speed(0.02f).tooltip("Degrees or metres. Distance: the length, 0 = as at the start.")
            .field("motor", &JointComponent::motor, "Motor")
            .field("motorSpeed", &JointComponent::motorSpeed, "Motor Speed").speed(0.5f).tooltip("Degrees or metres per second. 0 with a force: a brake.")
            .field("motorForce", &JointComponent::motorForce, "Motor Force").range(0.0f, 1e9f).speed(1.0f).tooltip("The most it can do: Nm for a hinge, N for a slider.")
            .field("breakForce", &JointComponent::breakForce, "Breaks At (N)").range(0.0f, 1e9f).speed(10.0f).tooltip("0 = never.")
            .field("collide", &JointComponent::collide, "Bodies Touch Each Other")
            .field("held", &JointComponent::held).hidden()
            .field("heldPoint", &JointComponent::heldPoint).hidden()
            .field("heldWorld", &JointComponent::heldWorld).hidden()
            .field("heldTurn", &JointComponent::heldTurn).hidden()
            .field("heldLength", &JointComponent::heldLength).hidden()
            .field("broken", &JointComponent::broken).hidden()
            .component();

        TypeBuilder<ForceZoneComponent>("ForceZone", "Force Zone (Physics)")
            .field("kind", &ForceZoneComponent::kind, "Kind").enumNames({ "Wind", "Pull", "Whirl" })
                .tooltip("Pushes what is inside the trigger collider of this entity. Wind: one way. Pull: to the middle. Whirl: around the direction.")
            .field("direction", &ForceZoneComponent::direction, "Direction").speed(0.02f)
            .field("strength", &ForceZoneComponent::strength, "Strength (m/s2)").speed(0.1f).tooltip("Gravity is 9.81. Below 0 it pushes the other way.")
            .field("falloff", &ForceZoneComponent::falloff, "Weaker To The Rim").range(0.0f, 1.0f).speed(0.01f)
            .field("drag", &ForceZoneComponent::drag, "Drag (1/s)").range(0.0f, 100.0f).speed(0.02f)
            .field("airSpeed", &ForceZoneComponent::airSpeed, "Air Speed (m/s)").range(-1.0f, 200.0f).speed(0.05f).tooltip("How fast plants, cloth, hair and effects feel it. Below 0: from the strength. 0: only bodies feel this zone.")
            .field("everyMass", &ForceZoneComponent::everyMass, "Same For Every Mass").tooltip("Off: the strength is a force in N, so light things fly farther.")
            .field("characters", &ForceZoneComponent::characters, "Characters Too")
            .field("enabled", &ForceZoneComponent::enabled, "Enabled")
            .component();

        // ---- T25.2 ----
        const std::vector<std::string> levers{ "None", "Throttle", "Brake", "Hand Brake", "Steer", "Pitch", "Roll" };
        TypeBuilder<VehicleComponent>("Vehicle", "Vehicle (Physics)")
            .field("player", &VehicleComponent::player, "Player Drives").tooltip("Move gives throttle and steering, Jump is the hand brake. Scripts use drive() instead.")
            .field("flies", &VehicleComponent::flies, "Player Flies").tooltip("Move is a stick: back lifts the nose, sideways rolls and steers. Sprint opens the throttle, Walk closes it.")
            .field("torque", &VehicleComponent::torque, "Engine Torque (Nm)").range(0.0f, 1e6f).speed(2.0f).tooltip("The most the engine has. It goes to the wheels with a share of power.")
            .field("idleRpm", &VehicleComponent::idleRpm, "Idle (rpm)").range(1.0f, 20000.0f).speed(10.0f)
            .field("maxRpm", &VehicleComponent::maxRpm, "Highest (rpm)").range(100.0f, 30000.0f).speed(20.0f)
            .field("gears", &VehicleComponent::gears, "Gears").range(1, 12)
            .field("firstGear", &VehicleComponent::firstGear, "First Gear").range(0.1f, 20.0f).speed(0.02f).tooltip("Turns of the engine for one of the shaft. Those between first and last are spaced evenly.")
            .field("topGear", &VehicleComponent::topGear, "Last Gear").range(0.1f, 20.0f).speed(0.02f)
            .field("finalDrive", &VehicleComponent::finalDrive, "Final Drive").range(0.1f, 50.0f).speed(0.02f)
            .field("shiftSeconds", &VehicleComponent::shiftSeconds, "Seconds To Shift").range(0.0f, 2.0f).speed(0.01f)
            .field("engineBrake", &VehicleComponent::engineBrake, "Engine Brake").range(0.0f, 1.0f).speed(0.01f)
            .field("differentialLock", &VehicleComponent::differentialLock, "Differential Lock").range(0.0f, 1.0f).speed(0.01f).tooltip("0: a wheel without grip gets all of the turning. 1: driven wheels turn alike.")
            .field("steerSeconds", &VehicleComponent::steerSeconds, "Seconds To Steer").range(0.0f, 5.0f).speed(0.01f)
            .field("calmSpeed", &VehicleComponent::calmSpeed, "Calm At (m/s)").range(1.0f, 1000.0f).speed(0.5f).tooltip("At this speed the wheels steer half as far.")
            .field("antiRoll", &VehicleComponent::antiRoll, "Anti-Roll").range(0.0f, 3.0f).speed(0.01f).tooltip("How much the two wheels of an axle hold each other in curves.")
            .field("airDrag", &VehicleComponent::airDrag, "Air Drag (m2)").range(0.0f, 100.0f).speed(0.01f).tooltip("Front area times drag coefficient: a car has about 0.7, a truck 6.")
            .field("gripControl", &VehicleComponent::gripControl, "Grip Control").tooltip("Neither throttle nor brake makes the wheels slide, and it turns no faster than it is steered. The hand brake still slides. Off: for drifting.")
            .field("throttle", &VehicleComponent::throttle).hidden()
            .field("brake", &VehicleComponent::brake).hidden()
            .field("handBrake", &VehicleComponent::handBrake).hidden()
            .field("steer", &VehicleComponent::steer).hidden()
            .field("pitch", &VehicleComponent::pitch).hidden()
            .field("roll", &VehicleComponent::roll).hidden()
            .field("rpm", &VehicleComponent::rpm).hidden()
            .field("speed", &VehicleComponent::speed).hidden()
            .field("steerNow", &VehicleComponent::steerNow).hidden()
            .field("gear", &VehicleComponent::gear).hidden()
            .field("wheelsDown", &VehicleComponent::wheelsDown).hidden()
            .field("slip", &VehicleComponent::slip).hidden()
            .field("wet", &VehicleComponent::wet).hidden()
            .component();

        TypeBuilder<WheelComponent>("Wheel", "Wheel (Physics)")
            .field("radius", &WheelComponent::radius, "Radius").range(0.02f, 10.0f).speed(0.01f)
                .tooltip("The entity is the middle of the wheel while the vehicle stands on level ground. It is below a rigid body, turns around the body's x axis, and needs no collider.")
            .field("travel", &WheelComponent::travel, "Travel (m)").range(0.0f, 3.0f).speed(0.01f).tooltip("From its highest to its lowest place.")
            .field("springHertz", &WheelComponent::springHertz, "Spring (Hz)").range(0.2f, 12.0f).speed(0.02f).tooltip("How often the body would swing in a second: 1 to 1.5 soft, 2 to 3 sporty. The mass does not matter.")
            .field("springDamping", &WheelComponent::springDamping, "Spring Damping").range(0.0f, 3.0f).speed(0.01f)
            .field("grip", &WheelComponent::grip, "Grip").range(0.0f, 5.0f).speed(0.01f).tooltip("1 = an ordinary tyre. What the ground is made of counts too.")
            .field("slideGrip", &WheelComponent::slideGrip, "Grip While Sliding").range(0.0f, 1.0f).speed(0.01f).tooltip("The share that is left. Near 1: drifts are easy to hold.")
            .field("steerDegrees", &WheelComponent::steerDegrees, "Steers (deg)").range(-90.0f, 90.0f).speed(0.5f).tooltip("At the end of the lever. Below 0: against it, for rear wheels.")
            .field("power", &WheelComponent::power, "Share Of Power").range(0.0f, 1.0f).speed(0.01f)
            .field("brakeTorque", &WheelComponent::brakeTorque, "Brake (Nm)").range(0.0f, 1e6f).speed(10.0f)
            .field("handBrakeTorque", &WheelComponent::handBrakeTorque, "Hand Brake (Nm)").range(0.0f, 1e6f).speed(10.0f)
            .field("mass", &WheelComponent::mass, "Mass (kg)").range(0.1f, 10000.0f).speed(0.2f).tooltip("How slowly it starts and stops turning. It adds nothing to the mass of the body.")
            .field("held", &WheelComponent::held).hidden()
            .field("hub", &WheelComponent::hub).hidden()
            .field("hubTurn", &WheelComponent::hubTurn).hidden()
            .field("turn", &WheelComponent::turn).hidden()
            .field("spin", &WheelComponent::spin).hidden()
            .field("lift", &WheelComponent::lift).hidden()
            .field("load", &WheelComponent::load).hidden()
            .field("slip", &WheelComponent::slip).hidden()
            .field("grounded", &WheelComponent::grounded).hidden()
            .component();

        TypeBuilder<WingComponent>("Wing", "Wing / Rudder / Keel (Physics)")
            .field("span", &WingComponent::span, "Span (m)").range(0.01f, 200.0f).speed(0.02f).tooltip("Along x of this entity; z points forwards, y is the side it lifts to. The body above it is pushed. Works in air and in water.")
            .field("chord", &WingComponent::chord, "Depth (m)").range(0.01f, 100.0f).speed(0.02f)
            .field("camber", &WingComponent::camber, "Camber (deg)").range(-15.0f, 15.0f).speed(0.05f).tooltip("Above 0 it lifts when it flies straight ahead.")
            .field("stallDegrees", &WingComponent::stallDegrees, "Stalls At (deg)").range(1.0f, 60.0f).speed(0.1f)
            .field("drag", &WingComponent::drag, "Drag").range(0.0f, 2.0f).speed(0.001f)
            .field("control", &WingComponent::control, "Lever").enumNames(levers)
            .field("controlDegrees", &WingComponent::controlDegrees, "Lever Turns It (deg)").range(-90.0f, 90.0f).speed(0.2f)
            .field("turnsMesh", &WingComponent::turnsMesh, "Entity Turns Too")
            .field("held", &WingComponent::held).hidden()
            .field("hubTurn", &WingComponent::hubTurn).hidden()
            .field("attack", &WingComponent::attack).hidden()
            .component();

        TypeBuilder<ThrusterComponent>("Thruster", "Thruster (Physics)")
            .field("direction", &ThrusterComponent::direction, "Pushes Towards").speed(0.02f).tooltip("In the space of this entity. It pushes the body above it, at its own place.")
            .field("force", &ThrusterComponent::force, "Force (N)").range(0.0f, 1e9f).speed(10.0f)
            .field("backwards", &ThrusterComponent::backwards, "Backwards").range(0.0f, 1.0f).speed(0.01f).tooltip("Share of its force with the lever below 0.")
            .field("topSpeed", &ThrusterComponent::topSpeed, "Nothing Left At (m/s)").range(0.0f, 10000.0f).speed(0.5f).tooltip("A propeller loses its force with speed. 0: always the same, like a rocket.")
            .field("seconds", &ThrusterComponent::seconds, "Seconds To Follow").range(0.0f, 20.0f).speed(0.02f)
            .field("control", &ThrusterComponent::control, "Lever").enumNames(levers).tooltip("None: always on.")
            .field("medium", &ThrusterComponent::medium, "Works").enumNames({ "Anywhere", "Only In The Air", "Only In Water" })
            .field("steerDegrees", &ThrusterComponent::steerDegrees, "Steers (deg)").range(-90.0f, 90.0f).speed(0.5f).tooltip("Turns with the steering, for a motor at the stern. Below 0: for one at the bow.")
            .field("meshTurns", &ThrusterComponent::meshTurns, "Entity Turns (1/s)").range(-100.0f, 100.0f).speed(0.1f).tooltip("At full lever, around its direction: a propeller.")
            .field("held", &ThrusterComponent::held).hidden()
            .field("hubTurn", &ThrusterComponent::hubTurn).hidden()
            .field("output", &ThrusterComponent::output).hidden()
            .component();

        // T25.3
        TypeBuilder<SplineComponent>("Spline", "Spline")
            .field("closed", &SplineComponent::closed, "Closed").tooltip("A smooth curve through its children with a Spline Point. Roads, fences and rails are children with a Spline Mesh; things move along it with a Spline Follower.")
            .field("color", &SplineComponent::color, "Color in the Editor").color()
            .component();
        TypeBuilder<SplinePointComponent>("SplinePoint", "Spline Point")
            .field("width", &SplinePointComponent::width, "Width").range(0.0f, 100.0f).speed(0.01f).tooltip("Times the width of the ribbons along the curve.")
            .field("roll", &SplinePointComponent::rollDegrees, "Lean (deg)").range(-180.0f, 180.0f).speed(0.5f)
            .field("corner", &SplinePointComponent::corner, "Sharp Corner")
            .component();
        TypeBuilder<SplineMeshComponent>("SplineMesh", "Spline Mesh")
            .field("fill", &SplineMeshComponent::fill, "Kind").enumNames({ "Ribbon (Road)", "Bent Mesh (Rail)", "Copies (Posts)" }).tooltip("Runs along the Spline of this entity or of the one above it. The material is that of the Mesh Renderer.")
            .field("mesh", &SplineMeshComponent::mesh, "Mesh").asset(AssetKind::Mesh).tooltip("Its Z axis runs along the curve. Not for ribbons.")
            .field("width", &SplineMeshComponent::width, "Width (m)").range(0.05f, 200.0f).speed(0.02f)
            .field("thickness", &SplineMeshComponent::thickness, "Thickness (m)").range(0.0f, 10.0f).speed(0.01f)
            .field("detail", &SplineMeshComponent::detail, "Detail (m)").range(0.1f, 20.0f).speed(0.02f).tooltip("Distance between the corners of a ribbon. Smaller follows the ground closer.")
            .field("tile", &SplineMeshComponent::tile, "Texture Size (m)").range(0.01f, 100.0f).speed(0.02f)
            .field("stretch", &SplineMeshComponent::stretch, "Texture as Wide as It")
            .field("spacing", &SplineMeshComponent::spacing, "Spacing (m)").range(0.0f, 1000.0f).speed(0.02f).tooltip("From piece to piece; it is adjusted so that they fit. 0 = as long as the mesh is.")
            .field("offset", &SplineMeshComponent::offset, "Right, Up, Ahead (m)").speed(0.01f)
            .field("turn", &SplineMeshComponent::turn, "Turn of the Mesh (deg)").speed(0.5f)
            .field("scale", &SplineMeshComponent::scale, "Scale").range(0.001f, 1000.0f).speed(0.01f).tooltip("Before the turn: right, up, along the curve.")
            .field("turnChance", &SplineMeshComponent::turnChance, "Random Turn (deg)").range(0.0f, 180.0f).speed(0.5f)
            .field("scaleChance", &SplineMeshComponent::scaleChance, "Random Size").range(0.0f, 0.9f).speed(0.005f)
            .field("upright", &SplineMeshComponent::upright, "Copies Stand Upright")
            .field("onGround", &SplineMeshComponent::onGround, "On the Ground").tooltip("Lies on the meshes and terrains below the curve.")
            .field("start", &SplineMeshComponent::start, "Left Out at the Start (m)").range(0.0f, 1e5f).speed(0.05f)
            .field("end", &SplineMeshComponent::end, "Left Out at the End (m)").range(0.0f, 1e5f).speed(0.05f)
            .field("seed", &SplineMeshComponent::seed, "Seed")
            .component();
        TypeBuilder<SplineFollowerComponent>("SplineFollower", "Spline Follower")
            .field("spline", &SplineFollowerComponent::spline, "Spline").tooltip("Moves this entity along it in Play mode: lifts, trains, cameras, guards.")
            .field("speed", &SplineFollowerComponent::speed, "Speed (m/s)").speed(0.02f)
            .field("distance", &SplineFollowerComponent::distance, "Distance (m)").speed(0.05f)
            .field("atEnd", &SplineFollowerComponent::atEnd, "At the End").enumNames({ "Stay", "From the Start Again", "Go Back" })
            .field("moving", &SplineFollowerComponent::moving, "Moving")
            .field("turns", &SplineFollowerComponent::turns, "Looks Ahead")
            .field("upright", &SplineFollowerComponent::upright, "Stays Upright")
            .field("offset", &SplineFollowerComponent::offset, "Right, Up, Ahead (m)").speed(0.01f)
            .field("back", &SplineFollowerComponent::back, "Back").hidden()
            .field("arrived", &SplineFollowerComponent::arrived, "Arrived").hidden()
            .component();
        TypeBuilder<BlockComponent>("Block", "Block")
            .field("shape", &BlockComponent::shape, "Shape").enumNames({ "Box, Wall, Floor", "Stairs", "Ramp", "Gable Roof", "Column" }).tooltip("A simple solid to lay out a level with. Pull its sides in the viewport. Children with a Block Opening cut doors, windows and stairwells.")
            .field("size", &BlockComponent::size, "Size (m)").range(0.01f, 10000.0f).speed(0.05f)
            .field("steps", &BlockComponent::steps, "Steps").range(0.0f, 200.0f).tooltip("Of stairs. 0 = 18 cm each.")
            .field("sides", &BlockComponent::sides, "Sides").range(3.0f, 96.0f).tooltip("Of a column.")
            .field("tile", &BlockComponent::tile, "Texture Size (m)").range(0.01f, 100.0f).speed(0.02f)
            .component();
        TypeBuilder<BlockOpeningComponent>("BlockOpening", "Block Opening")
            .field("width", &BlockOpeningComponent::width, "Width (m)").range(0.01f, 1000.0f).speed(0.02f).tooltip("Cuts a hole through the thin side of the Block above it. The entity stands in the middle of the lower edge.")
            .field("height", &BlockOpeningComponent::height, "Height (m)").range(0.01f, 1000.0f).speed(0.02f)
            .component();
        TypeBuilder<BreakableComponent>("Breakable", "Breakable")
            .field("pattern", &BreakableComponent::pattern, "Breaks Into").enumNames({ "Chunks", "Splinters", "Bricks" }).tooltip("The mesh is cut into pieces when the scene is loaded. Without a moving Rigid Body it stands where it is held and pieces break off; with one it falls apart.")
            .field("pieces", &BreakableComponent::pieces, "Pieces").range(2.0f, 512.0f)
            .field("rough", &BreakableComponent::rough, "Rough Faces").range(0.0f, 1.0f).speed(0.01f).tooltip("How uneven the new faces are.")
            .field("seed", &BreakableComponent::seed, "Seed").range(0.0f, 1000000.0f)
            .field("inside", &BreakableComponent::inside, "Inside").asset(reflect::AssetKind::Material).tooltip("Material of the new faces. Empty: that of the mesh.")
            .field("tile", &BreakableComponent::tile, "Texture Size (m)").range(0.01f, 100.0f).speed(0.02f).tooltip("On the new faces.")
            .field("strength", &BreakableComponent::strength, "Strength").range(0.01f, 1000000.0f).tooltip("Damage that knocks one piece off. Less than that leaves cracks: blows add up.")
            .field("fromImpact", &BreakableComponent::fromImpact, "From Impacts").range(0.0f, 1000.0f).speed(0.01f).tooltip("For each Ns: mass times speed of what hits it. 0 = only by scripts, weapons and explosions.")
            .field("carries", &BreakableComponent::carries, "Carries (m)").range(0.0f, 10000.0f).speed(0.1f).tooltip("How many metres of itself can hang on a place before it gives way. 0 = any: only what is cut off falls.")
            .field("hold", &BreakableComponent::hold, "Held").enumNames({ "Below", "Below and at the Sides", "All Around", "Above" }).tooltip("Where something without a moving Rigid Body is held.")
            .field("stays", &BreakableComponent::stays, "Pieces Stay (s)").range(0.0f, 100000.0f).tooltip("Then they shrink away. 0 = for good.")
            .field("sound", &BreakableComponent::sound, "Sound").asset(reflect::AssetKind::Audio)
            .field("effect", &BreakableComponent::effect, "Effect").asset(reflect::AssetKind::Class).tooltip("A class that is spawned where something comes off, such as Break Dust.")
            .field("groups", &BreakableComponent::groups, "Groups").hidden()
            .field("hitAt", &BreakableComponent::hitAt, "Hit At").hidden()
            .field("hitPush", &BreakableComponent::hitPush, "Hit Push").hidden()
            .component();
        TypeBuilder<EditorStateComponent>("EditorState", "Editor")
            .field("layer", &EditorStateComponent::layer, "Layer")
            .field("hidden", &EditorStateComponent::hidden, "Hidden").tooltip("Not drawn in the editor; it is there in Play mode and in the game.")
            .field("locked", &EditorStateComponent::locked, "Locked").tooltip("Cannot be picked in the viewport.")
            .field("group", &EditorStateComponent::group, "Group").tooltip("A click on something in it picks the group first, the next click what is in it.")
            .component();

        TypeBuilder<FollowCameraComponent>("FollowCamera", "Follow Camera")
            .field("distance", &FollowCameraComponent::distance, "Distance (m)").range(0.1f, 500.0f).speed(0.05f).tooltip("Follows the entity above it, behind and out of walls. The entity needs a Camera too.")
            .field("height", &FollowCameraComponent::height, "Looks At Height (m)").range(-50.0f, 50.0f).speed(0.02f)
            .field("pitchDegrees", &FollowCameraComponent::pitchDegrees, "From Above (deg)").range(-80.0f, 80.0f).speed(0.2f)
            .field("turnSeconds", &FollowCameraComponent::turnSeconds, "Seconds To Turn").range(0.0f, 10.0f).speed(0.01f)
            .field("moveSeconds", &FollowCameraComponent::moveSeconds, "Seconds To Follow").range(0.0f, 5.0f).speed(0.005f)
            .field("speedFov", &FollowCameraComponent::speedFov, "Wider When Fast (deg)").range(0.0f, 60.0f).speed(0.1f).tooltip("At 40 m/s.")
            .field("speedDistance", &FollowCameraComponent::speedDistance, "Farther When Fast").range(0.0f, 2.0f).speed(0.01f).tooltip("Share of the distance at 40 m/s.")
            .field("followPitch", &FollowCameraComponent::followPitch, "Follows Pitch").tooltip("For things that fly.")
            .field("mouse", &FollowCameraComponent::mouse, "Player Looks Around")
            .field("collide", &FollowCameraComponent::collide, "Stays Out Of Walls")
            .component();

        TypeBuilder<CameraRigComponent>("CameraRig", "Player Camera")
            .field("kind", &CameraRigComponent::kind, "View").enumNames({ "Third Person", "First Person", "Top Down", "Side View" }).tooltip("The camera of the player on this Character Controller. Two and more players with one share the screen.")
            .field("distance", &CameraRigComponent::distance, "Distance (m)").range(0.0f, 1000.0f).speed(0.05f)
            .field("height", &CameraRigComponent::height, "Looks At Height (m)").range(-50.0f, 50.0f).speed(0.02f).tooltip("Above the feet. In first person the height of the eyes.")
            .field("shoulder", &CameraRigComponent::shoulder, "To The Right (m)").range(-20.0f, 20.0f).speed(0.02f)
            .field("yawDegrees", &CameraRigComponent::yawDegrees, "Direction (deg)").range(-360.0f, 360.0f).speed(0.5f)
            .field("pitchDegrees", &CameraRigComponent::pitchDegrees, "Up Or Down (deg)").range(-89.0f, 89.0f).speed(0.2f)
            .field("lowestPitch", &CameraRigComponent::lowestPitch, "Lowest (deg)").range(-89.0f, 89.0f).speed(0.2f)
            .field("highestPitch", &CameraRigComponent::highestPitch, "Highest (deg)").range(-89.0f, 89.0f).speed(0.2f)
            .field("fovDegrees", &CameraRigComponent::fovDegrees, "Field of View").range(5.0f, 150.0f).speed(0.2f)
            .field("flat", &CameraRigComponent::flat, "Flat").tooltip("No perspective, as in drawn 2D.")
            .field("flatHeight", &CameraRigComponent::flatHeight, "Flat: Height Seen (m)").range(0.1f, 1000.0f).speed(0.05f)
            .field("looks", &CameraRigComponent::looks, "Player Looks Around").tooltip("Third and first person: mouse or right stick.")
            .field("zooms", &CameraRigComponent::zooms, "Player Zooms").tooltip("With the wheel.")
            .field("bodyFollows", &CameraRigComponent::bodyFollows, "Body Looks Along").tooltip("The body looks where the camera looks and walks sideways and backwards, as in shooters. Always so in first person.")
            .field("collides", &CameraRigComponent::collides, "Stays Out Of Walls")
            .field("lag", &CameraRigComponent::lag, "Seconds To Follow").range(0.0f, 5.0f).speed(0.005f)
            .field("lookAhead", &CameraRigComponent::lookAhead, "Looks Ahead (m)").range(0.0f, 100.0f).speed(0.02f).tooltip("At full speed.")
            .field("freeWidth", &CameraRigComponent::freeWidth, "Free Width (m)").range(0.0f, 100.0f).speed(0.02f).tooltip("Within this much of the middle the player moves without the camera.")
            .field("freeHeight", &CameraRigComponent::freeHeight, "Free Height (m)").range(0.0f, 100.0f).speed(0.02f)
            .field("limited", &CameraRigComponent::limited, "Limited").tooltip("The picture does not leave the box below.")
            .field("low", &CameraRigComponent::low, "Lowest Corner").speed(0.1f)
            .field("high", &CameraRigComponent::high, "Highest Corner").speed(0.1f)
            .field("everybody", &CameraRigComponent::everybody, "Everybody In One Picture").tooltip("On the first player: one picture that grows as the players part, instead of a shared screen.")
            .field("stacked", &CameraRigComponent::stacked, "One Above The Other").tooltip("On the first player: how two pictures share the screen.")
            .component();
        TypeBuilder<SpriteComponent>("Sprite", "Sprite")
            .field("sheet", &SpriteComponent::sheet, "Sheet").asset(AssetKind::Sprite).tooltip("Made in the Sprites tab.")
            .field("animation", &SpriteComponent::animation, "Animation")
            .field("frame", &SpriteComponent::frame, "Frame").range(0.0f, 65000.0f).tooltip("Shown while there is no animation.")
            .field("speed", &SpriteComponent::speed, "Speed").range(0.0f, 100.0f).speed(0.01f)
            .field("playing", &SpriteComponent::playing, "Playing")
            .field("byMotion", &SpriteComponent::byMotion, "Follows The Character").tooltip("Takes the animations Idle, Walk, Run, Jump, Fall and Swim of the sheet by what the character above it does, and turns with it.")
            .field("flip", &SpriteComponent::flip, "Mirrored")
            .field("facing", &SpriteComponent::facing, "Faces").enumNames({ "Its Own Way", "The Camera", "The Camera, Upright" })
            .field("color", &SpriteComponent::color, "Color").color()
            .field("glow", &SpriteComponent::glow, "Glow").range(0.0f, 25.0f).speed(0.05f)
            .field("time", &SpriteComponent::time, "Time").hidden()
            .component();
        TypeBuilder<TileMapComponent>("TileMap", "Tile Map")
            .field("sheet", &TileMapComponent::sheet, "Sheet").asset(AssetKind::Sprite).tooltip("Its frames are the tiles. Paint them in the Sprites tab.")
            .field("tiles", &TileMapComponent::tiles, "Tiles").hidden()
            .field("solid", &TileMapComponent::solid, "Solid").tooltip("Tiles are what the sheet says they are: ground, slope, platform. Off: a background.")
            .field("thickness", &TileMapComponent::thickness, "Thickness (m)").range(0.01f, 1000.0f).speed(0.02f).tooltip("How far the solid tiles reach through, for things that move freely.")
            .field("color", &TileMapComponent::color, "Color").color()
            .component();

        TypeBuilder<CharacterControllerComponent>("CharacterController", "Character Controller (Physics)")
            .field("radius", &CharacterControllerComponent::radius, "Capsule Radius").range(0.1f, 5.0f).speed(0.02f)
            .field("height", &CharacterControllerComponent::height, "Capsule Height").range(0.5f, 10.0f).speed(0.05f)
            .field("stepOffset", &CharacterControllerComponent::stepOffset, "Step Height").range(0.0f, 2.0f).speed(0.02f)
            .field("slopeLimit", &CharacterControllerComponent::slopeLimitDegrees, "Slope Limit (deg)").range(5.0f, 85.0f).speed(0.5f)
            .field("moveSpeed", &CharacterControllerComponent::moveSpeed, "Move Speed (m/s)").range(0.5f, 50.0f).speed(0.1f)
            .field("sprintMultiplier", &CharacterControllerComponent::sprintMultiplier, "Sprint Mult").range(1.0f, 5.0f).speed(0.05f)
            .field("jumpSpeed", &CharacterControllerComponent::jumpSpeed, "Jump Speed").range(0.0f, 30.0f).speed(0.1f)
            .field("gravity", &CharacterControllerComponent::gravity, "Gravity").range(-100.0f, 0.0f).speed(0.2f)
            .field("walkSpeed", &CharacterControllerComponent::walkSpeed, "Walk Speed with Ctrl (m/s)").range(0.0f, 10.0f).speed(0.05f)
            .field("swims", &CharacterControllerComponent::swims, "Swims").tooltip("In water up to its chest it swims. Off: it walks on the bottom.")
            .field("swimSpeed", &CharacterControllerComponent::swimSpeed, "Swim Speed (share)").range(0.05f, 3.0f).speed(0.01f)
            .field("player", &CharacterControllerComponent::player, "Player").range(0.0f, 15.0f).tooltip("Whose keys or pad it listens to: 0 is the first player. Up to four at one screen, more on several computers.")
            .field("plane", &CharacterControllerComponent::plane, "Moves").enumNames({ "Freely", "Along X And Up", "Along Z And Up" }).tooltip("For games seen from the side.")
            .field("swimming", &CharacterControllerComponent::swimming).hidden()
            .field("seated", &CharacterControllerComponent::seated).hidden()
            .field("acceleration", &CharacterControllerComponent::acceleration, "Acceleration (1/s)").range(1.0f, 40.0f).speed(0.1f)
            .field("turnSpeedDegrees", &CharacterControllerComponent::turnSpeedDegrees, "Turn Speed (deg/s, 0 = at once)").range(0.0f, 2000.0f).speed(5.0f)
            .field("enablePlayerInput", &CharacterControllerComponent::enablePlayerInput, "Player Input (WASD+Space)")
            .component();

        TypeBuilder<NavAgentComponent>("NavAgent", "Nav Agent (Navigation)")  // T24.1
            .field("speed", &NavAgentComponent::speed, "Speed (m/s)").range(0.1f, 20.0f).speed(0.05f)
            .field("radius", &NavAgentComponent::radius, "Radius (m)").range(0.1f, 2.0f).speed(0.02f)
                .tooltip("How much room it takes among other agents. How near it comes to walls is the same for all (0.4 m).")
            .field("acceleration", &NavAgentComponent::acceleration, "Acceleration (m/s2)").range(1.0f, 40.0f).speed(0.1f)
            .field("stopDistance", &NavAgentComponent::stopDistance, "Stops at (m)").range(0.05f, 20.0f).speed(0.02f)
                .tooltip("It has arrived when it is this near to its goal.")
            .field("goal", &NavAgentComponent::goal, "Goal").speed(0.05f)
            .field("state", &NavAgentComponent::state, "State").enumNames({ "Idle", "Moving", "Arrived", "Failed" })
                .tooltip("Moving: it walks to its goal. Scripts: moveTo(point), stopMoving(); the messages onArrived and onPathFailed tell how it ended.")
            .field("avoidance", &NavAgentComponent::avoidance, "Avoidance")
                .tooltip("Keeps out of the way of other agents, moving bodies and trees.")
            .component();
        TypeBuilder<FlyerComponent>("Flyer", "Flies Or Swims")  // T26.6
            .field("medium", &FlyerComponent::medium, "In").enumNames({ "Air", "Water" }).tooltip("With a Nav Agent: it finds its way through the air or below the surface, not over the ground. It must not have a Character Controller.")
            .field("turn", &FlyerComponent::turn, "Turns (deg/s)").range(5.0f, 1440.0f).speed(1.0f)
            .field("tilt", &FlyerComponent::tilt, "Leans (deg)").range(0.0f, 80.0f).speed(0.2f).tooltip("How far it leans into curves and points up and down.")
            .component();
        // T26.5
        TypeBuilder<UsePlaceComponent>("UsePlace", "Place To Use")
            .field("enabled", &UsePlaceComponent::enabled, "Enabled")
            .field("kind", &UsePlaceComponent::kind, "What For").tooltip("sit, work, lean, eat ... Who looks for a place asks for this word.")
            .field("at", &UsePlaceComponent::at, "Stands At (m)").speed(0.01f).tooltip("As seen from this entity.")
            .field("turn", &UsePlaceComponent::turn, "Looks (deg)").range(-180.0f, 180.0f).speed(0.5f)
            .field("clip", &UsePlaceComponent::clip, "Animation").asset(AssetKind::AnimClip)
            .field("least", &UsePlaceComponent::least, "Stays At Least (s)").range(0.0f, 36000.0f).speed(0.1f)
            .field("most", &UsePlaceComponent::most, "At Most (s)").range(0.0f, 36000.0f).speed(0.1f)
            .field("fromHour", &UsePlaceComponent::fromHour, "From Hour").range(0.0f, 24.0f).speed(0.05f).tooltip("From 22 to 5 goes over midnight; from 0 to 24 is always.")
            .field("toHour", &UsePlaceComponent::toHour, "To Hour").range(0.0f, 24.0f).speed(0.05f)
            .component();
        TypeBuilder<PatrolComponent>("Patrol", "Patrol")
            .field("path", &PatrolComponent::path, "Path").tooltip("A spline, or any entity with children: they are the points.")
            .field("order", &PatrolComponent::order, "Order").enumNames({ "Around", "Back And Forth", "Once" })
            .field("speed", &PatrolComponent::speed, "Speed (m/s)").range(0.1f, 20.0f).speed(0.05f)
            .field("wait", &PatrolComponent::wait, "Waits (s)").range(0.0f, 600.0f).speed(0.05f).tooltip("At each point.")
            .field("walks", &PatrolComponent::walks, "Walks By Itself").tooltip("Off: only its logic asks for patrolPlace().")
            .component();
        TypeBuilder<FormationComponent>("Formation", "Formation")
            .field("leader", &FormationComponent::leader, "Leader")
            .field("shape", &FormationComponent::shape, "Shape").enumNames({ "Line", "Column", "Wedge", "Circle" })
            .field("spacing", &FormationComponent::spacing, "Spacing (m)").range(0.5f, 50.0f).speed(0.02f)
            .field("hurry", &FormationComponent::hurry, "Hurry (times)").range(1.0f, 5.0f).speed(0.01f).tooltip("How much faster than its leader it may be to catch up.")
            .field("walks", &FormationComponent::walks, "Walks By Itself").tooltip("Off: only its logic asks for formationPlace().")
            .component();
        TypeBuilder<PopulationComponent>("Population", "Population")
            .field("enabled", &PopulationComponent::enabled, "Enabled")
            .field("what", &PopulationComponent::what, "Who").asset(AssetKind::Class)
            .field("count", &PopulationComponent::count, "How Many").range(0, 500)
            .field("radius", &PopulationComponent::radius, "Radius (m)").range(1.0f, 1000.0f).speed(0.1f)
            .field("comes", &PopulationComponent::comes, "Come Within (m)").range(1.0f, 5000.0f).speed(0.5f).tooltip("From a viewer to the rim of the place.")
            .field("goes", &PopulationComponent::goes, "Go Beyond (m)").range(1.0f, 5000.0f).speed(0.5f).tooltip("From every viewer. Larger than the distance at which they come.")
            .field("nearest", &PopulationComponent::nearest, "Never Nearer (m)").range(0.0f, 1000.0f).speed(0.1f).tooltip("They appear and vanish where nobody sees it, and never nearer than this.")
            .field("kind", &PopulationComponent::kind, "Begin At Places For").tooltip("Of Place To Use. Empty: anywhere.")
            .field("fromHour", &PopulationComponent::fromHour, "From Hour").range(0.0f, 24.0f).speed(0.05f)
            .field("toHour", &PopulationComponent::toHour, "To Hour").range(0.0f, 24.0f).speed(0.05f)
            .field("pause", &PopulationComponent::pause, "Between Two (s)").range(0.0f, 600.0f).speed(0.05f)
            .field("again", &PopulationComponent::again, "New Ones After (s)").range(0.0f, 36000.0f).speed(0.5f).tooltip("For one that died.")
            .field("members", &PopulationComponent::members, "Members").hidden()
            .component();
        TypeBuilder<NavLinkComponent>("NavLink", "Nav Link (Jump, Ladder, Door)")
            .field("kind", &NavLinkComponent::kind, "Kind").enumNames({ "Jump", "Ladder", "Door" })
            .field("start", &NavLinkComponent::start, "Start (local)").speed(0.02f)
            .field("end", &NavLinkComponent::end, "End (local)").speed(0.02f)
            .field("cost", &NavLinkComponent::cost, "Cost (s)").range(0.0f, 60.0f).speed(0.05f)
                .tooltip("An agent takes this way when it saves more than so many seconds of walking.")
            .field("wait", &NavLinkComponent::wait, "Waits First (s)").range(0.0f, 20.0f).speed(0.05f)
                .tooltip("It stands in front of it for so long, while a door opens. Agent and link get the message onNavLink.")
            .field("bidirectional", &NavLinkComponent::bidirectional, "Both Ways")
            .component();
        TypeBuilder<NavAreaComponent>("NavArea", "Nav Area (Costly, Closed)")
            .field("halfExtents", &NavAreaComponent::halfExtents, "Half Extents (m)").range(0.1f, 1000.0f).speed(0.05f)
            .field("cost", &NavAreaComponent::cost, "Cost (times)").range(1.0f, 50.0f).speed(0.05f)
                .tooltip("A metre in here counts as so many metres: agents walk around it when that is shorter.")
            .field("blocked", &NavAreaComponent::blocked, "Closed").tooltip("No agent walks in here.")
            .component();

        TypeBuilder<SensesComponent>("Senses", "Senses (Sight, Hearing, Memory)")  // T24.2
            .field("enabled", &SensesComponent::enabled, "Enabled")
            .field("sight", &SensesComponent::sight, "Sight (m)").range(0.0f, 300.0f).speed(0.1f)
            .field("sightAngle", &SensesComponent::sightAngle, "Sight Angle (deg)").range(1.0f, 360.0f).speed(1.0f)
            .field("closeSight", &SensesComponent::closeSight, "Notices All Around (m)").range(0.0f, 50.0f).speed(0.05f)
                .tooltip("Everybody this near is noticed at once, also from behind, but not through walls.")
            .field("noticeSeconds", &SensesComponent::noticeSeconds, "Notices After (s)").range(0.0f, 10.0f).speed(0.02f)
                .tooltip("Time in sight until it is sure, at half its sight. Four times as fast near by, less than half as fast at the end of its sight.")
            .field("hearing", &SensesComponent::hearing, "Hearing (times)").range(0.0f, 10.0f).speed(0.02f)
                .tooltip("A character running at 5 m/s is heard for 8.5 m, half of it through walls. Scripts: makeNoise(metres).")
            .field("memory", &SensesComponent::memory, "Memory (s)").range(0.0f, 600.0f).speed(0.1f)
                .tooltip("So long it looks for somebody it has lost.")
            .field("eyes", &SensesComponent::eyes, "Eyes (local)").speed(0.02f)
            .field("team", &SensesComponent::team, "Team")
            .field("enemies", &SensesComponent::enemies, "Enemies").tooltip("The teams it looks for, with ; between them. The character of the player is of the team player.")
            .component();
        TypeBuilder<NoticeableComponent>("Noticeable", "Noticeable (for Senses)")
            .field("team", &NoticeableComponent::team, "Team")
            .field("visibility", &NoticeableComponent::visibility, "Visibility (times)").range(0.0f, 2.0f).speed(0.01f)
                .tooltip("0.3: only seen from near, as in high grass. A trigger volume can change it.")
            .field("steps", &NoticeableComponent::steps, "Steps (times)").range(0.0f, 5.0f).speed(0.01f).tooltip("How far it is heard when it walks. 0 = silent.")
            .field("height", &NoticeableComponent::height, "Head Height (m)").range(0.0f, 20.0f).speed(0.02f)
            .component();
        TypeBuilder<MindComponent>("Mind", "Mind (Plan, Group)")
            .field("enabled", &MindComponent::enabled, "Enabled")
            .field("plan", &MindComponent::plan, "Plan").asset(AssetKind::Script).tooltip("A .achplan file: what it does in which case. The tasks are functions of its script or graph.")
            .field("group", &MindComponent::group, "Group").tooltip("Minds with the same group tell each other whom they see, stand around their enemy and take turns to attack.")
            .field("attackers", &MindComponent::attackers, "Attack at Once").range(1.0f, 32.0f).tooltip("How many of the group may have the turn on the same enemy.")
            .field("attackPause", &MindComponent::attackPause, "Pause between Turns (s)").range(0.0f, 30.0f).speed(0.02f)
            .field("tellDistance", &MindComponent::tellDistance, "Hears Its Group (m)").range(0.0f, 1000.0f).speed(0.2f)
            .field("thinkInterval", &MindComponent::thinkInterval, "Thinks Every (s)").range(0.02f, 5.0f).speed(0.01f)
            .component();

        TypeBuilder<HeroComponent>("Hero", "Hero (gait, foot IK)")  // T16.2
            .field("footIk", &HeroComponent::footIk, "Feet Find the Ground")
            .field("lean", &HeroComponent::lean, "Body Lean").range(0.0f, 2.0f).speed(0.01f)
            .field("demoHeading", &HeroComponent::demoHeading, "Demo Heading (deg)").range(-180.0f, 180.0f).speed(1.0f)
            .component();

        TypeBuilder<AttachToBoneComponent>("AttachToBone", "Attach to Bone")  // T21.6
            .field("bone", &AttachToBoneComponent::bone, "Bone")
                .tooltip("The entity follows this bone of the character it belongs to: the nearest skinned mesh above it or next to it.")
            .field("offset", &AttachToBoneComponent::offset, "Offset (m)").speed(0.002f)
            .field("rotation", &AttachToBoneComponent::rotation, "Rotation (deg)").speed(0.5f)
            .field("gripBone", &AttachToBoneComponent::gripBone, "Second Hand")
                .tooltip("A bone of the other arm that holds it too, like HandL. Empty: one hand is enough.")
            .field("gripPoint", &AttachToBoneComponent::gripPoint, "Grip Point (m)").speed(0.005f)
                .tooltip("Where the second hand holds it, in the space of this entity.")
            .field("gripAxis", &AttachToBoneComponent::gripAxis, "Axis of the Closed Hand").speed(0.01f)
                .tooltip("In the space of the second hand's bone. It turns until this runs along the entity's Y axis.")
            .field("gripPalm", &AttachToBoneComponent::gripPalm, "Middle of the Closed Hand (m)").speed(0.002f)
                .tooltip("In the space of the second hand's bone, which starts at the wrist.")
            .field("gripWeight", &AttachToBoneComponent::gripWeight, "Grip Weight").range(0.0f, 1.0f).speed(0.01f)
            .component();

        TypeBuilder<HandleGoalComponent>("HandleGoal", "Handle Goal")  // T22.3
            .field("handle", &HandleGoalComponent::handle, "Handle")
                .tooltip("The bone that comes here: a hand or a foot, with its whole limb. The head looks here instead.")
            .field("character", &HandleGoalComponent::character, "Character")
                .tooltip("Whose hand it is. Nothing: the character that this entity belongs to, as with the second grip of a weapon.")
            .field("enabled", &HandleGoalComponent::enabled, "Enabled")
            .field("turn", &HandleGoalComponent::turn, "Turn Too")
                .tooltip("The hand or foot is turned like this entity. Off: it stays turned as the animation has it.")
            .field("weight", &HandleGoalComponent::weight, "Weight").range(0.0f, 1.0f).speed(0.01f)
            .field("blend", &HandleGoalComponent::blend, "Time to Get There (s)").range(0.0f, 5.0f).speed(0.01f)
            .component();

        TypeBuilder<HitVolumeComponent>("HitVolume", "Hit Volume")  // T21.6
            .field("from", &HitVolumeComponent::from, "From (m)").speed(0.01f)
            .field("to", &HitVolumeComponent::to, "To (m)").speed(0.01f)
            .field("radius", &HitVolumeComponent::radius, "Radius (m)").range(0.005f, 10.0f).speed(0.005f)
            .field("window", &HitVolumeComponent::window, "Window")
                .tooltip("It hits between the events <window>_start and <window>_end of the action the character plays. What it hits is told to the logic above it: hit(target, point, bone, direction).")
            .field("always", &HitVolumeComponent::always, "Always Open").tooltip("For traps and flames: hits without an animation, everything once until it is switched off and on.")
            .field("hitsGround", &HitVolumeComponent::hitsGround, "Hits the Ground").tooltip("Also tells when it touches the ground: hit(nil, point, \"\", direction).")
            .component();

        TypeBuilder<EquipmentComponent>("Equipment", "Equipment")  // T23.3
            .field("hideCovered", &EquipmentComponent::hideCovered, "Hide Covered Skin")
                .tooltip("What this piece covers of the character's body is not drawn: it costs nothing and cannot come through.")
            .field("depth", &EquipmentComponent::depth, "Depth (m)").range(0.0f, 0.5f).speed(0.002f)
                .tooltip("How far below the piece the skin may lie to count as covered. Loose clothes need more.")
            .field("hides", &EquipmentComponent::hides, "Hides Group")
                .tooltip("A bone group of the skeleton's rig that is hidden as a whole, like the hand in a gauntlet.")
            .component();

        TypeBuilder<HurtBodyComponent>("HurtBody", "Hurt Body")  // T21.6
            .field("enabled", &HurtBodyComponent::enabled, "Enabled")
                .tooltip("Next to a skinned mesh: hits find the limbs, and the message says which bone. Without it a character is one capsule.")
            .field("inflate", &HurtBodyComponent::inflate, "Inflate (m)").range(0.0f, 0.5f).speed(0.002f)
            .component();

        TypeBuilder<AttributesComponent>("Attributes", "Attributes")  // T21.6
            .field("list", &AttributesComponent::list, "List")
                .tooltip("health 100; stamina 60 +20 after 0.8 - name, most, what comes back per second, seconds of rest before it does. Scripts: attribute, changeAttribute, addEffect.")
            .component();

        TypeBuilder<AudioSourceComponent>("AudioSource", "Audio Source (3D Spatial)")
            .field("sound", &AudioSourceComponent::sound, "Sound").asset(AssetKind::Sound).tooltip("T25.6: made in the Sound tab. It says by itself how far it is heard, what loops and where it goes in the mixer. Without one, the clip and the fields below count.")
            .field("clip", &AudioSourceComponent::clip, "Audio Clip").asset(AssetKind::Audio)
            .field("volume", &AudioSourceComponent::volume, "Volume").range(0.0f, 2.0f).speed(0.01f)
            .field("pitch", &AudioSourceComponent::pitch, "Pitch").range(0.25f, 4.0f).speed(0.01f)
            .field("minDistance", &AudioSourceComponent::minDistance, "Min Distance").range(0.1f, 100.0f).speed(0.1f)
            .field("maxDistance", &AudioSourceComponent::maxDistance, "Max Distance").range(1.0f, 500.0f).speed(0.5f)
            .field("loop", &AudioSourceComponent::loop, "Loop")
            .field("playOnStart", &AudioSourceComponent::playOnStart, "Play On Start")
            .field("spatial3D", &AudioSourceComponent::spatial3D, "Spatial 3D")
            .field("occlusion", &AudioSourceComponent::occlusion, "Physics Occlusion")
            .field("dopplerScale", &AudioSourceComponent::dopplerScale, "Doppler Scale").range(0.0f, 4.0f).speed(0.05f)
            .component();

        TypeBuilder<SoundZoneComponent>("SoundZone", "Sound Zone")
            .field("shape", &SoundZoneComponent::shape, "Shape").enumNames({ "Box", "Sphere", "Everywhere" })
            .field("size", &SoundZoneComponent::size, "Size (m)").speed(0.1f)
            .field("radius", &SoundZoneComponent::radius, "Radius (m)").range(0.1f, 5000.0f).speed(0.1f)
            .field("fade", &SoundZoneComponent::fade, "Fade (m)").range(0.0f, 500.0f).speed(0.05f).tooltip("From the rim to the place where it counts fully.")
            .field("priority", &SoundZoneComponent::priority, "Priority").tooltip("Where zones lie in each other, the higher one is on top.")
            .field("enabled", &SoundZoneComponent::enabled, "Enabled")
            .field("reverb", &SoundZoneComponent::reverb, "Reverb").enumNames({ "As Outside", "Dry", "Small Room", "Room", "Hall", "Church", "Cave", "Forest", "Pipe", "Own" })
                .tooltip("Without any zone the walls around the listener make it (Mixer: Surroundings).")
            .field("decay", &SoundZoneComponent::decay, "Own: Decay (s)").range(0.05f, 20.0f).speed(0.02f).tooltip("Until it is 60 dB lower.")
            .field("delay", &SoundZoneComponent::delay, "Own: Delay (s)").range(0.0f, 0.25f).speed(0.001f)
            .field("bright", &SoundZoneComponent::bright, "Own: Brightness (Hz)").range(200.0f, 20000.0f).speed(20.0f).tooltip("Tones above this die earlier: high for stone, low for wood and cloth.")
            .field("early", &SoundZoneComponent::early, "Own: First Echoes").range(0.0f, 2.0f).speed(0.01f)
            .field("amount", &SoundZoneComponent::amount, "Own: Amount").range(0.0f, 2.0f).speed(0.01f)
            .field("ambience", &SoundZoneComponent::ambience, "Ambience").asset(AssetKind::Sound).tooltip("A looping sound that is heard inside.")
            .field("ambienceVolume", &SoundZoneComponent::ambienceVolume, "Ambience Volume").range(0.0f, 4.0f).speed(0.01f)
            .field("music", &SoundZoneComponent::music, "Music").asset(AssetKind::Sound)
            .field("musicState", &SoundZoneComponent::musicState, "Music State").tooltip("Empty: the facts of the game choose, see the conditions of its states.")
            .field("snapshot", &SoundZoneComponent::snapshot, "Mixer Snapshot").tooltip("Is on while the listener is inside.")
            .component();

        TypeBuilder<WorldMapComponent>("WorldMap", "World Map")  // T26.15
            .field("picture", &WorldMapComponent::picture, "Picture").asset(AssetKind::Texture).tooltip("The level from above, north (+z) up. The button below takes it; a drawn one works too.")
            .field("size", &WorldMapComponent::size, "Size (m)").speed(1.0f).tooltip("Around the entity. A height of 0: it is the map at any height; else only within it, for a storey, a house or a cave.")
            .field("enabled", &WorldMapComponent::enabled, "Enabled")
            .field("hideUnseen", &WorldMapComponent::hideUnseen, "Hide the Unknown").tooltip("Parts where no player has been are covered.")
            .field("seeRadius", &WorldMapComponent::seeRadius, "Seen Around a Player (m)").range(0.0f, 10000.0f).speed(0.5f)
            .field("cell", &WorldMapComponent::cell, "Remembered Every (m)").range(1.0f, 1000.0f).speed(0.5f).tooltip("At most 512 x 512 parts.")
            .field("pixels", &WorldMapComponent::pixels, "Picture: Pixels").range(256.0f, 8192.0f).tooltip("Of its longer side, when it is taken.")
            .field("heightLines", &WorldMapComponent::heightLines, "Picture: Height Lines (m)").range(0.0f, 1000.0f).speed(0.5f).tooltip("One every so many metres is drawn over the ground, every fifth one stronger. 0: none.")
            .component();

        TypeBuilder<MapMarkComponent>("MapMark", "Map Mark")  // T26.15
            .field("label", &MapMarkComponent::label, "Label")
            .field("kind", &MapMarkComponent::kind, "Kind").tooltip("A word such as Goal or Shop: a map can show some kinds only.")
            .field("icon", &MapMarkComponent::icon, "Icon").asset(AssetKind::Texture).tooltip("Without one it is a dot.")
            .field("color", &MapMarkComponent::color, "Color").color()
            .field("size", &MapMarkComponent::size, "Size").range(4.0f, 256.0f).speed(0.2f).tooltip("On a screen 1080 high.")
            .field("shown", &MapMarkComponent::shown, "Shown").tooltip("Scripts and graphs change it with markOnMap(entity, true).")
            .field("alwaysKnown", &MapMarkComponent::alwaysKnown, "Also Where Nobody Was")
            .field("atRim", &MapMarkComponent::atRim, "Waits at the Rim").tooltip("When it is outside of what the map shows.")
            .field("turns", &MapMarkComponent::turns, "Turns with It")
            .component();

        TypeBuilder<LookZoneComponent>("LookZone", "Look Zone")
            .field("shape", &LookZoneComponent::shape, "Shape").enumNames({ "Box", "Sphere", "Everywhere" })
            .field("size", &LookZoneComponent::size, "Size (m)").speed(0.1f)
            .field("radius", &LookZoneComponent::radius, "Radius (m)").range(0.1f, 50000.0f).speed(0.1f)
            .field("fade", &LookZoneComponent::fade, "Fade (m)").range(0.0f, 5000.0f).speed(0.05f).tooltip("From the rim to the place where it counts fully.")
            .field("priority", &LookZoneComponent::priority, "Priority").tooltip("Where zones lie in each other, the higher one is on top.")
            .field("enabled", &LookZoneComponent::enabled, "Enabled")
            .field("fromHour", &LookZoneComponent::fromHour, "From Hour").range(0.0f, 24.0f).speed(0.05f).tooltip("From 22 to 5 goes over midnight; from 0 to 24 is always.")
            .field("toHour", &LookZoneComponent::toHour, "To Hour").range(0.0f, 24.0f).speed(0.05f)
            .field("hourFade", &LookZoneComponent::hourFade, "Hour Fade (h)").range(0.0f, 12.0f).speed(0.02f).tooltip("Before the first and after the last hour.")
            .field("when", &LookZoneComponent::when, "When").tooltip("A condition of facts, such as: alarm == true. Empty: always. While nothing is played it only counts for the selected zone.")
            .field("seconds", &LookZoneComponent::seconds, "Seconds").range(0.0f, 600.0f).speed(0.05f).tooltip("To come and to go.")
            .field("changes", &LookZoneComponent::changes, "Changes").choices("look.changes").tooltip("One value of the Environment each: exposure + 0.5, gradeSaturation * 0.8, clouds = false, fogAlbedo = (0.8, 0.9, 1); also sunIntensity and sunTint.")
            .field("weather", &LookZoneComponent::weather, "Weather").asset(AssetKind::Weather).tooltip("The kind of weather while the viewer is inside.")
            .component();

        TypeBuilder<FootstepsComponent>("Footsteps", "Footsteps")
            .field("sound", &FootstepsComponent::sound, "Sound").asset(AssetKind::Sound)
                .tooltip("Its layers can choose by the words \"ground\" (the physics material: Wood, Metal, Stone ...; Grass, Rock, Dirt, Snow on terrain; Water) and \"move\" (Walk, Run, Land). Its curves can use \"speed\" in m/s.")
            .field("volume", &FootstepsComponent::volume, "Volume").range(0.0f, 4.0f).speed(0.01f)
            .field("stride", &FootstepsComponent::stride, "Stride (m)").range(0.0f, 10.0f).speed(0.01f).tooltip("0: when a foot of the animation comes down (curves FootContactL and FootContactR), otherwise by the speed.")
            .component();

        TypeBuilder<AudioListenerComponent>("AudioListener", "Audio Listener (3D)")
            .field("active", &AudioListenerComponent::active, "Active")
            .field("masterVolume", &AudioListenerComponent::masterVolume, "Master Volume").range(0.0f, 2.0f).speed(0.01f)
            .component();

        TypeBuilder<ScriptComponent>("Script", "Script (AcheronScript)")
            .field("script", &ScriptComponent::script, "Script Asset").asset(AssetKind::Script)
            .field("inlineSource", &ScriptComponent::inlineSource, "Inline Source")
            .field("enabled", &ScriptComponent::enabled, "Enabled")
            .field("paramA", &ScriptComponent::paramA, "Param A").speed(0.05f)
            .field("paramB", &ScriptComponent::paramB, "Param B").speed(0.05f)
            .component();

        TypeBuilder<PrefabComponent>("Prefab", "Prefab Instance")
            .field("prefab", &PrefabComponent::prefab, "Prefab Asset").asset(AssetKind::Prefab)
            .field("isRoot", &PrefabComponent::isRoot, "Is Prefab Root")
            .component();

        TypeBuilder<StreamingSourceComponent>("StreamingSource", "Streaming Source (Loads Cells Around It)")
            .field("loadRadius", &StreamingSourceComponent::loadRadius, "Load Radius (m)").range(0.0f, 2000.0f).speed(1.0f).tooltip("0: as far as the World Cells or the Level Part say")
            .field("active", &StreamingSourceComponent::active, "Active")
            .component();

        TypeBuilder<WorldPartitionTagComponent>("WorldPartitionTag", "World Cells: Always Loaded")
            .field("alwaysLoaded", &WorldPartitionTagComponent::alwaysLoaded, "Always Loaded")
            .component();

        TypeBuilder<WorldCellsComponent>("WorldCells", "World Cells (Large World)")  // T25.4
            .field("cellSize", &WorldCellsComponent::cellSize, "Cell Size (m)").range(8.0f, 1024.0f).speed(1.0f)
            .field("distance", &WorldCellsComponent::distance, "Load Distance (m)").range(8.0f, 4000.0f).speed(1.0f).tooltip("From the player or the camera to the edge of a cell")
            .field("farDistance", &WorldCellsComponent::farDistance, "Far Distance (m)").range(0.0f, 20000.0f).speed(5.0f).tooltip("Up to here the large things of cells that are not loaded are still seen")
            .field("farSize", &WorldCellsComponent::farSize, "Far Size (m)").range(0.5f, 200.0f).speed(0.1f).tooltip("What is smaller is not seen from far away")
            .field("showGrid", &WorldCellsComponent::showGrid, "Show Grid")
            .component();

        TypeBuilder<LevelPartComponent>("LevelPart", "Level Part (Another Level Here)")  // T25.4
            .field("level", &LevelPartComponent::level, "Level").tooltip("A level file, like Content/Levels/House.achscene")
            .field("load", &LevelPartComponent::load, "Load").enumNames({ "Near", "Always", "Logic" }).tooltip("Logic: a script says loadLevelPart(part) and unloadLevelPart(part)")
            .field("distance", &LevelPartComponent::distance, "Load Distance (m)").range(0.0f, 4000.0f).speed(1.0f)
            .field("farDistance", &LevelPartComponent::farDistance, "Far Distance (m)").range(0.0f, 20000.0f).speed(5.0f).tooltip("Up to here its large things are still seen")
            .field("skipSky", &LevelPartComponent::skipSky, "Without Sky").tooltip("Leaves out its environment, sun, ocean and cameras")
            .field("wanted", &LevelPartComponent::wanted, "Wanted").hidden()
            .component();
    }

    // =================================================================================
    // Scene
    // =================================================================================
    Scene::Scene()
    {
        registerBuiltinComponents();
    }

    u64 Scene::newUuid()
    {
        static std::mt19937_64 rng{ std::random_device{}() ^ 0xA5C4E2D1F0B3ull };
        u64 v = 0;
        while (v == 0) v = rng();
        return v;
    }

    EntityId Scene::createEntity(std::string name, EntityId parent, u64 uuid)
    {
        const EntityId e = m_registry.create();
        if (!uuid) uuid = newUuid();
        m_registry.emplace<IdComponent>(e, IdComponent{ uuid });
        m_byUuid[uuid] = e;
        m_registry.emplace<NameComponent>(e, NameComponent{ std::move(name) });
        m_registry.emplace<HierarchyComponent>(e);
        m_registry.emplace<TransformComponent>(e);
        if (parent && isValid(parent))
        {
            m_registry.get<HierarchyComponent>(e).parent = parent;
            m_registry.get<HierarchyComponent>(parent).children.push_back(e);
        }
        else
        {
            m_rootOrder.push_back(e);
        }
        touch();
        return e;
    }

    void Scene::destroyRoots(std::span<const EntityId> roots)
    {
        for (const EntityId e : roots) if (isValid(e)) m_registry.get<HierarchyComponent>(e).leaving = true;
        std::erase_if(m_rootOrder, [&](EntityId e) { return isValid(e) && m_registry.get<HierarchyComponent>(e).leaving; });
        for (const EntityId e : roots) destroyEntity(e);
    }

    void Scene::destroyEntity(EntityId e)
    {
        if (!isValid(e)) return;
        HierarchyComponent& own = m_registry.get<HierarchyComponent>(e);
        const bool listed = !own.leaving && !isValid(own.parent);
        const std::vector<EntityId> children = own.children;
        for (EntityId c : children) destroyEntity(c);

        const EntityId parent = m_registry.get<HierarchyComponent>(e).parent;
        if (parent && isValid(parent)) std::erase(m_registry.get<HierarchyComponent>(parent).children, e);
        if (listed) std::erase(m_rootOrder, e);
        if (const auto it = m_byUuid.find(uuid(e)); it != m_byUuid.end() && it->second == e) m_byUuid.erase(it);
        m_registry.destroy(e);
        touch();
    }

    void Scene::clear()
    {
        m_registry.clear();
        m_rootOrder.clear();
        m_byUuid.clear();
        m_weatherNow = {};
        touch();
    }

    EntityId Scene::parentOf(EntityId e) const
    {
        return isValid(e) ? m_registry.get<HierarchyComponent>(e).parent : ecs::kNullEntity;
    }

    const std::vector<EntityId>& Scene::childrenOf(EntityId e) const
    {
        static const std::vector<EntityId> kEmpty;
        return isValid(e) ? m_registry.get<HierarchyComponent>(e).children : kEmpty;
    }

    std::vector<EntityId> Scene::roots() const
    {
        std::vector<EntityId> out;
        out.reserve(m_rootOrder.size());
        for (EntityId e : m_rootOrder) if (isValid(e)) out.push_back(e);
        return out;
    }

    bool Scene::isAncestor(EntityId ancestor, EntityId e) const
    {
        for (EntityId p = parentOf(e); p && isValid(p); p = parentOf(p))
        {
            if (p == ancestor) return true;
        }
        return false;
    }

    void Scene::setParent(EntityId child, EntityId parent, bool keepWorld)
    {
        if (!isValid(child) || child == parent) return;
        if (parent && (!isValid(parent) || isAncestor(child, parent))) return;  // no cycles

        if (keepWorld) updateTransforms();  // T25.9: only then; it goes through the whole scene
        const Mat4 world = m_registry.get<TransformComponent>(child).world;

        auto& h = m_registry.get<HierarchyComponent>(child);
        if (h.parent && isValid(h.parent)) std::erase(m_registry.get<HierarchyComponent>(h.parent).children, child);
        else std::erase(m_rootOrder, child);

        h.parent = parent;
        if (parent) m_registry.get<HierarchyComponent>(parent).children.push_back(child);
        else m_rootOrder.push_back(child);

        if (keepWorld) setWorldTransform(child, world);
        touch();
    }

    void Scene::placeChild(EntityId child, usize index)
    {
        if (!isValid(child)) return;
        const EntityId parent = parentOf(child);
        auto& list = parent && isValid(parent) ? m_registry.get<HierarchyComponent>(parent).children : m_rootOrder;
        std::erase(list, child);
        list.insert(list.begin() + static_cast<std::ptrdiff_t>((std::min)(index, list.size())), child);
        touch();
    }

    void Scene::setWorldTransform(EntityId e, const Mat4& world)
    {
        const EntityId p = parentOf(e);
        Mat4 local = world;
        if (p && isValid(p)) local = world * m_registry.get<TransformComponent>(p).world.inverse();

        DirectX::XMVECTOR s, r, t;
        if (DirectX::XMMatrixDecompose(&s, &r, &t, local.toXM()))
        {
            auto& tc = m_registry.get<TransformComponent>(e);
            tc.scale    = Vec3(s);
            tc.rotation = Quat(r).normalized();
            tc.position = Vec3(t);
        }
    }

    void Scene::updateOne(EntityId e, const Mat4& parentWorld, const DVec3& parentPosition)
    {
        auto& t = m_registry.get<TransformComponent>(e);
        t.world = t.local() * parentWorld;  // row-vector convention: child first
        t.worldPosition = parentPosition + parentWorld.transformVectorD(t.position);  // T10.1: exact, in double
        t.world = t.world.withTranslation(t.worldPosition.toFloat());
    }

    void Scene::updateRecursive(EntityId e, const Mat4& parentWorld, const DVec3& parentPosition)
    {
        updateOne(e, parentWorld, parentPosition);
        const TransformComponent& t = m_registry.get<TransformComponent>(e);
        for (EntityId c : m_registry.get<HierarchyComponent>(e).children)
        {
            if (isValid(c)) updateRecursive(c, t.world, t.worldPosition);
        }
    }

    void Scene::updateTree(EntityId e)
    {
        if (!isValid(e)) return;
        const EntityId p = parentOf(e);
        if (!isValid(p)) { updateRecursive(e, Mat4::identity(), DVec3{}); return; }
        const TransformComponent t = m_registry.get<TransformComponent>(p);
        updateRecursive(e, t.world, t.worldPosition);
    }

    void Scene::updateTransforms(JobSystem* jobs)
    {
        const Mat4 identity = Mat4::identity();
        if (!jobs || m_registry.entityCount() < 512)
        {
            for (EntityId r : m_rootOrder)
            {
                if (isValid(r)) updateRecursive(r, identity, DVec3{});
            }
            return;
        }

        // T15.1: parts of the tree that don't depend on each other. Long lists of children (a folder of props) are cut into
        // pieces once their parent is up to date; whatever is small stays whole.
        constexpr usize kPiece = 32;
        constexpr usize kMaxExpanded = 256;     // entities looked at here, before the threads start
        m_treeParts.clear();
        const auto cut = [&](const std::vector<EntityId>& list, const Mat4& world, const DVec3& position) {
            for (usize i = 0; i < list.size(); i += kPiece)
                m_treeParts.push_back({ std::span<const EntityId>(list).subspan(i, (std::min)(kPiece, list.size() - i)), world, position });
        };
        if (m_rootOrder.size() > kPiece) cut(m_rootOrder, identity, DVec3{});
        else
        {
            usize expanded = 0;
            const auto expand = [&](auto&& self, const EntityId& e, const Mat4& world, const DVec3& position) -> void {
                if (!isValid(e)) return;
                const std::vector<EntityId>& children = m_registry.get<HierarchyComponent>(e).children;
                if (children.empty() || ++expanded > kMaxExpanded)
                {
                    m_treeParts.push_back({ std::span<const EntityId>(&e, 1), world, position });
                    return;
                }
                updateOne(e, world, position);
                const TransformComponent& t = m_registry.get<TransformComponent>(e);
                if (children.size() > kPiece) cut(children, t.world, t.worldPosition);
                else for (const EntityId& c : children) self(self, c, t.world, t.worldPosition);
            };
            for (const EntityId& r : m_rootOrder) expand(expand, r, identity, DVec3{});
        }
        jobs->parallelFor(m_treeParts.size(), m_treeParts.size() / 128 + 1, [this](usize begin, usize end) {
            for (usize i = begin; i < end; ++i)
            {
                const TreePart& p = m_treeParts[i];
                for (const EntityId e : p.entities)
                {
                    if (isValid(e)) updateRecursive(e, p.world, p.position);
                }
            }
        }, jobs->frameThreads());
    }

    EntityId Scene::findByUuid(u64 uuid) const
    {
        const auto it = m_byUuid.find(uuid);
        return it != m_byUuid.end() && isValid(it->second) ? it->second : ecs::kNullEntity;
    }

    EntityId Scene::findByName(std::string_view name) const
    {
        EntityId found = ecs::kNullEntity;
        m_registry.each<NameComponent>([&](EntityId e, const NameComponent& n) {
            if (!found && n.name == name) found = e;
        });
        return found;
    }

    // ---- behaviours --------------------------------------------------------------------
    void Scene::beginPlay()
    {
        m_playTime = 0.0;
        m_registry.each<OscillatorComponent, TransformComponent>([](EntityId, OscillatorComponent& o, TransformComponent& t) {
            o.origin         = t.position;
            o.originCaptured = true;
        });
    }

    void Scene::tick(f32 dt)
    {
        m_playTime += dt;
        const bool network = m_localPlayer > 0;  // T25.8: what another computer moves is not turned here as well
        const auto elsewhere = [&](EntityId e) { return network && m_registry.has<NetworkComponent>(e); };
        m_registry.each<RotatorComponent, TransformComponent>([&](EntityId e, RotatorComponent& r, TransformComponent& t) {
            if (elsewhere(e)) return;
            const Quat delta = Quat::fromAxisAngle(r.axis, r.degreesPerSecond * kDegToRad * dt);
            t.rotation = (t.rotation * delta).normalized();
        });
        const f32 time = static_cast<f32>(m_playTime);
        m_registry.each<OscillatorComponent, TransformComponent>([&](EntityId e, OscillatorComponent& o, TransformComponent& t) {
            if (elsewhere(e)) return;
            if (!o.originCaptured) { o.origin = t.position; o.originCaptured = true; }
            const f32 s = std::sin(kTwoPi * o.frequencyHz * time + o.phase);
            t.position = o.origin + DVec3(o.amplitude * s);
        });
    }

    // ---- persistence -------------------------------------------------------------------
    JsonValue Scene::serializeEntity(EntityId e, const AssetResolver* assets) const
    {
        if (assets && assets->classes)
        {
            const auto* i = m_registry.tryGet<entity::ClassInstanceComponent>(e);
            if (i && (i->resolved || !i->missing.isNull())) return assets->classes->save(*this, e);  // T21.1
        }
        JsonValue::Object obj;
        if (const auto* i = m_registry.tryGet<entity::ClassInstanceComponent>(e); i && !i->node.empty()) obj["id"] = i->node;  // T21.2: a new part of a class being edited
        obj["uuid"] = uuidToString(m_registry.get<IdComponent>(e).uuid);
        obj["name"] = m_registry.get<NameComponent>(e).name;

        JsonValue::Object comps;
        auto& reg = const_cast<ecs::Registry&>(m_registry);
        for (const TypeInfo* t : TypeRegistry::instance().components())
        {
            if (void* c = t->get(reg, e)) comps[t->name] = toJson(*t, c, assets);
        }
        obj["components"] = JsonValue(std::move(comps));

        JsonValue::Array children;
        for (EntityId c : m_registry.get<HierarchyComponent>(e).children)
        {
            if (isValid(c) && !m_registry.has<StreamedComponent>(c) && !m_registry.has<PieceComponent>(c)) children.push_back(serializeEntity(c, assets));
        }
        obj["children"] = JsonValue(std::move(children));
        return JsonValue(std::move(obj));
    }

    EntityId Scene::deserializeEntity(const JsonValue& json, EntityId parent, const AssetResolver* assets, bool freshUuids)
    {
        if (!freshUuids || m_renamed) return deserializeTree(json, parent, assets, freshUuids);
        // T21.1: a copy: references inside of the tree point to the copies.
        std::unordered_map<u64, u64> renamed;
        m_renamed = &renamed;
        const EntityId e = deserializeTree(json, parent, assets, true);
        m_renamed = nullptr;
        renamed.erase(0);
        entity::ClassLibrary::remapRefs(*this, e, renamed);
        return e;
    }

    EntityId Scene::deserializeTree(const JsonValue& json, EntityId parent, const AssetResolver* assets, bool freshUuids)
    {
        if (json["class"].isString())
        {
            if (assets && assets->classes) return assets->classes->load(*this, json, parent, freshUuids, m_renamed);
            ACH_LOG_WARN("Scene", "'{}': classes need an asset database.", json["name"].asString());
        }
        const u64 uuid = freshUuids ? 0 : uuidFromString(json["uuid"].asString());
        const EntityId e = createEntity(json["name"].isString() ? json["name"].asString() : "Entity", parent, uuid);
        if (m_renamed) (*m_renamed)[uuidFromString(json["uuid"].asString())] = this->uuid(e);
        if (json["id"].isString()) m_registry.emplace<entity::ClassInstanceComponent>(e).node = json["id"].asString();

        const JsonValue& comps = json["components"];
        for (const auto& [typeName, data] : comps.asObject())
        {
            const TypeInfo* t = TypeRegistry::instance().find(typeName);
            if (!t || !t->isComponent)
            {
                ACH_LOG_WARN("Scene", "Unknown component '{}' skipped.", typeName);
                continue;
            }
            void* c = t->get(m_registry, e);
            if (!c) c = t->add(m_registry, e);
            fromJson(*t, c, data, assets);
        }
        for (const JsonValue& child : json["children"].asArray())
        {
            deserializeEntity(child, e, assets, freshUuids);
        }
        return e;
    }

    JsonValue::Object Scene::serializeDocument(const AssetResolver* assets, JobSystem* jobs) const
    {
        std::vector<EntityId> all;
        for (EntityId r : m_rootOrder) if (isValid(r) && !m_registry.has<StreamedComponent>(r) && !m_registry.has<PieceComponent>(r)) all.push_back(r);  // T25.4: pieces are saved by LevelStream, T25.9: broken ones are made again
        JsonValue::Array roots(all.size());
        const auto some = [&](usize begin, usize end) { for (usize i = begin; i < end; ++i) roots[i] = serializeEntity(all[i], assets); };
        if (jobs) jobs->parallelFor(all.size(), 64, some);
        else some(0, all.size());
        JsonValue::Object doc;
        doc["format"]   = "AcheronScene";
        doc["version"]  = 1;
        doc["entities"] = JsonValue(std::move(roots));
        return doc;
    }

    std::string Scene::serialize(const AssetResolver* assets) const
    {
        return json::write(JsonValue(serializeDocument(assets)), true);
    }

    bool Scene::deserializeDocument(const JsonValue& doc, const AssetResolver* assets)
    {
        if (doc["format"].asString() != "AcheronScene")
        {
            ACH_LOG_ERROR("Scene", "Not an Acheron scene file.");
            return false;
        }
        clear();
        for (const JsonValue& e : doc["entities"].asArray()) deserializeEntity(e, ecs::kNullEntity, assets, false);
        updateTransforms();
        return true;
    }

    bool Scene::deserialize(const std::string& text, const AssetResolver* assets)
    {
        auto parsed = JsonValue::parse(text);
        if (!parsed)
        {
            ACH_LOG_ERROR("Scene", "Scene parse error: {}", parsed.error());
            return false;
        }
        return deserializeDocument(*parsed, assets);
    }

    EntityId Scene::duplicate(EntityId e, const AssetResolver* assets)
    {
        if (!isValid(e)) return ecs::kNullEntity;
        JsonValue::Object source = serializeEntity(e, assets).asObject();
        source.erase("id");  // the copy is no part of the class
        const JsonValue json(std::move(source));
        const EntityId copy  = deserializeEntity(json, parentOf(e), assets, true);
        name(copy) += " Copy";
        updateTransforms();
        return copy;
    }

    void applyColorGradePreset(EnvironmentComponent& env, ColorGradePreset preset) noexcept
    {
        env.colorGradePreset = preset;
        switch (preset)
        {
        case ColorGradePreset::Neutral:
            env.gradeTemperature    = 0.0f;
            env.gradeTint           = 0.0f;
            env.gradeSaturation     = 1.0f;
            env.gradeContrast       = 1.0f;
            env.gradeLift           = { 0.0f, 0.0f, 0.0f };
            env.gradeGamma          = { 1.0f, 1.0f, 1.0f };
            env.gradeGain           = { 1.0f, 1.0f, 1.0f };
            env.gradeCurveBlack     = 0.00f;
            env.gradeCurveShadow    = 0.25f;
            env.gradeCurveMid       = 0.50f;
            env.gradeCurveHighlight = 0.75f;
            env.gradeCurveWhite     = 1.00f;
            break;

        case ColorGradePreset::WarmSunset:
            env.gradeTemperature    = 0.30f;
            env.gradeTint           = 0.06f;
            env.gradeSaturation     = 1.18f;
            env.gradeContrast       = 1.08f;
            env.gradeLift           = { 0.05f, 0.01f, -0.05f };
            env.gradeGamma          = { 1.07f, 1.00f, 0.88f };
            env.gradeGain           = { 1.16f, 1.02f, 0.82f };
            env.gradeCurveBlack     = 0.00f;
            env.gradeCurveShadow    = 0.22f;
            env.gradeCurveMid       = 0.51f;
            env.gradeCurveHighlight = 0.79f;
            env.gradeCurveWhite     = 1.00f;
            break;

        case ColorGradePreset::ColdStorm:
            env.gradeTemperature    = -0.34f;
            env.gradeTint           = -0.06f;
            env.gradeSaturation     = 0.72f;
            env.gradeContrast       = 1.14f;
            env.gradeLift           = { -0.04f, 0.00f, 0.08f };
            env.gradeGamma          = { 0.89f, 0.97f, 1.10f };
            env.gradeGain           = { 0.86f, 0.96f, 1.10f };
            env.gradeCurveBlack     = 0.00f;
            env.gradeCurveShadow    = 0.20f;
            env.gradeCurveMid       = 0.47f;
            env.gradeCurveHighlight = 0.74f;
            env.gradeCurveWhite     = 0.98f;
            break;

        case ColorGradePreset::Custom:
            break;
        }
    }
}
