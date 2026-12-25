#pragma once

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/Render/ParticleSystem.h>
#include <Acheron/Render/RaytracingWorld.h>
#include <array>
#include <Acheron/World/LookZones.h>
#include <Acheron/World/Scene.h>
#include <array>
#include <optional>
#include <unordered_map>
#include <vector>

namespace acheron::render
{
    namespace detail { class OceanSystem; }
    [[nodiscard]] std::string checkAirOnGpu(gfx::GfxDevice& device);  // T26.3 self-test: both versions of the air say the same
    namespace detail { class AtmosphereRenderer; class ShortRangeGi; class ManyLights; class HybridReflections; class ImpostorSystem; class TerrainSystem; class BiomeSystem; class GrassSystem; class AirSystem; class GroundDeform; class FurSystem; class ClothSystem; class MotionBlur; class DepthOfField; class ColorGrading; class WeatherSystem; struct FoliageSlots; }

    // T14.4: per-view physical bokeh depth-of-field parameters (populated from CameraComponent,
    // cinematic sequencer keyframes or CLI --dof; disabled by default).
    struct DepthOfFieldParams
    {
        bool enabled{ false };
        f32 focusDistance{ 10.0f };
        f32 fStop{ 2.8f };
        f32 focalLengthMm{ 50.0f };
        f32 sensorHeightMm{ 24.0f };
        u32 bladeCount{ 6 };
        f32 bladeRotationDeg{ 0.0f };
        bool cinematic{ false };
        f32 anamorphic{ 1.0f };
        f32 catsEye{ 0.25f };
    };

    struct RenderView
    {
        Mat4 view{};
        Mat4 projection{};  // reversed-Z, infinite far plane (see makeProjection)
        DVec3 position{};  // T10.1: double; `view`'s own translation is ignored (rebuilt relative to the render origin)

        // T10.1: view matrix whose rotation is exact far from the origin (lookAt(eye, eye + forward) in float is not):
        // rotation from the direction alone, translation -eye in float (for CPU users; the renderer rebuilds it).
        [[nodiscard]] static Mat4 makeView(const DVec3& eye, const Vec3& forward, const Vec3& up)
        {
            const Mat4 r = Mat4::lookAtLH({ 0, 0, 0 }, forward, up);
            return r.withTranslation(r.transformVector(-eye.toFloat()));
        }
        Vec3 forward{ 0, 0, 1 };
        f32 nearPlane{ 0.05f };
        f32 fovY{ 1.0472f };
        f32 aspect{ 1.0f };
        u32 width{ 1 }, height{ 1 };  // output resolution
        f32 deltaTime{ 1.0f / 60.0f };
        f32 waterTime{ -1 }; // fixed-step inland demo captures
        bool cameraCut{ false };      // discard temporal history (teleports, scene loads)
        bool orthographic{ false };   // orthographic projection (Top / Front / Right viewports)
        f32 orthoHeight{ 20.0f };     // world height covered by an orthographic viewport
        f32 foliageNearFade{ 0.0f };  // T16.2: m; branches between a following camera and its hero dissolve
        f32 clear{ 0.0f };            // T25.7: m before the lens without air: a flat picture is taken from far away, but its fog, light grids and shadow maps belong where it looks
        bool groundFromNear{ false }; // T26.15: with `clear`: the ground is as fine as if the camera stood where the air begins; from above, a coarse river bed would cover its water
        DepthOfFieldParams dof{};     // T14.4: per-camera bokeh depth of field (off by default)
        bool stage{ false };          // T26.9: a small scene of its own beside the game's: nothing is remembered by entity, and where nothing is drawn the picture is clear (alpha 0)

        [[nodiscard]] static Mat4 makeProjection(f32 fovY, f32 aspect, f32 nearPlane);
        [[nodiscard]] static Mat4 makeOrthoProjection(f32 width, f32 height, f32 nearPlane, f32 farPlane);
        [[nodiscard]] Mat4 viewProjection() const { return view * projection; }
    };

    struct TerrainRenderStats  // T11.1: the large terrain; GPU counts are a few frames old
    {
        bool active{ false };
        u32 levels{ 0 }, resident{ 0 }, wanted{ 0 }, loading{ 0 };  // tiles
        u32 uploads{ 0 }, evicted{ 0 };                             // tiles, this frame / since the terrain opened
        u64 uploadsTotal{ 0 };
        u32 patches{ 0 }, patchesLate{ 0 }, shadowPatches{ 0 };     // drawn (in phase 2), into shadow pages; 128 triangles each
        f32 reach{ 0.0f };                                          // m: how far the finest level is drawn
        f32 shortest{ 1.0f };                                       // smallest share of its full reach a level had so far (1 = streaming never fell behind)
        f32 updateMs{ 0.0f };                                       // CPU
    };

    struct TerrainVtStats  // T11.2: pages of the ground's virtual texture; requests are a few frames old
    {
        bool active{ false };
        u32 levels{ 0 }, pool{ 0 }, resident{ 0 }, wanted{ 0 }, missing{ 0 };  // pages; missing includes their coarser ones
        u32 baked{ 0 };                  // this frame
        u64 bakedTotal{ 0 }, rebaked{ 0 }, evicted{ 0 };
        u32 roads{ 0 }, decals{ 0 };
        f32 bias{ 0.0f };                // levels coarser than asked for, while the pool is too small
        f32 updateMs{ 0.0f };            // CPU
    };

    struct BiomeStats  // T11.3: procedural placement on the large terrain
    {
        bool active{ false };
        u32 species{ 0 }, tiles{ 0 }, missing{ 0 };   // 512 m tiles in reach
        u64 instances{ 0 };                            // on the tiles held
        u32 meshes{ 0 };                               // drawn as meshes in the primary view
        u32 poolChunks{ 0 }, usedChunks{ 0 };          // of 64 records (2 KiB)
        u64 placedTotal{ 0 }, overflow{ 0 };           // tiles placed; instances that did not fit
        f32 tileCpuMs{ 0.0f }, tileCpuMaxMs{ 0.0f };   // worker time per tile, all steps
        f32 updateMs{ 0.0f };                          // main thread
    };

    struct GrassStats  // T11.4
    {
        bool active{ false };
        u32 blocks{ 0 }, pushers{ 0 };
        u32 groups{ 0 };                // mesh shader groups drawn (a few frames ago)
        u64 blades{ 0 };                // upper bound: every group full
        u32 overflow{ 0 };              // groups that did not fit
    };

    struct FurStats  // T13.3
    {
        bool active{ false };
        u32 furs{ 0 }, strands{ 0 };
        u32 guides{ 0 };                // T13.4: simulated strands
        u32 coats{ 0 };                 // T13.8: characters that show a coat, all or in part
        u32 drawn{ 0 };                 // strands left after culling and thinning (a few frames ago)
    };

    struct ClothStats  // T13.5 / T23.2
    {
        u32 cloths{ 0 }, particles{ 0 }, links{ 0 }, capsules{ 0 };
        u32 proxies{ 0 }, layers{ 0 }, fallbackToBones{ 0 };
    };

    enum class DebugView : u32 { Lit = 0, Albedo, Normals, Roughness, Metallic, ShadowCascades, ShadowFactor, LightComplexity, MotionVectors, Meshlets, TextureStreaming, MeshLod, DdgiIrradiance, RtReflections, AmbientOcclusion, IndirectDiffuse, ShadingRate, Count };

    // T19.1: RenderStats::shadeFeatures in words.
    [[nodiscard]] inline std::string shadeFeatureText(u32 features)
    {
        if (features >= 31u) return "all";
        std::string s = "basic";
        if (features & 1u) s += " + debug views";
        if (features & 2u) s += " + layers";
        if (features & 4u) s += " + wet surfaces";
        if (features & 8u) s += " + special models";
        if (features & 16u) s += " + fur";
        return s;
    }
    const char* debugViewName(DebugView v);

    enum class ShadowTechnique : u32 { Cascaded = 0, Virtual };

    struct RenderSettings
    {
        // Sun shadows: virtual shadow maps (cached pages, needs mesh shaders) or 4 cascades.
        ShadowTechnique shadowTechnique{ ShadowTechnique::Virtual };
        bool shadows{ true };
        u32 cascadeResolution{ 2048 };
        u32 cascadeCount{ 4 };
        DebugView debugView{ DebugView::Lit };
        bool grid{ false };
        bool selectionOutline{ true };

        // Temporal anti-aliasing / upscaling. With TAA off the scene renders at full resolution.
        bool taa{ true };
        f32 renderScale{ 1.0f };        // 0.5 .. 1.0 of the output resolution (TAAU)
        f32 sharpen{ 0.25f };           // contrast-adaptive sharpening after TAA
        bool legacyTaau{ false };       // T14.7 --legacy-taau: previous TAAU shader + 8-tap Halton (bit-exact A/B)
        bool dynamicResolution{ false };// T14.7 --drs [targetMs]: adjust render scale to hold GPU span target (off by default)
        f32 drsTargetMs{ 16.6f };       // T14.7: the frame time to hold, in ms
        f32 drsRoom{ 0.12f };           // T16.8 --drs-room: this share of it stays free for single long frames (0 = aim at the target itself: a third of the frames are then over it)
        [[nodiscard]] f32 drsAimMs() const noexcept { return drsTargetMs * (1.0f - drsRoom); }
        u32 latencyMode{ 1 };           // T15.6: gfx::LatencyMode: 0 input before the waits (as before), 1 after them, 2 low latency
        f32 fpsLimit{ 0.0f };           // T15.6: frames per second at most, 0 = no limit
        // Exposure & bloom
        bool autoExposure{ true };      // histogram metering; Environment EV acts as compensation
        f32 minLuminance{ 0.02f };
        f32 maxLuminance{ 40.0f };
        bool bloom{ true };
        f32 bloomIntensity{ 0.04f };
        // Geometry: meshlet visibility buffer (mesh shaders) or the classic forward path.
        bool meshletPipeline{ true };
        bool coneCulling{ true };
        bool occlusionCulling{ true };  // two-phase Hi-Z occlusion of meshlets
        bool meshLod{ true };           // per-instance LOD from projected geometric error
        bool materialBinning{ false };  // shade the visibility buffer in per-material batches (pays off with many/heavy materials)
        bool forwardBinning{ true };    // T8.6: forward path draws per shading-model permutation (one ExecuteIndirect each)
        bool forwardDepthPrepass{ false };  // T17.1: depth-only draws before the forward shading, so early-Z kills the overdraw
        f32 lodErrorPixels{ 1.0f };     // allowed screen-space deviation of a coarser LOD
        bool clusterLod{ true };        // T10.3 --no-cluster-lod: meshes with a cluster hierarchy draw a per-view cut of it (meshlet path)
        f32 clusterLodPixels{ 1.0f };   // T10.3: allowed screen-space error of the cut (output pixels)
        f32 foliageLodScale{ 8.0f };    // T16.8 --foliage-lod: plants may be off by this many times more; among leaves nobody sees it. 1 = like everything else
        bool clusterStreaming{ true };  // T10.5: cluster pages of streamed meshes load on GPU demand (--no-cluster-streaming: all of them stay resident)
        bool vramBudget{ true };        // T15.5 --no-vram-budget: pools share the video memory Windows allows; quality steps down when it is short
        u32 vramBudgetMB{ 0 };          // T15.5 --vram-budget: 0 = what Windows allows
        bool largeTerrain{ true };      // T11.1: draw LargeTerrainComponents (--no-large-terrain)
        bool terrainVt{ true };         // T11.2 --no-terrain-vt: 16 ground layers, roads and decals from a virtual texture baked on demand; off = the procedural ground of T11.1
        bool terrainHoles{ true };      // T26.10 --no-terrain-holes: draw the holes in large terrains (feet, rays and ways know them anyhow)
        bool groundTextures{ true };    // T16.8 --no-ground-textures: scanned materials on the ground's layers (GroundTexturesComponent)
        bool terrainAntiTiling{ true }; // T19.3 --no-antitiling: hex-tiled terrain layers (the small terrain's splat and the large terrain's baked pages)
        bool biomes{ true };            // T11.3 --no-biomes: species placed on the large terrain by rules
        bool grass{ true };             // T11.4 --no-grass: blades on the large terrain (GrassComponent, mesh shader path)
        bool treeWind{ true };          // T11.5 --no-tree-wind: trunks bend, branches swing and leaves flutter (meshes with a wind hierarchy)
        bool groundDeform{ true };      // T11.6 --no-ground-deform: snow and mud on the large terrain rise above the ground and keep footprints (mesh shader path)
        u32 terrainVtPages{ 1536 };     // T11.2 --terrain-vt-pages: pool size (160 KiB each)
        bool textureTiles{ true };      // T10.7: textures cooked as tiles (8192 texels and up) stream single 64 KiB tiles (--no-texture-tiles: whole mips)
        u32 clusterPoolMB{ 512 };       // T10.5: page pool size (--cluster-pool)
        bool exactCoverage{ false };    // T10.3 --exact-coverage: count the pixels covered by geometry (stats, ~0.02 ms)
        bool cutouts{ true };           // T16.7: materials with Cut Out ticked have holes and two sides (--no-cutouts: solid)
        bool swRaster{ true };          // T10.4: clusters with micro-triangles go to a compute rasterizer (--no-sw-raster)
        f32 swRasterPixels{ 2.0f };     // T10.4: largest estimated triangle edge (render pixels) sent to it
        u32 swRasterMinTriangles{ 1000000 };  // T10.4: runs only while at least this many triangles qualify (off below half); 0 = always
        bool impostors{ true };         // T10.6 --no-impostors: foliage and mesh renderers that ask for it turn into octahedral impostors far away (meshlet path)
        bool impostorBake{ true };      // T10.6: bake missing impostors (the editor; a packaged game brings its own)
        bool impostorCards{ true };     // T16.8 --no-impostor-cards: false = a depth of its own for every pixel of an impostor, as before
        bool impostorFade{ true };      // T10.6 --no-impostor-fade: false = hard swap (A/B)
        // Raytracing (DXR 1.1): DDGI global illumination + glossy RT reflections
        bool ddgi{ true };
        f32 ddgiIntensity{ 1.0f };
        f32 ddgiSpacing{ 2.5f };
        bool ddgiShowProbes{ false };
        bool ddgiProbeRelocation{ true };  // T9.4: move probes out of geometry, turn off / put to sleep probes in solid / empty space
        bool ddgiCascades{ true };         // T9.5: 3 more nested probe volumes at 3x, 9x and 27x the spacing (GI out to ~370 m)
        bool shortRangeGi{ true };         // T9.6 --no-ssgi: screen-space + ray-traced diffuse bounce within shortRangeGiRadius (meshlet path, needs TAA)
        f32 shortRangeGiRadius{ 3.0f };    // metres
        bool shortRangeGiRays{ true };     // T9.6 --no-ssgi-rays: 1/4 ray per pixel where the screen trace has no answer (off = screen-space only)
        bool manyLights{ true };           // T9.7 --no-restir: ReSTIR direct lighting (1 shadow ray per pixel) instead of clusters + local VSM (meshlet path, needs DXR 1.1)
        u32 manyLightsThreshold{ 1000 };   // local lights in the scene from which it takes over (0 = always, --restir)
        bool emissiveLights{ true };       // T9.7 --no-emissive-lights: while ReSTIR is active, untextured emissive meshes (<= 256 triangles) light the scene as area lights
        bool areaLights{ true };           // T9.9 --no-area-lights: rectangle / disk lights keep their shape (LTC highlights, soft shadows); off = shaded as a wide spot light
        bool manyLightsReference{ false }; // T9.7 --restir-reference: every light with its own shadow ray, no resampling (verification, very slow)
        bool rtReflections{ true };
        f32 rtReflectionStrength{ 1.0f };
        bool hybridReflections{ true };    // T9.8 --no-hybrid-reflections: screen-space march, rays for what it misses, denoiser; off = the previous ray-only pass (meshlet path)
        bool screenReflections{ true };    // T9.8 --no-screen-reflections: every reflection ray goes to DXR (A/B)
        bool incrementalRt{ true };        // T18.4 --no-incremental-rt: compacted static BLASes, dirty/displacement TLAS update, multi-buffered TLAS, GPU instance descs
        // Lighting & atmosphere (Phase 4). The Environment component holds the scene parameters;
        // these switch the techniques on or off globally.
        // T15.3: how much the techniques below may cost. The defaults are the "High" preset (QualityPresets.h).
        u32 gtaoSlices{ 2 }, gtaoSteps{ 6 };    // per pixel: directions, and steps to each side (1..8, 1..15)
        u32 contactShadowSteps{ 16 };           // 4..64
        u32 shortRangeGiSteps{ 8 };             // screen-space steps to each side, 2..64
        u32 cloudSteps{ 64 };                   // along a view ray, 16..192
        u32 fogQuality{ 2 };                    // froxel grid: 96x54x48, 128x72x64, 160x90x64, 192x108x96, 240x136x128
        bool fogTemporalAmortize{ true };       // T17.4 --no-fog-amortize: half the froxel fog per frame, the rest from the reprojected history
        bool localExposure{ true };            // T20.2 --no-local-exposure: dark and bright regions of the picture are exposed apart
        bool nightLight{ true };               // T20.2 --no-night-light: twilight, the moon as main light after sunset, glow of the night sky, eyes used to the dark
        bool godRays{ true };                  // T20.1 --no-god-rays: shafts of sunlight marched through the sun's shadow maps at half resolution
        f32 ddgiRate{ 1.0f };                   // probes updated per frame, times this (0.25..4)
        f32 shadowDetail{ 0.0f };               // sun shadow map levels finer (> 0) or coarser than one texel per pixel (-2..2)
        f32 grassDensity{ 1.0f }, grassDistance{ 1.0f };  // times what the GrassComponent asks for
        bool multithreadedFrame{ true };// T15.1 --no-mt-frame: transforms, poses, instances and command lists on several threads
        bool atmosphere{ true };        // physical sky, sky light, aerial perspective (Environment > Physical Sky)
        bool volumetricFog{ true };     // froxel height fog with shadowed sun / local light scattering
        bool ocean{ true };
        bool rivers{ true };
        bool waterShading{ true };
        bool underwater{ true };        // T12.4 --no-underwater: absorption, light shafts and caustics while the camera is in water
        bool volumetricClouds{ true };  // raymarched cloud layer + cloud shadows (Environment > Clouds)
        bool cloudBilateral{ true };    // T7.2 --no-cloud-bilateral: depth-aware cloud upsample (off = bilinear)
        bool cloudFlyThrough{ true };   // T7.6 --no-cloud-flythrough: clouds from above / inside the layer, altitude-scaled aerial perspective range
        bool fogVolumes{ true };        // T7.9 --no-fog-volumes: FogVolume components injected into the froxel fog
        bool fogNoiseTexture{ true };   // T7.9 --no-fog-noise-tex: 64^3 tiling noise texture for fog density (off = ALU value noise)
        bool cirrus{ true };            // T7.3 --no-cirrus: 2D high-altitude cirrus layer in the sky and the sky capture
        bool cloudShadowFar{ true };    // T7.4 --no-cloud-shadow-far: 64 km far cloud shadow cascade (terrain 10-30 km out)
        bool localLightShadows{ true };    // T9.1 --no-local-shadows: virtual shadow maps for up to 64 spot/point lights (Phase9.md)
        bool livePictures{ true };         // T26.9 --no-live-pictures: cameras and films on screens, things in 3D in menus (LivePictures.h)
        u32 livePictureViews{ 1 };         // T26.9: pictures of cameras drawn per frame at most; the others take turns
        bool lightPatterns{ true };        // T26.8 --no-light-patterns: pictures, measured profiles and flicker of lights
        bool terrainHorizonShadow{ true }; // T7.4 --no-terrain-shadow: swept-heightfield sun shadow beyond the VSM range
        bool adaptiveCloudQueue{ true };   // T7.5 --no-adaptive-clouds: async atmosphere passes (aerial, fog, clouds) on graphics when < ~20% of the view is geometry
        // Time of day (T7.1): astronomical sun when the Environment enables it or timeOverride >= 0.
        bool timeOfDay{ true };         // --no-time-of-day: the directional light's rotation drives the sun
        f32 timeOverride{ -1.0f };      // --time <h>: hours at shader time 0 (forces time of day on); < 0 = scene's
        f32 daySpeed{ 1.0f };           // --day-speed <x>: play-speed multiplier on Environment > Day Length
        bool gtao{ true };             // ground-truth ambient occlusion (meshlet path)
        f32 gtaoRadius{ 0.8f };         // metres
        f32 gtaoIntensity{ 1.0f };      // exponent on the visibility term
        bool cameraRelative{ true };   // T10.1 --no-camera-relative: GPU data relative to a render origin near the camera (precision far from 0)
        bool cookClusterHierarchies{ true };  // T10.2 --no-cluster-hierarchy: cooking (.achpak, packaged game) stores each rigid mesh's cluster DAG (.achmesh v2)
        bool cookClusterStreaming{ true };    // T10.5: cooking stores large hierarchies in streaming pages (.achmesh v3)
        bool cookCompress{ true };            // T15.2 --no-pak-compression: paks are written as compressed 64 KiB blocks
        bool directStorage{ true };           // T15.2 --no-direct-storage: the streamers read through DirectStorage (off: one thread, one read at a time)
        bool cookPakTextures{ true };         // T15.7 --no-pak-textures: paks carry the cooked textures of all materials
        bool contactShadows{ true };   // T9.2 screen-space sun contact shadows (meshlet path), min() with the VSM
        bool shadowTurnSpread{ true };   // T16.5 --no-shadow-spread: when the sun has moved, the shadow levels are drawn again one after the other instead of all in one frame
        bool shadowClothPieces{ true };  // T16.5 --no-cloth-pages: moving cloth redraws the shadow pages its pieces touch instead of all it could reach
        bool shadowStaticCache{ true };  // T9.10 --no-shadow-cache: shadow pages touched by movers keep the depth of their static casters (128 MiB, same image)
        bool shadowPlantLayer{ true };   // T16.8 --no-shadow-plants: plants that only sway are in that static layer too; a passing animal no longer draws a whole wood again
        bool cascadeCache{ true };       // T17.3 --no-cascade-cache: cache static casters per CSM cascade (texel-snapped, 1 far scroll/frame, dirty-rect mover compose, sub-texel cull)
        bool bentNormals{ true };       // T9.3: GTAO bent normal for sky/DDGI irradiance + cone specular occlusion
        bool fur{ true };               // T13.3 --no-fur: strands on meshes with a FurComponent (visibility buffer path)
        bool furCoat{ true };           // T13.8 --no-fur-coat: fur without strands on characters beyond the nearest ones, and in rays
        u32 furStrandCharacters{ 8 };   // T13.8 --fur-strands: how many of the nearest get strands (0..8)
        bool furSimulation{ true };     // T13.4 --no-fur-sim: strands hang on moving guides; off: they follow the skin stiffly
        bool characterLod{ true };      // T13.7 --no-character-lod: levels of detail for skinned meshes, a coarse one for rays that is refitted, shadow pages by limb
        bool morphs{ true };            // T13.6 --no-morphs: morph targets of meshes; off: every mesh keeps its rest shape
        bool cloth{ true };             // T13.5 --no-cloth: meshes with a ClothComponent are simulated; off: they keep the shape of their pose
        u32 maxActiveCloths{ 16 };      // T23.2: nearest cloths within lodDistance simulated on GPU; excess fall back smoothly
        f32 furMinPixels{ 0.7f };       // --fur-pixels x: narrowest strand in pixels; below it fewer, wider ones are drawn
        // Materials & shading (Phase 8). Off: every material shades as Standard PBR.
        bool extendedBrdf{ true };      // ClearCoat, Cloth sheen, Anisotropic GGX, Subsurface, TwoSidedFoliage
        bool specularAA{ false };       // T17.2: widen the specular lobe by the normal's variance inside a pixel. Off: the temporal upscaler averages it already, better (Phase17.md)
        bool leanShading{ true };       // T19.1 --no-lean-shading: material shading runs without the code this view has no use for (same picture)
        bool fastFoliageGi{ true };     // T19.1 --no-fast-foliage-gi: leaves and grass blend four light probes instead of eight
        bool adaptiveShading{ true };   // T15.4 --no-adaptive-shading: one pixel in four is shaded where last frame's picture was calm (needs TAA)
        f32 adaptiveShadingContrast{ 0.10f };  // T15.4 --shading-contrast: largest step between neighbouring pixels, as a share of their brightness
        bool subsurfaceScattering{ true };  // Screen-space Burley normalized diffusion SSS + thin-object transmission (T8.2)
        bool skinShading{ true };         // T13.1 --no-skin: second highlight, pores and cavities of Subsurface materials that ask for them
        bool eyeShading{ true };          // T13.2 --no-eyes: cornea refraction, iris light and limbus of Eye materials (off = a plain ball)
        // T8.3: `translucent` materials leave the opaque pass for the sorted forward translucent
        // pass (after fog/clouds, refraction from a mip-chained scene copy). Off = drawn opaque as before.
        bool translucency{ true };
        bool decals{ true };        // T8.4 deferred decals (off = no decal clustering / apply)
        bool parallaxOcclusion{ true };  // T8.5 POM for materials with a height map (off = flat UVs)
        // T8.7 layered materials: moss/dust/snow masks + world-space detail (off = previous image).
        // The amounts are the global weather hooks T7.7 drives (0..1, scaled per material by layerWeight).
        bool surfaceLayers{ true };
        f32 snowAmount{ 0.0f };
        f32 dustAmount{ 0.0f };
        f32 mossAmount{ 0.0f };
        f32 detailStrength{ 1.0f };
        bool particleOit{ false };  // T8.3 option: weighted blended OIT for premultiplied particles (off = sorted-free premultiplied blend)
        // T14.1: lit and volumetric fog-coupled particles
        bool litParticles{ true };  // --no-lit-particles: sun (VSM/CSM), clustered lights (local VSM), DDGI ambient, forward phase & self-shadow
        bool particleFog{ true };   // --no-particle-fog: order-independent froxel density/emission splatting + soft smoke shadows
        // T14.2: advanced particle features (ribbons/trails, depth collisions, 3D curl/vortex, particle lights, events, flipbooks, mesh particles)
        bool particleFeatures{ true };  // --no-particle-features: off (previous image and cost)
        u32 maxParticleLights{ 64 };    // GPU top-N particle lights appended to clustered lights (0..128)
        // Test infrastructure (T6.2, --deterministic): freeze the shader clock at 0 so
        // golden-image compares are reproducible frame to frame.
        bool deterministic{ false };
        // T16.4: editor spline-camera sequencer active (drives the viewport camera, time of
        // day and weather from a --cinematic sequence). Off = free editor camera, zero cost.
        bool cinematicSequencer{ false };
        // T14.3: per-object + camera motion blur (McGuire tile max -> neighbor max -> half-res gather + full-res reconstruct).
        bool motionBlur{ true };               // --no-motion-blur: off (previous image and cost)
        f32 motionBlurShutterAngle{ 180.0f };  // degrees (0..360); 180 = standard cinema shutter (0.5x frame displacement)
        f32 motionBlurCameraScale{ 0.75f };    // multiplier on camera-induced motion (0..2)
        f32 motionBlurObjectScale{ 1.0f };     // multiplier on per-object motion (0..2)
        // T14.4: physical bokeh depth of field master switch (artistic effect; off by default per camera).
        bool depthOfField{ true };             // --no-dof: disable depth of field globally (previous image and cost)
        // T14.5: color pipeline master switch (32^3 3D LUT grading, filmic tone curve, physical exposure, lens effects).
        bool colorGrading{ true };             // --no-color-grading: bypass grading, filmic curve, physical exposure and lens effects
        // T7.7: dynamic weather system (overcast, rain, wetness, puddles, splashes, optional camera drops).
        bool weather{ true };                  // --no-weather: disable weather overrides, wetness and rain (zero cost)
        i32 weatherOverride{ -1 };             // --weather clear|cloudy|overcast|rain|storm (-1 = scene's EnvironmentComponent)
        bool weatherDemo{ false };             // --weather-demo: scripted 60 s Clear -> Storm -> Clear cycle
        bool rainOnCamera{ false };            // --rain-on-camera: optional lens drops while raining (off by default)
        u64 weatherKind{ 0 };                  // T26.1 --weather <name>: a kind of the project instead of the scene's (0 = the scene's)
        bool weatherFlakes{ true };            // T26.1 --no-flakes: snow, ash, dust, embers in the air
        bool lightning{ true };                // T26.1 --no-lightning: strikes with light, bolt and thunder
        bool aurora{ true };                   // T26.1 --no-aurora: northern lights
        bool lookZones{ true };                // T26.2 --no-look-zones: looks by place, hour and story
        bool sharedAir{ true };                // T26.3 --no-shared-air: one wind with gusts, zones and blasts for plants, cloth, hair and effects
        u32 rainDrops{ 65536 };                // T15.3 quality preset: active GPU rain drop count at peak storm
        bool rainSplashes{ true };             // T15.3 quality preset: surface splashes and puddle ripples on/off
        // T16.3: combat VFX showcase switch (toggles combat VFX layers, cracked scorch decals and camera shake).
        // T25.10: the player's, on the finished picture (Gfx/PlayerDisplay.hlsli). As they are here they cost nothing.
        f32 brightness{ 1.0f };                // 0.5 .. 1.8
        u32 colorVision{ 0 };                  // 0 off, 1 red, 2 green, 3 blue is hard to see
        f32 colorVisionStrength{ 1.0f };
        [[nodiscard]] u32 playerDisplay() const noexcept
        {
            const u32 kind = colorVision < 4 && colorVisionStrength > 0.0f ? colorVision : 0u;
            const i32 light = static_cast<i32>(brightness * 100.0f + 0.5f) - 45;
            return kind | (kind ? static_cast<u32>((colorVisionStrength > 1.0f ? 1.0f : colorVisionStrength) * 127.0f + 0.5f) << 2 : 0u) |
                   (light == 55 || light < 1 ? 0u : static_cast<u32>(light > 255 ? 255 : light) << 9);
        }
        bool combatVfx{ true };                // --no-combat-vfx: off (A/B perf comparison & fallback)
        // T24.1: navigation (navmesh, paths, agents). Off = no tile building, no path requests, no agent update.
        bool navigation{ true };               // --no-navigation
        bool minds{ true };                    // T24.2: senses and plans of characters. --no-ai: they notice and decide nothing
        bool stories{ true };                  // T24.3: quests, conversations and cutscenes. --no-story: lines and cutscenes are over at once, quests stand still
        bool showMinds{ false };               // editor viewport: what they see, believe and do. --show-ai
        bool showNavigation{ false };          // editor viewport: draw the navmesh, links, tiles being built and the selected agent's path
    };

    struct LineVertex
    {
        Vec3 position;
        u32 color;  // RGBA8 (display-encoded)
    };

    // Editor-only decorations drawn on top of the frame.
    struct EditorOverlay
    {
        u32 selectedEntity{ 0 };              // entity index + 1, 0 = none
        std::vector<LineVertex> lines;        // depth-tested
        std::vector<LineVertex> overlayLines; // always on top (gizmos)

        void line(const Vec3& a, const Vec3& b, u32 color, bool onTop = false)
        {
            auto& v = onTop ? overlayLines : lines;
            v.push_back({ a, color });
            v.push_back({ b, color });
        }
        void box(const AABB& bb, const Mat4& world, u32 color);
        void circle(const Vec3& center, const Vec3& axisA, const Vec3& axisB, f32 radius, u32 color, bool onTop = false, u32 segments = 48);
    };

    struct WorldRenderStats
    {
        bool underwater{ false };       // T12.4: the pass ran (camera in or close above water)
        u32 instances{ 0 };
        u32 shadowCasters{ 0 };
        u32 localLights{ 0 };
        u32 areaLights{ 0 };  // T9.9: rectangle / disk lights among them
        u32 cascades{ 0 };
        bool hasSun{ false };
        u32 renderWidth{ 0 }, renderHeight{ 0 };
        u32 clusters{ 0 };
        u32 bloomLevels{ 0 };
        u32 meshlets{ 0 };          // total meshlets of the drawn instances (at their selected LOD)
        u32 lodInstances[8]{};      // instances per selected LOD level
        bool materialBinning{ false };
        u32 shadeFeatures{ 31 };  // T19.1: code in the material shading (Shading.hlsli SHADE_FEATURES); 31 = everything
        bool forwardBinning{ false };
        u32 materialBins{ 0 }, texturedBins{ 0 }, shadingModelBins{ 0 };
        bool extendedBrdf{ false };
        bool subsurfaceScattering{ false };
        u32 standingSkins{ 0 };         // skinned meshes whose vertices stay as they are (T26.12)
        u32 translucentInstances{ 0 };  // instances excluded from the opaque pass (T8.3)
        u32 decals{ 0 };                // T8.4 decals uploaded this frame
        bool meshletPath{ false };  // visibility buffer active this frame
        // Meshlets rasterized (GPU counters, a few frames old): without occlusion culling,
        // phase 1 (visible last frame) and phase 2 (newly visible).
        u32 meshletsDrawn{ 0 }, meshletsPhase1{ 0 }, meshletsPhase2{ 0 };
        u32 trianglesDrawn{ 0 };        // T10.3: triangles of those meshlets
        u32 coveredPixels{ 0 };         // T10.3: pixels covered by geometry (--exact-coverage, else 0)
        u32 holePixels{ 0 };            // T11.1: sky pixels with geometry right above and below (--exact-coverage): cracks in the ground
        u32 holeAt{ 0 };                // x | y << 16 of the lowest of them (render pixels)
        // T10.3 cluster LOD: instances drawing a cut, and (GPU counters, a few frames old) the cuts' size
        bool clusterLod{ false };
        u32 clusterInstances{ 0 };
        f32 clusterTau{ 0 };           // camera threshold (error per metre of distance) of the primary view
        f32 foliageTau{ 0 };           // T16.8: the same for plants
        // The view that the sizes of the cuts below belong to (a few frames old like them): eye (absolute), render origin, view-projection.
        struct CutView { DVec3 eye{}, origin{}; Mat4 viewProj{}; bool inViewOnly{ false }; } clusterView;  // inViewOnly (T16.8): what is outside has no camera cut
        u32 clusterCutClusters{ 0 }, clusterCutTriangles{ 0 }, clusterShadowClusters{ 0 }, clusterShadowTriangles{ 0 }, clusterOverflow{ 0 };
        u32 coarseTiles{ 0 }, shadingTiles{ 0 };  // T15.4: 8x8 tiles shaded at quarter rate, all tiles (0 = every pixel is shaded)
        u32 swClusters{ 0 }, swTriangles{ 0 };  // T10.4: software-rasterized clusters; qualifying triangles (drawn by it while on)
        bool swRaster{ false };                  // T10.4: the software passes ran this frame
        // Virtual shadow maps (GPU counters, a few frames old)
        bool vsmActive{ false };
        DVec3 renderOrigin{};  // T10.1: GPU data is relative to this (0 with --no-camera-relative)
        u32 vsmPagesRendered{ 0 }, vsmCommands{ 0 }, vsmPagesResident{ 0 }, vsmPagesAllocated{ 0 };
        u32 vsmPoolPages{ 0 };
        u32 vsmStaticCommands{ 0 }, vsmPagesBuilt{ 0 }, vsmPagesReused{ 0 };  // T9.10: draws into the static layer, pages that filled / copied it
        u32 vsmLocalLights{ 0 };   // T9.1: shadow-casting local lights holding a VSM slot
        bool cascadeCacheActive{ false };  // T17.3: CSM static cascade cache active this frame
        u32 cascadesCached{ 0 }, cascadesRebuilt{ 0 }, cascadeCopies{ 0 };  // T17.3: cascades reusing / rebuilding static depth this frame; cascades that copy between the two layers
        // Raytracing (DXR 1.1)
        bool rtSupported{ false };
        bool ddgiActive{ false };
        bool rtReflectionsActive{ false };
        bool hybridReflectionsActive{ false };  // T9.8
        u32 ddgiProbes{ 0 };
        u32 ddgiProbesUpdated{ 0 };  // probes traced this frame (round-robin budget)
        // T9.4 (read back kMaxFramesInFlight frames late; all probes active when relocation is off)
        bool ddgiRelocationActive{ false };
        u32 ddgiProbesActive{ 0 }, ddgiProbesSleeping{ 0 }, ddgiProbesOff{ 0 }, ddgiProbesRelocated{ 0 };
        u32 ddgiRaysPerFrame{ 0 };      // rays traced this frame (64 per active, 32 per sleeping, 16 per off probe)
        u32 ddgiRaysPerFrameFull{ 0 };  // the same probes at 64 rays each (no classification)
        u32 ddgiCascades{ 0 };          // T9.5: active cascades (1 = base volume only)
        bool terrainSkyVisibility{ false };  // T9.5: terrain sky-visibility map in use past the last cascade
        u32 rtBlasCount{ 0 };
        u32 rtInstances{ 0 };
        u64 rtTlasBuilds{ 0 }, rtTlasUpdates{ 0 }, rtTlasSkips{ 0 };  // cumulative since start
        u32 rtMovedInstances{ 0 };  // T18.4: instances whose place was patched last frame
        u32 rtCompactedBlas{ 0 };                                      // T18.4: compacted static BLAS count
        u64 rtBlasUncompactedBytes{ 0 }, rtBlasCompactedBytes{ 0 };    // T18.4: static BLAS memory before/after compaction
        u64 rtDynBlasBuilds{ 0 }, rtDynBlasRefits{ 0 };                // T18.4: dynamic BLAS rebuilds vs refits
        bool rtGpuDescsActive{ false };                                // T18.4: compute shader filled TLAS instance descs
        // World & VFX
        u32 terrainChunks{ 0 };
        u32 foliageInstances{ 0 };
        bool impostors{ false };                 // T10.6: impostors were drawn this frame
        u32 impostorObjects{ 0 };                // objects that have an impostor
        u32 impostorsDrawn{ 0 }, impostorShadowPairs{ 0 };  // GPU counters, a few frames old: drawn in the view, (object, shadow page) pairs
        u32 impostorsWaiting{ 0 }, impostorsBaked{ 0 }, impostorsLoaded{ 0 };  // (mesh, material) pairs without one yet; baked / loaded from the cache since start
        TerrainRenderStats terrain{};            // T11.1
        TerrainVtStats terrainVt{};              // T11.2
        BiomeStats biomes{};                     // T11.3
        GrassStats grass{};                      // T11.4
        FurStats fur{};                          // T13.3
        ClothStats cloth{};                      // T13.5
        u32 groundStamps{ 0 };                   // T11.6: what pressed into the ground this frame
        u32 particleEmitters{ 0 };
        // Lighting & atmosphere
        bool physicalSky{ false };
        bool volumetricFog{ false };
        bool godRays{ false };  // T20.1
        bool aerialPerspective{ false };
        bool gtaoActive{ false };
        bool contactShadowsActive{ false };
        bool bentNormalsActive{ false };  // T9.3
        bool shortRangeGiActive{ false };     // T9.6
        bool shortRangeGiRaysActive{ false };
        bool manyLightsActive{ false };       // T9.7
        u32 emissiveTriangles{ 0 };
        bool volumetricClouds{ false };
        bool cirrus{ false };
        bool cloudShadowFar{ false };  // T7.4 far cloud shadow cascade drawn this frame
        bool terrainHorizonShadow{ false };  // T7.4 terrain horizon shadow applied this frame
        u32 cloudDims[2]{};           // cloud trace resolution (half render resolution)
        f32 geometryCoverage{ -1.0f };  // T7.5: share of the primary view covered by geometry (GPU counter, a few frames old)
        bool cloudsAsync{ false };      // T7.5: cloud trace ran on the async compute queue this frame
        f32 timeOfDayHours{ -1.0f };  // current solar time when time of day drives the sun, else -1
        u32 fogFroxels[3]{};
        u32 fogVolumes{ 0 };          // T7.9: local fog volumes injected this frame (primary view)
        Vec3 ddgiOrigin{};            // world-space min corner of the (camera-following) probe grid
        f32 ddgiSpacing{ 0.0f };
        Vec3 ddgiCascadeOrigin[4]{};  // T9.5: per cascade ([0] == ddgiOrigin)
        f32 ddgiCascadeSpacing[4]{};
        u32 ddgiDims[3]{};
        bool motionBlurActive{ false };  // T14.3
        bool dofActive{ false };         // T14.4
        bool dofCinematic{ false };
        f32 dofFocusDistance{ 0.0f };
        f32 dofFStop{ 0.0f };
        f32 dofFocalLengthMm{ 0.0f };
        bool colorGradingActive{ false };      // T14.5: 3D LUT active (non-neutral)
        bool filmicTonemap{ false };           // T14.5: true = Filmic, false = ACES
        bool physicalExposureActive{ false };  // T14.5: physical camera EV100 active
        f32 physicalEv100{ 0.0f };
        bool lensEffectsActive{ false };       // T14.5: any of lens flare / CA / vignette / grain active
        bool lensFlareActive{ false };
        bool enhancedUpscaler{ false };        // T14.7: true when TemporalUpscaleCS ran
        bool reactiveMaskActive{ false };      // T14.7: true when particles/translucency fed a reactive mask
        f32 activeRenderScale{ 1.0f };         // T14.7: render scale actually used this frame
        bool litParticlesActive{ false };      // T14.1: lit particle shading active this frame
        bool particleFogActive{ false };       // T14.1: particle froxel fog coupling active this frame
        bool particleFeaturesActive{ false };  // T14.2: any advanced particle feature active this frame
        u32 particleRibbons{ 0 };              // T14.2: active ribbon/trail emitters
        u32 particleMeshEmitters{ 0 };         // T14.2: active mesh particle emitters
        u32 particleLightSlots{ 0 };           // T14.2: reserved GPU particle light slots this frame
        bool weatherActive{ false };           // T7.7: weather system active this frame
        f32 weatherStateValue{ 0.0f };         // T7.7: 0 Clear .. 4 Storm
        f32 weatherWetness{ 0.0f };            // T7.7: global surface wetness (0..1)
        f32 weatherRain{ 0.0f };               // T7.7: rain intensity (0..1)
        u32 airPushes{ 0 }, airBodies{ 0 };    // T26.3: zones, blasts and fast bodies in the air; bodies that part plants
        u32 lookZones{ 0 };                    // T26.2: that count for the first view
        u32 weatherFlakes{ 0 };                // T26.1: snow, ash, dust in the air
        u32 weatherStrikes{ 0 };               //        strikes that are seen or not heard yet
        f32 weatherSnow{ 0.0f }, weatherDust{ 0.0f };  // on the ground (0..1)
        u32 rainDropCount{ 0 };                // T7.7: active GPU rain drops simulated this frame
        bool rainOcclusionActive{ false };     // T7.7: 512^2 top-down rain occlusion depth map active
    };

    // ---------------------------------------------------------------------------------
    // WorldRenderer — turns a world::Scene into render-graph passes:
    //   GPU culling (camera + 4 cascades, one dispatch) -> clustered light culling ->
    //   cascaded shadow atlas -> forward PBR + sky (HDR, entity ids, motion vectors; jittered,
    //   at render resolution) -> TAAU (output resolution) -> auto exposure -> bloom ->
    //   composite (sharpen, exposure, ACES, sRGB, grid, selection outline) -> editor lines ->
    //   optional pick readback.
    // ---------------------------------------------------------------------------------
    class WorldRenderer : NonCopyable
    {
    public:
        [[nodiscard]] ParticleSystem& particles() noexcept { return *m_particles; }  // T25.5: the effect editor asks for compile errors
        WorldRenderer(gfx::GfxDevice& device, content::AssetDatabase& assets);
        ~WorldRenderer();

        // T18.3: starts compiling the material graphs the loaded materials use, so that they do not wait for each other in the first frame.
        void prepareGraphMaterials(const RenderSettings& settings);

        // Renders into `output` (an R8G8B8A8_UNORM render target of view.width x view.height).
        // `viewportId` isolates temporal history, exposure, occlusion bits and GPU picking per viewport.
        void addPasses(gfx::RenderGraph& graph, world::Scene& scene, const RenderView& view, const RenderSettings& settings,
                       const EditorOverlay* overlay, gfx::RGTexture output, u32 viewportId = 0);

        // GPU picking: the entity-id texel under (x, y) is read back asynchronously.
        void requestPick(u32 x, u32 y, u32 viewportId = 0);
        // Returns the picked value (entity index + 1, 0 = background) once available.
        [[nodiscard]] std::optional<u32> takePickResult(u32 viewportId = 0);

        bool oceanSelfTest();
        [[nodiscard]] std::string clothSelfTest(std::string& report);  // T23.2: GPU readback self-test (only called in --selftest)
        [[nodiscard]] const WorldRenderStats& stats() const noexcept { return m_stats; }
        // T9.4 probe debug view: every probe of the last read-back volume (world position after
        // relocation, grid position, state 0 active / 1 sleeping / 2 off). Empty while DDGI or relocation is off.
        struct DdgiProbeDebug { Vec3 position, gridPosition; u32 state; u32 cascade; };
        [[nodiscard]] const std::vector<DdgiProbeDebug>& ddgiProbeDebug() const noexcept { return m_ddgiProbeDebug; }

    private:
        struct ViewportState
        {
            world::LookZones looks;  // T26.2
            std::array<gfx::TextureHandle, 2> history{};
            std::array<gfx::TextureHandle, 2> historyDepth{};  // T14.7: output-res R16_FLOAT log2 linearZ
            u32 historyWidth{ 0 }, historyHeight{ 0 };
            u32 historyIndex{ 0 };
            bool historyValid{ false };
            bool historyDepthValid{ false };
            // T14.2: previous-frame reversed-Z render-res depth for GPU particle collisions (allocated only when colliding emitters exist)
            gfx::TextureHandle prevSceneDepth{};
            u32 prevSceneDepthW{ 0 }, prevSceneDepthH{ 0 };
            bool prevSceneDepthValid{ false };
            f32 lastRenderScale{ 1.0f };
            Mat4 prevViewProj{};
            f32 previousOceanTime{};
            gfx::TextureHandle oceanFoam{}, wakes[2]{};
            DVec3 wakeCenter{};
            u32 wakeIndex{};
            bool wakeValid{};
            struct Contact { u64 key{}; DVec3 position{}; };
            Contact contacts[32]{};
            bool foamValid{};
            DVec3 prevOrigin{};  // T10.1: render origin prevViewProj is relative to
            bool prevValid{ false };
            u32 jitterIndex{ 0 };
            gfx::BufferHandle exposureState{}, histogramBuffer{};
            bool exposureReset{ true };
            gfx::BufferHandle meshletVisibility{};
            u32 visibilityWords{ 0 };
            gfx::BufferHandle instanceVisibility{};
            u32 instanceVisibilityWords{ 0 };
            u64 visibilityLayout{ 0 };
            gfx::BufferHandle clusterTable{}, clusterCut{};  // T10.3: per-instance cut ranges, cut list (ClusterLod.hlsl)
            u32 clusterTableBytes{ 0 }, clusterCutCap{ 0 };
            gfx::BufferHandle swVis;  // T10.4: 64-bit depth | id per render pixel, zero between uses
            gfx::BufferHandle swTiles;  // T10.4: 8 x 8 tile bits (zero between uses) + tile list for the merge
            u32 swVisWidth{ 0 }, swVisHeight{ 0 };
            std::unordered_map<u64, std::shared_ptr<detail::FoliageSlots>> foliageSlots;  // T10.6: mesh instances of impostor foliage, per component
            std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> pickReadback{};
            std::optional<std::pair<u32, u32>> pickRequest;
            u64 pickFrame{ 0 };
            u32 pickSlot{ 0 };
            bool pickInFlight{ false };
            // T17.3: per-viewport cascaded shadow static cache (isolated per viewport for --viewports 4)
            static constexpr u32 kMaxCascadeMoverRects = 16;
            struct CascadeRect { u32 x0, y0, x1, y1; };
            struct CascadeCacheEntry
            {
                bool valid{ false };
                bool staticInAtlasOnly{ false };
                DVec3 snapLight{};
                i64 snapXi{ 0 }, snapYi{ 0 };
                f32 radius{ 0.0f };
                f32 backoff{ 0.0f };
                u64 lastRebuildFrame{ 0 };
                u32 prevMoverRectCount{ 0 };
                std::array<CascadeRect, kMaxCascadeMoverRects> prevMoverRects{};
            };
            gfx::TextureHandle cascadeAtlas{};
            gfx::TextureHandle cascadeStaticAtlas{};
            u32 cascadeAtlasRes{ 0 };
            u32 cascadeCacheCount{ 0 };
            bool cascadeAtlasInit{ false };
            bool cascadeStaticInit{ false };
            u64 cascadeStaticLayout{ 0 };
            Vec3 cascadeSunDir{};          // the direction all cached cascades were drawn with
            u32 cascadeCasterFrame{ 0 };   // m_casterFrame of the last frame this view was drawn: changes are listed for one frame only
            bool cascadeTerrain{ false };  // the large terrain cast into them
            u64 cascadeFrame{ 0 };
            std::array<CascadeCacheEntry, 4> cascadeCache{};
        };

        ViewportState& viewportState(u32 viewportId);
        const LineVertex* relativeLines(const std::vector<LineVertex>& lines, const DVec3& origin);
        std::vector<LineVertex> m_lineScratch;
        void createPipelines();
        void ensureHistory(ViewportState& vp, u32 width, u32 height);

        gfx::GfxDevice& m_device;
        content::AssetDatabase& m_assets;
        gfx::PipelineHandle m_clusterLodSelect;  // T10.3
        gfx::PipelineHandle m_swRaster, m_swMerge, m_swClear, m_swArgs;  // T10.4
        bool m_swAutoOn{ false };  // T10.4: enough qualifying triangles (primary viewport counters, with hysteresis)
        bool m_adaptiveShadingPays{ true };  // T15.4: enough calm tiles lately (primary viewport counters, with hysteresis)
        std::array<u32, gfx::kMaxFramesInFlight> m_shadingTilesPending{};  // tiles of the frame whose counters are on the way
        u32 m_gpuCounters[16]{};  // T10.3: last read MeshletStats [4..6] and cut header [0..5] -> [8..13]
        gfx::PipelineHandle m_clearCounts, m_cull, m_shadow, m_forward, m_sky, m_forwardSss, m_skySss, m_composite, m_lines, m_linesOnTop;
        gfx::PipelineHandle m_forwardDepth;  // T17.1 depth-only prepass for the forward path
        gfx::PipelineHandle m_cascadeCopy;   // T17.3 exact D32 depth copy between static and composed CSM atlases
        std::vector<Vec4> m_frameStaticChanges;  // T17.3 static caster change spheres (relative to m_renderOrigin) for all viewports
        bool m_frameStaticOverflow{ false };
        std::array<u8, 64 * 48> m_prevLocalViews{};  // last frame's GpuLocalShadowView per slot (T9.1 slot reset), position absolute (T10.1)
        std::array<DVec3, 64> m_prevLocalPositions{};
        gfx::PipelineHandle m_vsmResetPso, m_vsmMark, m_vsmMarkAir, m_vsmMarkLocal, m_vsmFree, m_vsmInvalidate, m_vsmAlloc, m_vsmFinalize, m_vsmCull, m_vsmClear, m_vsmCopy, m_vsmRender;
        gfx::PipelineHandle m_visibilityCut, m_shadowCut, m_shadowMeshCut, m_vsmRenderCut, m_forwardDepthCut;  // T16.7
        gfx::PipelineHandle m_fwdCut[2][9];  // made when a forward view first shows a cut-out material: permutations, then the dynamic one
        gfx::PipelineHandle forwardCut(bool sss, u32 perm);
        gfx::PipelineHandle m_visibility, m_visibilityFade, m_shadowMesh, m_resolve[2], m_hzbCopy, m_hzbReduce, m_clearBuffer, m_geomCoverage;
        f32 m_geomCoverage01{ -1.0f };   // T7.5: geometry share of the primary view (a few frames old), < 0 = unknown
        bool m_cloudsOnGraphics{ false }; // T7.5: hysteresis state of the cloud trace queue
        gfx::PipelineHandle m_shadingContrast, m_shadingTiles, m_shadingTilesReset, m_shadingRateImage, m_resolveCoarse[2];  // T15.4
        gfx::PipelineHandle m_matClassify, m_matScatter, m_matShade[2][content::kShadePermCount];  // material binning
        // T19.1: the same shaders without code a view has no use for, [area lights][features][whole screen, calm tiles, bins of each kind, all simple materials];
        // compiled in the background when first wanted, the full one shades until then.
        static constexpr u32 kShadeFeaturesAll = 31;
        gfx::PipelineHandle m_shadeLean[2][kShadeFeaturesAll][3 + content::kShadePermCount];
        [[nodiscard]] gfx::PipelineHandle shadePipeline(u32 area, u32 features, u32 kind);  // render thread only
        gfx::PipelineHandle m_fwdBin[2][content::kShadePermCount];  // T8.6 forward binning: [sss][perm]
        gfx::PipelineHandle m_sssHorizontal, m_sssVertical;  // screen-space Burley subsurface scattering (T8.2)
        gfx::PipelineHandle m_translucent, m_refractionCopy, m_refractionDown;  // forward translucency + refraction (T8.3)
        gfx::PipelineHandle m_decalCluster;  // T8.4
        struct TranslucentDraw { u32 instance, firstIndex, indexCount; f32 distSq; };
        std::vector<TranslucentDraw> m_translucentDraws;  // all views of this frame, each view sorts its own range
        gfx::PipelineHandle m_cluster, m_temporal, m_temporalLegacy, m_histogramClear, m_histogram, m_exposure, m_bloomDown, m_bloomUp, m_localDown, m_localBlur;
        gfx::PipelineHandle m_ddgiTrace, m_ddgiUpdateIrr, m_ddgiUpdateVis, m_ddgiProbeUpdate, m_rtReflectTrace, m_rtReflectDenoise;
        gfx::PipelineHandle m_skinning, m_skinBounds;

        // Per-entity GPU skinned vertex pool slices
        struct SkinSlice
        {
            gfx::TlsfAllocator::Allocation alloc{};
            u32 vertexCount{ 0 };
            u64 lastFrame{ 0 };
            u64 paletteHash{ 0 };  // T9.1: unchanged pose -> not a moved shadow caster (pages stay cached)
            u32 capacity{ 0 };     // T13.7: vertices there is room for
            u32 skinned{ 0 };      // T13.7: vertices that hold last frame's pose
            std::array<Vec4, 8> limbs{};  // T13.7: where they were, from the entity's place
            // T26.12: what was worked out for the pose with this number; the mesh and settings it was for
            u32 poseRevision{ 0 }, ownLimbCount{ 0 };
            u64 ownMesh{ 0 }, ownHash{ 0 };
            Vec4 ownBall{};                 // in the space of the mesh
            std::array<Vec4, 8> ownLimbs{};
            u64 writtenHash{ 0 };           // the pose the vertices hold together with its level; written twice, so that they stand still
            u32 poseFrame{ 0 };             // m_casterFrame when the pose changed
            bool still{ false };
            bool raysOwed{ false };         // its shape for ray tracing is not this pose yet
            u32 limbCount{ 0 };
            u32 clothFrame{ 0 };   // T16.5: the caster frame in which the bounds behind the vertices were last those of moving cloth
        };
        std::unordered_map<u64, SkinSlice> m_skinSlices;
        std::vector<std::pair<ecs::EntityId, f32>> m_furShares;  // T13.8: who has strands, and how many of them; chosen by the main view

        // DXR 1.1 raytracing + DDGI probe volume
        void ensureDdgi(u32 cascades);
        std::unique_ptr<RaytracingWorld> m_rt;
        std::unique_ptr<ParticleSystem> m_particles;
        gfx::TextureHandle m_ddgiIrradiance{}, m_ddgiVisibility{};
        bool m_ddgiReset{ true };
        // T9.5: per-cascade state (same probe dims, spacing x3 per cascade, stacked in the atlases)
        static constexpr u32 kDdgiMaxCascades = 4;
        struct DdgiCascade
        {
            std::array<i32, 3> cell{}, prevCell{};  // origin in cells: this frame, last update
            u32 fullFrames{ 0 };                    // converge frames left (every probe each frame)
            u32 phase{ 0 };                         // round-robin counter
        };
        std::array<DdgiCascade, kDdgiMaxCascades> m_ddgiCascade{};
        u32 m_ddgiCascadeCount{ 0 };   // cascades the atlases are sized for
        u32 m_ddgiFarBoost{ 0 };       // frames left with the far cascades at the base rate (instance set changed)
        f32 m_ddgiLastSpacing{ 2.5f };
        bool m_ddgiRanLastFrame{ false };
        // T9.4 probe data (float4 per probe by storage slot) + delayed readback for stats and the debug view.
        gfx::BufferHandle m_ddgiProbeData{};
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_ddgiProbeReadback{};
        struct DdgiReadbackMeta { bool pending{ false }; u32 cascades{ 0 }; Vec4 origin[kDdgiMaxCascades]{}; i32 scroll[kDdgiMaxCascades][4]{}; };
        std::array<DdgiReadbackMeta, gfx::kMaxFramesInFlight> m_ddgiProbeMeta{};
        std::vector<DdgiProbeDebug> m_ddgiProbeDebug;
        bool m_ddgiProbeReset{ true };
        bool m_ddgiRelocationLast{ false };
        u32 m_ddgiReadbackTick{ 0 };
        u32 m_ddgiCounts[kDdgiMaxCascades][4]{};  // per cascade: active, sleeping, off, relocated (last readback)
        gfx::RGBuffer m_frameDdgiProbe{};
        std::unique_ptr<detail::AtmosphereRenderer> m_atmosphere;
        std::unique_ptr<detail::ShortRangeGi> m_shortRangeGi;  // T9.6
        std::unique_ptr<detail::ManyLights> m_manyLights;      // T9.7
        std::unique_ptr<detail::ImpostorSystem> m_impostors;   // T10.6
        std::unique_ptr<detail::TerrainSystem> m_terrain;      // T11.1
        u32 m_terrainVram{ kInvalidIndex };                    // T15.5: pool of the terrain texture cache
        u32 m_vtPages{ 0 };
        std::unique_ptr<detail::BiomeSystem> m_biomes;         // T11.3
        std::unique_ptr<detail::AirSystem> m_air;              // T26.3
        std::unique_ptr<detail::GrassSystem> m_grass;          // T11.4
        std::unique_ptr<detail::GroundDeform> m_deform;        // T11.6
        std::unique_ptr<detail::FurSystem> m_fur;              // T13.3
        std::unique_ptr<detail::ClothSystem> m_cloth;          // T13.5
        std::unique_ptr<detail::HybridReflections> m_hybridReflections;  // T9.8
        std::unique_ptr<detail::OceanSystem> m_ocean;
        std::unique_ptr<detail::MotionBlur> m_motionBlur;      // T14.3
        std::unique_ptr<detail::DepthOfField> m_depthOfField;  // T14.4
        std::unique_ptr<detail::ColorGrading> m_colorGrading;  // T14.5
        std::unique_ptr<detail::WeatherSystem> m_weather;      // T7.7
        gfx::RGBuffer m_frameTextureWishes{}, m_framePageWishes{};  // T26.9: streaming feedback that every view of the frame writes; read back at the start of the next
        u32 m_textureWishWords{ 0 }, m_pageWishes{ 0 };             // cleared for the last frame
        gfx::BufferHandle m_pageWishBuffer{};
        gfx::RGTexture m_frameRoofs[2]{};                      // T7.7: 512^2 top-down rain occlusion depth (imported once per frame); T26.1: [1] only what stays
        Vec4 m_rainOcclBounds{};                               // of that map, relative to m_rainOcclOrigin
        DVec3 m_rainOcclOrigin{};
        u32 m_roofsSrv[2]{ kInvalidIndex, kInvalidIndex };
        gfx::RGBuffer m_frameLightGrid{}, m_frameLightList{};  //       current view's light grid (invalid = ReSTIR off)
        gfx::RGBuffer m_frameTlas{};
        DVec3 m_prevRtOrigin{};
        bool m_prevRtOriginValid{ false };
        gfx::RGTexture m_frameDdgiIrr{}, m_frameDdgiVis{};
        ParticleFrame m_frameParticleFrame{};  // T14.2: primary-view sim output shared across multi-viewport panes
        u32 m_frameParticleLightSrv{ kInvalidIndex };
        u32 m_frameParticleLightSlots{ 0 };

        // Per-viewport persistent state (supports single, 2-pane and 4-pane multi-viewport rendering)
        std::unordered_map<u32, std::unique_ptr<ViewportState>> m_viewports;
        struct PrevInstance
        {
            Mat4 world;           // float, absolute translation (rotation + scale used)
            DVec3 position;       // T10.1: exact world translation
            u32 generation{ 0 };  // of the entity, 0 = free
            u32 frame{ 0 };       // m_casterFrame it was drawn in
            u32 movedFrame{ 0 };  // T9.10: m_casterFrame of the last movement
            u32 lodFrame{ 0 };    // m_casterFrame that chose `lod`
            u8 lod{ 0 };
            bool mover{ false };
        };
        std::vector<PrevInstance> m_history;    // T15.1: by entity index
        u32 m_casterFrame{ 0 };
        bool m_rtCapWarned{ false };
        struct InstancePrep;                    // T15.1: what the threads work out per object (WorldRenderer.cpp)
        struct FrameScratch;
        std::unique_ptr<FrameScratch> m_scratch;
        std::vector<std::array<Vec4, 8>> m_prepLimbs;
        u64 m_cachedFrame{ ~0ull };
        content::AssetDatabase::GpuTables m_cachedTables{};

        // Meshlet occlusion stats (primary viewport)
        gfx::BufferHandle m_meshletStats{};
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_statsReadback{};
        std::array<bool, gfx::kMaxFramesInFlight> m_statsPending{};
        std::array<WorldRenderStats::CutView, gfx::kMaxFramesInFlight> m_cutViews{};
        WorldRenderStats::CutView m_cutView{};

        // Virtual shadow maps
        void ensureVsm();
        gfx::TextureHandle m_vsmPool{};
        gfx::TextureHandle m_vsmStaticPool{};  // T9.10: same pages, static casters only (valid = the cache is on)
        gfx::BufferHandle m_vsmTable{}, m_vsmTags{}, m_vsmRequests{}, m_vsmStack{}, m_vsmFreeCount{};
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_vsmReadback{};
        std::array<bool, gfx::kMaxFramesInFlight> m_vsmPending{};
        bool m_vsmNeedsReset{ true };
        std::vector<u32> m_lightPictures, m_lightPicturesNow;  // T26.8: streamer slots of the pictures that lights throw
        std::array<u64, 64> m_localShadowOwner{};  // T9.1 stable VSM slot -> light key (0 = free)

        // T7.4 swept-heightfield terrain sun shadow: horizon tan map over the largest terrain, marched on the
        // CPU in row bands while the sun moves; uploaded once per finished map (no GPU pass, no readback)
        static constexpr u32 kHorizonSize = 256, kHorizonRowsPerFrame = 8;
        gfx::TextureHandle m_horizonTex{};
        gfx::TextureHandle m_ltcMatrix{}, m_ltcMagnitude{};  // T9.9: area light tables (Content/LtcFit.h)
        std::vector<f32> m_horizonBuild;
        Vec3 m_horizonSun{}, m_horizonBuildSun{};
        Vec4 m_horizonPlacement{}, m_horizonBuildPlacement{};
        u64 m_horizonKey{ 0 }, m_horizonBuildKey{ 0 };
        u32 m_horizonRow{ kHorizonSize };  // next row of the map being built; kHorizonSize = idle
        bool m_horizonValid{ false };
        bool m_horizonLogged{ false };

        // T9.5 terrain sky visibility (sky light past the last DDGI cascade): 128^2 over the largest terrain,
        // sun-independent, marched in row bands after the terrain changes; the old map stays in use meanwhile.
        static constexpr u32 kSkyVisSize = 128, kSkyVisRowsPerFrame = 4, kSkyVisAzimuths = 16;
        gfx::TextureHandle m_skyVisTex{};
        std::vector<u8> m_skyVisBuild;
        Vec4 m_skyVisPlacement{}, m_skyVisBuildPlacement{};
        u64 m_skyVisKey{ 0 }, m_skyVisBuildKey{ 0 };
        u32 m_skyVisRow{ kSkyVisSize };  // next row being built; kSkyVisSize = idle
        bool m_skyVisValid{ false };
        f64 m_skyVisMs{ 0.0 };
        Vec3 m_vsmLightDir{ 0, 0, 0 };
        DVec3 m_renderOrigin{};  // T10.1: this frame's render origin (set by the primary view)
        DVec3 m_vsmAnchor{};  // T10.1: light-space anchor (xy whole coarsest pages, z = zCenter)
        f32 m_vsmZCenter{ 0 };
        Vec3 m_vsmOldDir{ 0, 0, 0 };   // T16.5: the direction before, for the levels in m_vsmOldLevels
        f32 m_vsmOldZCenter{ 0 };
        u32 m_vsmOldLevels{ 0 }, m_vsmTurnFrame{ 0 };
        bool m_vsmSunLevels{ false };  // T9.9: the sun had shadow levels last frame
        u32 m_vsmFrame{ 0 };
        u32 m_vsmLocalStillFrames{ 0 };  // T9.1 decision 9: consecutive frames with nothing local changed
        u64 m_vsmLayout{ 0 };

        // Custom compiled MaterialGraph compute shading PSOs
        struct CustomMatPso
        {
            u64 revision{ 0 };
            u64 hlslHash{ 0 };
            gfx::PipelineHandle pso{};
            std::string error;
            bool checked{ true };  // false: compiling, its result has not been looked at
        };
        gfx::PipelineHandle ensureCustomMaterialPso(u64 graphId);
        [[nodiscard]] gfx::PipelineHandle leanCustomMaterialPso(u64 graphId, u32 features);  // T19.1
        void checkCustomMaterialPso(CustomMatPso& entry, content::MaterialGraphAsset& graph, std::unordered_map<u64, gfx::PipelineHandle>& byHash);
        std::unordered_map<u64, CustomMatPso> m_customMatPsos;
        std::unordered_map<u64, gfx::PipelineHandle> m_customMatPsoByHash;
        // T17.1: the same graph as a forward pixel shader ([0] plain, [1] with the SSS targets).
        gfx::PipelineHandle ensureCustomMaterialForwardPso(u64 graphId, bool sss);
        std::unordered_map<u64, CustomMatPso> m_customMatFwdPsos[2];
        std::unordered_map<u64, gfx::PipelineHandle> m_customMatFwdPsoByHash[2];
        f32 m_animTime{ 0.0f };

        WorldRenderStats m_stats{};
    };
}
