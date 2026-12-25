#pragma once

#include <Acheron/ECS/Entity.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Reflect/Reflect.h>
#include <memory>
#include <string>
#include <vector>

namespace acheron::content { class TerrainStore; }
namespace acheron::vfx { struct EffectState; }

namespace acheron::anim
{
    struct Pose;
    struct AnimRuntimeState;
    struct FaceState;  // T26.7
    struct AnimRuntimeHandle
    {
        std::unique_ptr<AnimRuntimeState> ptr;

        AnimRuntimeHandle() noexcept;
        ~AnimRuntimeHandle() noexcept;
        AnimRuntimeHandle(const AnimRuntimeHandle&) noexcept;
        AnimRuntimeHandle& operator=(const AnimRuntimeHandle&) noexcept;
        AnimRuntimeHandle(AnimRuntimeHandle&&) noexcept;
        AnimRuntimeHandle& operator=(AnimRuntimeHandle&&) noexcept;
    };
    struct DynamicBonesRuntime;
    struct DynamicBonesRuntimeHandle
    {
        std::unique_ptr<DynamicBonesRuntime> ptr;

        DynamicBonesRuntimeHandle() noexcept;
        ~DynamicBonesRuntimeHandle() noexcept;
        DynamicBonesRuntimeHandle(const DynamicBonesRuntimeHandle&) noexcept;
        DynamicBonesRuntimeHandle& operator=(const DynamicBonesRuntimeHandle&) noexcept;
        DynamicBonesRuntimeHandle(DynamicBonesRuntimeHandle&&) noexcept;
        DynamicBonesRuntimeHandle& operator=(DynamicBonesRuntimeHandle&&) noexcept;
    };
    struct RagdollRuntime;
    struct RagdollRuntimeHandle
    {
        std::unique_ptr<RagdollRuntime> ptr;
        bool prepared{ false };  // T16.6: the bodies of its mesh are worked out when it appears (27 ms for a creature), not at the first blow

        RagdollRuntimeHandle() noexcept;
        ~RagdollRuntimeHandle() noexcept;
        RagdollRuntimeHandle(const RagdollRuntimeHandle&) noexcept;
        RagdollRuntimeHandle& operator=(const RagdollRuntimeHandle&) noexcept;
        RagdollRuntimeHandle(RagdollRuntimeHandle&&) noexcept;
        RagdollRuntimeHandle& operator=(RagdollRuntimeHandle&&) noexcept;
    };
}

namespace acheron::world
{
    class TerrainGenerator;
    using ecs::EntityId;
    using reflect::AssetRef;

    // ---- Core (always present, not user-removable) ------------------------------------
    struct IdComponent
    {
        u64 uuid{ 0 };
    };

    struct NameComponent
    {
        std::string name{ "Entity" };
    };

    struct HierarchyComponent
    {
        EntityId parent{ ecs::kNullEntity };
        std::vector<EntityId> children;
        bool leaving{ false };  // taken out of the list of roots already
    };

    struct TransformComponent
    {
        DVec3 position{ 0.0, 0.0, 0.0 };  // T10.1: double, relative to the parent
        Quat rotation{ Quat::identity() };
        Vec3 scale{ 1.0f, 1.0f, 1.0f };
        Mat4 world{};           // derived each frame by Scene::updateTransforms(); float translation (mm far from the origin)
        DVec3 worldPosition{};  // T10.1: derived, exact world translation (the renderer uses this, not world's)

        [[nodiscard]] Mat4 local() const noexcept { return Mat4::trs(position.toFloat(), rotation, scale); }  // float translation (Scene re-derives it in double)
    };

    // ---- Rendering ------------------------------------------------------------------
    struct MeshRendererComponent
    {
        AssetRef mesh{};
        AssetRef material{};
        bool castShadows{ true };
        bool visible{ true };
        bool impostor{ false };        // T10.6: far away, an octahedral impostor stands in for the mesh (uniform scale only)
        f32 impostorDetail{ 1.0f };    // T10.6: scales the swap distance (1 = where an atlas texel covers a render pixel)
        u64 garmentBody{ 0 };          // T23.2, runtime: remainder body mesh when a garment was split off this entity (0 = unsplit)
        bool hiddenHere{ false };      // T25.3, runtime: the editor does not draw it
        u64 shown{ 0 };                // T23.3, runtime: drawn in place of the mesh while clothes cover parts of it; ~0 = nothing
        u64 materialShown{ 0 };        // T26.9, runtime: in place of the material, on a screen that shows something
        u64 posedAs{ 0 };              // T26.9, runtime: a copy on a menu's stage has the pose of this entity of the game (EntityId::pack)
    };

    enum class LightType : i32 { Directional = 0, Point = 1, Spot = 2, Rect = 3, Disk = 4 };

    enum class LightLife : i32 { Steady = 0, Flame, Pulse, Faulty, Own };  // T26.8, World/LightPattern.h

    struct LightComponent
    {
        LightType type{ LightType::Point };
        Vec3 color{ 1.0f, 0.95f, 0.85f };
        f32 intensity{ 10.0f };        // lux for directional, candela-ish for local lights
        f32 range{ 12.0f };
        f32 innerConeDegrees{ 20.0f };
        f32 outerConeDegrees{ 30.0f };
        // T9.9 rectangle / disk: metres, times the entity's x / y scale; shines along +z. Intensity = candela along the
        // normal, so the size changes the softness, not the light on a distant wall. A mesh on the same entity or a direct
        // child counts as the visible source: its glow is not added again through GI and rough highlights.
        f32 width{ 2.0f };
        f32 height{ 1.0f };
        bool twoSided{ false };
        bool castShadows{ true };      // directional: CSM/VSM; spot/point: local VSM slot (64 max) when RenderSettings::localLightShadows (T9.1)
        // T26.8 point and spot lights: a picture they throw, and a lamp as it was measured
        AssetRef pattern{};            // spot: across its cone, upright as the entity; point: all around it (longitude, latitude)
        bool wholePicture{ false };    // spot: a pyramid with the picture's edges instead of a round cone
        f32 patternScale{ 1.0f };      // times it is repeated
        f32 patternRight{ 0.0f }, patternUp{ 0.0f };  // it moves so many pictures a second
        f32 patternBlur{ 0.0f };       // 0 .. 1
        AssetRef profile{};            // .ies: brightness by direction, straight down in the file = along +z
        LightLife life{ LightLife::Steady };
        f32 lifeAmount{ 0.5f };        // 0 .. 1
        f32 lifeSpeed{ 1.0f };
        std::string lifeCurve{ "0 1, 0.5 0.2, 1 1" };  // Own: seconds and brightness
        bool together{ false };        // with all others that are together, instead of each on its own
        f32 sway{ 0.0f };              // m a flame moves about; its shadows are drawn anew all the time
    };

    struct CameraComponent
    {
        f32 fovDegrees{ 60.0f };
        f32 nearPlane{ 0.05f };
        bool primary{ true };
        i32 priority{ 0 };         // T21.5: above 0 the game is seen through it, the highest wins (World/GameCamera.h)
        f32 blendSeconds{ 0.8f };  // to get there and back
        i32 player{ 0 };           // T25.7: for player 1 .. 4 only; 0 = for all
        bool flat{ false };        // T25.7: no perspective, as in drawn 2D (a very long lens, far behind where it stands)
        f32 flatHeight{ 12.0f };   // m from the lower to the upper edge of the picture
        // T14.4: physical bokeh depth of field (off by default: zero passes, previous image and cost)
        bool dofEnabled{ false };
        f32 dofFocusDistance{ 10.0f };     // metres
        f32 dofFStop{ 2.8f };              // aperture f-number (f/1.0 .. f/22)
        f32 dofFocalLengthMm{ 50.0f };     // focal length (mm)
        f32 dofSensorHeightMm{ 24.0f };    // sensor vertical height (mm; 24 = 35mm full-frame)
        i32 dofBladeCount{ 6 };            // diaphragm blades: 0 = circular, 3..12 = polygonal (6 = hexagon)
        f32 dofBladeRotation{ 0.0f };      // diaphragm rotation (degrees)
        bool dofCinematic{ false };        // cutscene quality: 4-ring 61-tap gather + wider bokeh radius
        f32 dofAnamorphic{ 1.0f };         // horizontal squeeze (>= 1.0; 1 = spherical, 1.33..2.0 = anamorphic)
        f32 dofCatsEye{ 0.25f };           // optical corner vignetting (0..1)
        std::string dofFocusEntity;        // optional entity name: autofocus tracks its distance along view forward
    };

    // ---- T26.9: a picture that lives, on the entity's mesh (Render/LivePictures.h) ----------------
    enum class ScreenShows : i32 { Camera = 0, Film, Other };

    struct ScreenComponent
    {
        ScreenShows shows{ ScreenShows::Camera };
        bool on{ true };                   // off: the mesh has its own material
        std::string name;                  // "live://name" is this picture everywhere: in menus, materials, the pattern of a lamp
        reflect::EntityRef camera{};                // with a Camera; none = this entity's own
        i32 width{ 640 }, height{ 360 };   // of a camera's picture
        f32 perSecond{ 30.0f };            // pictures of the camera; 0 = one each frame
        bool plain{ false };               // the camera's picture without clouds, fog and fine shadows
        std::string film;                  // a file of the project: Content/Films/x.mp4
        bool playing{ true }, loop{ true };
        f32 volume{ 1.0f };                // heard from where the screen is
        std::string other;                 // the name of another screen, whose picture this one shows too
        f32 brightness{ 2.0f };
        f32 roughness{ 0.18f };            // of the glass
        f32 reach{ 40.0f };                // m: from further away it keeps its last picture
    };

    // ---- Phase 16 (T16.3): reusable trauma-based deterministic camera shake ------------
    struct CameraShakeComponent
    {
        f32 trauma{ 0.0f };                // [0, 1] current shake energy; decays linearly, applied quadratically (trauma^2)
        f32 decayRate{ 1.15f };            // trauma units decayed per second
        f32 maxPitchDeg{ 2.6f };           // max pitch rotation at trauma = 1 (degrees)
        f32 maxYawDeg{ 2.2f };             // max yaw rotation at trauma = 1 (degrees)
        f32 maxRollDeg{ 3.8f };            // max roll rotation at trauma = 1 (degrees)
        f32 maxOffset{ 0.14f };            // max camera-local translation offset at trauma = 1 (metres)
        f32 frequency{ 22.0f };            // smooth noise oscillation speed (Hz)
        u32 seed{ 1337u };                 // deterministic noise seed
        f32 vibration{ 0.7f };             // T26.13: how much of it gamepads feel
        bool enabled{ true };

        // Runtime state (not serialized)
        f32 clock{ 0.0f };
        Vec3 currentEulerRad{ 0.0f, 0.0f, 0.0f };
        Vec3 currentOffset{ 0.0f, 0.0f, 0.0f };
    };

    struct OceanComponent
    {
        f32 seaLevel{0}, wind{10}, heading{54}, choppiness{1.25f};
        f32 swell{251}, waves{47}, ripples{9};
        Vec3 absorption{0.32f, 0.075f, 0.035f}; // per metre
        f32 crestGlow{1.f};
        [[nodiscard]] f32 domain(int cascade) const;
        [[nodiscard]] Vec3 displacement(f64 x, f64 z, f32 seconds) const;
        // Approximate free surface at world XZ, including sea level.
        [[nodiscard]] f32 waveHeight(f64 x, f64 z, f32 seconds) const;
    };
    // T14.5: 3D LUT color-grading presets and selectable tone-mapping curve.
    enum class ColorGradePreset : i32 { Neutral = 0, WarmSunset = 1, ColdStorm = 2, Custom = 3 };
    enum class TonemapCurve : i32 { Aces = 0, Filmic = 1 };
    // T7.7: dynamic weather states (Clear -> Cloudy -> Overcast -> Rain -> Storm).
    enum class WeatherState : i32 { Clear = 0, Cloudy = 1, Overcast = 2, Rain = 3, Storm = 4 };

    struct EnvironmentComponent
    {
        Vec3 skyZenith{ 0.18f, 0.36f, 0.78f };
        Vec3 skyHorizon{ 0.70f, 0.80f, 0.92f };
        Vec3 ground{ 0.26f, 0.23f, 0.20f };
        f32 ambientIntensity{ 0.6f };
        f32 exposureEV{ 0.0f };
        f32 localShadows{ 0.25f };         // T20.2: how far dark regions come up to the middle, 0..1
        f32 localHighlights{ 0.2f };       //        and how far bright ones come down
        Vec3 fogColor{ 0.68f, 0.76f, 0.88f };
        f32 fogDensity{ 0.0025f };
        f32 shadowDistance{ 120.0f };

        // ---- Phase 4: physical atmosphere (Hillaire 2020) + volumetric height fog ----
        bool physicalSky{ true };          // sky, sky light and aerial perspective from the atmosphere model
        f32 skyLightIntensity{ 1.0f };     // scales sky ambient (used instead of ambientIntensity with the physical sky)
        f32 rayleighScale{ 1.0f };         // air density (bluer / redder skies)
        f32 mieScale{ 1.0f };              // aerosol density (haze around the sun, hazier horizon)
        f32 mieAnisotropy{ 0.8f };
        f32 sunDiskDegrees{ 0.53f };       // angular diameter of the visible sun disk
        bool volumetricFog{ true };
        f32 heightFogDensity{ 0.0035f };   // extinction (1/m) at the base height
        f32 heightFogFalloff{ 0.1f };      // density halves every ln(2)/falloff metres above the base
        f32 heightFogBase{ 0.0f };         // metres
        Vec3 fogAlbedo{ 0.9f, 0.92f, 0.95f };
        f32 fogAnisotropy{ 0.55f };        // Henyey-Greenstein g: forward scattering -> god rays towards the sun
        f32 fogNoise{ 0.45f };             // animated density variation
        f32 volumetricRange{ 96.0f };      // metres covered by the froxel grid (analytic fog beyond)

        // ---- Phase 5: volumetric cloud layer (needs the physical sky) ----
        bool volumetricClouds{ true };
        f32 cloudCoverage{ 0.45f };        // share of the weather map that forms clouds (0 clear .. 1 overcast)
        f32 cloudType{ 0.5f };             // 0 stratus, 0.5 cumulus, 1 towering cumulus
        f32 cloudDensity{ 0.03f };         // extinction (1/m) in the densest part of a cloud
        f32 cloudBase{ 1500.0f };          // metres above the ground
        f32 cloudThickness{ 3000.0f };     // metres
        f32 cloudDetail{ 0.35f };          // edge erosion by the detail noise (0 smooth .. 1 wispy)
        f32 cloudWindSpeed{ 12.0f };       // m/s
        f32 cloudWindHeading{ 30.0f };     // degrees: 0 = towards +x, 90 = towards +z
        f32 godRayDensity{ 0.004f };       // T20.1: extinction (1/m) of the mist that shows shafts of sunlight, the same at any height; 0 = none
        f32 godRayRange{ 60.0f };          // metres from the camera
        f32 cloudShadowStrength{ 1.0f };   // how much clouds dim the sun on the ground
        f32 cloudAmbient{ 1.0f };          // sky light on the clouds
        f32 cirrusCoverage{ 0.4f };        // T7.3: share of the sky under the 2D cirrus layer at ~9 km (0 = off)
        f32 cirrusWind{ 25.0f };           // T7.3: cirrus drift (m/s) along cloudWindHeading

        // ---- Phase 7: time of day (T7.1). Off = the directional light's own rotation drives the sun ----
        bool timeOfDayEnabled{ false };    // astronomical sun from the fields below
        f32 timeOfDay{ 14.0f };            // local solar hours, 0..24
        f32 dayLengthMinutes{ 24.0f };     // real minutes per 24 h at play speed 1
        f32 latitude{ 45.0f };             // degrees north
        f32 dayOfYear{ 172.0f };           // 1..365 (172 = June solstice)
        f32 moonBrightness{ 1.0f };        // T20.2: 1 = as made for the engine's exposure, 0 = no moonlight
        f32 nightSkyGlow{ 1.0f };          // T20.2: light of the sky without a moon

        // ---- Phase 14 (T14.5): color grading (32^3 3D LUT), filmic curve, physical exposure & lens ----
        // All defaults keep the exact previous ACES image and zero extra passes.
        ColorGradePreset colorGradePreset{ ColorGradePreset::Neutral };
        TonemapCurve tonemapCurve{ TonemapCurve::Aces };
        f32 filmicContrast{ 1.28f };       // Filmic Naka-Rushton contrast exponent (0.7..2.2)
        f32 filmicShoulder{ 1.0f };        // Filmic highlight headroom scale (0.5..2.0)
        f32 filmicHighlightDesat{ 0.65f }; // Filmic highlight desaturation toward white (0..1)
        f32 gradeTemperature{ 0.0f };      // White balance temperature (-1 cool .. +1 warm)
        f32 gradeTint{ 0.0f };             // White balance tint (-1 green .. +1 magenta)
        f32 gradeSaturation{ 1.0f };       // Scene-linear saturation (0..2)
        f32 gradeContrast{ 1.0f };         // Log-space contrast around 18% mid-gray (0.25..2.5)
        Vec3 gradeLift{ 0.0f, 0.0f, 0.0f };    // Shadows lift (-0.5..+0.5)
        Vec3 gradeGamma{ 1.0f, 1.0f, 1.0f };   // Midtones gamma (0.2..3.0)
        Vec3 gradeGain{ 1.0f, 1.0f, 1.0f };    // Highlights gain (0..4.0)
        f32 gradeCurveBlack{ 0.00f };      // 5-point master tone curve at x = 0.00
        f32 gradeCurveShadow{ 0.25f };     // at x = 0.25
        f32 gradeCurveMid{ 0.50f };        // at x = 0.50
        f32 gradeCurveHighlight{ 0.75f };  // at x = 0.75
        f32 gradeCurveWhite{ 1.00f };      // at x = 1.00

        // Physical camera exposure (alternative to auto exposure; off by default).
        bool physicalExposure{ false };
        f32 cameraApertureFStop{ 2.8f };   // Fallback f-number N (shared with primary CameraComponent::dofFStop when present)
        f32 cameraShutterSpeed{ 120.0f };  // Reciprocal shutter speed 1/t (e.g. 120 = 1/120 s; shared with motion blur when active)
        f32 cameraIso{ 100.0f };           // Sensor ISO sensitivity (50..25600)
        f32 physicalExposureCalibrationEV{ 10.0f }; // Calibration offset bridging unitless scene lights to physical EV100

        // Lens effects (all off by default = 0).
        f32 lensFlareIntensity{ 0.0f };    // Screen-space bloom ghosts + halo (0 = off, zero passes)
        f32 lensFlareThreshold{ 1.2f };    // HDR luminance threshold for ghosts/halo
        f32 lensFlareDispersal{ 0.35f };   // Ghost spacing along optical axis
        f32 lensFlareHaloRadius{ 0.42f };  // Diffraction halo ring radius
        f32 chromaticAberration{ 0.0f };   // Radial lateral R/B chromatic dispersion (0 = off)
        f32 vignetteIntensity{ 0.0f };     // Optical corner falloff (0 = off)
        f32 vignetteSmoothness{ 0.45f };   // Vignette edge softness
        f32 filmGrainIntensity{ 0.0f };    // Post-TAA film grain (0 = off; deterministic-stable)

        // ---- Phase 7 (T7.7): dynamic weather system (off by default -> authored fields untouched) ----
        bool weatherEnabled{ false };
        WeatherState weatherState{ WeatherState::Clear };
        f32 weatherTransitionSeconds{ 15.0f };
        reflect::AssetRef weatherKind;     // T26.1: a kind of the project (.achweather); empty = weatherState
        f32 weatherVolume{ 1.0f };         // T26.1: of rain, wind and thunder
    };

    // T26.1: one kind of weather after the other while the game runs. Belongs to the entity with the Environment, or any other.
    struct WeatherCycleComponent
    {
        std::vector<reflect::AssetRef> kinds;  // each comes once in every round; one that is there twice comes twice
        f32 minutes{ 8.0f };                   // of each
        bool enabled{ true };
    };

    // T14.5: applies Neutral, WarmSunset or ColdStorm grading values onto `env` (single source of truth).
    void applyColorGradePreset(EnvironmentComponent& env, ColorGradePreset preset) noexcept;

    // ---- Phase 7: local fog volume (T7.9), injected into the froxel fog --------------------
    enum class FogVolumeShape : i32 { Box = 0, Sphere = 1 };

    struct FogVolumeComponent
    {
        FogVolumeShape shape{ FogVolumeShape::Box };
        Vec3 extents{ 4.0f, 2.0f, 4.0f };  // half size (m), times the entity scale; oriented by the entity rotation
        f32 density{ 0.15f };              // extinction (1/m) inside
        Vec3 albedo{ 0.85f, 0.87f, 0.9f };
        f32 falloff{ 0.4f };               // share of the half size over which density fades to 0 at the edge
        f32 noiseScale{ 4.0f };            // metres per noise feature (0 = uniform)
        f32 noiseAmount{ 0.6f };           // 0 uniform .. 1 fully broken up
        bool enabled{ true };
    };

    // ---- Gameplay behaviours (run in Play mode) ----------------------------------------
    struct RotatorComponent
    {
        Vec3 axis{ 0.0f, 1.0f, 0.0f };
        f32 degreesPerSecond{ 45.0f };
    };

    struct OscillatorComponent
    {
        Vec3 amplitude{ 0.0f, 0.5f, 0.0f };
        f32 frequencyHz{ 0.5f };
        f32 phase{ 0.0f };
        DVec3 origin{};  // captured when play starts
        bool originCaptured{ false };
    };

    // ---- Phase 3: Skeletal Animation (Blend Spaces + State Machine + IK) --------------
    enum class IkSolverType : i32 { TwoBone = 0, Fabrik = 1 };

    // T21.6 / T22.1: a clip on top of the pose: a stance, persistent/additive layer, or one-shot action.
    struct AnimLayer
    {
        enum Slot : u32 { Stance, Action, Layer, OneShot };
        u64 clip{ 0 };
        u32 slot{ Action };
        u32 id{ 0 };              // of this playing: the same clip played again is another one
        i32 bone{ -1 };           // it moves this bone and everything below it; -1 = the whole body
        f32 time{ 0.0f };
        f32 before{ -1.0f };      // time in the frame before
        f32 rate{ 1.0f };
        f32 weight{ 0.0f };
        f32 targetWeight{ 1.0f }; // T22.1: overall weight multiplier (0..1; 1.0 = exact T21.6 behavior)
        f32 fadeIn{ 0.10f }, fadeOut{ 0.18f };  // seconds
        bool leaving{ false }, stays{ false };  // stays: keeps its last frame
        u8 blendMode{ 0 };        // T22.1: 0 = Override, 1 = Additive
        u64 referenceClip{ 0 };   // T22.1: additive reference clip (0 = frame 0 of `clip` or rest pose)
        f32 referenceTime{ 0.0f };
        bool referenceFromRest{ false };
        std::string maskName;     // T22.1: optional named BoneMask (empty = use `bone` branch)
        // T26.4 (anim::bendMove): between these seconds of the clip its way is bent so that it ends there
        bool bent{ false }, bentTurn{ false };
        DVec3 bentAt{};
        f32 bentYaw{ 0.0f }, bentFrom{ 0.0f }, bentTo{ 0.0f };
        bool operator==(const AnimLayer&) const = default;
    };
    // T21.6: a second hand on something that hangs on another bone (AttachToBoneComponent).
    struct AnimGrip
    {
        i32 hand{ -1 }, holder{ -1 };
        Vec3 point{}, along{};    // where it grips and the direction of what it grips, in the space of the holding bone
        Vec3 axis{ 0, 0, 1 }, palm{};  // of the closed hand and its middle, in its own space
        f32 weight{ 1.0f };
        bool operator==(const AnimGrip&) const = default;
    };
    // T22.3: a hand, foot or the head that goes to a place (HandleGoalComponent).
    struct AnimGoal
    {
        i32 upper{ -1 }, middle{ -1 }, end{ -1 };  // upper < 0: the head, which looks there
        i32 holder{ -1 };                          // the place belongs to this bone; -1 = to the model
        Vec3 straight{ 0, 0, 1 }, place{};
        Quat turn{ Quat::identity() };
        f32 weight{ 1.0f };
        bool turned{ true };                       // the hand turns like the goal, too
        bool operator==(const AnimGoal& o) const noexcept
        {
            return upper == o.upper && end == o.end && holder == o.holder && weight == o.weight && turned == o.turned && place.x == o.place.x && place.y == o.place.y &&
                   place.z == o.place.z && turn.x == o.turn.x && turn.y == o.turn.y && turn.z == o.turn.z && turn.w == o.turn.w;
        }
    };
    // T21.6: a blow that turns a bone out of the pose; a spring brings it back.
    struct AnimJolt
    {
        i32 bone{ -1 };
        Vec3 angle{}, speed{};    // axis times radians, in model space
        bool operator==(const AnimJolt&) const = default;
    };

    struct SkinnedMeshComponent
    {
        AssetRef skeleton{};
        AssetRef clip{};          // optional single-clip override (when useAnimGraph is false)
        AssetRef animGraph{};     // T22.4: .achanimgraph asset (when useAnimGraph is true)
        bool useAnimGraph{ true };
        f32 speedParam{ 0.5f };   // drives 1D/2D blend spaces (0 = idle, 0.5 = walk, 1.0 = run)
        f32 directionParam{ 0.0f };
        f32 waveParam{ 0.0f };    // > 0.5 transitions state machine to Wave state
        f32 playRate{ 1.0f };
        bool playing{ true };
        bool ikEnabled{ false };
        IkSolverType ikSolver{ IkSolverType::TwoBone };
        Vec3 ikTarget{ 0.45f, 1.35f, 0.45f };  // model-space target for IK chain
        Vec3 ikPole{ 0.4f, 1.0f, -0.5f };      // elbow/knee pole hint for Two-Bone IK
        f32 ikWeight{ 1.0f };
        std::string ikTipBone{ "ForearmR" };
        u32 ikChainLength{ 3 };
        bool showSkeleton{ false };
        bool lookAtEnabled{ false };           // T13.6: chest, neck, head and eyes turn to a place
        Vec3 lookAtTarget{ 0.0f, 1.5f, 2.0f };  // model space
        f32 lookAtWeight{ 1.0f };
        bool inertialBlend{ true };            // T22.1: Bollo GDC 2018 inertialization on graph state transitions

        // Runtime pose / GPU palette (not serialized)
        std::vector<std::pair<u32, f32>> morphs;  // T13.6: what the clips ask of the mesh's targets
        std::vector<std::pair<u32, f32>> curves;  // T22.1: sampled named float curves (hash -> value)
        f32 animTime{ 0.0f };
        u32 currentState{ 0 };
        u32 prevState{ 0 };
        f32 prevStateTime{ 0.0f };
        f32 transitionTime{ 0.0f };
        f32 transitionDuration{ 0.0f };
        bool inTransition{ false };
        std::vector<Mat4> skinMatrices;
        static constexpr u32 kOnlyPose = 0x80000000u;               // T26.12: in poseRevision: no other pose has this number
        u32 poseRevision{ 0 };                                      // T26.12: another one when the matrices were written; 0 = nobody counts
        u8 raysEvery{ 1 };                                          // T26.12: frames between changes of its shape for ray tracing
        bool poseStays{ false };                                    // T26.12: this pose is shown for several frames
        ecs::EntityId poseOf{ ecs::kNullEntity };                   // T26.12: the mesh of the same character whose pose this one copies
        ecs::EntityId poseFrom{ ecs::kNullEntity };                 // T26.12: far away: the mesh of another character that is seen with this one's place (poseShown)
        f32 lodNearer{ 1.0f };                                      // T26.12: others that show its pose are this much closer
        std::vector<Vec3> boneModelPositions;
        std::vector<Mat4> boneModelMatrices;                        // T16.3: model-space bone transforms for weapon/socket attachment
        std::shared_ptr<const anim::Pose> givenPose;                // T16.2: somebody else worked out the pose (updateHeroes); replaces clip and graph
        std::vector<std::pair<std::string, f32>> firedEvents;       // T16.3: AnimEvents crossed during the current frame
        struct StateEvent { std::string state; std::string layer; bool entered{ true }; };
        std::vector<StateEvent> stateEvents;                        // T22.4: state enter/exit events fired this frame
        std::string pendingGraphStateJson;                          // T22.4: saved-game graph state applied on next bind
        std::vector<std::pair<std::string, f32>> pendingGraphParams;// T22.4: params set before first graph bind
        std::vector<AnimLayer> layers;                              // T21.6 / T22.1: stances, override/additive layers and one-shot actions
        std::vector<AnimGrip> grips;                                // T21.6: made anew every frame from AttachToBoneComponent
        std::vector<AnimGoal> goals;                                // T22.3: made anew every frame from HandleGoalComponent
        AnimJolt jolt;                                              // T21.6
        f32 hold{ 0.0f };                                           // T21.6: seconds it stands still (hit stop)
        Vec3 rootMotionDeltaPos{ 0, 0, 0 };                         // T22.1: root motion extracted this frame (character local)
        Quat rootMotionDeltaRot{ Quat::identity() };                // T22.1: root motion yaw rotation extracted this frame
        struct Animated { u32 curve{ 0 }; f32 before{ 0.0f }; bool now{ false }; };
        std::vector<Animated> animated;                             // T22.2: fields of components that a curve moves, and what they were
        anim::AnimRuntimeHandle animRuntime;                        // T22.1: zero-alloc cursors, inertial state & scratch poses
    };

    // ---- Phase 23 (T23.1): Dynamic Bones (CPU XPBD secondary motion on skeleton chains) --
    struct DynamicBonesComponent
    {
        std::string groups;             // serialized DynamicBoneGroup array (JSON); edited via Inspector UI
        bool enabled{ true };
        bool previewInEdit{ true };     // live preview in edit mode without pressing Play
        bool debugDraw{ false };        // draw chains, cone limits and body colliders in viewport
        f32 lodNearDistance{ 15.0f };   // m: full substeps up to this distance
        f32 lodFarDistance{ 45.0f };    // m: fades to animated pose and sleeps beyond this distance
        f32 sleepSpeed{ 0.004f };       // m/s: chain sleeps when stationary below this speed
        f32 teleportDistance{ 1.5f };   // m: root jump beyond this resets particles without a whip

        // Runtime simulation state (not serialized; resets to null on copy -> no shared mutable state)
        anim::DynamicBonesRuntimeHandle runtime;
        bool suppressedByCloth{ false };  // T23.2: paused while GPU cloth owns this garment at close range
    };

    // ---- T23.4: a character whose body gives way to blows, falls as things fall, and stands up again (Anim/Ragdoll.h) --
    struct RagdollComponent
    {
        bool enabled{ true };
        f32 mass{ 0.0f };               // kg; 0 = as heavy as water of its size
        f32 strength{ 2.0f };           // Hz: how fast it takes back what a blow did
        f32 muscles{ 0.5f };            // Hz: what is left of that when it lies; 0 = limp
        AssetRef standFromBack{}, standFromFront{};  // clips; without one it finds its own way up
        f32 standSeconds{ 1.6f };       // for its own way
        std::string lying;              // where its limbs are while it is down, so that a saved game knows

        anim::RagdollRuntimeHandle runtime;
    };

    // ---- T26.4: bodies in the world (Anim/BodyPlacement.h). On a skinned mesh or on the character it belongs to -------
    struct FeetComponent
    {
        bool enabled{ true };
        std::vector<std::string> feet;  // names of the foot bones; none = found by the shape of the skeleton
        f32 up{ 0.45f }, down{ 0.45f }; // m
        f32 lean{ 1.0f };               // of a body on three legs or more, along the slope
        f32 tilt{ 1.0f };               // how flat a foot lies on the ground
        f32 weight{ 1.0f };
        f32 distance{ 60.0f };          // m from the camera; farther away the clip stays as it is
    };
    struct AimComponent
    {
        bool enabled{ true };
        reflect::EntityRef at{};        // what it aims at; none = the point below
        Vec3 point{ 0, 0, 0 };          // seen from that thing, or a place in the world
        std::string pointer;            // the bone that is to point there, like the hand with the weapon; empty = the upper end of the spine
        Vec3 axis{ 0, 0, 1 };           // where that bone points in the rest pose
        std::vector<std::string> bones; // that share the turn; none = the spine
        f32 sideways{ 70.0f }, up{ 45.0f };  // degrees
        f32 speed{ 360.0f };            // degrees per second
        f32 weight{ 1.0f };

        // Runtime
        f32 off{ 180.0f };              // degrees between where it points and the target
        bool inReach{ false };
    };

    // T26.7: a face that speaks, blinks and looks about (Anim/Face.h). On a character or on its mesh.
    struct FaceHandle  // a copy of a face begins anew
    {
        std::shared_ptr<anim::FaceState> ptr;
        FaceHandle() = default;
        FaceHandle(const FaceHandle&) noexcept {}
        FaceHandle& operator=(const FaceHandle&) noexcept { return *this; }
        FaceHandle(FaceHandle&&) noexcept = default;
        FaceHandle& operator=(FaceHandle&&) noexcept = default;
    };
    enum class Mood : i32 { Neutral, Happy, Sad, Angry, Afraid, Surprised, Disgusted };
    struct FaceComponent
    {
        bool enabled{ true };
        Mood mood{ Mood::Neutral };
        f32 moodStrength{ 1.0f };
        f32 speech{ 1.0f };             // how far the mouth goes
        bool withoutVoice{ true };      // lines that nobody has recorded move the mouth by their letters
        f32 blinks{ 15.0f };            // a minute
        f32 lively{ 1.0f };             // glances and small movements of the head
        bool looks{ true };             // at who speaks, and at whom it speaks to
        f32 reach{ 12.0f };             // m
        reflect::EntityRef at{};        // looks at this one, whatever happens
        f32 distance{ 30.0f };          // m from the camera; farther away the face rests
        std::string names;              // "jawOpen = Mouth_A; blinkL = Lid_7"

        FaceHandle state;               // runtime
    };

    // ---- Phase 3: Terrain (chunked heightfield + splatmap + sculpting) -----------------
    enum class TerrainBrushMode : i32
    {
        Raise = 0,
        Lower = 1,
        Smooth = 2,
        Flatten = 3,
        Noise = 4,
        PaintGrass = 5,
        PaintRock = 6,
        PaintDirt = 7,
        PaintSnow = 8,
        Hole = 9,      // T26.10: large terrains only
        FillHole = 10,
    };

    enum class TerrainMegatexture : i32
    {
        Off = 0,
        Size8K = 1,
        Size16K = 2,
    };

    struct TerrainComponent
    {
        u32 resolution{ 129 };        // vertices per side (e.g. 65, 129, 257)
        f32 worldSize{ 120.0f };      // total X/Z extent in metres
        f32 maxHeight{ 18.0f };
        u32 chunksPerSide{ 4 };       // N x N spatial chunks for culling + meshlets
        u32 seed{ 1337 };
        f32 noiseFrequency{ 0.025f };
        f32 roughness{ 0.85f };
        bool sculptMode{ false };
        TerrainBrushMode brushMode{ TerrainBrushMode::Raise };
        f32 brushRadius{ 6.0f };
        f32 brushStrength{ 4.0f };
        bool castShadows{ true };
        TerrainMegatexture megatexture{ TerrainMegatexture::Off };  // T10.7: baked colour (+ normals at half the size) over the whole terrain

        // Runtime heightfield, 4-layer RGBA splatmap & generated chunk meshes
        std::vector<f32> heights;
        std::vector<u8> splatRgba;
        std::vector<u64> chunkMeshIds;
        u64 terrainMaterialId{ 0 };
        u64 splatTextureId{ 0 };
        u64 generatedHash{ 0 };
        bool dirty{ true };
        bool bakeMegatexture{ false };   // bake now if it is not in the derived data cache
        bool megatextureReady{ false };  // in use
        i32 megatextureApplied{ -1 };    // setting the material was last built for
    };

    // ---- T11.1: Large terrain (streamed tile pyramid, 0.5 m samples) -------------------
    enum class LargeTerrainSize : i32 { Km2 = 0, Km4 = 1, Km8 = 2, Km16 = 3 };

    struct LargeTerrainComponent
    {
        LargeTerrainSize size{ LargeTerrainSize::Km16 };
        u32 seed{ 7 };
        f32 maxHeight{ 1500.0f };     // m
        f32 featureSize{ 4200.0f };   // m between mountain chains
        f32 erosion{ 1.0f };
        f32 detail{ 1.0f };
        f32 snowLine{ 1000.0f };      // m
        std::string heightmap{};      // T16.8: files below the project, see TerrainSettings
        std::string layerMap{};
        f32 roughness{ 0.9f };
        f32 snowDepth{ 0.22f };       // m, T11.6: near the camera snow lies on the ground this deep and keeps footprints
        f32 mudDepth{ 0.06f };        // m, the same for bare earth
        f32 trailLifetime{ 600.0f };  // s until a print is full again (ten times as fast in full snowfall), 0 = never
        bool castShadows{ true };
        bool sculptMode{ false };
        TerrainBrushMode brushMode{ TerrainBrushMode::Raise };
        f32 brushRadius{ 20.0f };
        f32 brushStrength{ 8.0f };

        // Runtime. The tiles come from the derived data cache; sculpted ones are saved next to the scene.
        std::shared_ptr<content::TerrainStore> store;
        std::shared_ptr<TerrainGenerator> generator;  // while generating
        u64 terrainMaterialId{ 0 };
        bool generate{ false };       // make the terrain again from the current settings
        bool failed{ false };
        std::string editsFile;        // sculpted tiles next to the scene, read when the store opens
        bool editsLoaded{ false };
    };

    // ---- Phase 11 (T11.2): a road on the large terrain ----------------------------------
    // It runs through this entity's children in order; a child's x scale widens the road there.
    enum class RoadSurface : i32 { Track = 0, Gravel, Cobbles, Asphalt };
    struct RiverComponent
    {
        f32 width{10}, depth{0.8f}, speed{1};
        Vec3 absorption{ 0.32f, 0.075f, 0.035f };  // T16.8: per metre; the first river colours all water of a scene without an ocean
        f32 crestGlow{ 1.0f };
    };
    struct LakeComponent { f32 radius{20}, level{}, depth{2}; };
    struct WaterObstacleComponent { f32 radius{1}; };

    struct RoadComponent
    {
        RoadSurface surface{ RoadSurface::Track };
        f32 width{ 4.0f };      // m
        f32 edge{ 0.6f };       // m of ragged border
        f32 opacity{ 1.0f };
        bool closed{ false };
        bool enabled{ true };
    };

    // ---- Phase 11 (T11.4): grass on the large terrain -------------------------------------
    // Blades grow where the terrain's grass layer is, except on roads and steep ground. The first enabled one counts.
    struct GrassComponent
    {
        AssetRef material{};                    // shading model and translucency; the colours are below
        f32 density{ 1.0f };                    // of 800 blades per square metre
        f32 height{ 0.42f };                    // m, before clumps and chance
        f32 width{ 0.011f };                    // m
        f32 bend{ 0.55f };                      // how far blades droop
        f32 windStrength{ 1.0f };
        f32 fullDensityDistance{ 14.0f };       // m; beyond it blades thin out with the distance and widen
        f32 reach{ 110.0f };                    // m
        f32 recoverSeconds{ 2.5f };             // time blades take to rise after something passed
        f32 roughness{ 0.45f };
        Vec3 tipColor{ 0.23f, 0.34f, 0.075f };
        Vec3 baseColor{ 0.055f, 0.095f, 0.025f };
        bool enabled{ true };
    };
    // T16.8: pictures for the ground of the large terrain in place of the computed ones. Each layer takes the colour, normal, occlusion /
    // roughness and height textures of a material, repeated every 2 m. Empty = computed. The first enabled one counts.
    struct GroundTexturesComponent
    {
        AssetRef lushGrass{}, dryGrass{}, moss{}, litter{}, crackedRock{}, layeredRock{}, scree{}, lichenRock{}, soil{}, pebbles{}, mud{}, sand{}, freshSnow{}, packedSnow{}, ice{}, dirtySnow{}, track{}, gravel{}, cobbles{}, asphalt{};
        bool enabled{ true };
    };
    inline constexpr AssetRef GroundTexturesComponent::* kGroundLayers[20] = {   // the order of TerrainVt.hlsl: 4 x grass, rock, dirt, snow, then 4 roads
        &GroundTexturesComponent::lushGrass, &GroundTexturesComponent::dryGrass, &GroundTexturesComponent::moss, &GroundTexturesComponent::litter, &GroundTexturesComponent::crackedRock, &GroundTexturesComponent::layeredRock, &GroundTexturesComponent::scree, &GroundTexturesComponent::lichenRock, &GroundTexturesComponent::soil, &GroundTexturesComponent::pebbles, &GroundTexturesComponent::mud, &GroundTexturesComponent::sand, &GroundTexturesComponent::freshSnow, &GroundTexturesComponent::packedSnow, &GroundTexturesComponent::ice, &GroundTexturesComponent::dirtySnow, &GroundTexturesComponent::track, &GroundTexturesComponent::gravel, &GroundTexturesComponent::cobbles, &GroundTexturesComponent::asphalt };
    // Pushes grass aside; characters and moving rigid bodies do so by themselves.
    struct GrassPusherComponent
    {
        f32 radius{ 0.6f };                     // m
    };

    // ---- Phase 13 (T13.3): fur or hair as strands on the mesh of the same entity ---
    struct FurComponent
    {
        i32 strands{ 1000 };                    // thousands
        f32 density{ 1.0f };                    // share of them that grow
        f32 length{ 1.0f };                     // times the length its style gives
        f32 width{ 0.11f };                     // mm at the root
        f32 clump{ 1.0f };                      // how far strands lean into tufts
        f32 gravity{ 0.35f };                   // how far tips hang, in strand lengths
        f32 curl{ 0.16f };                      // how much tips part from each other
        f32 windStrength{ 1.0f };
        bool simulate{ true };                  // T13.4: swings and gives way to wind and body
        f32 stiffness{ 34.0f };                 // 1/s: how fast a strand of 3 cm swings back
        f32 damping{ 0.4f };                    // 1 = comes back without swinging over
        f32 roughness{ 0.32f };                 // 0.15 = wet or silky, 0.5 = dull
        f32 selfShadow{ 1.0f };
        Vec3 tint{ 1.0f, 1.0f, 1.0f };          // times the colour of the strand
        bool enabled{ true };
    };

    // T13.6: weights of the morph targets of this entity's mesh, on top of what the animation asks for.
    struct MorphComponent
    {
        std::string weights;                    // "Smile 0.5; Blink L 1": set by hand, saved with the scene
        bool enabled{ true };

        std::vector<std::pair<u32, f32>> driven;  // by scripts; not saved. Hash of the name (content::morphHash), weight
    };

    // T13.5 / T23.2: single source of truth for cloth & garment default simulation parameters.
    inline constexpr f32 kClothDefaultPinned            = 0.03f;
    inline constexpr f32 kClothDefaultMaxDistance       = 0.30f;
    inline constexpr f32 kClothDefaultStretchStiffness  = 1.0f;
    inline constexpr f32 kClothDefaultBendStiffness     = 0.75f;
    inline constexpr f32 kClothDefaultDamping           = 0.35f;
    inline constexpr f32 kClothDefaultAirDrag           = 3.0f;
    inline constexpr f32 kClothDefaultWindStrength      = 1.0f;
    inline constexpr f32 kClothDefaultGravity           = 1.0f;
    inline constexpr f32 kClothDefaultThickness         = 3.0f;    // mm
    inline constexpr f32 kClothDefaultMargin            = 0.025f;  // m
    inline constexpr f32 kClothDefaultFriction          = 0.25f;
    inline constexpr f32 kClothDefaultBackstop          = -1.0f;   // < 0 = off
    inline constexpr i32 kClothDefaultSteps             = 12;      // simulation substeps per 1/60 s
    inline constexpr f32 kClothDefaultLayerGap          = 0.008f;  // m
    inline constexpr f32 kClothDefaultLodDistance       = 25.0f;   // m (0 = always cloth)
    inline constexpr f32 kClothDefaultLodTransition     = 0.40f;   // s
    inline constexpr u32 kClothDefaultProxyMaxParticles = 512u;    // coarse proxy particle budget for high-poly garments (> kClothProxyTriggerParticles)

    // T13.5: the mesh of this entity is cloth. Skinned meshes hang from the pose of their skeleton, others from their own place.
    struct ClothComponent
    {
        f32 pinned{ kClothDefaultPinned };                     // without paint: this share of the height, from the top, does not hang
        std::string paint;                                     // how far each vertex may leave the pose, one letter each (Cloth.h); empty = by `pinned`
        f32 maxDistance{ kClothDefaultMaxDistance };           // m: leash of half painted places, times their paint
        f32 stretchStiffness{ kClothDefaultStretchStiffness }; // 0..1
        f32 bendStiffness{ kClothDefaultBendStiffness };       // 0..1: silk .. leather
        f32 damping{ kClothDefaultDamping };                   // 1/s
        f32 airDrag{ kClothDefaultAirDrag };                   // 1/s: how strongly air takes it along; heavy cloth 1, silk 10
        f32 windStrength{ kClothDefaultWindStrength };
        f32 gravity{ kClothDefaultGravity };
        f32 thickness{ kClothDefaultThickness };               // mm between front and back, for meshes with both
        f32 margin{ kClothDefaultMargin };                     // m between cloth and body
        f32 friction{ kClothDefaultFriction };                 // of the body
        f32 backstop{ kClothDefaultBackstop };                 // m the cloth may sink behind its pose; below 0 = any
        i32 steps{ kClothDefaultSteps };                       // simulation steps per 1/60 s
        bool enabled{ true };
        bool painting{ false };                                // set by the editor's brush: it keeps the shape of its pose meanwhile
        // T23.2: clothing tool — recipe, per-vertex stiffness/distance paint, layers, proxy & far LOD fallback
        std::string garment;                                   // path to .achgarment recipe (optional; recipe is source of truth when set)
        std::string stiffnessPaint;                            // per-vertex 0..1 stiffness (64 steps, same encoding as paint)
        std::string distancePaint;                             // per-vertex 0..1 body distance mapped to [0, 0.15 m]
        i32 layer{ 0 };                                        // 0 = inner (shirt), 1 = mid (coat), 2 = outer (cape)
        f32 layerGap{ kClothDefaultLayerGap };                 // m separation between this layer and inner layers
        f32 lodDistance{ kClothDefaultLodDistance };           // m: beyond this, smoothly hand off to dynamic bones or plain animation (0 = always cloth)
        f32 lodTransition{ kClothDefaultLodTransition };       // s: smooth cross-fade duration for LOD & budget transitions
        i32 fallbackMode{ 0 };                                 // 0 = DynamicBones (when present, else plain), 1 = PlainAnimation
        bool useProxy{ false };                                // simplify large meshes (> proxyMaxParticles) to a coarse simulation proxy (T13.5 cape keeps direct 1843p)
        i32 proxyMaxParticles{ static_cast<i32>(kClothDefaultProxyMaxParticles) }; // coarse proxy particle budget (<= 2048)
        bool livePreview{ true };                              // keep simulating while painting in the Clothing tab

        // Runtime-only paint hash cache (not serialized): avoids re-hashing paint strings every frame in ClothSystem::cage.
        u64 paintRevision{ 0 };
        mutable u64 cachedCageKey{ 0 };
        mutable u64 cachedMeshId{ 0 }, cachedMeshRev{ 0 }, cachedPaintRev{ ~0ull };
        mutable const char* cachedPaintPtr{ nullptr };
        mutable const char* cachedStiffPtr{ nullptr };
        mutable const char* cachedDistPtr{ nullptr };
        mutable usize cachedPaintSize{ 0 }, cachedStiffSize{ 0 }, cachedDistSize{ 0 };
        mutable f32 cachedPinned{ -1.0f };
        mutable i32 cachedProxyMax{ -1 };
        mutable bool cachedUseProxy{ false };
        mutable bool cachedValid{ false };
    };

    // ---- Phase 11 (T11.3): one kind of plant or rock that covers the large terrain by rules ---
    // Species of one layer never stand inside each other; the first ones listed get their share of the places first.
    enum class BiomeLayer : i32 { Large = 0, Medium, Small };
    // T11.3: keeps the ground around an entity free of biome species (camps, buildings, ruins).
    struct BiomeClearingComponent
    {
        f32 radius{ 12.0f };                    // m
    };

    struct BiomeSpeciesComponent
    {
        AssetRef mesh{};
        AssetRef material{};
        BiomeLayer layer{ BiomeLayer::Large };  // trees; bushes and rocks; ground plants. A layer uses the smallest spacing of its species
        f32 spacing{ 7.0f };                    // m between neighbours where it is densest
        f32 density{ 0.8f };                    // share of the places it takes under perfect conditions
        f32 minScale{ 0.75f }, maxScale{ 1.35f };
        f32 maxSlopeDegrees{ 32.0f };
        f32 minHeight{ -1000.0f }, maxHeight{ 1000.0f };  // m above the terrain's zero, faded over 30 m
        f32 minMoisture{ 0.0f }, maxMoisture{ 1.0f };     // valleys and hollows are moist, slopes and ridges dry
        f32 grass{ 1.0f }, rock{ 0.0f }, dirt{ 0.3f }, snow{ 0.0f };  // liking for the ground's layers
        f32 clusterSize{ 60.0f };               // m across a group
        f32 clustering{ 0.6f };                 // 0 even, 1 only in groups
        f32 alignToNormal{ 0.0f };              // 0 upright, 1 along the ground's normal
        f32 sink{ 0.1f };                       // m below the ground, at scale 1
        f32 windStrength{ 0.5f };
        f32 cullDistance{ 4000.0f };
        bool impostor{ true };                  // off for ground plants with a short cull distance: meshes only
        f32 impostorDetail{ 1.0f };
        bool castShadows{ true };
        bool enabled{ true };
        bool inWater{ false };                  // T16.8: may stand in rivers and lakes, as boulders do
        // T16.8: more parts of the same plant (bark, leaves, twigs), each with its own material; the first one holds the trunk.
        AssetRef mesh2{}, material2{}, mesh3{}, material3{}, mesh4{}, material4{};
        bool tree{ false };                     // bends in gusts like a tree (T11.5) and not like a blade; trees grown by the engine always do
    };

    // ---- Phase 3: Foliage (instanced GPU-culled scatter + wind sway) -------------------
    struct FoliageComponent
    {
        AssetRef mesh{};
        AssetRef material{};
        u32 instanceCount{ 400 };
        f32 scatterRadius{ 45.0f };
        f32 minScale{ 0.75f };
        f32 maxScale{ 1.45f };
        f32 maxSlopeDegrees{ 38.0f };
        f32 minHeight{ -50.0f };
        f32 maxHeight{ 50.0f };
        bool alignToNormal{ true };
        f32 windStrength{ 0.65f };
        f32 cullDistance{ 150.0f };
        u32 seed{ 42 };
        bool castShadows{ true };
        bool impostor{ false };        // T10.6: octahedral impostors past the swap distance; the instances live on the GPU
        f32 impostorDetail{ 1.0f };    // T10.6: scales the swap distance (1 = where an atlas texel covers a render pixel)

        // T25.3: placed with the brush in place of scattered; `places` holds them (Foliage.h)
        bool painted{ false };
        std::string places;
        f32 trunkRadius{ 0.0f };       // m at size 1; more than 0: characters and rays do not pass
        f32 trunkHeight{ 3.0f };
        f32 spacing{ 1.5f };           // m, of the brush
        bool hiddenHere{ false };      // runtime: the editor does not draw it

        // Runtime cached instance transforms: translation relative to instanceOrigin (T10.1)
        std::vector<Mat4> instanceWorlds;
        DVec3 instanceOrigin{};
        u64 generatedHash{ 0 };
        u32 revision{ 0 };             // T10.6: counts changes of instanceWorlds
        bool dirty{ true };
    };

    // ---- Phase 3: GPU Particle System --------------------------------------------------
    enum class EmitterShape : i32 { Point = 0, Sphere = 1, Box = 2, Cone = 3 };
    enum class ParticleRibbonMode : i32 { None = 0, EmitterStrip = 1, ParticleTrail = 2 };
    enum class ParticleEventTrigger : i32 { None = 0, OnDeath = 1, OnCollision = 2, OverLifetime = 3 };

    struct ParticleEmitterComponent
    {
        u32 maxParticles{ 2048 };
        f32 emissionRate{ 140.0f };
        u32 burstCount{ 0 };
        f32 lifetimeMin{ 1.0f };
        f32 lifetimeMax{ 2.6f };
        f32 speedMin{ 1.5f };
        f32 speedMax{ 4.5f };
        f32 spreadDegrees{ 26.0f };
        Vec3 gravity{ 0.0f, -2.5f, 0.0f };
        f32 drag{ 0.25f };
        f32 curlNoiseStrength{ 1.2f };
        f32 sizeStart{ 0.16f };
        f32 sizeEnd{ 0.02f };
        Vec3 colorStart{ 1.0f, 0.65f, 0.18f };
        Vec3 colorEnd{ 0.90f, 0.12f, 0.02f };
        f32 emissiveIntensity{ 8.0f };
        bool additive{ true };
        bool playing{ true };
        EmitterShape shape{ EmitterShape::Cone };
        f32 shapeRadius{ 0.35f };
        // T14.1: lit & volumetric fog-coupled particles
        bool lit{ true };             // non-additive particles receive sun (VSM/CSM), clustered lights, DDGI ambient & self-shadow
        f32 phaseG{ 0.45f };          // Henyey-Greenstein forward scattering anisotropy (-0.8..0.9)
        f32 selfShadow{ 0.85f };      // optical-depth self-shadow strength across emitter bounds
        f32 opacity{ 1.0f };          // base billboard alpha multiplier (0..1)
        bool injectFog{ false };      // inject smoke density / fire emission into froxel volumetric fog (sparse sparks show the coarse cells: leave it off)
        f32 fogDensity{ 1.0f };       // volumetric fog density / emission scale (0..4)
        f32 prewarmSeconds{ 0.0f };   // initial analytical pre-warm duration (0 = start empty)
        // T14.2: ribbons/trails, depth collisions, 3D curl/vortex, particle lights, events, flipbooks, mesh particles
        ParticleRibbonMode ribbonMode{ ParticleRibbonMode::None };
        f32 ribbonBladeLength{ 0.0f };   // > 0 in EmitterStrip mode: two-point sword-edge ribbon along local +Y
        f32 ribbonUvScale{ 0.5f };       // texture repeats per metre of arc length (zero stretch under speed change)
        f32 ribbonSegmentLength{ 0.06f };// target sub-frame arc subdivision length (m)
        bool collisionEnabled{ false };  // GPU depth-buffer collisions against previous-frame reversed-Z depth
        f32 collisionBounce{ 0.55f };    // normal velocity restitution (0..1)
        f32 collisionFriction{ 0.20f };  // tangential velocity damping on hit (0..1)
        f32 collisionKillChance{ 0.0f }; // probability of dying on collision (0..1)
        f32 collisionThickness{ 0.35f }; // thickness test depth (m) so particles behind thin objects pass through
        f32 curlFrequency{ 0.0f };       // > 0: spatial frequency of 3D tiled divergence-free curl volume (0 = legacy analytic curl)
        f32 vortexStrength{ 0.0f };      // tangential swirl acceleration around vortexAxis
        f32 vortexPull{ 0.0f };          // inward radial pull toward vortexAxis
        Vec3 vortexAxis{ 0.0f, 1.0f, 0.0f };
        f32 vortexRadius{ 4.0f };        // radial falloff scale (m)
        f32 vortexFalloff{ 1.5f };       // falloff exponent
        bool emitLights{ false };        // contribute top-N brightest/nearest particles to clustered lights (GPU, no readback)
        f32 lightRange{ 5.0f };          // particle point light range (m)
        f32 lightIntensity{ 2.5f };      // particle point light intensity multiplier
        ParticleEventTrigger eventTrigger{ ParticleEventTrigger::None };
        std::string eventTargetEntity{}; // name of target ParticleEmitter entity to spawn into
        u32 eventSpawnCount{ 2 };        // child particles spawned per triggering event (1..16)
        f32 eventInterval{ 0.25f };      // seconds between OverLifetime event triggers
        f32 eventInheritVelocity{ 0.35f };// fraction of parent velocity inherited by spawned child
        u32 flipbookCols{ 1 };           // atlas columns (cols * rows > 1 activates flipbook mode)
        u32 flipbookRows{ 1 };           // atlas rows
        f32 flipbookFps{ 0.0f };         // 0 = play once over particle lifetime; > 0 = loop at fps
        f32 flipbookMotionScale{ 0.35f };// motion-vector frame-blending warp strength (0 = linear crossfade)
        AssetRef flipbookTexture{};
        AssetRef flipbookMotionTexture{};
        AssetRef mesh{};
        AssetRef material{};
        f32 spinSpeed{ 3.0f };           // random 3D angular velocity (rad/s) for mesh particles

        // Runtime accumulator
        f32 emitCarry{ 0.0f };
        u32 pendingBurst{ 0 };
    };

    // ---- T25.5: plays a particle effect (.achfx) ----
    struct EffectComponent
    {
        AssetRef effect{};
        bool playing{ true };
        f32 scale{ 1.0f };
        f32 rate{ 1.0f };               // times what the effect spawns
        bool removeWhenDone{ false };   // the entity goes when a one-time effect is over
        std::string values;             // of its parameters: "size=2;colour=1 0.5 0.2"
        bool restart{ false };          // runtime
        bool done{ false };
        std::shared_ptr<vfx::EffectState> state;
    };

    // ---- Phase 8 (T8.4): deferred decal (box projector: entity transform = box, projects along local -y) ----
    enum class DecalBlendMode : i32 { AlphaBlend = 0, Multiply = 1 };
    enum class DecalPattern : i32 { Round = 0, RadialCracks = 1 };

    struct DecalComponent
    {
        Vec3 baseColor{ 0.12f, 0.10f, 0.08f };
        f32 opacity{ 0.9f };
        f32 roughness{ 0.85f };
        f32 normalStrength{ 0.4f };      // procedural raised-splat normal, RNM-blended
        Vec3 emissiveColor{ 1.0f, 0.45f, 0.1f };
        f32 emissiveIntensity{ 0.0f };   // masked by the decal shape
        DecalBlendMode blendMode{ DecalBlendMode::AlphaBlend };
        i32 sortOrder{ 0 };              // higher draws on top
        f32 maxAngleDegrees{ 70.0f };    // angle fade: surfaces steeper than this vs the projection axis get none
        f32 edgeFade{ 0.2f };
        bool affectDynamic{ false };     // false: skips skinned / dynamic rigid-body instances
        bool bakeIntoTerrain{ true };    // T11.2: a decal that stays still and does not glow becomes part of a large terrain's virtual texture
        bool enabled{ true };
        DecalPattern pattern{ DecalPattern::Round }; // T16.3: Round splat or RadialCracks charred scorch + cooling glowing fissures
    };

    // ---- Phase 3: Physics (Rigid Bodies + Colliders + Character Controller) ------------
    enum class RigidBodyType : i32 { Static = 0, Dynamic = 1, Kinematic = 2 };
    enum class ColliderShape : i32 { Box = 0, Sphere = 1, Capsule = 2, Hull = 3, Mesh = 4 };  // T25.1: hull and mesh of a mesh asset

    // T25.7: what moves only in a plane, as in games seen from the side.
    enum class MotionPlane : i32 { Free = 0, AcrossX = 1, AcrossZ = 2 };  // AcrossX: x and up, z stays; AcrossZ: z and up, x stays

    struct RigidBodyComponent
    {
        RigidBodyType bodyType{ RigidBodyType::Dynamic };
        f32 mass{ 1.0f };              // T25.1: 0 = from its size and what it is made of
        f32 linearDamping{ 0.04f };
        f32 angularDamping{ 0.08f };
        f32 restitution{ 0.35f };
        f32 friction{ 0.55f };
        bool useGravity{ true };
        bool freezeRotation{ false };
        bool floats{ true };           // T25.2: water carries it, as much as it is lighter than water
        f32 waterDrag{ 1.0f };         // times what a thing of its shape has
        Vec3 massOffset{ 0, 0, 0 };    // the middle of mass, from where its colliders put it; lower: it does not tip over
        MotionPlane plane{ MotionPlane::Free };  // T25.7

        // Runtime state
        Vec3 linearVelocity{ 0, 0, 0 };   // of its middle of mass
        Vec3 angularVelocity{ 0, 0, 0 };
        Vec3 forceAccum{ 0, 0, 0 };
        Vec3 torqueAccum{ 0, 0, 0 };
        bool sleeping{ false };
        f32 sleepTimer{ 0.0f };
    };

    struct ColliderComponent
    {
        ColliderShape shape{ ColliderShape::Box };
        Vec3 halfExtents{ 0.5f, 0.5f, 0.5f };
        f32 radius{ 0.5f };
        f32 height{ 1.8f };
        Vec3 offset{ 0.0f, 0.0f, 0.0f };
        bool isTrigger{ false };
        // T25.1. A collider below a rigid body that has none of its own belongs to that body.
        reflect::AssetRef mesh{};      // of hull and mesh; empty: the mesh this entity is drawn with
        u32 layer{ 0 };                // physics::PhysicsRules
        std::string material{};        // empty: friction and restitution of the body
        bool fromAbove{ false };       // T25.7: holds only what comes down on it: a platform to jump through
    };

    // T25.1: holds two bodies together. The first is the one this entity belongs to, the second `other` or, if it is empty, the world.
    enum class JointKind : i32 { Fixed = 0, Hinge = 1, Slider = 2, Ball = 3, Distance = 4 };

    struct JointComponent
    {
        JointKind kind{ JointKind::Hinge };
        reflect::EntityRef other{};    // one without a body counts as the world, but may be moved. Distance: to its middle
        Vec3 anchor{ 0, 0, 0 };        // where it sits, in the space of this entity
        Vec3 axis{ 0, 1, 0 };          // of hinge and slider; the bone of a ball joint
        bool limited{ false };
        f32 low{ -90.0f }, high{ 90.0f };  // degrees of a hinge, metres of a slider; ball: `high` is how far it swings
        f32 spring{ 0.0f };            // Hz, towards `target`; 0 = none. Distance: 0 = a rope
        f32 springDamping{ 1.0f };     // 1 = without swinging over
        f32 target{ 0.0f };            // degrees or metres. Distance: its length, 0 = as at the start
        bool motor{ false };
        f32 motorSpeed{ 0.0f };        // degrees or metres per second
        f32 motorForce{ 100.0f };      // the most it can do: Nm or N. With speed 0 it is a brake
        f32 breakForce{ 0.0f };        // N; 0 = never
        bool collide{ false };         // the two bodies touch each other

        // Runtime state
        bool held{ false };            // where the second body is held is known
        Vec3 heldPoint{ 0, 0, 0 };     // in the space of the second body (or of `other`, if that has none)
        DVec3 heldWorld{};             // without `other`: in the world
        Quat heldTurn{};
        f32 heldLength{ 0.0f };
        bool broken{ false };
        f32 position{ 0.0f };          // degrees or metres now
        f32 force{ 0.0f };             // N now
    };

    // T25.1: pushes what is inside the trigger volume of its entity.
    enum class ForceZoneKind : i32 { Wind = 0, Pull = 1, Whirl = 2 };

    struct ForceZoneComponent
    {
        ForceZoneKind kind{ ForceZoneKind::Wind };
        Vec3 direction{ 0, 1, 0 };     // of wind, axis of a whirl; in the space of the entity
        f32 strength{ 20.0f };         // m/s2 where it is strongest; below 0 the other way
        f32 falloff{ 0.0f };           // 0: the same everywhere, 1: nothing at the rim
        f32 drag{ 0.0f };              // 1/s, slows down what is inside
        f32 airSpeed{ -1.0f };         // T26.3: m/s for plants, cloth, hair, effects. Below 0: 0.6 of the strength
        bool everyMass{ true };        // false: strength is a force in N, light things fly farther
        bool characters{ true };
        bool enabled{ true };
    };

    // ---- Phase 25 (T25.2): parts that make a body a vehicle -----------------------------
    // Any body can have them, on itself or on its children, in any number: a car is a body with four wheels, a boat one with a thruster
    // and a rudder, a glider one with wings. Levers are moved by scripts (`drive`), by C++, or by the player.
    enum class Lever : i32 { None = 0, Throttle, Brake, HandBrake, Steer, Pitch, Roll };

    struct VehicleComponent
    {
        bool player{ false };          // the player drives it: Move (throttle, steer), Jump (hand brake)
        bool flies{ false };           // the player's Move is a stick: pitch and roll; Sprint and Walk raise and lower the throttle
        // Engine of the wheels
        f32 torque{ 320.0f };          // Nm, the most it has
        f32 idleRpm{ 900.0f }, maxRpm{ 6500.0f };
        i32 gears{ 5 };
        f32 firstGear{ 3.4f }, topGear{ 0.85f }, finalDrive{ 3.6f };  // turns of the engine for one of the wheel; gears between are spaced evenly
        f32 shiftSeconds{ 0.22f };
        f32 engineBrake{ 0.12f };      // share of its torque that holds against the wheels without throttle
        f32 differentialLock{ 0.35f }; // 0: the wheel without grip gets away, 1: driven wheels turn alike
        // Behaviour
        f32 steerSeconds{ 0.25f };     // from the middle to the end
        f32 calmSpeed{ 22.0f };        // m/s; at this speed it steers half as far
        f32 antiRoll{ 0.35f };         // how much the two wheels of an axle hold each other
        f32 airDrag{ 0.7f };           // m2: front area times drag coefficient
        bool gripControl{ true };      // neither throttle nor brake makes the wheels slide

        // Levers: -1 .. 1, brakes 0 .. 1. Throttle below 0 brakes, then drives backwards.
        f32 throttle{ 0.0f }, brake{ 0.0f }, handBrake{ 0.0f }, steer{ 0.0f }, pitch{ 0.0f }, roll{ 0.0f };
        // Runtime state
        f32 rpm{ 0.0f }, speed{ 0.0f }, steerNow{ 0.0f }, shiftLeft{ 0.0f }, sinceShift{ 0.0f };
        i32 gear{ 1 };                 // -1 backwards
        i32 wheelsDown{ 0 };           // wheels on the ground
        f32 slip{ 0.0f };              // m/s, of the wheel that slides most
        bool wet{ false };             // it swims
    };

    // Where its entity is: the middle of the wheel while the vehicle stands on level ground. It turns around the x axis of the body.
    struct WheelComponent
    {
        f32 radius{ 0.34f };
        f32 travel{ 0.22f };           // m from the highest to the lowest place
        f32 springHertz{ 1.6f };       // how often the body would swing in a second
        f32 springDamping{ 0.6f };     // 1 = without swinging over
        f32 grip{ 1.05f };             // times what the ground has
        f32 slideGrip{ 0.75f };        // share that is left while it slides
        f32 steerDegrees{ 0.0f };      // at the end of the lever; below 0: against it
        f32 power{ 0.0f };             // share of the engine, 0: runs free
        f32 brakeTorque{ 1600.0f }, handBrakeTorque{ 0.0f };  // Nm
        f32 mass{ 18.0f };

        // Runtime state
        bool held{ false };            // the next two are known
        DVec3 hub{};                   // its place and turn below its parent, as made
        Quat hubTurn{};
        f32 turn{ 0.0f }, spin{ 0.0f }; // radians, radians per second
        f32 lift{ 0.0f };              // m above `hub`
        f32 load{ 0.0f }, slip{ 0.0f }; // N; m/s that the tyre slides
        f32 angle{ 0.0f };             // radians it is steered
        bool grounded{ false };
        EntityId ground{ ecs::kNullEntity };
        Vec3 contact{};                // of the world
    };

    // A thin surface that air or water pushes against: wing, tail, rudder, keel. x is its span, z points forwards, y is up.
    struct WingComponent
    {
        f32 span{ 2.0f }, chord{ 0.5f };  // m
        f32 camber{ 0.0f };               // degrees; more than 0: it lifts when it goes straight ahead
        f32 stallDegrees{ 15.0f };
        f32 drag{ 0.015f };               // coefficient when it goes straight ahead
        Lever control{ Lever::None };
        f32 controlDegrees{ 20.0f };      // at the end of the lever; below 0: the other way
        bool turnsMesh{ false };          // its entity turns with the lever, around its x axis

        // Runtime state
        bool held{ false };
        Quat hubTurn{};
        f32 attack{ 0.0f };               // degrees
        Vec3 force{};                     // N
    };

    // Pushes its body: propeller, jet, outboard motor. It sits at its entity.
    struct ThrusterComponent
    {
        Vec3 direction{ 0, 0, 1 };
        f32 force{ 2000.0f };             // N at full lever
        f32 backwards{ 0.4f };            // share of it with the lever below 0
        f32 topSpeed{ 0.0f };             // m/s at which nothing is left of it; 0: always the same
        f32 seconds{ 0.6f };              // until it follows the lever
        Lever control{ Lever::Throttle };
        i32 medium{ 0 };                  // 0 anywhere, 1 only in the air, 2 only in water
        f32 steerDegrees{ 0.0f };         // turns with the steering around y
        f32 meshTurns{ 0.0f };            // turns of its entity per second at full lever, around `direction`

        // Runtime state
        bool held{ false };
        Quat hubTurn{};
        f32 output{ 0.0f };               // -1 .. 1
        f32 meshAngle{ 0.0f };
    };

    // A camera that follows its parent, behind it and out of walls. Put it on a child with a Camera. For everything that is steered.
    struct FollowCameraComponent
    {
        f32 distance{ 7.0f }, height{ 1.6f };  // m; the point it looks at is `height` above the parent
        f32 pitchDegrees{ 12.0f };        // from above
        f32 turnSeconds{ 0.35f };         // until it is behind it again
        f32 moveSeconds{ 0.06f };
        f32 speedFov{ 8.0f };             // degrees more at 40 m/s
        f32 speedDistance{ 0.12f };       // share farther away at 40 m/s
        bool followPitch{ false };        // for things that fly
        bool mouse{ true };               // the player looks around with mouse or right stick; it comes back after a while
        bool collide{ true };

        // Runtime state
        bool started{ false };
        DVec3 at{}, seen{};
        f32 yaw{ 0.0f }, pitch{ 0.0f }, lookYaw{ 0.0f }, lookPitch{ 0.0f }, sinceLook{ 0.0f }, away{ 0.0f }, fov{ 0.0f };
    };

    struct CharacterControllerComponent
    {
        f32 radius{ 0.4f };
        f32 height{ 1.8f };
        f32 stepOffset{ 0.45f };
        f32 slopeLimitDegrees{ 48.0f };
        f32 moveSpeed{ 6.0f };
        f32 sprintMultiplier{ 1.75f };
        f32 jumpSpeed{ 6.5f };
        f32 gravity{ -19.6f };
        f32 walkSpeed{ 0.0f };         // T16.2: with Ctrl held; 0 = no walking
        f32 acceleration{ 18.0f };     // 1/s: how fast it reaches the wished speed
        f32 turnSpeedDegrees{ 0.0f };  // per second; 0 = turns at once
        bool enablePlayerInput{ true };
        bool swims{ true };            // T25.2: in water up to its chest it swims; off: it walks on the bottom
        f32 swimSpeed{ 0.5f };         // share of its speed
        i32 player{ 0 };               // T25.7: whose keys or pad it listens to, 0 .. 3
        MotionPlane plane{ MotionPlane::Free };

        // Runtime state
        f32 through{ 0.0f };           // seconds it falls through what holds only from above
        bool onPlatform{ false };      // stands on such a thing
        bool seated{ false };          // it rides in something: goes where its parent goes, and nothing bumps into it
        bool swimming{ false };
        f32 inWater{ 0.0f };           // m of it under water
        Vec3 velocity{ 0, 0, 0 };
        Vec3 groundNormal{ 0, 1, 0 };
        bool grounded{ false };
        f32 yaw{ 0.0f };
        f32 coyoteTimer{ 0.0f };
        // Movement asked for by code (m/s, world space); keys win while they are pressed.
        Vec3 aiMove{ 0, 0, 0 };
        bool aiJump{ false };
        // T21.5: what it stands on (nothing for terrain and moving bodies), and where on it
        EntityId ground{ ecs::kNullEntity };
        Vec3 groundOffset{};
        Quat groundRotation{};
        // T21.6: asked for by code
        f32 hold{ 0.0f };              // seconds it stands still (hit stop)
        Vec3 dash{ 0, 0, 0 };          // a way in metres that it covers within dashSeconds, fast at first; wins over keys
        f32 dashSeconds{ 0.0f }, dashLeft{ 0.0f };
        bool facing{ false };          // it looks along faceYaw and walks sideways and backwards
        f32 faceYaw{ 0.0f };
        bool rooted{ false };          // it does not walk or jump, whatever keys and code ask for
        f32 down{ 0.0f };              // T23.4: seconds; somebody else moves it, nothing bumps into its capsule
        f32 carried{ 0.0f };           // T26.4: seconds; a bent move (anim::bendMove) moves it, neither weight nor walls do
        // T22.1: root motion accumulated by AnimSystem, consumed in SimPhysics::stepCharacters
        Vec3 rootMotionMove{ 0, 0, 0 };
        f32 rootMotionYaw{ 0.0f };
        // T26.11: where it is wanted, for clips that follow or lead it
        Vec3 wish{ 0, 0, 0 };          // m/s, world space, by keys or code
        f32 wishTurn{ 0.0f };          // rad to where it should look
        f32 wishLeft{ 0.0f };          // seconds this still holds; 0 = nobody steps this controller
        f32 led{ 0.0f };               // seconds; clips move and turn it, its own speed over the ground is only told
    };

    // T25.8: the network moves this entity, or a part of it. Made while a game on several computers runs, never saved.
    struct NetworkComponent
    {
        enum class Role : u8
        {
            Copy,    // another computer decides where it is
            Own,     // the character of the player here: it goes ahead of what the server says
            Driven   // at the server: the character of a player at another computer
        };
        Role role{ Role::Copy };
        u32 item{ 0 };  // number of the whole
        bool lies{ false };  // on the ground at the server, there: the body here falls in its own way and is drawn to it
        DVec3 liesAt{};
    };

    // T25.7: the camera of a player, on the entity with its Character Controller. One picture for each player that has one; two and more
    // share the screen. Game/Players.h.
    enum class CameraRigKind : i32 { ThirdPerson = 0, FirstPerson = 1, TopDown = 2, SideView = 3 };

    struct CameraRigComponent
    {
        CameraRigKind kind{ CameraRigKind::ThirdPerson };
        f32 distance{ 5.0f };
        f32 height{ 1.5f };            // of the point it looks at, above the feet; first person: of the eyes
        f32 shoulder{ 0.0f };          // m to the right of it
        f32 yawDegrees{ 0.0f }, pitchDegrees{ -12.0f };  // at the start, or for good
        f32 lowestPitch{ -70.0f }, highestPitch{ 60.0f };
        f32 fovDegrees{ 60.0f };
        bool flat{ false };            // no perspective, as in drawn 2D
        f32 flatHeight{ 12.0f };       // m of the world from the lower to the upper edge of the picture
        bool looks{ true };            // the player turns it
        bool zooms{ false };           // and brings it nearer and farther with the wheel
        bool bodyFollows{ false };     // the body looks where the camera looks and walks sideways; always so in first person
        bool collides{ true };         // stays out of walls (third person)
        f32 lag{ 0.08f };              // seconds to follow
        f32 lookAhead{ 0.0f };         // m it goes ahead at full speed
        f32 freeWidth{ 0.0f }, freeHeight{ 0.0f };  // m around the middle within which it stays where it is
        bool limited{ false };         // the picture does not leave this part of the world
        Vec3 low{ -100, -100, -100 }, high{ 100, 100, 100 };
        bool everybody{ false };       // of the first player: all of them in one picture that grows as they part
        bool stacked{ false };         // of the first player: two pictures above each other

        struct Run { bool placed{ false }; DVec3 at{}; Vec3 ahead{}; f32 yaw{ 0 }, pitch{ 0 }, zoom{ 1 }, near_{ 1 }; } run;
    };

    // T25.7: a picture that stands in the world, cut out along what is opaque in it. World/Sprites.h.
    enum class SpriteFacing : i32 { Fixed = 0, Camera = 1, Upright = 2 };

    struct SpriteComponent
    {
        AssetRef sheet{};
        i32 frame{ 0 };                // without an animation
        std::string animation{};
        f32 speed{ 1.0f };
        bool playing{ true };
        bool byMotion{ false };        // Idle, Walk, Run, Jump, Fall, Swim of the character it belongs to, and its direction
        bool flip{ false };
        SpriteFacing facing{ SpriteFacing::Fixed };
        Vec3 color{ 1, 1, 1 };
        f32 glow{ 0.0f };
        // Runtime
        f32 time{ 0.0f };
        bool once{ false };            // an animation that code asked for: byMotion waits for its end
        bool finished{ false }, made{ false };
        i32 shown{ 0 };
    };

    struct TileMapComponent
    {
        AssetRef sheet{};
        std::string tiles{};           // TileGrid::encode()
        bool solid{ true };            // tiles are what the sheet says they are; off: a background
        f32 thickness{ 2.0f };         // m that its solid tiles reach through, for things that are not held to a plane
        Vec3 color{ 1, 1, 1 };
        u64 solidMesh{ 0 };            // runtime
    };

    // T21.6: hangs an entity on a bone of the character it belongs to: a weapon in the hand, a lamp on the belt.
    struct AttachToBoneComponent
    {
        std::string bone{ "HandR" };
        Vec3 offset{ 0, 0, 0 };
        Vec3 rotation{ 0, 0, 0 };      // degrees
        std::string gripBone;          // the other hand holds it too: this bone comes to gripPoint
        Vec3 gripPoint{ 0, 0, 0 };     // in the space of this entity, whose y axis runs through the hand
        Vec3 gripAxis{ 0, 0, 1 };      // the axis of the closed other hand, in the space of its bone
        Vec3 gripPalm{ 0, 0, 0 };      // the middle of the closed other hand, in the space of its bone
        f32 gripWeight{ 1.0f };
    };

    // T22.3: a hand, a foot or the head of a character goes to where this entity is: a lever, a ladder rung, the second grip of a staff.
    struct HandleGoalComponent
    {
        std::string handle{ "HandL" };  // the bone: a hand, a foot, or the head, which looks at it
        reflect::EntityRef character;            // nothing = the character this belongs to
        bool enabled{ true };
        bool turn{ true };              // the hand is turned like this entity, too
        f32 weight{ 1.0f };
        f32 blend{ 0.2f };              // s to get there and back
        f32 now{ 0.0f };                // how far it is
        bool told{ false };
    };

    // T23.3: clothes or armour on a character. The body they cover is not drawn.
    struct EquipmentComponent
    {
        bool hideCovered{ true };
        f32 depth{ 0.04f };            // m below the piece where nobody sees the skin
        std::string hides;             // a bone group of the rig that is hidden as a whole, like the hand in a gauntlet
    };

    // T21.6: what hits: a capsule that follows its entity and is swept from frame to frame while its window is open.
    struct HitVolumeComponent
    {
        Vec3 from{ 0, 0, 0 }, to{ 0, 1, 0 };
        f32 radius{ 0.08f };
        std::string window{ "hit" };   // open between the events <window>_start and <window>_end of the character's action
        bool always{ false };          // open all the time: traps, flames, thrown things
        bool hitsGround{ false };

        struct Runtime
        {
            bool open{ false }, placed{ false };
            u32 play{ 0 };             // the action it is open for
            DVec3 a{}, b{};
            std::vector<EntityId> done;  // each is hit once in a window
        } run;
    };

    // T21.6: next to a skinned mesh: hits find its limbs, as capsules made from the skin weights. Without it a character is one capsule.
    struct HurtBodyComponent
    {
        bool enabled{ true };
        f32 inflate{ 0.02f };          // m
    };

    // T21.6: named values with an upper end and a way back, and what changes them for a while (World/Combat.h).
    struct AttributesComponent
    {
        std::string list{ "health 100" };  // "health 100; stamina 60 +20 after 0.8": name, most, per second, seconds of rest before that

        struct Attribute { std::string name; f32 value{ 0.0f }, most{ 0.0f }, perSecond{ 0.0f }, after{ 0.0f }, rest{ 0.0f }; bool empty{ false }; };
        struct Effect { std::string name, attribute; f32 seconds{ 0.0f }, perSecond{ 0.0f }, add{ 0.0f }, multiply{ 1.0f }; };  // seconds < 0: until removed
        struct Runtime
        {
            std::string parsed;
            std::vector<Attribute> attributes;
            std::vector<Effect> effects;
        } run;
    };

    // T16.2: turns the movement of a CharacterController into the pose of the creature below it (World/Hero.h).
    struct HeroComponent
    {
        bool footIk{ true };       // feet find the ground, hips give way
        f32 lean{ 1.0f };          // how much the body leans into speed and turns
        f32 demoHeading{ 0.0f };   // degrees; where the --hero-demo route starts out to

        struct Foot
        {
            DVec3 place{};         // where it stands in the world
            DVec3 touch{};         // the point it turns about: heel or ball
            f32 yaw{ 0.0f };       // of the standing foot in the world
            f32 turned{ 0.0f };    // the foot against the root
            bool heel{ false };
            Vec3 offset{};
            Vec3 normal{ 0, 1, 0 };
            f32 ground{ 0.0f };    // height of the ground below it, above the root
            f32 contact{ 1.0f };
            bool planted{ false };
        };
        struct Runtime
        {
            bool started{ false }, flying{ false };
            DVec3 position{};
            f64 time{ 0.0 };
            f32 yaw{ 0.0f }, speed{ 0.0f }, turn{ 0.0f }, push{ 0.0f }, climb{ 0.0f }, fall{ 0.0f };
            f32 phase{ 0.0f }, moving{ 0.0f }, air{ 0.0f }, airTime{ 0.0f }, sink{ 0.0f }, squash{ 0.0f }, squashSpeed{ 0.0f }, tailTurn{ 0.0f }, overreach{ 0.0f };
            Vec3 look{ 0, 0, 1 };
            Foot feet[2];          // right, left
            std::shared_ptr<anim::Pose> pose;
            f32 way{ 0.0f }, back{ 0.0f };       // T21.6: radians from where it looks to where it goes; 1 = backwards
            EntityId lock{ ecs::kNullEntity };   // T21.6: its camera keeps this in view
            // T22.4: cached parameter handles into the hero's AnimGraphPlayer (zero string lookup per frame)
            struct ParamSlot { u64 graphId{ 0 }; u32 rev{ 0 }; u32 idx{ kInvalidIndex }; };
            std::array<ParamSlot, 8> paramSlots{};
        } run;
    };

    // ---- Phase 3: Spatial Audio (XAudio2 + X3DAudio) -----------------------------------
    struct AudioSourceComponent
    {
        AssetRef sound{};      // T25.6: a sound says by itself how it is heard; without one the clip is played as the fields below say
        AssetRef clip{};
        f32 volume{ 0.8f };
        f32 pitch{ 1.0f };
        f32 minDistance{ 1.5f };
        f32 maxDistance{ 45.0f };
        bool loop{ true };
        bool playOnStart{ true };
        bool spatial3D{ true };
        bool occlusion{ true };
        f32 dopplerScale{ 1.0f };

        // Runtime flags
        bool playing{ false };
        f32 currentOcclusion{ 0.0f };
        f32 currentGain{ 0.0f };
        std::vector<std::pair<std::string, f32>> numbers;        // T25.6: for the curves of the sound
        std::vector<std::pair<std::string, std::string>> words;  // for its cases; asked when it starts
    };

    // ---- Phase 25 (T25.6): places that sound, and steps ---------------------------------
    enum class ZoneShape : u32 { Box, Sphere, Everywhere };
    enum class ZoneReverb : u32 { Keep, Dry, SmallRoom, Room, Hall, Church, Cave, Forest, Pipe, Own };
    struct SoundZoneComponent
    {
        ZoneShape shape{ ZoneShape::Box };
        Vec3 size{ 10, 5, 10 };     // m, of a box, around the entity
        f32 radius{ 10.0f };        // m, of a sphere
        f32 fade{ 2.0f };           // m from the rim to where it counts fully
        i32 priority{ 0 };          // the higher one is on top of the lower one
        bool enabled{ true };
        ZoneReverb reverb{ ZoneReverb::Hall };
        f32 decay{ 1.5f }, delay{ 0.02f }, bright{ 5000.0f }, early{ 0.5f }, amount{ 0.35f };  // of ZoneReverb::Own
        AssetRef ambience{};        // heard inside
        f32 ambienceVolume{ 1.0f };
        AssetRef music{};           // plays while the listener is inside
        std::string musicState;     // empty: what the facts of the game say
        std::string snapshot;       // of the mixer, while the listener is inside
    };

    // T26.2: the look of a place, an hour or a moment of the story. See World/LookZones.h.
    struct LookZoneComponent
    {
        ZoneShape shape{ ZoneShape::Box };
        Vec3 size{ 10, 5, 10 };     // m, of a box, around the entity
        f32 radius{ 10.0f };        // m, of a sphere
        f32 fade{ 2.0f };           // m from the rim to where it counts fully
        i32 priority{ 0 };          // the higher one is on top of the lower one
        bool enabled{ true };
        f32 fromHour{ 0.0f }, toHour{ 24.0f }, hourFade{ 1.0f };
        std::string when;           // a condition of facts; empty: always
        f32 seconds{ 1.0f };        // to come and to go
        std::vector<std::string> changes;  // "exposure + 0.5"
        AssetRef weather{};         // a kind of weather while the viewer is inside

        // Runtime state
        bool holds{ false };        // `when`, written by the story
    };

    // T26.15: a picture of the level from above and what of it the players have seen. World/WorldMap.h; drawn by the Map widget.
    struct WorldMapComponent
    {
        AssetRef picture{};         // north (+z) up, over all of `size`; the Studio takes it
        Vec3 size{ 512, 0, 512 };   // m around the entity; y = 0: at any height, else a storey, a house or a cave of its own
        bool enabled{ true };
        bool hideUnseen{ true };
        f32 seeRadius{ 60.0f };     // m around a player that become known
        f32 cell{ 16.0f };          // m: how finely that is remembered
        i32 pixels{ 2048 };         // of the picture's longer side, when it is taken
        f32 heightLines{ 0.0f };    // m between two of them, drawn over the picture; 0: none

        // Runtime state
        std::vector<u8> seen;       // rows from the north, 1 = seen
        u32 columns{ 0 }, rows{ 0 }, seenCount{ 0 };
    };

    // T26.15: something a map shows.
    struct MapMarkComponent
    {
        std::string label;          // empty: only the sign
        std::string kind;           // a word, so that a map can show some kinds only: Goal, Shop
        AssetRef icon{};            // empty: a dot
        Vec3 color{ 0.95f, 0.75f, 0.25f };
        f32 size{ 26.0f };          // on a screen 1080 high
        bool shown{ true };         // logic changes it: markOnMap(entity, true)
        bool alwaysKnown{ false };  // also where nobody has been yet
        bool atRim{ false };        // outside of what the map shows it waits at the edge
        bool turns{ false };        // the way the entity looks
    };

    struct FootstepsComponent
    {
        AssetRef sound{};           // its words: ground = Wood, Stone, Grass, Water ...; move = Walk, Run, Land; its number: speed
        f32 volume{ 1.0f };
        f32 stride{ 0.0f };         // m; 0: by the feet of the animation, or by its speed if that says nothing
    };

    struct AudioListenerComponent
    {
        bool active{ true };
        f32 masterVolume{ 1.0f };
    };

    // ---- Phase 3: Scripting Runtime (AcheronScript) ------------------------------------
    struct ScriptComponent
    {
        AssetRef script{};
        std::string inlineSource;
        bool enabled{ true };
        f32 paramA{ 1.0f };
        f32 paramB{ 1.0f };

        // Runtime state
        std::string lastError;
        bool compiled{ false };
        u64 compiledHash{ 0 };
    };

    // ---- T25.3: what levels are built of (World/Building.h) ------------------------------
    // A smooth curve through the children that have a Spline Point, in their order.
    struct SplineComponent
    {
        bool closed{ false };
        Vec3 color{ 1.0f, 0.75f, 0.2f };  // in the editor
    };

    struct SplinePointComponent
    {
        f32 width{ 1.0f };         // times that of what runs along the curve
        f32 rollDegrees{ 0.0f };   // to the right
        bool corner{ false };
    };

    // Makes the mesh of its entity along the curve of the entity itself or of the closest one above it.
    enum class SplineFill : i32 { Ribbon = 0, Bend = 1, Copies = 2 };
    struct SplineMeshComponent
    {
        SplineFill fill{ SplineFill::Ribbon };
        AssetRef mesh{};               // of Bend and Copies; its z axis runs along the curve
        f32 width{ 4.0f };             // m, a ribbon
        f32 thickness{ 0.12f };        // m, its sides
        f32 detail{ 0.5f };            // m between its corners
        f32 tile{ 2.0f };              // m that the texture covers
        bool stretch{ false };         // the texture is as wide as the ribbon
        f32 spacing{ 0.0f };           // m from piece to piece, 0: as long as the mesh is
        Vec3 offset{ 0.0f, 0.03f, 0.0f };  // m to the right, up, ahead
        Vec3 turn{};                   // degrees, of the mesh
        Vec3 scale{ 1.0f, 1.0f, 1.0f };
        f32 turnChance{ 0.0f }, scaleChance{ 0.0f };  // degrees, share: each copy a little different
        bool upright{ true };          // copies do not lean with the curve
        bool onGround{ true };         // lies on what is below the curve
        f32 start{ 0.0f }, end{ 0.0f };  // m left out
        u32 seed{ 1 };
    };

    enum class SplineEnd : i32 { Stay = 0, Again = 1, Return = 2 };
    struct SplineFollowerComponent
    {
        reflect::EntityRef spline{};
        f32 speed{ 2.0f };             // m/s
        f32 distance{ 0.0f };          // m along the curve
        SplineEnd atEnd{ SplineEnd::Again };
        bool moving{ true };
        bool turns{ true };            // looks where it goes
        bool upright{ false };         // and does not lean
        Vec3 offset{};                 // m to the right, up, ahead
        // Runtime state
        bool back{ false }, arrived{ false };
    };

    // A simple solid to lay out a level with. It stands on its origin; walls and floors get holes by children with an Opening.
    enum class BlockShape : i32 { Box = 0, Stairs = 1, Ramp = 2, Roof = 3, Column = 4 };
    struct BlockComponent
    {
        BlockShape shape{ BlockShape::Box };
        Vec3 size{ 2.0f, 2.0f, 2.0f };  // m
        i32 steps{ 0 };                 // of stairs, 0: 18 cm each
        i32 sides{ 24 };                // of a column
        f32 tile{ 2.0f };               // m that the texture covers
    };

    struct BlockOpeningComponent
    {
        f32 width{ 1.0f }, height{ 2.1f };  // m; its origin is the middle of the lower edge
    };

    // T25.9: Acheron/World/Breaking.h.
    enum class BreakPattern : i32 { Chunks = 0, Splinters = 1, Bricks = 2 };
    enum class BreakHold : i32 { Below = 0, BelowAndSides = 1, Around = 2, Above = 3 };
    struct BreakableComponent
    {
        BreakPattern pattern{ BreakPattern::Chunks };
        i32 pieces{ 24 };
        f32 rough{ 0.3f };
        i32 seed{ 1 };
        AssetRef inside{};              // material of the new faces; empty: that of the mesh
        f32 tile{ 1.0f };               // m that its texture covers
        f32 strength{ 10.0f };          // damage that knocks one piece off
        f32 fromImpact{ 0.1f };         // damage for each Ns
        f32 carries{ 0.0f };            // m of itself that hang on a place before it gives way; 0 = any
        BreakHold hold{ BreakHold::Below };  // of a thing without a moving body
        f32 stays{ 12.0f };             // s that what fell off lies there; 0 = for good
        AssetRef sound{}, effect{};     // where something comes off
        // state: 0 = the piece is still a part, else the number of the group it left with
        std::vector<i32> groups;
        Vec3 hitAt{}, hitPush{};        // the last blow, from the entity, for the other computers

        struct Blow { DVec3 at{}; f32 damage{ 0.0f }, radius{ 0.0f }; Vec3 push{}; f32 burst{ 0.0f }; };
        std::vector<Blow> blows;        // not looked at yet
        bool opened{ false };           // runtime: its pieces are there instead of its mesh and its collider
        u32  known{ 0 };       // to Breakables: another number means that this is another thing under the same entity
    };

    // A piece, or a group of them, that a breakable thing consists of now. Not reflected: never saved, never sent.
    struct PieceComponent
    {
        ecs::EntityId root{ ecs::kNullEntity };  // may be gone
        i32 piece{ -1 };                         // -1: the body of a group
        bool fresh{ false };                     // it came off a moment ago: it slides along its neighbours and does not jam
    };

    // Only the editor looks at it.
    struct EditorStateComponent
    {
        std::string layer;
        bool hidden{ false }, locked{ false };
        bool group{ false };           // a click on what is below takes this entity first
    };

    // ---- Phase 3: Prefabs --------------------------------------------------------------
    struct PrefabComponent
    {
        AssetRef prefab{};
        u64 sourceUuid{ 0 };
        bool isRoot{ false };
    };

    // ---- Phase 3: World Partition & Streaming ------------------------------------------
    struct StreamingSourceComponent
    {
        f32 loadRadius{ 0.0f };  // 0: as far as the World Cells or the Level Part say
        bool active{ true };
    };

    struct WorldPartitionTagComponent
    {
        bool alwaysLoaded{ false };
    };

    // T25.4: the running game keeps only what is near (World/Levels.h, Game/LevelStream.h).
    struct WorldCellsComponent
    {
        f32 cellSize{ 64.0f };
        f32 distance{ 96.0f };      // from the player or the camera to the edge of a cell
        f32 farDistance{ 800.0f };  // up to here large things of cells that are not loaded are still seen
        f32 farSize{ 3.0f };        // metres; what is smaller is not seen from far away
        bool showGrid{ false };
    };

    enum class PartLoad : u32 { Near, Always, Logic };  // Logic: by loadLevelPart(part) and unloadLevelPart(part)

    struct LevelPartComponent  // another level inside of this one, at the place of this entity
    {
        std::string level;  // Content/Levels/House.achscene
        PartLoad load{ PartLoad::Near };
        f32 distance{ 100.0f };
        f32 farDistance{ 800.0f };
        bool skipSky{ true };  // not its sky, sun, ocean and cameras
        bool wanted{ false };  // Logic: what was asked for last. Saved.
        // Not saved
        bool here{ false };    // all of it is loaded and runs
        u64 shown{ 0 };        // the editor's preview: what it was made from
    };

    // Registers every built-in component with the reflection system (idempotent).
    void registerBuiltinComponents();
}
