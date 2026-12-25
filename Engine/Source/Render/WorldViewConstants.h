#pragma once
// Internal to the world renderer: the per-view constant buffer (b2) shared by every world
// pass. Layout must match `struct WorldView` in Shaders/World/WorldShared.hlsli.
#include <Acheron/Math/Math.h>

namespace acheron::render::detail
{
    inline constexpr u32 kMaxViews    = 5;
    inline constexpr u32 kMaxCascades = 4;
    inline constexpr u32 kMaxFogVolumes = 8;  // T7.9 (WorldShared.hlsli kMaxFogVolumes)

    // atmoFlags bits (WorldShared.hlsli kAtmo*)
    inline constexpr u32 kAtmoPhysicalSky = 1u;  // sky LUTs valid: SkyColor / sky ambient come from the atmosphere
    inline constexpr u32 kAtmoFogVolume   = 2u;  // froxel volume valid (applied after shading)
    inline constexpr u32 kAtmoAerial      = 4u;  // aerial perspective volume valid
    inline constexpr u32 kAtmoAo          = 8u;  // GTAO texture valid
    inline constexpr u32 kAtmoClouds      = 16u; // volumetric cloud layer on (noise volumes + shadow map valid)
    inline constexpr u32 kAtmoStars       = 32u; // time of day drives the sun: night star field in the sky background
    inline constexpr u32 kAtmoCloudBilateral = 64u; // T7.2: joint bilateral (depth-aware) cloud upsample in AtmosphereApplyCS
    inline constexpr u32 kAtmoCloudFlyThrough = 128u; // T7.6: march from above / inside the cloud layer, cloud density in froxels when inside
    inline constexpr u32 kAtmoBentNormal  = 256u; // T9.3: GTAO texture is RGBA8 (x = AO, yzw = view-space bent normal)
    inline constexpr u32 kAtmoWeatherFlow = 512u; // T7.7: weather is transitioning -> use smooth tiled double-buffered sky capture

    struct WorldViewCB
    {
        Mat4 viewProj;
        Mat4 invViewProj;
        Mat4 cascadeViewProj[kMaxCascades];
        Vec4 cascadeSplits;
        Vec4 cascadeTexelWorld;
        Vec4 cameraPos;
        Vec4 cameraForward;
        Vec4 sunDirection;
        Vec4 sunColor;
        Vec4 skyZenith;
        Vec4 skyHorizon;
        Vec4 groundColor;
        Vec4 fogColor;
        Vec2 viewport;
        Vec2 invViewport;
        u32 instanceSrv, meshSrv, materialSrv, vertexSrv;
        u32 lightSrv, lightCount, shadowAtlasSrv, debugMode;
        u32 cascadeResolution, cascadeCount, selectedEntity, frameIndex;
        Mat4 viewProjNoJitter;
        Mat4 prevViewProj;
        Mat4 view;
        Vec4 jitter;         // xy jitter (NDC), zw = P._11, P._22
        Vec4 clusterParams;  // log scale, log bias, near, far
        u32 clusterDimX, clusterDimY, clusterDimZ, clusterTileSize;
        u32 clusterGridSrv, clusterIndexSrv, maxLightsPerCluster, meshletSrv;
        u32 meshletVertexSrv, meshletTriangleSrv, meshletFlags, pad1;
        Mat4 vsmLight;
        Vec4 vsmParams;  // level-0 extent, z near, z far, level count
        Vec4 vsmCamera;  // camera xy in light space
        u32 vsmPageTableSrv, vsmTagSrv, vsmPoolSrv, vsmFlags;
        u32 streamResidencySrv, streamFeedbackUav, streamTileSrv, streamPad;
        Vec4 ddgiOrigin;
        u32 ddgiDims[4];
        u32 tlasSrv, indexSrv, ddgiIrradianceSrv, ddgiVisibilitySrv;
        u32 rtReflectionSrv;
        f32 ddgiIntensity, rtReflectionStrength;
        u32 rtPad;
        // ---- Phase 4: physical atmosphere, volumetric fog, ambient occlusion -----------
        Vec4 sunIlluminance;  // rgb: sun illuminance at the top of the atmosphere, w: sun disk angular radius (rad)
        Vec4 atmoRayleigh;    // rgb: Rayleigh scattering (1/km), w: scale height (km)
        Vec4 atmoMie;         // x: Mie scattering, y: Mie absorption (1/km), z: scale height (km), w: phase g
        Vec4 atmoOzone;       // rgb: ozone absorption (1/km), w: layer centre altitude (km)
        Vec4 atmoGround;      // rgb: ground albedo, w: ozone layer half width (km)
        Vec4 atmoParams;      // x: planet radius (km), y: atmosphere top radius (km), z: camera altitude (km), w: aerial perspective range (km)
        Vec4 fogParams;       // x: density (1/m) at base height, y: height falloff (1/m), z: base height (m), w: phase g
        Vec4 fogAlbedo;       // rgb: scattering albedo, w: volumetric range (m)
        Vec4 fogGrid;         // xyz: froxel grid dims, w: noise amount (0..1)
        Vec4 aoParams;        // x: radius (m), y: intensity, z: sky light intensity, w: unused
        u32 transmittanceSrv, multiScatterSrv, skyViewSrv, aerialSrv;
        u32 skyEnvSrv, skyShSrv, fogSrv, aoSrv;
        u32 atmoFlags, skyEnvMips;
        f32 deltaTime;
        u32 phase4Pad;
        i32 ddgiScroll[4];    // xyz: toroidal storage offset of the DDGI probe grid
        // ---- Phase 5: volumetric clouds -----------------------------------------------
        Vec4 cloudLayer;      // x: base altitude (m), y: thickness (m), z: coverage (0..1), w: extinction (1/m) at density 1
        Vec4 cloudWind;       // xy: wind offset (m, world xz, wrapped to the weather tile), z: weather tile (m), w: cloud type (0 stratus .. 1 towering)
        Vec4 cloudShadow;     // xy: world xz of the shadow map corner on the cloud base plane, z: map extent (m), w: shadow strength
        Vec4 cloudParams;     // x: detail erosion, y: ambient strength, z: max trace distance (m), w: unused
        u32 cloudShapeSrv, cloudDetailSrv, cloudWeatherSrv, cloudShadowSrv;
        // ---- Phase 7: sky capture double buffer --------------------------------------------
        u32 skyEnvPrevSrv, skyShPrevSrv; // previous capture, blended out while skyBlend < 1
        f32 skyBlend;                    // 0 = previous capture .. 1 = current only
        u32 cirrusSrv;                   // T7.3: Texture2D RGBA8 1024^2 + mips, high clouds (kInvalidIndex = no cirrus)
        Vec4 moonDirection;              // xyz towards the moon, w = lit fraction (0 new .. 1 full); 0 = no moon
        Vec4 moonColor;                  // rgb moonlight illuminance (premultiplied), w = cloud dimming (coverage * strength)
        Vec4 cirrusParams;               // T7.3: x coverage, yz wind offset (km, wrapped to the tile), w layer altitude (km)
        Vec4 cloudShadowFar;             // T7.4: far cloud shadow cascade: xy corner (world xz), z extent (m), w unused
        u32 cloudShadowFarSrv;           // T7.4: Texture2D<float> 256^2 over 64 km (kInvalidIndex = near map only)
        u32 terrainHorizonSrv;           // T7.4: Texture2D<float> horizon tan map (kInvalidIndex = off)
        f32 vsmPixelScale;               // T15.3: exp2(-shadowDetail), scales the pixel footprint that picks the shadow level
        u32 t74Pad;
        Vec4 terrainHorizon;             // T7.4: horizon map xy corner (world xz), zw extent (m)
        // ---- T7.9: local fog volumes + tiling fog noise ----
        u32 fogVolumeCount;              // <= kMaxFogVolumes
        u32 fogNoiseSrv;                 // Texture3D R8 64^3 tiling Perlin fBm (kInvalidIndex = ALU value noise)
        u32 giSrv;                       // T9.6: Texture2D<float4> short-range GI (kInvalidIndex = off)
        u32 quality;                     // T15.3: sample counts, see WorldShared.hlsli
        Vec4 fogVolumes[kMaxFogVolumes * 5]; // see WorldShared.hlsli
        // ---- Phase 8 (T8.2): screen-space subsurface scattering ------------------------
        u32 sssDiffuseUav, sssMaskUav, sssAlbedoUav, sssFlags;
        // ---- Phase 8 (T8.4): deferred decals ------------------------------------------
        u32 decalSrv, decalCount;
        u32 localShadowViewSrv;          // T9.1: StructuredBuffer<LocalShadowView>[64] (kInvalidIndex = no shadowed local light)
        u32 contactShadowSrv;            // T9.2: Texture2D<float> screen-space sun contact shadow (kInvalidIndex = off)
        // ---- Phase 8 (T8.7): layered materials (all 0 = off) -------------------------
        Vec4 surfaceLayers;              // x snow, y dust, z moss amount (0..1), w detail strength
        // ---- Phase 9 (T9.2): local-light contact shadows ---------------------------------
        u32 contactDepthSrv;             // Texture2D<float> visibility depth for local-light contact shadows (kInvalidIndex = off)
        u32 ddgiProbeSrv;                // T9.4: StructuredBuffer<float4> per probe (xyz relocation offset, w state) by storage index (kInvalidIndex = off)
        u32 ddgiCascades;                // T9.5: nested DDGI cascades (1 = base volume only)
        u32 terrainSkyVisSrv;            // T9.5: Texture2D<float> terrain sky visibility past the last cascade (kInvalidIndex = off)
        Vec4 ddgiCascadeOrigin[4];       // T9.5: per cascade: xyz volume min corner, w spacing ([0] == ddgiOrigin)
        i32 ddgiCascadeScroll[4][4];     // T9.5: per cascade: toroidal storage offset ([0] == ddgiScroll)
        Vec4 terrainSkyVis;              // T9.5: sky visibility map xy corner (world xz), zw extent (m)
        // ---- Phase 9 (T9.7): many lights (light grid + ReSTIR) ---------------------------
        u32 lightGridSrv;                // StructuredBuffer<uint2> (first, count) per world grid cell (kInvalidIndex = off)
        u32 lightListSrv;                // StructuredBuffer<uint> light indices
        u32 manyLightCount;              // local lights + emissive triangles in lightSrv (lightCount = local lights only)
        u32 manyLightFlags;              // bit0: ReSTIR lights this pass's opaque surfaces, the clustered loop skips them; bit1: the light grid exists this frame; bit2: some meshes show an area light; bit3: there are area lights
        u32 restirSurfaceUav;            // RWTexture2D<uint2> packed surface for ReSTIR (kInvalidIndex = off)
        u32 restirAlbedoUav;             // RWTexture2D<unorm float4> sqrt(base colour), metallic
        u32 reflSurfaceUav;              // T9.8: RWTexture2D<uint2> packed reflecting surface (kInvalidIndex = off)
        u32 reflFactorUav;               // T9.8: RWTexture2D<float3> factor for the traced radiance
        u32 ltcMatrixSrv;                // T9.9: LTC tables (AreaLights.hlsli)
        u32 ltcMagnitudeSrv;
        u32 shadingTileSrv;              // T15.4: ByteAddressBuffer, quarter-rate tiles (kInvalidIndex = none)
        f32 ltcPad;
        // ---- Phase 10 (T10.1): large-world coordinates ---------------------------------------
        Vec4 worldTile;                  // xyz: render origin wrapped to 4096 m (absolute patterns: rel + worldTile), w: foliage wind phase of the origin (mod 20 pi)
        Vec4 cloudOrigin;                // xy: render origin xz wrapped to the cloud weather tile (m)
        i32 vsmAnchor[4];                // xy: VSM light-space anchor in coarsest-level pages (shader light space = absolute - anchor)
        Vec4 patternPhase;               // terrain colour sines: x 0.6 * origin.x, y 0.9 * origin.x, z 0.9 * origin.z (mod 2 pi)
        Vec4 originXZ;                 // xy: render origin xz mod 10 m (editor grid), zw: render origin xz (float, exact: multiples of 256 m)
        Vec4 fogNoiseOrigin[kMaxFogVolumes + 1]; // render origin in fog noise cells, wrapped to the noise tile: [0] height fog, [1 + k] fog volume k
        // ---- Phase 10 (T10.3): cluster LOD ------------------------------------------------------
        u32 clusterLod[4];               // x per-instance cut table SRV (kInvalidIndex = off), y cut list SRV, z DagCluster SRV (debug view)
        // ---- Phase 10 (T10.5): cluster page streaming --------------------------------------------
        u32 clusterStream[4];            // x page pool SRV (kInvalidIndex = nothing streams), y page table SRV
        // ---- Phase 10 (T10.6): octahedral impostors ----------------------------------------------
        u32 impostorSrv[4];              // x static records, y this view's entity records, z groups, w infos (kInvalidIndex = off)
        Vec4 impostorParams;             // x swap distance per metre of sphere radius, y share of it where the cross-fade starts, z 1 = temporal noise, w focal length (render px)
        // ---- Phase 11 (T11.1): large terrain -------------------------------------------------------
        u32 terrainSrv[4];               // x TerrainView (kInvalidIndex = none), y TerrainVtView (T11.2), z wanted pages UAV, w impostor records of the biome (T11.3)
        // ---- Phase 11 (T11.4): grass ----------------------------------------------------------------
        u32 grassSrv[4];                 // x GrassView (kInvalidIndex = none)
        Vec4 treeWind;                   // T11.5: xy wind direction (xz plane), z strength, w m before the lens without air (T25.7: RenderView::clear)
        // ---- Phase 7 (T7.7): weather, wetness, puddles, rain occlusion ------------------------------
        Vec4 weatherParams;              // x wetness (0..1), y rain intensity (0..1), z puddle level (0..1), w weather clock (s)
        Vec4 rainOcclBounds;             // xy snapped min corner XZ (rel renderOrigin), z extent (m), w topY (rel renderOrigin)
        u32  rainOcclSrv;                // Texture2D<float> 512^2 top-down depth (kInvalidIndex = off)
        u32  weatherFlags;               // bit0: rain occlusion active, bit1: splashes/ripples on, bit2: rain on camera
        f32  rainOcclDepthRange;         // metres below topY covered by the top-down depth map
        f32  foliageNearFade;         // T16.2: plants nearer to the camera than this (m) dissolve, 0 = off
        // ---- Phase 20 (T20.2): night. sunDirection / sunColor are the main light, which is the moon at night ---------
        Vec4 trueSun;                    // xyz towards the sun itself, w = 1: the main light is the moon
        Vec4 moonDisk;                   // rgb radiance of the moon's lit side
        Vec4 nightSky;                   // rgb radiance of the sky without sun and moon, w luminance below which the eye is used to the dark (0 = off)
        // ---- Phase 16 (T16.5): the sun turned and some shadow levels still show its last direction -------------------
        Mat4 vsmLightOld;                // as vsmLight and vsmCamera, with the same vsmAnchor
        Vec4 vsmCameraOld;
        u32  vsmOldLevels[4];            // x: bit per level: still the last direction
        Mat4 vsmTurn;                    // from vsmLight's space to vsmLightOld's, less the identity
        // ---- Phase 26 (T26.1): weather made in data --------------------------------------------------------------------
        Vec4 coverTint;                  // rgb of the dust on things, w 1 = snow and dust fall from the sky: none below a roof
        Vec4 flash;                      // xyz where a strike lights up the clouds, w 1 / (how far that reaches)^2
        Vec4 flashColor;                 // rgb radiance of the clouds there (0 = no strike), w 1 = one of the lights is a strike (type 2, pad.x = 1)
        Vec4 aurora;                     // rgb at their lower edge, w 0 = no northern lights
        Vec4 auroraTop;                  // rgb above, w clock (s)
        Vec4 greyLight;                  // rgb what grey light looks like, w how grey the light of sun and sky is below the clouds
        u32  roofs[4];                   // x as rainOcclSrv, but only what stays: no plants, nobody who moves. For flakes, snow and dust.
        // ---- T26.3: one air for everything (AirSystem) ---------------------------------------------------------------------
        Vec4 airWind;                    // xyz m/s without gusts
        u32  air[4]{ kInvalidIndex, kInvalidIndex, kInvalidIndex, kInvalidIndex };  // wind map now, last frame's (kInvalidIndex = off), pushes, bodies
        u32  airCount[4]{};              // pushes, bodies that part plants
        u32  lightPatterns{ kInvalidIndex };  // T26.8: LightPattern SRV
        f32  pixelAngle{ 0.0f };         // rad a pixel covers
        f32  lightPad[2]{};
    };
    static_assert(sizeof(WorldViewCB) == 1488 + 16 + 640 + 16 + 16 + 16 + 16 + 144 + 32 + 16 + 48 + 32 + 144 + 16 + 16 + 32 + 16 + 16 + 16 + 48 + 48 + 96 + 64 + 112 + 48 + 16);
}
