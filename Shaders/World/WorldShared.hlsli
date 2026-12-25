#ifndef ACHERON_WORLD_SHARED_HLSLI
#define ACHERON_WORLD_SHARED_HLSLI
// Layouts must match Engine/Source/Render/WorldRenderer.cpp and Content/AssetDatabase.cpp.
#include "../Gfx/GfxBindless.hlsli"
#include "Air.hlsli"

static const uint kMaxViews = 5;      // 0 = camera, 1..4 = shadow cascades
static const uint kMaxCascades = 4;

struct Vertex          // 48 bytes
{
    float3 position;
    float3 normal;
    float4 tangent;
    float2 uv;
};

struct MeshInfo        // 64 bytes
{
    uint indexCount;
    uint firstIndex;
    uint baseVertex;
    uint meshletCount;
    float4 sphere;
    uint meshletOffset;
    uint vertexCount;
    uint2 pad;
    uint4 dag;           // T10.3 cluster hierarchy: x first group, y group count (0 = none), z first cluster, w first meshlet
};

struct Meshlet         // 48 bytes: <= 64 vertices, <= 124 triangles
{
    uint vertexOffset;   // into the meshlet vertex list (global vertex indices); bit 31: streamed, see OpenCluster
    uint triangleOffset; // into the packed triangle list (3 x u8 local indices per uint)
    uint vertexCount;
    uint triangleCount;
    float4 sphere;       // mesh-space bounding sphere
    float4 cone;         // xyz normal-cone axis, w = sin(spread) cutoff (>1 = never cull)
};

static const uint kShadingStandard        = 0u;
static const uint kShadingClearCoat       = 1u;
static const uint kShadingCloth           = 2u;
static const uint kShadingAnisotropic     = 3u;
static const uint kShadingSubsurface      = 4u;
static const uint kShadingTwoSidedFoliage = 5u;
static const uint kShadingHair            = 6u;  // T13.3: hair cards, and the material of fur (Hair.hlsli)
static const uint kShadingEye             = 7u;  // T13.2, shaded by the Subsurface permutation (Eye.hlsli)

static const uint kMeshletFlagConeCull     = 1u;
static const uint kMeshletFlagOrtho        = 2u;
static const uint kMeshletFlagExtendedBrdf = 4u;
static const uint kMeshletFlagSss          = 8u;
static const uint kMeshletFlagPom          = 16u;  // T8.5 parallax occlusion mapping on
static const uint kMeshletFlagSkin         = 32u;  // T13.1 second highlight, micro relief and cavities of Subsurface materials
static const uint kMeshletFlagEye          = 64u;  // T13.2 cornea, iris and limbus of Eye materials
static const uint kMeshletFlagSpecularAa   = 128u; // T17.2 geometric specular antialiasing (roughness widened by the normal's screen-space variance)
static const uint kMeshletFlagAntiTiling   = 256u; // T19.3 hex-tiled terrain splat layers (HexTiling.hlsli)
static const uint kMeshletFlagFoliageGi4  = 512u; // T19.1 leaves and grass look up four light probes instead of eight

struct Material        // 160 bytes (matches AssetDatabase.cpp GpuMaterial)
{
    float4 baseColor;
    float metallic;
    float roughness;
    float normalStrength;
    float uvScale;
    float3 emissive;
    uint baseColorTex;
    uint normalTex;
    uint mrTex;
    uint emissiveTex;
    uint flags;          // bits 0..7 material flags, bits 8..11 ShadingModel
    uint baseColorSlot;  // TextureStreamer slots: feedback + residency LOD clamp
    uint normalSlot;
    uint mrSlot;
    uint emissiveSlot;
    // Extended BRDF parameters (Phase 8, bytes 80..143; untouched by Standard materials)
    // T13.1: Subsurface materials use the slots of the other models: clearCoat = share of the second highlight,
    // clearCoatRoughness = its roughness (factor), anisotropy = strength and anisotropyRotation = tiling of the micro
    // relief, sheenColor.xy = its texture and slot (bits), sheenColor.z = cavity strength.
    // T13.2: Eye materials: clearCoat = limbal darkening, clearCoatRoughness = cornea roughness, anisotropy = half angle
    // of the iris (rad), anisotropyRotation = depth of the iris (eye radii), sheenColor.z = cavity strength.
    uint shadingModel;
    float clearCoat;
    float clearCoatRoughness;
    float anisotropy;
    float3 sheenColor;
    float sheenRoughness;
    float3 subsurfaceColor;
    float subsurfaceRadius;
    float anisotropyRotation;
    float porosity;
    uint thicknessTex;
    uint thicknessSlot;
    uint heightTex;      // T8.5 parallax occlusion (bytes 144..159)
    uint heightSlot;
    float heightScale;
    float layerWeight;   // T8.7: 0 = no moss/dust/snow/detail layers, 1 = full
};

struct Instance        // 176 bytes
{
    float4 world[3];     // rows of the 3x4 world matrix (column-vector convention)
    float4 normal[3];    // rows of the 3x3 normal matrix
    uint mesh;
    uint material;
    uint entityId;       // entity index + 1 (0 = none)
    uint flags;          // bit0 cast shadows, bit1 selected
    float4 sphere;       // world-space bounding sphere
    float4 prevWorld[3]; // last frame's world matrix (motion vectors)
};

struct Light           // 64 bytes
{
    float3 position;
    float range;
    float3 color;      // premultiplied by intensity
    uint type;         // 0 directional, 1 point, 2 spot, 3 emissive triangle (T9.7, ManyLights.hlsli), 4 rectangle, 5 disk (T9.9, AreaLights.hlsli)
    float3 direction;  // direction the light travels
    float spotScale;
    float spotOffset;
    uint shadowSlot;   // T9.1 local-light VSM slot (0..63), 0xFFFFFFFF = unshadowed
    float2 pad;        // type 2: x = 1: a strike of lightning (T26.1): only for what is seen, not for what bounces.
                       // types 1, 2: x = 2: throws a pattern (T26.8), y = asfloat(its place in g_View.lightPatterns)
};
bool IsStrike(Light l) { return l.type == 2u && l.pad.x == 1.0; }

struct Decal           // 112 bytes (T8.4)
{
    float4 sphere;      // world bounding sphere (clustering)
    float4 toLocal[3];  // rows: world -> unit box [-0.5, 0.5]^3, projects along local -y
    float4 color;       // rgb base colour, a opacity
    float4 emissive;    // rgb emissive (premultiplied by intensity, masked by the decal shape), w roughness
    float4 params;      // x normal strength, y cos(max angle), z edge fade, w asuint flags: bit0 multiply, bit1 affect dynamic, bit2 baked into the ground (T11.2)
};

struct DrawCommand     // 24 bytes (ExecuteIndirect stride)
{
    uint drawId;
    uint indexCount;
    uint instanceCount;
    uint startIndex;
    int baseVertex;
    uint startInstance;
};

struct WorldView
{
    float4x4 viewProj;
    float4x4 invViewProj;
    float4x4 cascadeViewProj[kMaxCascades];
    float4 cascadeSplits;      // view-space depth where each cascade ends
    float4 cascadeTexelWorld;  // world size of one shadow texel per cascade
    float4 cameraPos;          // w = time
    float4 cameraForward;      // w = near plane
    float4 sunDirection;       // xyz towards the sun, w = has sun
    float4 sunColor;           // rgb premultiplied, w = shadows enabled
    float4 skyZenith;          // w = ambient intensity
    float4 skyHorizon;         // w = exposure multiplier
    float4 groundColor;        // w = fog density
    float4 fogColor;
    float2 viewport;
    float2 invViewport;
    uint instanceSrv;
    uint meshSrv;
    uint materialSrv;
    uint vertexSrv;
    uint lightSrv;
    uint lightCount;
    uint shadowAtlasSrv;
    uint debugMode;
    uint cascadeResolution;
    uint cascadeCount;
    uint selectedEntity;
    uint frameIndex;
    // ---- temporal ----
    float4x4 viewProjNoJitter;  // current frame, without sub-pixel jitter
    float4x4 prevViewProj;      // previous frame, without jitter
    float4x4 view;              // world -> view (LH, +z forward)
    float4 jitter;              // xy: current jitter in NDC, zw: projection scale (P._11, P._22)
    // ---- clustered lighting ----
    float4 clusterParams;       // x: log slice scale, y: log slice bias, z: near, w: far
    uint clusterDimX;
    uint clusterDimY;
    uint clusterDimZ;
    uint clusterTileSize;       // pixels (render resolution)
    uint clusterGridSrv;        // uint2 (first, count) per cluster
    uint clusterIndexSrv;       // light indices
    uint maxLightsPerCluster;
    uint meshletSrv;
    uint meshletVertexSrv;
    uint meshletTriangleSrv;
    uint meshletFlags;          // bit0 cone culling
    uint pad1;
    // ---- virtual shadow maps (sun) ----
    float4x4 vsmLight;          // world -> light space (rotation only, light travels along +z)
    float4 vsmParams;           // x: level-0 extent (m), y: z near, z: z far, w: level count
    float4 vsmCamera;           // xy: camera position in light space
    uint vsmPageTableSrv;
    uint vsmTagSrv;
    uint vsmPoolSrv;
    uint vsmFlags;              // bit0 enabled
    uint streamResidencySrv;    // StructuredBuffer<float>: per streamed texture LOD clamp (TextureStreaming.hlsli)
    uint streamFeedbackUav;     // RWByteAddressBuffer: per streamed texture, then per cell, max(16 - wanted mip)
    uint streamTileSrv;         // T10.7: StructuredBuffer<uint>, textures that stream tiles
    uint streamPad;
    // ---- raytracing (DDGI + RT specular reflections) ----
    float4 ddgiOrigin;          // xyz: volume min corner, w: probe spacing
    uint4  ddgiDims;            // xyz: probe grid dims, w: flags (bit0=ddgi, bit1=rtRefl, bit2=tlasValid)
    uint   tlasSrv;
    uint   indexSrv;
    uint   ddgiIrradianceSrv;
    uint   ddgiVisibilitySrv;
    uint   rtReflectionSrv;
    float  ddgiIntensity;
    float  rtReflectionStrength;
    uint   rtPad;
    // ---- Phase 4: physical atmosphere, volumetric fog, ambient occlusion ----
    float4 sunIlluminance;      // rgb: sun illuminance at the top of the atmosphere, w: sun disk angular radius (rad)
    float4 atmoRayleigh;        // rgb: Rayleigh scattering (1/km), w: scale height (km)
    float4 atmoMie;             // x: scattering, y: absorption (1/km), z: scale height (km), w: phase g
    float4 atmoOzone;           // rgb: ozone absorption (1/km), w: layer centre altitude (km)
    float4 atmoGround;          // rgb: ground albedo, w: ozone layer half width (km)
    float4 atmoParams;          // x: planet radius (km), y: top radius (km), z: camera altitude (km), w: aerial perspective range (km)
    float4 fogParams;           // x: density (1/m) at base height, y: height falloff (1/m), z: base height (m), w: phase g
    float4 fogAlbedo;           // rgb: scattering albedo, w: volumetric range (m)
    float4 fogGrid;             // xyz: froxel grid dims, w: noise amount
    float4 aoParams;            // x: radius (m), y: intensity, z: sky light intensity
    uint   transmittanceSrv;
    uint   multiScatterSrv;
    uint   skyViewSrv;
    uint   aerialSrv;
    uint   skyEnvSrv;           // octahedral sky radiance (mip chain, no sun disk)
    uint   skyShSrv;            // StructuredBuffer<float4>[9]: cosine-convolved sky irradiance / pi (L2 SH)
    uint   fogSrv;
    uint   aoSrv;               // Texture2D<float4>: GTAO (render resolution); x = AO, yzw = bent normal if kAtmoBentNormal
    uint   atmoFlags;           // kAtmo* bits
    uint   skyEnvMips;
    float  deltaTime;
    uint   phase4Pad;
    int4   ddgiScroll;          // xyz: toroidal storage offset of the DDGI probe grid
    // ---- Phase 5: volumetric clouds ----
    float4 cloudLayer;          // x: base altitude (m), y: thickness (m), z: coverage, w: extinction (1/m) at density 1
    float4 cloudWind;           // xy: wind offset (m, wrapped), z: weather tile (m), w: cloud type (0 stratus .. 1 towering)
    float4 cloudShadow;         // xy: world xz of the shadow map corner (cloud base plane), z: extent (m), w: strength
    float4 cloudParams;         // x: detail erosion, y: ambient strength, z: max trace distance (m), w: unused
    uint   cloudShapeSrv;       // Texture3D RGBA8 128^3: Perlin-Worley + 3 Worley octaves (tiling)
    uint   cloudDetailSrv;      // Texture3D RGBA8 32^3: 3 Worley octaves (tiling)
    uint   cloudWeatherSrv;     // Texture2D RGBA8 256^2: r coverage, g type (tiling)
    uint   cloudShadowSrv;      // Texture2D<float> 256^2: sun transmittance through the layer
    // ---- Phase 7: sky capture double buffer ----
    uint   skyEnvPrevSrv;       // previous capture, blended out while skyBlend < 1
    uint   skyShPrevSrv;
    float  skyBlend;            // 0 = previous capture .. 1 = current only
    uint   cirrusSrv;           // T7.3: Texture2D RGBA8 1024^2 + mips, high clouds (tiling), kInvalidIndex = off
    float4 moonDirection;       // xyz towards the moon, w = lit fraction (0 new .. 1 full); 0 = no moon
    float4 moonColor;           // rgb moonlight illuminance, w = cloud dimming (coverage * strength)
    float4 cirrusParams;        // T7.3: x coverage, yz wind offset (km), w layer altitude (km)
    float4 cloudShadowFar;      // T7.4: far cloud shadow cascade: xy corner (world xz), z extent (m)
    uint   cloudShadowFarSrv;   // T7.4: Texture2D<float> 256^2 over 64 km, kInvalidIndex = near only
    uint   terrainHorizonSrv;   // T7.4: Texture2D<float> horizon tan map, kInvalidIndex = off
    float  vsmPixelScale;       // T15.3: scales the pixel footprint that picks the sun shadow level
    uint   t74Pad;
    float4 terrainHorizon;      // T7.4: horizon map xy corner (world xz), zw extent (m)
    // ---- T7.9: local fog volumes + tiling fog noise ----
    uint   fogVolumeCount;      // <= kMaxFogVolumes
    uint   fogNoiseSrv;         // Texture3D<float> R8 64^3 tiling Perlin fBm, kInvalidIndex = ALU value noise
    uint   giSrv;               // T9.6: Texture2D<float4> short-range GI at render resolution: rgb near irradiance / pi, a open share (kInvalidIndex = off)
    uint   quality;             // T15.3: bits 0-3 AO slices, 4-7 AO steps, 8-14 contact shadow steps, 15-21 GI steps, 22-31 cloud steps
    float4 fogVolumes[8 * 5];   // per volume: 3 columns of world->unit-local (x,y,z = dot(float4(p,1), col)),
                                // [3] density, edge falloff, noise scale (1/m), noise amount, [4] albedo rgb, shape (0 box, 1 sphere)
    // ---- Phase 8 (T8.2): screen-space subsurface scattering ----
    uint   sssDiffuseUav;       // RWTexture2D<float4> R16G16B16A16_FLOAT: rgb unfiltered diffuse irradiance, a linear view depth
    uint   sssMaskUav;          // RWTexture2D<float4> R8G8B8A8_UNORM: rgb=sssColor, a=sssRadius (0 = non-SSS)
    uint   sssAlbedoUav;        // RWTexture2D<float4> R8G8B8A8_UNORM: rgb=albedo (post-scatter modulation)
    uint   sssFlags;            // bit0 = SSSS active
    // ---- Phase 8 (T8.4): deferred decals (cells after the light cells in the cluster buffers) ----
    uint   decalSrv;            // StructuredBuffer<Decal>, CPU-sorted by sortOrder
    uint   decalCount;          // 0 = off
    uint   localShadowViewSrv;  // T9.1: StructuredBuffer<LocalShadowView>[64] (0xFFFFFFFF = none)
    uint   contactShadowSrv;    // T9.2: Texture2D<float> screen-space sun contact shadow (kInvalidIndex = off)
    // ---- Phase 8 (T8.7): layered materials (all 0 = off) ----
    float4 surfaceLayers;       // x snow, y dust, z moss amount (0..1), w detail strength
    // ---- Phase 9 (T9.2): local-light contact shadows ----
    uint   contactDepthSrv;     // Texture2D<float> visibility depth for local-light contact shadows (kInvalidIndex = off)
    uint   ddgiProbeSrv;        // T9.4: StructuredBuffer<float4> per probe (xyz relocation offset, w state) by storage index (kInvalidIndex = off)
    uint   ddgiCascades;        // T9.5: number of nested DDGI cascades (0 or 1 = base volume only)
    uint   terrainSkyVisSrv;    // T9.5: Texture2D<float> terrain sky visibility, used past the last cascade (kInvalidIndex = off)
    float4 ddgiCascadeOrigin[4]; // T9.5: per cascade: xyz volume min corner, w probe spacing ([0] == ddgiOrigin)
    int4   ddgiCascadeScroll[4]; // T9.5: per cascade: toroidal storage offset ([0] == ddgiScroll)
    float4 terrainSkyVis;       // T9.5: sky visibility map xy corner (world xz), zw extent (m)
    // ---- Phase 9 (T9.7): many lights (light grid + ReSTIR) ----
    uint   lightGridSrv;        // StructuredBuffer<uint2> (first, count) per world grid cell, layout in ManyLights.hlsli (kInvalidIndex = off)
    uint   lightListSrv;        // StructuredBuffer<uint> light indices
    uint   manyLightCount;      // local lights + emissive triangles in lightSrv (lightCount = local lights only)
    uint   manyLightFlags;      // bit0: ReSTIR lights this pass's opaque surfaces, the clustered loop skips them; bit1: the light grid exists this frame; bit2: some meshes show an area light (kInstanceAreaSource); bit3: there are area lights
    uint   restirSurfaceUav;    // RWTexture2D<uint2> packed surface for ReSTIR (kInvalidIndex = off)
    uint   restirAlbedoUav;     // RWTexture2D<unorm float4> sqrt(base colour), metallic
    // ---- Phase 9 (T9.8): hybrid reflections ----
    uint   reflSurfaceUav;      // RWTexture2D<uint2> packed reflecting surface (ReflectCommon.hlsli, kInvalidIndex = off)
    uint   reflFactorUav;       // RWTexture2D<float3> factor for the traced radiance
    // ---- Phase 9 (T9.9): area lights ----
    uint   ltcMatrixSrv;        // AreaLights.hlsli tables
    uint   ltcMagnitudeSrv;
    uint   shadingTileSrv;      // T15.4: quarter-rate tiles, for the material classification (kInvalidIndex = none)
    float  ltcPad;
    // ---- Phase 10 (T10.1): large-world coordinates (WorldViewConstants.h) ----
    float4 worldTile;           // xyz: render origin wrapped to 4096 m (absolute patterns: rel + worldTile), w: foliage wind phase of the origin (mod 20 pi)
    float4 cloudOrigin;         // xy: render origin xz wrapped to the cloud weather tile (m)
    int4   vsmAnchor;           // xy: VSM light-space anchor in coarsest-level pages (shader light space = absolute - anchor)
    float4 patternPhase;        // terrain colour sines: x 0.6 * origin.x, y 0.9 * origin.x, z 0.9 * origin.z (mod 2 pi)
    float4 originXZ;          // xy: render origin xz mod 10 m (editor grid), zw: render origin xz (float, exact: multiples of 256 m)
    float4 fogNoiseOrigin[9];   // render origin in fog noise cells, wrapped to the noise tile: [0] height fog, [1 + k] fog volume k
    // ---- Phase 10 (T10.3): cluster LOD ----
    uint4  clusterLod;          // x per-instance cut table SRV (kInvalidIndex = off), y cut list SRV, z DagCluster SRV (debug view)
    // ---- Phase 10 (T10.5): cluster page streaming ----
    uint4  clusterStream;       // x page pool SRV (kInvalidIndex = nothing streams), y page table SRV
    // ---- Phase 10 (T10.6): octahedral impostors ----
    uint4  impostorSrv;         // Impostor.hlsli: x static records, y this view's entity records, z groups, w infos (kInvalidIndex = off)
    float4 impostorParams;      // x swap distance per metre of sphere radius, y share of it where the cross-fade starts, z 1 = temporal noise, w focal length (render px)
    // ---- Phase 11 (T11.1): large terrain ----
    uint4  terrainSrv;          // Terrain.hlsli: x TerrainView (kInvalidIndex = none); TerrainVt.hlsli: y TerrainVtView (kInvalidIndex = off), z wanted pages UAV; Impostor.hlsli: w records of the biome
    // ---- Phase 11 (T11.4): grass ----
    uint4  grassSrv;            // x GrassView (Grass.hlsli), y FurViews (Fur.hlsli), z number of them, w FurDrawn (kInvalidIndex = none)
    float4 treeWind;            // T11.5: xy wind direction (xz plane), z strength, w: m before the lens without air (T25.7)
    // ---- Phase 7 (T7.7): weather, wetness, puddles, rain occlusion ----
    float4 weatherParams;       // x wetness (0..1), y rain intensity (0..1), z puddle level (0..1), w weather clock (s)
    float4 rainOcclBounds;      // xy snapped min corner XZ (rel renderOrigin), z extent (m), w topY (rel renderOrigin)
    uint   rainOcclSrv;         // Texture2D<float> 512^2 top-down depth (kInvalidIndex = off)
    uint   weatherFlags;        // bit0: rain occlusion active, bit1: splashes/ripples on, bit2: rain on camera
    float  rainOcclDepthRange;  // metres below topY covered by the top-down depth map
    float  foliageNearFade;         // T16.2: plants nearer to the camera than this (m) dissolve, 0 = off
    // T20.2: night. sunDirection / sunColor are the main light, which is the moon at night
    float4 trueSun;                 // xyz towards the sun itself, w = 1: the main light is the moon
    float4 moonDisk;                // rgb radiance of the moon's lit side
    float4 nightSky;                // rgb radiance of the sky without sun and moon, w luminance below which the eye is used to the dark (0 = off)
    // T16.5: the sun turned and some shadow levels still show its last direction (VsmCommon.hlsli)
    float4x4 vsmLightOld;           // as vsmLight and vsmCamera, with the same vsmAnchor
    float4 vsmCameraOld;
    uint4  vsmOldLevels;            // x: bit per level: still the last direction
    float4x4 vsmTurn;               // from vsmLight's space to vsmLightOld's, less the identity
    // T26.1: weather made in data
    float4 coverTint;               // rgb of the dust on things, w 1 = snow and dust fall from the sky: none below a roof
    float4 flash;                   // xyz where a strike lights up the clouds, w 1 / (how far that reaches)^2
    float4 flashColor;              // rgb radiance of the clouds there (0 = no strike), w 1 = one of the lights is a strike (type 2, pad.x = 1)
    float4 aurora;                  // rgb at their lower edge, w 0 = no northern lights
    float4 auroraTop;               // rgb above, w clock (s)
    float4 greyLight;               // rgb what grey light looks like, w how grey the light of sun and sky is below the clouds
    uint4  roofs;                   // x as rainOcclSrv, but only what stays: no plants, nobody who moves. For flakes, snow and dust.
    // ---- T26.3: one air for everything ----
    float4 airWind;                 // xyz m/s without gusts
    uint4  air;                     // x: map now, y: last frame's (kInvalidIndex = every plant and cloth has gusts of its own), z: AirPush SRV, w: AirBody SRV
    uint4  airCount;                // x: pushes, y: bodies that part plants
    uint   lightPatterns;           // T26.8: LightPattern SRV
    float  pixelAngle;              // rad a pixel covers
    float2 lightPad;
};
static const uint kMaxFogVolumes = 8u;

static const uint kAtmoPhysicalSky = 1u;
static const uint kAtmoFogVolume   = 2u;
static const uint kAtmoAerial      = 4u;
static const uint kAtmoAo          = 8u;
static const uint kAtmoClouds      = 16u;
static const uint kAtmoStars       = 32u;
static const uint kAtmoCloudBilateral = 64u;
static const uint kAtmoCloudFlyThrough = 128u;
static const uint kAtmoBentNormal = 256u;  // T9.3: aoSrv is RGBA8: x = AO, yzw = view-space bent normal * 0.5 + 0.5
static const uint kAtmoWeatherFlow = 512u; // T7.7: weather is transitioning -> smooth tiled double-buffered sky capture

ConstantBuffer<WorldView> g_View : register(b2);
float AirStart() { return g_View.treeWind.w; }  // T25.7: m before the lens without fog and haze (0 but for flat pictures)

// T15.4: what the resolve writes per pixel. At quarter rate the shaded pixel stands for its 2x2 block.
#ifndef COARSE_SHADING
#define COARSE_SHADING 0
#endif
#if COARSE_SHADING
#define WRITE_PIXEL(target, at, value) { const uint2 block_ = uint2(at) & ~1u; target[block_] = value; target[block_ + uint2(1, 0)] = value; target[block_ + uint2(0, 1)] = value; target[block_ + 1u] = value; }
#else
#define WRITE_PIXEL(target, at, value) target[uint2(at)] = value
#endif

// ---- T10.3: an instance's meshlet list --------------------------------------------------
// With the cluster LOD on and a mesh that has a hierarchy, an instance draws its cut
// (ClusterLod.hlsl): the camera cut in the camera view, the shadow cut in shadow views. The
// cut holds meshlet indices; the visibility bit of a cut meshlet is its cluster index, so it
// stays the same while the cut changes.
struct DagCluster      // 32 bytes (AssetDatabase DagClusterGpu)
{
    float4 lodSphere;
    float lodError;
    uint triangleCount;
    uint level;
    uint generatingPage;  // T10.5: page code of the finer group it stands for (ClusterLod.hlsl PageResident)
};

struct MeshletList
{
    uint offset;  // first meshlet (plain mesh) or first cut entry
    uint count;
    bool cut;
};

MeshletList InstanceMeshlets(uint instanceId, MeshInfo mesh, bool shadow)
{
    MeshletList l;
    l.offset = mesh.meshletOffset;
    l.count  = mesh.meshletCount;
    l.cut    = false;
    if (g_View.clusterLod.x != kInvalidIndex && mesh.dag.y != 0u)
    {
        ByteAddressBuffer table = ResourceDescriptorHeap[g_View.clusterLod.x];
        const uint2 e = table.Load2(instanceId * 16 + (shadow ? 8u : 0u));
        l.offset = e.x;
        l.count  = e.y;
        l.cut    = true;
    }
    return l;
}

uint ListMeshlet(MeshletList l, uint local)
{
    if (!l.cut) return l.offset + local;
    ByteAddressBuffer cut = ResourceDescriptorHeap[g_View.clusterLod.y];
    return cut.Load((l.offset + local) * 4);
}

// Visibility bit of a list entry, relative to the instance's base bit.
uint ListBit(MeshletList l, MeshInfo mesh, uint local, uint meshletIndex)
{
    return l.cut ? meshletIndex - mesh.dag.w : local;
}

int SkinVertexDelta(Instance inst)
{
    return asint(inst.normal[1].w);
}

// ---- Cluster geometry (T10.5) -------------------------------------------------------------
// A meshlet reads its vertices through the meshlet vertex list from the vertex pool. A cluster
// of a streamed mesh (vertexOffset bit 31) reads them from its page: bits 15..30 are the page,
// bits 0..14 the dword offset in it; the page table gives the 128 KiB slot of the page pool.
struct ClusterGeometry
{
    uint vertexBase;    // list offset, or byte address in the page pool
    uint triangleBase;
    int skinDelta;
    bool streamed;
};

ClusterGeometry OpenCluster(Meshlet m, Instance inst)
{
    ClusterGeometry g;
    g.vertexBase   = m.vertexOffset;
    g.triangleBase = m.triangleOffset;
    g.skinDelta    = SkinVertexDelta(inst);
    g.streamed     = g_View.clusterStream.x != kInvalidIndex && (m.vertexOffset & 0x80000000u) != 0u;
    if (g.streamed)
    {
        StructuredBuffer<uint> pageTable = ResourceDescriptorHeap[g_View.clusterStream.y];
        const uint slot = pageTable[(m.vertexOffset >> 15) & 0xFFFFu];  // resident: the cut only holds resident clusters
        g.vertexBase   = (slot << 17) + (m.vertexOffset & 0x7FFFu) * 4u;
        g.triangleBase = (slot << 17) + m.triangleOffset * 4u;
    }
    return g;
}

Vertex ClusterVertex(ClusterGeometry g, uint i)
{
    if (g.streamed)
    {
        ByteAddressBuffer pool = ResourceDescriptorHeap[g_View.clusterStream.x];
        return pool.Load<Vertex>(g.vertexBase + i * 48u);
    }
    StructuredBuffer<uint> list       = ResourceDescriptorHeap[g_View.meshletVertexSrv];
    StructuredBuffer<Vertex> vertices = ResourceDescriptorHeap[g_View.vertexSrv];
    return vertices[uint(int(list[g.vertexBase + i]) + g.skinDelta)];
}

// 3 x u8 cluster-local vertex indices.
uint ClusterTriangle(ClusterGeometry g, uint t)
{
    if (g.streamed)
    {
        ByteAddressBuffer pool = ResourceDescriptorHeap[g_View.clusterStream.x];
        return pool.Load(g.triangleBase + t * 4u);
    }
    StructuredBuffer<uint> tris = ResourceDescriptorHeap[g_View.meshletTriangleSrv];
    return tris[g.triangleBase + t];
}

// An animated mesh keeps last frame's positions behind its skinned vertices (SkinningCS), four to a vertex slot; the bounds of
// its meshlets follow. `index` counts from the first vertex of the mesh.
// T13.7: how many vertices the slice of a posed mesh has room for; last frame's positions and the bounds lie behind them.
uint SkinCapacity(Instance inst) { return asuint(inst.normal[2].w); }
uint SkinPrevSlots(uint vertexCount) { return (vertexCount + 3u) / 4u; }
float3 SkinPrevPosition(Instance inst, MeshInfo mesh, uint index)
{
    StructuredBuffer<Vertex> vertices = ResourceDescriptorHeap[g_View.vertexSrv];
    const Vertex p = vertices[uint(int(mesh.baseVertex) + SkinVertexDelta(inst)) + SkinCapacity(inst) + index / 4u];
    switch (index & 3u)
    {
        case 0u: return p.position;
        case 1u: return p.normal;
        case 2u: return p.tangent.xyz;
        default: return float3(p.tangent.w, p.uv);
    }
}
// Puts last frame's pose into the corners of a triangle (mesh space). Does nothing for meshes that are not animated.
void ClusterPrevPose(ClusterGeometry g, Instance inst, uint tri, inout Vertex a, inout Vertex b, inout Vertex c)
{
    if (g.skinDelta == 0) return;
    StructuredBuffer<uint> list       = ResourceDescriptorHeap[g_View.meshletVertexSrv];
    StructuredBuffer<MeshInfo> meshes = ResourceDescriptorHeap[g_View.meshSrv];
    const MeshInfo mesh = meshes[inst.mesh];
    a.position = SkinPrevPosition(inst, mesh, list[g.vertexBase + (tri & 0xFFu)] - mesh.baseVertex);
    b.position = SkinPrevPosition(inst, mesh, list[g.vertexBase + ((tri >> 8) & 0xFFu)] - mesh.baseVertex);
    c.position = SkinPrevPosition(inst, mesh, list[g.vertexBase + ((tri >> 16) & 0xFFu)] - mesh.baseVertex);
}

// Sway of a mesh-space point; root = xz of the object's world translation.
// ---- T26.3 ------------------------------------------------------------------------------------
static const float kAirMapSize = 1024.0, kAirTexel = 4.0;  // m
struct AirBody { float3 now; float radius; float3 before; float height; };

bool AirShared() { return g_View.air.x != kInvalidIndex; }
bool AirBefore(float t) { return t < g_View.cameraPos.w; }

// xy: pushes (m/s), z: gust, w: swirl. p: xz relative to the render origin.
float4 AirMapAt(float2 p, bool before)
{
    Texture2D<float4> map = ResourceDescriptorHeap[before ? g_View.air.y : g_View.air.x];
    return map.SampleLevel(g_LinearWrap, (p + g_View.worldTile.xz) / kAirMapSize, 0);
}
// The wind of the map with its gusts, without pushes (m/s).
float3 AirWindOf(float4 m)
{
    const float3 w = g_View.airWind.xyz;
    const float2 xz = w.xz * (0.35 + 1.15 * m.z) + float2(-w.z, w.x) * m.w;
    return float3(xz.x, w.y, xz.y);
}
// What pushes the air at a place in space (m/s).
float3 AirPushesAt(float3 p)
{
    float3 v = 0.0;
    if (g_View.airCount.x > 0u)
    {
        StructuredBuffer<AirPush> pushes = ResourceDescriptorHeap[g_View.air.z];
        for (uint i = 0u; i < g_View.airCount.x; ++i) v += AirPushAt(pushes[i], p);
    }
    return v;
}
// For effects (m/s): half of the wind, as much as arrives near the ground, and all that pushes the air.
float3 AirForEffects(float3 p)
{
    const float3 half1 = float3(g_View.treeWind.x, 0.0, g_View.treeWind.y) * (g_View.treeWind.z * 6.0);
    if (!AirShared()) return half1;
    return AirWindOf(AirMapAt(p.xz, false)) * (g_View.treeWind.z > 0.0 ? 0.5 : 0.0) + AirPushesAt(p);
}
// For cloth and fur, which have a wind and a flutter of their own (0..1): the wind they get, with gusts and pushes (m/s).
float3 AirOnThing(float3 p, float3 wind, float flutter, float middle, float catches)
{
    if (!AirShared()) return wind * flutter;
    const float4 m = AirMapAt(p.xz, false);
    return (wind * (0.35 + 1.15 * m.z) + float3(-wind.z, 0.0, wind.x) * m.w) * middle + wind * (0.6 * (flutter - middle)) + AirPushesAt(p) * catches;
}

// Plants bend with wind and pushes up to this many times the wind of 12 m/s. Culling counts on it.
static const float kAirMostLean = 2.5;
float TreeWindMost() { return AirShared() && g_View.airCount.x > 0u ? max(g_View.treeWind.z, kAirMostLean) : g_View.treeWind.z; }

// Bodies part the plants they walk through. The foot of a plant stays; high = metres above it.
static const float kAirMostPart = 0.6;
float2 AirPartOf(AirBody b, float3 at, float3 world)
{
    const float3 d = world - at;
    const float r = b.radius * 1.4 + 0.35, l = length(d.xz);
    if (l >= r || d.y < -0.3 || d.y > b.height + 0.5) return 0.0;
    const float k = 1.0 - l / r;
    return d.xz / max(l, 0.05) * (k * (2.0 - k) * r * 0.75) * saturate((b.height + 0.5 - d.y) * 2.0);
}
float3 AirPartEnd(float2 o, float3 world, float3 root)
{
    const float l = length(o);
    if (l <= 0.0) return 0.0;
    o *= min(1.0, kAirMostPart / l) * smoothstep(0.05, 0.6, world.y - root.y);
    return float3(o.x, -0.25 * length(o), o.y);
}
float3 AirPart(float3 world, float3 root, bool before)
{
    if (g_View.airCount.y == 0u) return 0.0;
    const float3 toCam = root - g_View.cameraPos.xyz;
    if (dot(toCam, toCam) > 45.0 * 45.0) return 0.0;
    StructuredBuffer<AirBody> bodies = ResourceDescriptorHeap[g_View.air.w];
    float2 o = 0.0;
    for (uint i = 0u; i < g_View.airCount.y; ++i)
    {
        const AirBody b = bodies[i];
        o += AirPartOf(b, before ? b.before : b.now, world);
    }
    return AirPartEnd(o, world, root);
}
// Three points of one plant at once, now; and what changed since the last frame at a point between them. For shaders that need a whole
// triangle: AirPart() for every corner and both frames puts ten of these loops into Material Resolve, which cost it 1 ms everywhere.
void AirPart3(float3 a, float3 b, float3 c, float3 root, out float3 pa, out float3 pb, out float3 pc)
{
    pa = pb = pc = 0.0;
    const float3 toCam = root - g_View.cameraPos.xyz;
    [branch] if (g_View.airCount.y == 0u || dot(toCam, toCam) > 45.0 * 45.0) return;
    StructuredBuffer<AirBody> bodies = ResourceDescriptorHeap[g_View.air.w];
    float2 oa = 0.0, ob = 0.0, oc = 0.0;
    [loop] for (uint i = 0u; i < g_View.airCount.y; ++i)
    {
        const AirBody body = bodies[i];
        oa += AirPartOf(body, body.now, a); ob += AirPartOf(body, body.now, b); oc += AirPartOf(body, body.now, c);
    }
    pa = AirPartEnd(oa, a, root); pb = AirPartEnd(ob, b, root); pc = AirPartEnd(oc, c, root);
}
float3 AirPartChange(float3 world, float3 root)
{
    const float3 toCam = root - g_View.cameraPos.xyz;
    [branch] if (g_View.airCount.y == 0u || dot(toCam, toCam) > 45.0 * 45.0) return 0.0;
    StructuredBuffer<AirBody> bodies = ResourceDescriptorHeap[g_View.air.w];
    float2 now = 0.0, before = 0.0;
    [loop] for (uint i = 0u; i < g_View.airCount.y; ++i)
    {
        const AirBody body = bodies[i];
        now += AirPartOf(body, body.now, world); before += AirPartOf(body, body.before, world);
    }
    return AirPartEnd(now, world, root) - AirPartEnd(before, world, root);
}

// A plant without the hierarchy of a tree. xy: which way it leans (xz of the world), z: how much it swings, w: phase of that.
// Times FoliageBend() it is the way of a point in mesh space.
float4 FoliageLean(float2 root, float t)
{
    const float4 m = AirMapAt(root, AirBefore(t));
    const float3 v = AirWindOf(m);
    float2 lean = v.xz * (g_View.treeWind.z > 0.0 ? 1.0 / 12.0 : 0.0);
    lean *= min(1.0, 1.1 / max(length(lean), 1e-3));
    lean += m.xy / 4.0;  // a small plant is stiff against the wind it lives in, not against a blast
    const float l = length(lean), phase = root.x * 0.73 + root.y * 0.59 + g_View.worldTile.w + t * 2.4;
    const float swing = min(l, 1.0);
    lean *= 0.75 + 0.22 * sin(phase);
    return float4(lean, 0.30 * swing, fmod(phase * 2.3, 6.2831853));
}
float FoliageBend(float height, float strength) { const float h = max(height, 0.0); return h * h * strength * 0.14; }
// Never farther than 0.6 of its height, about 30 degrees.
float3 FoliageLeans(float2 lean, float height, float strength)
{
    const float2 o = lean * FoliageBend(height, strength);
    return float3(o.x, 0.0, o.y) / (1.0 + length(o) / max(0.6 * height, 1e-3));
}

float3 FoliageWindOffset(float3 localPos, float2 root, float strength, float t)
{
    const float h = max(localPos.y, 0.0);
    const float phase = root.x * 0.73 + root.y * 0.59 + g_View.worldTile.w + t * 2.4;  // T10.1: + the origin's phase
    const float gust = sin(phase) + 0.35 * sin(phase * 2.3 + localPos.x * 1.7);
    const float bend = h * h * strength * 0.14;
    return float3(gust * bend, 0.0, cos(phase * 0.8) * bend * 0.6);
}

// part: where bodies push the point (m, world space)
float3 FoliageAt(Instance inst, float3 localPos, float4 lean, float3 part)
{
    const float3 x = float3(inst.world[0].x, inst.world[1].x, inst.world[2].x), y = float3(inst.world[0].y, inst.world[1].y, inst.world[2].y), z = float3(inst.world[0].z, inst.world[1].z, inst.world[2].z);
    const float size = max(dot(y, y), 1e-6);
    const float3 way = part + FoliageLeans(lean.xy, localPos.y, inst.normal[2].w) * sqrt(size);
    return localPos + float3(dot(x, way), dot(y, way), dot(z, way)) / size + float3(lean.z * sin(lean.w + localPos.x * 1.7), 0.0, 0.0) * FoliageBend(localPos.y, inst.normal[2].w);
}

float3 ApplyFoliageWind(Instance inst, float3 localPos, float t)
{
    if ((inst.flags & 4u) == 0u) return localPos;
    if (AirShared())
    {
        const float3 root = float3(inst.world[0].w, inst.world[1].w, inst.world[2].w);
        const float4 q = float4(localPos, 1.0);
        const float3 world = float3(dot(inst.world[0], q), dot(inst.world[1], q), dot(inst.world[2], q));
        return FoliageAt(inst, localPos, FoliageLean(root.xz, t), AirPart(world, root, AirBefore(t)));
    }
    return localPos + FoliageWindOffset(localPos, float2(inst.world[0].w, inst.world[2].w), inst.normal[2].w, t);
}

// ---- T11.5: trees sway in world space: the trunk bends, branches swing, leaves flutter -------
// Vertices carry their place in that hierarchy in |tangent.w| - 1 (TreeGenerator.h packTreeWind): 7 bits branch, 8 bits phase, 7 bits leaf.
bool IsTree(Instance inst) { return inst.normal[2].w < 0.0 && (inst.flags & 4u) != 0u; }

struct TreeSway
{
    float2 trunk;   // m per TreeBend()
    float2 dir;
    float gust, own, t, strength;
};

float TreeBend(float height) { const float h = max(height, 0.0); return 0.02 * h * h / (1.0 + 0.06 * h); }

// root: xz of the tree's foot relative to the render origin.
TreeSway MakeTreeSway(float2 root, float strength, float t)
{
    TreeSway s;
    const float2 d = g_View.treeWind.xy, p = root + g_View.worldTile.xz;
    const float along = dot(p, d), across = dot(p, float2(-d.y, d.x));
    s.dir      = d;
    s.t        = t;
    s.own      = frac(dot(p, float2(0.754878, 0.569840))) * 6.2831853;
    s.strength = strength * g_View.treeWind.z;
    if (AirShared())
    {
        const float4 m = AirMapAt(root, AirBefore(t));
        const float2 push = m.xy / 12.0;
        const float most = TreeWindMost(), l = length(push);
        s.gust  = saturate(m.z + 0.5 * l);
        s.trunk = (d * (0.15 + 0.75 * m.z + (0.10 + 0.22 * m.z) * sin(t * 1.35 + s.own)) + float2(-d.y, d.x) * (m.w * 0.6 + (0.05 + 0.2 * m.z) * sin(t * 1.08 + s.own * 1.7))) * s.strength + push * strength;
        s.trunk *= min(1.0, 1.2 * strength * most / max(length(s.trunk), 1e-4));
        s.strength = strength * min(g_View.treeWind.z + l, most);
        return s;
    }
    // Gusts travel at the speed of the grass' ones.
    s.gust  = saturate(0.42 + 0.34 * sin(along * 0.119 - t * 1.25 + 1.3 * sin(across * 0.041)) + 0.24 * sin(along * 0.31 - t * 3.2 + across * 0.17));
    s.trunk = (d * (0.15 + 0.75 * s.gust + (0.10 + 0.22 * s.gust) * sin(t * 1.35 + s.own)) + float2(-d.y, d.x) * (0.05 + 0.2 * s.gust) * sin(t * 1.08 + s.own * 1.7)) * s.strength;
    return s;
}

// rel: world-space vector from the tree's foot.
float3 TreeOffset(TreeSway s, float3 rel, float packed)
{
    const uint bits = uint(abs(packed) - 0.5);
    const float branch = float(bits & 127u) / 127.0, phase = float((bits >> 7) & 255u) * (6.2831853 / 256.0) + s.own, leaf = float(bits >> 15) / 127.0;
    float3 o = float3(s.trunk.x, 0.0, s.trunk.y) * TreeBend(rel.y);
    const float swing = branch * (0.05 + 0.2 * s.gust) * s.strength;
    o.y  += swing * (sin(s.t * 2.1 + phase) + 0.4 * sin(s.t * 3.7 + phase * 2.0));
    o.xz += swing * (s.dir * (0.6 * sin(s.t * 1.7 + phase * 1.3) + 0.5) + float2(-s.dir.y, s.dir.x) * 0.5 * sin(s.t * 2.5 + phase * 3.0));
    if (leaf > 0.0)
    {
        const float f = s.t * (6.0 + 3.0 * s.gust), at = dot(rel, float3(9.1, 13.7, 11.3)) * 0.5 + phase * 5.0;
        o += leaf * (0.006 + 0.028 * s.gust) * min(s.strength, 2.0) * float3(sin(f + at), sin(f * 1.31 + at * 1.2), cos(f * 0.87 + at));
    }
    return o;
}

float TreePartShare(float packed) { const uint bits = uint(abs(packed) - 0.5); return saturate(float(bits & 127u) / 32.0 + float(bits >> 15) / 64.0); }
float3 TreePart(float3 world, float3 root, float packed, bool before)
{
    if (!AirShared() || g_View.airCount.y == 0u) return 0.0;
    return AirPart(world, root, before) * TreePartShare(packed);
}

// How far a branch or leaf leaves the trunk's motion, for culling bounds (0 = not a tree).
float TreeMargin(Instance inst)
{
    const float parted = AirShared() && g_View.airCount.y > 0u && (inst.flags & 4u) != 0u ? kAirMostPart * 1.1 : 0.0;  // T26.3
    if (IsTree(inst)) return 0.45 * -inst.normal[2].w * TreeWindMost() + parted;
    if (parted == 0.0 && (g_View.airCount.x == 0u || !AirShared())) return 0.0;
    if ((inst.flags & 4u) == 0u) return 0.0;
    return parted + (g_View.airCount.x > 0u ? 1.2 * inst.sphere.w : 0.0);  // FoliageLeans: 0.6 of a height of two radii
}

// Bounding radius of an instance with everything the wind can add to it.
float InstanceCullRadius(Instance inst) { return inst.sphere.w + TreeMargin(inst) + (IsTree(inst) ? 1.2 * -inst.normal[2].w * TreeWindMost() * TreeBend(2.0 * inst.sphere.w) : 0.0); }

float3 InstancePoint(float4 rows[3], float3 p) { const float4 q = float4(p, 1.0); return float3(dot(rows[0], q), dot(rows[1], q), dot(rows[2], q)); }
float3 InstanceRoot(float4 rows[3]) { return float3(rows[0].w, rows[1].w, rows[2].w); }

float3 TransformPoint(Instance inst, float3 p)
{
#ifdef PLANTS_AT_REST
    return InstancePoint(inst.world, p);
#endif
    if (IsTree(inst))  // the trunk's part only: bounds
    {
        const float3 w = InstancePoint(inst.world, p), root = InstanceRoot(inst.world);
        const TreeSway s = MakeTreeSway(root.xz, -inst.normal[2].w, g_View.cameraPos.w);
        return w + float3(s.trunk.x, 0.0, s.trunk.y) * TreeBend(w.y - root.y);
    }
    const float3 lp = ApplyFoliageWind(inst, p, g_View.cameraPos.w);
    const float4 p4 = float4(lp, 1.0);
    return float3(dot(inst.world[0], p4), dot(inst.world[1], p4), dot(inst.world[2], p4));
}

float MaxScale(Instance inst)
{
    // Largest axis scale: columns of the rotation-scale part.
    const float3 c0 = float3(inst.world[0].x, inst.world[1].x, inst.world[2].x);
    const float3 c1 = float3(inst.world[0].y, inst.world[1].y, inst.world[2].y);
    const float3 c2 = float3(inst.world[0].z, inst.world[1].z, inst.world[2].z);
    return sqrt(max(dot(c0, c0), max(dot(c1, c1), dot(c2, c2))));
}

// World-space bounding sphere of a meshlet. An animated mesh keeps the spheres of its current pose behind the skinned
// vertices of the instance and last frame's positions, one vertex each (SkinBoundsCS): position = centre, uv.x = radius, in mesh space.
// The level of detail rays meet: the finest one, and for a posed mesh (T13.7) the one in bits 16..19 of the flags.
uint RayMesh(Instance inst)
{
    return inst.mesh - ((inst.flags >> 4) & 15u) + (SkinVertexDelta(inst) != 0 ? (inst.flags >> 16) & 15u : 0u);
}

float4 MeshletBounds(Instance inst, MeshInfo mesh, Meshlet m, uint meshletIndex)
{
    float4 sphere = m.sphere;
    const int delta = SkinVertexDelta(inst);
    if (delta != 0)
    {
        StructuredBuffer<Vertex> vertices = ResourceDescriptorHeap[g_View.vertexSrv];
        const Vertex b = vertices[uint(int(mesh.baseVertex) + delta) + SkinCapacity(inst) + SkinPrevSlots(SkinCapacity(inst)) + (meshletIndex - mesh.meshletOffset)];
        sphere = float4(b.position, b.uv.x);
    }
    return float4(TransformPoint(inst, sphere.xyz), sphere.w * MaxScale(inst) + TreeMargin(inst));
}

float3 TransformVertex(Instance inst, Vertex v)
{
#ifdef PLANTS_AT_REST
    return InstancePoint(inst.world, v.position);
#endif
    if (!IsTree(inst)) return TransformPoint(inst, v.position);
    const float3 w = InstancePoint(inst.world, v.position), root = InstanceRoot(inst.world);
    return w + TreeOffset(MakeTreeSway(root.xz, -inst.normal[2].w, g_View.cameraPos.w), w - root, v.tangent.w) + TreePart(w, root, v.tangent.w, false);
}

float3 TransformNormal(Instance inst, float3 n)
{
    return float3(dot(inst.normal[0].xyz, n), dot(inst.normal[1].xyz, n), dot(inst.normal[2].xyz, n));
}

float3 TransformPrevPoint(Instance inst, float3 p)
{
    const float3 lp = ApplyFoliageWind(inst, p, max(g_View.cameraPos.w - g_View.deltaTime, 0.0));
    const float4 p4 = float4(lp, 1.0);
    return float3(dot(inst.prevWorld[0], p4), dot(inst.prevWorld[1], p4), dot(inst.prevWorld[2], p4));
}

float3 TransformPrevVertex(Instance inst, Vertex v)
{
    if (!IsTree(inst)) return TransformPrevPoint(inst, v.position);
    const float3 w = InstancePoint(inst.prevWorld, v.position), root = InstanceRoot(inst.prevWorld);
    return w + TreeOffset(MakeTreeSway(root.xz, -inst.normal[2].w, max(g_View.cameraPos.w - g_View.deltaTime, 0.0)), w - root, v.tangent.w) + TreePart(w, root, v.tangent.w, true);
}

// Three vertices of one triangle, the same as TransformVertex() of each. parts: how far bodies push each of them (rows, m).
void TransformTriangle(Instance inst, Vertex a, Vertex b, Vertex c, out float3 wa, out float3 wb, out float3 wc, out float3x3 parts)
{
    parts = (float3x3)0.0;
    wa = InstancePoint(inst.world, a.position); wb = InstancePoint(inst.world, b.position); wc = InstancePoint(inst.world, c.position);
    [branch] if ((inst.flags & 4u) == 0u) return;
    const float3 root = InstanceRoot(inst.world);
    const bool air = AirShared();
    [branch] if (air) AirPart3(wa, wb, wc, root, parts[0], parts[1], parts[2]);
    [branch] if (IsTree(inst))
    {
        parts[0] *= TreePartShare(a.tangent.w); parts[1] *= TreePartShare(b.tangent.w); parts[2] *= TreePartShare(c.tangent.w);
        const TreeSway s = MakeTreeSway(root.xz, -inst.normal[2].w, g_View.cameraPos.w);
        wa += TreeOffset(s, wa - root, a.tangent.w) + parts[0];
        wb += TreeOffset(s, wb - root, b.tangent.w) + parts[1];
        wc += TreeOffset(s, wc - root, c.tangent.w) + parts[2];
    }
    else if (air)
    {
        const float4 lean = FoliageLean(root.xz, g_View.cameraPos.w);
        wa = InstancePoint(inst.world, FoliageAt(inst, a.position, lean, parts[0]));
        wb = InstancePoint(inst.world, FoliageAt(inst, b.position, lean, parts[1]));
        wc = InstancePoint(inst.world, FoliageAt(inst, c.position, lean, parts[2]));
    }
    else
    {
        wa = InstancePoint(inst.world, a.position + FoliageWindOffset(a.position, root.xz, inst.normal[2].w, g_View.cameraPos.w));
        wb = InstancePoint(inst.world, b.position + FoliageWindOffset(b.position, root.xz, inst.normal[2].w, g_View.cameraPos.w));
        wc = InstancePoint(inst.world, c.position + FoliageWindOffset(c.position, root.xz, inst.normal[2].w, g_View.cameraPos.w));
    }
}
void TransformTriangle(Instance inst, Vertex a, Vertex b, Vertex c, out float3 wa, out float3 wb, out float3 wc)
{
    float3x3 parts;
    TransformTriangle(inst, a, b, c, wa, wb, wc, parts);
}
// The point with the weights l one frame ago. What bodies pushed is taken from `parts` and changed by how much they moved since:
// where nobody moves the point does not move either.
float3 TransformPrevTriangle(Instance inst, Vertex a, Vertex b, Vertex c, float3 l, float3x3 parts)
{
    const float3 p = a.position * l.x + b.position * l.y + c.position * l.z;
    [branch] if ((inst.flags & 4u) == 0u) return InstancePoint(inst.prevWorld, p);
    const float t = max(g_View.cameraPos.w - g_View.deltaTime, 0.0);
    const float3 root = InstanceRoot(inst.prevWorld), rest = InstancePoint(inst.prevWorld, p);
    const bool tree = IsTree(inst);
    float3 part = 0.0;
    [branch] if (AirShared())
    {
        const float share = tree ? TreePartShare(a.tangent.w) * l.x + TreePartShare(b.tangent.w) * l.y + TreePartShare(c.tangent.w) * l.z : 1.0;
        part = mul(l, parts) - AirPartChange(rest, root) * share;
    }
    [branch] if (tree)
    {
        const TreeSway s = MakeTreeSway(root.xz, -inst.normal[2].w, t);
        const float3 pa = InstancePoint(inst.prevWorld, a.position), pb = InstancePoint(inst.prevWorld, b.position), pc = InstancePoint(inst.prevWorld, c.position);
        return (pa + TreeOffset(s, pa - root, a.tangent.w)) * l.x + (pb + TreeOffset(s, pb - root, b.tangent.w)) * l.y + (pc + TreeOffset(s, pc - root, c.tangent.w)) * l.z + part;
    }
    const float2 stem = float2(inst.world[0].w, inst.world[2].w);
    if (AirShared()) return InstancePoint(inst.prevWorld, FoliageAt(inst, p, FoliageLean(stem, t), 0.0)) + part;
    return InstancePoint(inst.prevWorld, p + FoliageWindOffset(p, stem, inst.normal[2].w, t));
}

uint ClusterIndex(float2 pixel, float viewZ)
{
    const uint2 tile = min(uint2(pixel) / g_View.clusterTileSize, uint2(g_View.clusterDimX - 1, g_View.clusterDimY - 1));
    const float s = log(max(viewZ, g_View.clusterParams.z)) * g_View.clusterParams.x + g_View.clusterParams.y;
    const uint slice = min(uint(max(s, 0.0)), g_View.clusterDimZ - 1);
    return (slice * g_View.clusterDimY + tile.y) * g_View.clusterDimX + tile.x;
}

float3 TransformDir(Instance inst, float3 d)
{
    return float3(dot(inst.world[0].xyz, d), dot(inst.world[1].xyz, d), dot(inst.world[2].xyz, d));
}

float2 SignNotZero(float2 v)
{
    return float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
}

// Maps unit 3D direction -> octahedral coordinates in [-1, 1]^2.
float2 OctEncode(float3 v)
{
    const float invL1 = rcp(max(abs(v.x) + abs(v.y) + abs(v.z), 1e-6));
    float2 p = v.xy * invL1;
    if (v.z < 0.0) p = (1.0 - abs(p.yx)) * SignNotZero(p);
    return p;
}

// Maps octahedral coordinates in [-1, 1]^2 -> unit 3D direction.
float3 OctDecode(float2 e)
{
    float3 v = float3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0) v.xy = (1.0 - abs(v.yx)) * SignNotZero(v.xy);
    return normalize(v);
}

// Artist gradient sky (used when the physical atmosphere is off).
float3 LegacySkyColor(float3 dir)
{
    const float y = dir.y;
    float3 c = (y >= 0.0)
        ? lerp(g_View.skyHorizon.rgb, g_View.skyZenith.rgb, pow(saturate(y), 0.5))
        : lerp(g_View.skyHorizon.rgb, g_View.groundColor.rgb, pow(saturate(-y * 3.0), 0.5));
    if (g_View.sunDirection.w > 0.0)
    {
        const float sd = dot(dir, g_View.sunDirection.xyz);
        c += g_View.sunColor.rgb * (pow(saturate(sd), 800.0) * 2.0 + pow(saturate(sd), 8.0) * 0.04);
    }
    return c;
}

bool PhysicalSky()
{
    return (g_View.atmoFlags & kAtmoPhysicalSky) != 0u && g_View.skyEnvSrv != kInvalidIndex && g_View.skyShSrv != kInvalidIndex;
}

// Sky radiance along dir, without the sun disk (ray misses, reflection fallbacks).
// With the physical atmosphere this is the octahedral sky capture; roughness picks a blurrier mip.
float3 SkyColorLod(float3 dir, float roughness)
{
    if (PhysicalSky())
    {
        Texture2D<float4> env = ResourceDescriptorHeap[g_View.skyEnvSrv];
        const float lod = saturate(roughness) * float(max(g_View.skyEnvMips, 1u) - 1u);
        const float2 uv = OctEncode(normalize(dir)) * 0.5 + 0.5;
        const float3 c = env.SampleLevel(g_LinearClamp, uv, lod).rgb;
        if (g_View.skyBlend >= 1.0) return c;
        Texture2D<float4> prev = ResourceDescriptorHeap[g_View.skyEnvPrevSrv];
        return lerp(prev.SampleLevel(g_LinearClamp, uv, lod).rgb, c, g_View.skyBlend);
    }
    return LegacySkyColor(dir);
}

float3 SkyColor(float3 dir)
{
    return SkyColorLod(dir, 0.0);
}

// Cosine-weighted sky irradiance divided by pi (so albedo * SkyIrradiance(n) is the
// outgoing Lambert radiance). Physical sky: 9-coefficient SH of the sky capture.
float3 SkyIrradiance(float3 n)
{
    if (PhysicalSky())
    {
        StructuredBuffer<float4> sh = ResourceDescriptorHeap[g_View.skyShSrv];
        const float x = n.x, y = n.y, z = n.z;
        const float b[9] = { 1.0, y, z, x, x * y, y * z, 3.0 * z * z - 1.0, x * z, x * x - y * y };
        float3 e = 0.0;
        [unroll] for (uint k = 0; k < 9; ++k) e += sh[k].rgb * b[k];
        if (g_View.skyBlend < 1.0)
        {
            StructuredBuffer<float4> prev = ResourceDescriptorHeap[g_View.skyShPrevSrv];
            float3 ep = 0.0;
            [unroll] for (uint k = 0; k < 9; ++k) ep += prev[k].rgb * b[k];
            e = lerp(ep, e, g_View.skyBlend);
        }
        return max(e, 0.0);
    }
    return LegacySkyColor(n);
}

// Sun transmittance through the cloud layer at a world position (1 = no cloud). The shadow
// maps store transmittance along the sun direction from points on the cloud base plane, so a
// receiver looks up where its sun ray crosses that plane. T7.4: a 16 km near map (62 m texels)
// and a 64 km far map (250 m texels, mountains 10-30 km out); the near map fades into the far
// one over its outer 10 %, the far one fades to no shadow over its outer 10 %.
float CloudShadowMap(uint srv, float4 placement, float2 xz, out float weight)
{
    const float2 uv = (xz - placement.xy) / placement.z;
    weight = 0.0;
    if (srv == kInvalidIndex || any(uv <= 0.0) || any(uv >= 1.0)) return 1.0;
    Texture2D<float> map = ResourceDescriptorHeap[srv];
    const float2 e = min(uv, 1.0 - uv);
    weight = saturate(min(e.x, e.y) * 10.0);
    return map.SampleLevel(g_LinearClamp, uv, 0);
}

float CloudShadow(float3 p)
{
    if ((g_View.atmoFlags & kAtmoClouds) == 0u || g_View.cloudShadowSrv == kInvalidIndex) return 1.0;
    const float3 s = g_View.sunDirection.xyz;
    if (g_View.sunDirection.w <= 0.0 || s.y <= 0.01) return 1.0;
    const float t = max(g_View.cloudLayer.x - p.y, 0.0) / s.y;
    const float2 xz = p.xz + s.xz * t;
    float wNear, wFar;
    const float trNear = CloudShadowMap(g_View.cloudShadowSrv, g_View.cloudShadow, xz, wNear);
    float tr = trNear;
    float w = wNear;
    if (wNear < 1.0 && g_View.cloudShadowFarSrv != kInvalidIndex)  // off: exactly the near-only result
    {
        const float trFar = CloudShadowMap(g_View.cloudShadowFarSrv, g_View.cloudShadowFar, xz, wFar);
        tr = lerp(trFar, trNear, wNear);
        w = lerp(wFar, 1.0, wNear);
    }
    return lerp(1.0, tr, g_View.cloudShadow.w * w * saturate((s.y - 0.01) * 20.0));
}


// T7.4 swept-heightfield terrain sun shadow (1 = lit). The horizon map stores, per terrain texel, the
// max tan(elevation) of the terrain seen along the sun's azimuth; the sun is blocked when its own
// elevation is below that. Faded in from 1.5 to 3 km so the VSM keeps the near detail.
float TerrainShadow(float3 p)
{
    if (g_View.terrainHorizonSrv == kInvalidIndex) return 1.0;
    const float2 uv = (p.xz - g_View.terrainHorizon.xy) / g_View.terrainHorizon.zw;
    if (any(uv <= 0.0) || any(uv >= 1.0)) return 1.0;
    const float fade = saturate((distance(p, g_View.cameraPos.xyz) - 1500.0) / 1500.0);
    if (fade <= 0.0) return 1.0;
    Texture2D<float> map = ResourceDescriptorHeap[g_View.terrainHorizonSrv];
    const float3 s = g_View.sunDirection.xyz;
    const float tanSun = s.y / max(length(s.xz), 1e-4);
    const float lit = smoothstep(-0.03, 0.03, tanSun - map.SampleLevel(g_LinearClamp, uv, 0));
    return lerp(1.0, lit, fade);
}

// T9.5: sky irradiance past the last DDGI cascade, occluded by the terrain horizon. The map stores the
// share of the cosine-weighted sky dome (relative to the open slope) that the terrain leaves visible; the
// blocked share sees sunlit ground instead, taken as the sky capture below the horizon.
float3 SkyIrradianceAt(float3 p, float3 n)
{
    const float3 sky = SkyIrradiance(n);
    if (g_View.terrainSkyVisSrv == kInvalidIndex) return sky;
    const float2 uv = (p.xz - g_View.terrainSkyVis.xy) / g_View.terrainSkyVis.zw;
    if (any(uv <= 0.0) || any(uv >= 1.0)) return sky;
    Texture2D<float> map = ResourceDescriptorHeap[g_View.terrainSkyVisSrv];
    return lerp(SkyIrradiance(float3(0.0, -1.0, 0.0)), sky, map.SampleLevel(g_LinearClamp, uv, 0));
}


// ---- T26.8: what a light throws ------------------------------------------------------------------------------------------
struct LightPattern    // 64 bytes
{
    float3 right;      // of the light; the way it points is Light.direction
    uint picture;      // SRV, kInvalidIndex = none
    float3 up;
    uint profile;      // SRV: x around, y sqrt(angle / pi)
    float2 scroll;
    float repeats;
    float tanOuter;    // 0: a point light, the picture is a map of all directions
    float blur;        // rad
    float texels;      // of the picture along its side
    float firstMip;    // what is in memory
    uint square;       // 1 = up to the edges of the picture, no cone
};

static const float kLightPi = 3.14159265;
float3 LightThrows(Light L, LightPattern q, float3 dir, float spread)
{
    const float3 d = float3(dot(dir, q.right), dot(dir, q.up), dot(dir, L.direction));
    float3 c = 1.0;
    if (q.square != 0u && q.tanOuter > 0.0)
    {
        if (d.z <= 1e-4) return 0.0;
        const float edge = max(abs(d.x), abs(d.y)) / (d.z * q.tanOuter);
        const float soft = max(0.01 + q.blur / q.tanOuter, spread / q.tanOuter);
        c = saturate((1.0 - edge) / soft);
    }
    if (q.profile != kInvalidIndex)
    {
        Texture2D<float4> map = ResourceDescriptorHeap[q.profile];
        const float v = clamp(sqrt(acos(clamp(d.z, -1.0, 1.0)) / kLightPi), 0.5 / 256.0, 1.0 - 0.5 / 256.0);
        // Texel 0 lies at the angle 0.
        const float u = (abs(d.x) + abs(d.y) > 1e-6 ? atan2(d.y, d.x) / (2.0 * kLightPi) : 0.0) + 0.5 / 64.0;
        c *= map.SampleLevel(g_LinearWrap, float2(u, v), 0).r;
    }
    if (q.picture != kInvalidIndex && any(c > 0.0))
    {
        Texture2D<float4> map = ResourceDescriptorHeap[q.picture];
        float2 uv;
        float perRadian;
        if (q.tanOuter > 0.0)
        {
            if (d.z <= 1e-4) return 0.0;
            uv = float2(d.x, -d.y) / (d.z * q.tanOuter) * 0.5;
            perRadian = 0.5 / q.tanOuter;
        }
        else
        {
            uv = float2(atan2(d.x, d.z) / (2.0 * kLightPi), acos(clamp(d.y, -1.0, 1.0)) / kLightPi - 0.5);
            perRadian = 0.5 / kLightPi;
        }
        const float lod = max(log2(max((spread + q.blur) * perRadian * q.repeats * q.texels, 1.0)), q.firstMip);
        uv = uv * q.repeats + 0.5 + q.scroll;
        c *= map.SampleLevel(g_LinearWrap, uv, lod).rgb;
    }
    return c;
}

// Cone, picture and profile of a point or spot light towards P. dir: from the light to P (unit). coarse: m, how large what is lit is; 0 = a pixel.
float3 LightBeam(Light L, float3 P, float3 dir, float coarse = 0.0)
{
    const bool pattern = L.type <= 2u && L.pad.x == 2.0;
    float cone = 1.0;
    if (L.type == 2u)
    {
        const float sp = saturate(dot(dir, L.direction) * L.spotScale + L.spotOffset);
        cone = sp * sp;
    }
    if (!pattern) return cone;
    StructuredBuffer<LightPattern> patterns = ResourceDescriptorHeap[g_View.lightPatterns];
    const LightPattern q = patterns[asuint(L.pad.y)];
    if (q.square != 0u) cone = 1.0;
    if (cone <= 0.0) return 0.0;
    const float size = max(coarse, length(P - g_View.cameraPos.xyz) * g_View.pixelAngle);
    return cone * LightThrows(L, q, dir, size / max(length(P - L.position), 0.01));
}

#endif
